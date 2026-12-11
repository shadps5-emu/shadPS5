// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "common/thread.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/sleepq.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/linker.h"
#include "core/memory.h"
#include "core/signals.h"
#include "core/tls.h"
#include "elf_builder.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace fs = std::filesystem;
using namespace Core;
using namespace Libraries::Kernel;

namespace {

// clang-format off
	const std::vector<u8> CODE = {
		// 0x00: mov rax, fs:[0]; ret
		0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0xC3,
		// 0x0A: mov rax, rdi; ret
		0x48, 0x89, 0xF8, 0xC3,
	};
// clang-format on
constexpr u64 READ_TCB = 0x00, RETURN_ARG = 0x0A;
constexpr u64 TLS_SIZE = 0x30;

// What a test's guest threads share.
struct Shared {
    VAddr code = 0;
    std::atomic<int> count = 0;
    std::atomic<int> ended = 0;
    std::vector<PthreadT> threads;
    std::vector<VAddr> stacks;
};
Shared* g_shared = nullptr;

// The HLE table the test's functions come from.
Loader::SymbolsResolver* g_hle = nullptr;

// The libkernel function with this NID, as the game gets it.
template <typename F>
F Libkernel(const char* nid, const char* library = "libkernel") {
    Loader::SymbolResolver wanted{};
    wanted.name = nid;
    wanted.library = library;
    wanted.module = "libkernel";
    wanted.library_version = 1;
    const auto* symbol = g_hle->FindSymbol(wanted);
    EXPECT_NE(symbol, nullptr) << nid;
    return symbol ? reinterpret_cast<F>(symbol->virtual_address) : nullptr;
}

using CreateFn = s32(PS5_SYSV_ABI*)(PthreadT*, const PthreadAttrT*, PthreadEntryFunc, void*,
                                    const char*);
using JoinFn = s32(PS5_SYSV_ABI*)(PthreadT, void**);
using SelfFn = PthreadT(PS5_SYSV_ABI*)();
using ExitFn = void(PS5_SYSV_ABI*)(void*);
using OnceFn = s32(PS5_SYSV_ABI*)(PthreadOnce*, void(PS5_SYSV_ABI*)());
using EqualFn = s32(PS5_SYSV_ABI*)(PthreadT, PthreadT);
using GetNameFn = s32(PS5_SYSV_ABI*)(PthreadT, char*);
using RenameFn = s32(PS5_SYSV_ABI*)(PthreadT, const char*);
using TidFn = s32(PS5_SYSV_ABI*)();
using DetachFn = s32(PS5_SYSV_ABI*)(PthreadT);
using YieldFn = int(PS5_SYSV_ABI*)();
using CleanupPushFn = void(PS5_SYSV_ABI*)(PthreadCleanupFunc, void*, void*);
using CleanupPopFn = void(PS5_SYSV_ABI*)(int);

// scePthread*, from the HLE table.
CreateFn Create() {
    return Libkernel<CreateFn>("6UgtwV+0zb4");
}
JoinFn Join() {
    return Libkernel<JoinFn>("onNY9Byn-W8");
}
SelfFn Self() {
    return Libkernel<SelfFn>("aI+OeCz8xrQ");
}
ExitFn Exit() {
    return Libkernel<ExitFn>("3kg7rT0NQIs");
}
OnceFn Once() {
    return Libkernel<OnceFn>("14bOACANTBo");
}
EqualFn Equal() {
    return Libkernel<EqualFn>("3PtV6p3QNX4");
}
GetNameFn GetName() {
    return Libkernel<GetNameFn>("How7B8Oet6k");
}
RenameFn Rename() {
    return Libkernel<RenameFn>("GBUY7ywdULE");
}
TidFn GetThreadId() {
    return Libkernel<TidFn>("EI-5-jlq2dE");
}
DetachFn Detach() {
    return Libkernel<DetachFn>("4qGrR6eoP9Y");
}
CleanupPushFn CleanupPush() {
    return Libkernel<CleanupPushFn>("1xvtUVx1-Sg");
}
CleanupPopFn CleanupPop() {
    return Libkernel<CleanupPopFn>("iWsFlYMf3Kw");
}

PthreadEntryFunc Guest(u64 at) {
    return reinterpret_cast<PthreadEntryFunc>(g_shared->code + at);
}

// A game with TLS in /app0, loaded by the emulator's linker; every test gives back its memory.
class PthreadTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        GTEST_FLAG_SET(death_test_style, "threadsafe");
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_pthread_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        // A death test's child process runs SetUp too: a game folder per process.
        game = root / fmt::format("game{}", ProcessId());
        fs::remove_all(game);
        fs::create_directories(game);
        fs::create_directories(root / "log");
        std::error_code ec;
        fs::remove(root / "log" / "crash.txt", ec);
        std::vector<u8> init(TLS_SIZE, 0);
        init[0] = 0x5A;
        const auto bytes = TestElf::MakeModule({
            {1 /*PT_LOAD*/, 5 /*R X*/, 0, CODE},
            {1, 6 /*R W*/, 0x4000, init, 0x6000},
            {7 /*PT_TLS*/, 4, 0x4000, init, TLS_SIZE, 16},
        });
        std::ofstream(game / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(game, "/app0", true);
        Libraries::InitHLELibs(&linker()->GetHLESymbols());
        g_hle = &linker()->GetHLESymbols();
        ASSERT_EQ(linker()->LoadModule("/app0/eboot.bin"), 0);
        shared.code = linker()->GetModule(0)->GetBaseAddress();
        g_shared = &shared;
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        ThrState::Instance()->Reset();
        linker()->Reset();
        g_shared = nullptr;
        mnt()->UnmountAll();
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static FileSys::MntPoints* mnt() {
        return Common::Singleton<FileSys::MntPoints>::Instance();
    }

    static Linker* linker() {
        return Common::Singleton<Linker>::Instance();
    }

    // Runs start on the game's first thread, as the emulator will, and waits for it.
    static void* RunMain(PthreadEntryFunc start, void* arg = nullptr,
                         const char* name = "GAME_MainThread") {
        PthreadT main = nullptr;
        EXPECT_EQ(posix_pthread_create_name_np(&main, nullptr, start, arg, name), 0);
        void* ret = nullptr;
        EXPECT_EQ(posix_pthread_join(main, &ret), 0);
        return ret;
    }

    void LogToFile() const {
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("crash.txt");
        Signals::Instance();
        std::fputs("crash test: logging to crash.txt\n", stderr);
        std::fflush(stderr);
    }

    std::string ReadLog() const {
        std::ifstream in{root / "log" / "crash.txt"};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    static u64 ProcessId() {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<u64>(getpid());
#endif
    }

    MemoryManager* memory = nullptr;
    fs::path root;
    fs::path game;
    Shared shared;
};

} // namespace

TEST_F(PthreadTest, MainThreadRunsGuestCode) {
    const u64 tls_flexible = memory->GetTotalFlexibleSize() - memory->GetAvailableFlexibleSize();
    auto* tcb = static_cast<Tcb*>(RunMain(Guest(READ_TCB)));
    ASSERT_NE(tcb, nullptr);
    EXPECT_EQ(reinterpret_cast<VAddr>(tcb), 0x881000000u + TLS_SIZE)
        << "the first thread's TLS, after its static TLS";
    EXPECT_EQ(tcb->tcb_self, tcb);
    EXPECT_EQ(*(reinterpret_cast<u8*>(tcb) - TLS_SIZE), 0x5A) << "the eboot's TLS image";
    EXPECT_EQ(memory->GetTotalFlexibleSize() - memory->GetAvailableFlexibleSize(),
              tls_flexible + 0x4000)
        << "until the thread is collected";
}

TEST_F(PthreadTest, ReturnValueAndArgument) {
    EXPECT_EQ(RunMain(Guest(RETURN_ARG), reinterpret_cast<void*>(0x1234)),
              reinterpret_cast<void*>(0x1234));
}

TEST_F(PthreadTest, RejectsInvalidCreateArguments) {
    PthreadT thread = nullptr;
    EXPECT_EQ(posix_pthread_create_name_np(nullptr, nullptr, Guest(RETURN_ARG), nullptr, nullptr),
              POSIX_EINVAL);
    EXPECT_EQ(posix_pthread_create_name_np(&thread, nullptr, nullptr, nullptr, nullptr),
              POSIX_EINVAL);
    EXPECT_EQ(thread, nullptr);
    EXPECT_EQ(ThrState::Instance()->active_threads, 0);
}

namespace {

void* PS5_SYSV_ABI ChildRecordsTcb(void* arg) {
    auto* out = static_cast<Tcb**>(arg);
    *out = reinterpret_cast<Tcb*(PS5_SYSV_ABI*)()>(g_shared->code + READ_TCB)();
    g_shared->count++;
    return *out;
}

void* PS5_SYSV_ABI MainCreatesChildren(void*) {
    const auto create = Create();
    const auto join = Join();
    std::vector<Tcb*> tcbs(4);
    std::vector<PthreadT> threads(4);
    for (size_t i = 0; i < threads.size(); i++) {
        EXPECT_EQ(create(&threads[i], nullptr, ChildRecordsTcb, &tcbs[i], "child"), PROSPERO_OK);
    }
    for (size_t i = 0; i < threads.size(); i++) {
        void* ret = nullptr;
        EXPECT_EQ(join(threads[i], &ret), PROSPERO_OK);
        EXPECT_EQ(ret, tcbs[i]);
    }
    std::set<Tcb*> distinct(tcbs.begin(), tcbs.end());
    EXPECT_EQ(distinct.size(), tcbs.size()) << "each thread its own TCB";
    for (size_t i = 0; i < threads.size(); i++) {
        EXPECT_EQ(tcbs[i]->tcb_self, tcbs[i]);
        EXPECT_EQ(tcbs[i]->tcb_thread, threads[i]);
        EXPECT_EQ(*(reinterpret_cast<u8*>(tcbs[i]) - TLS_SIZE), 0x5A) << "its TLS image";
    }
    EXPECT_EQ(join(threads[0], nullptr), static_cast<s32>(PROSPERO_KERNEL_ERROR_ESRCH))
        << "joined, and gone";
    EXPECT_EQ(join(Self()(), nullptr), static_cast<s32>(PROSPERO_KERNEL_ERROR_EDEADLK));
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, ThreadsCreateThreads) {
    RunMain(MainCreatesChildren);
    EXPECT_EQ(shared.count, 4);
}

namespace {

struct ConcurrentCreate {
    std::atomic<bool> go{false};
    std::atomic<int> completed{0};
};

void* PS5_SYSV_ABI CreatesGrandchild(void* arg) {
    auto& shared = *static_cast<ConcurrentCreate*>(arg);
    shared.go.wait(false);
    PthreadT child = nullptr;
    if (posix_pthread_create_name_np(&child, nullptr, Guest(RETURN_ARG),
                                     reinterpret_cast<void*>(0x1234), nullptr) == 0) {
        void* result = nullptr;
        if (posix_pthread_join(child, &result) == 0 && result == reinterpret_cast<void*>(0x1234)) {
            shared.completed++;
        }
    }
    return nullptr;
}

void* PS5_SYSV_ABI MainCreatesConcurrently(void* arg) {
    auto& shared = *static_cast<ConcurrentCreate*>(arg);
    PthreadT workers[8]{};
    for (auto& worker : workers) {
        EXPECT_EQ(
            posix_pthread_create_name_np(&worker, nullptr, CreatesGrandchild, &shared, nullptr), 0);
    }
    shared.go.store(true);
    shared.go.notify_all();
    for (auto worker : workers) {
        if (worker) {
            EXPECT_EQ(posix_pthread_join(worker, nullptr), 0);
        }
    }
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, ConcurrentThreadsCreateAndJoinChildren) {
    ConcurrentCreate shared;
    RunMain(MainCreatesConcurrently, &shared);
    EXPECT_EQ(shared.completed, 8);
}

namespace {

void* PS5_SYSV_ABI ExitsEarly(void*) {
    Exit()(reinterpret_cast<void*>(0x77));
    ADD_FAILURE() << "pthread_exit returned";
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, ExitEndsTheThread) {
    EXPECT_EQ(RunMain(ExitsEarly), reinterpret_cast<void*>(0x77));
}

namespace {

struct CleanupEvent {
    std::vector<int>* events;
    int value;
};

void PS5_SYSV_ABI RecordCleanup(void* arg) {
    auto& event = *static_cast<CleanupEvent*>(arg);
    event.events->push_back(event.value);
}

void PS5_SYSV_ABI RecordAndPopCleanup(void* arg) {
    RecordCleanup(arg);
    CleanupPop()(1);
}

void* PS5_SYSV_ABI PopsCleanups(void* arg) {
    auto* events = static_cast<std::vector<int>*>(arg);
    CleanupEvent first{events, 1}, second{events, 2}, skipped{events, 3};
    alignas(8) std::byte first_record[64], second_record[64], skipped_record[64];
    CleanupPush()(RecordCleanup, &first, first_record);
    CleanupPush()(RecordCleanup, &second, second_record);
    CleanupPush()(RecordCleanup, &skipped, skipped_record);
    CleanupPop()(0);
    CleanupPop()(1);
    CleanupPop()(1);
    CleanupPop()(1);
    return nullptr;
}

void* PS5_SYSV_ABI ExitsWithCleanups(void* arg) {
    auto* events = static_cast<std::vector<int>*>(arg);
    CleanupEvent first{events, 1}, second{events, 2};
    alignas(8) std::byte first_record[64], second_record[64];
    CleanupPush()(RecordCleanup, &first, first_record);
    CleanupPush()(RecordCleanup, &second, second_record);
    Exit()(reinterpret_cast<void*>(0x77));
    ADD_FAILURE() << "pthread_exit returned";
    return nullptr;
}

void* PS5_SYSV_ABI PopsCleanupFromCallback(void* arg) {
    auto* events = static_cast<std::vector<int>*>(arg);
    CleanupEvent first{events, 1}, second{events, 2};
    alignas(8) std::byte first_record[64], second_record[64];
    CleanupPush()(RecordCleanup, &first, first_record);
    CleanupPush()(RecordAndPopCleanup, &second, second_record);
    CleanupPop()(1);
    return nullptr;
}

void* PS5_SYSV_ABI Yields(void*) {
    EXPECT_EQ(Libkernel<YieldFn>("6XG4B33N09g")(), 0);
    EXPECT_EQ(Libkernel<YieldFn>("6XG4B33N09g", "libScePosix")(), 0);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, CleanupPopsInReverseOrder) {
    std::vector<int> events;
    RunMain(PopsCleanups, &events);
    EXPECT_EQ(events, (std::vector<int>{2, 1}));
}

TEST_F(PthreadTest, ExitRunsPendingCleanups) {
    std::vector<int> events;
    EXPECT_EQ(RunMain(ExitsWithCleanups, &events), reinterpret_cast<void*>(0x77));
    EXPECT_EQ(events, (std::vector<int>{2, 1}));
}

TEST_F(PthreadTest, CleanupIsRemovedBeforeCallbackRuns) {
    std::vector<int> events;
    RunMain(PopsCleanupFromCallback, &events);
    EXPECT_EQ(events, (std::vector<int>{2, 1}));
}

TEST_F(PthreadTest, PosixYieldReturnsSuccess) {
    RunMain(Yields);
}

namespace {

void* PS5_SYSV_ABI Identity(void* arg) {
    const auto self = Self()();
    EXPECT_EQ(self, g_curthread);
    EXPECT_EQ(Equal()(self, self), 1);
    EXPECT_EQ(Equal()(self, nullptr), 0);
    EXPECT_EQ(GetThreadId()(), self->tid.load());
    // As in shadPS4, guest thread IDs start after 100001.
    EXPECT_GT(self->tid.load(), 100001);
    char name[33]{};
    EXPECT_EQ(GetName()(self, name), PROSPERO_OK);
    EXPECT_STREQ(name, "GAME_MainThread");
    EXPECT_EQ(Common::GetCurrentThreadName(), "GAME_MainThread") << "the log's name for it";
    // Longer than Linux keeps for a thread: the log has it whole.
    EXPECT_EQ(Rename()(self, "Renamed_PastFifteenChars"), PROSPERO_OK);
    std::memset(name, 0, sizeof(name));
    GetName()(self, name);
    EXPECT_STREQ(name, "Renamed_PastFifteenChars");
    EXPECT_EQ(Common::GetCurrentThreadName(), "Renamed_PastFifteenChars");
#if defined(__x86_64__) || defined(_M_X64)
    *static_cast<u32*>(arg) = _mm_getcsr();
#else
    (void)arg;
#endif
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, SelfNameAndFloatingPoint) {
    u32 mxcsr = 0;
    RunMain(Identity, &mxcsr);
#if defined(__x86_64__) || defined(_M_X64)
    EXPECT_EQ(mxcsr, 0x9FC0u) << "the PS5's MXCSR: denormals are zero, flush to zero";
#endif
}

namespace {

PthreadOnce g_once{};
std::atomic<int> g_once_calls = 0;

std::atomic<int> g_once_ready = 0;

void PS5_SYSV_ABI OnceInit() {
    g_once_calls++;
    // Long enough for the other threads to arrive while it runs.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

void PS5_SYSV_ABI OnceInitExits() {
    Exit()(nullptr);
}

void* PS5_SYSV_ABI CallsOnceAndExits(void*) {
    Once()(&g_once, OnceInitExits);
    ADD_FAILURE() << "pthread_exit returned";
    return nullptr;
}

void* PS5_SYSV_ABI CallsOnceAfterExit(void*) {
    EXPECT_EQ(Once()(&g_once, OnceInit), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI CallsOnce(void*) {
    // All at once.
    g_once_ready++;
    while (g_once_ready < 8) {
        std::this_thread::yield();
    }
    EXPECT_EQ(Once()(&g_once, OnceInit), PROSPERO_OK);
    EXPECT_EQ(g_once_calls, 1) << "done before once returns";
    return nullptr;
}

void* PS5_SYSV_ABI MainRunsOnce(void*) {
    std::vector<PthreadT> threads(8);
    for (auto& thread : threads) {
        EXPECT_EQ(Create()(&thread, nullptr, CallsOnce, nullptr, nullptr), PROSPERO_OK);
    }
    for (auto& thread : threads) {
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, OnceRunsOnce) {
    g_once.state = PthreadOnceState::NeverDone;
    g_once_calls = 0;
    g_once_ready = 0;
    RunMain(MainRunsOnce);
    EXPECT_EQ(g_once_calls, 1);
}

TEST_F(PthreadTest, OnceCanRetryAfterInitializerExits) {
    g_once.state = PthreadOnceState::NeverDone;
    g_once_calls = 0;
    RunMain(CallsOnceAndExits);
    EXPECT_EQ(g_once.state, PthreadOnceState::NeverDone);
    RunMain(CallsOnceAfterExit);
    EXPECT_EQ(g_once_calls, 1);
    EXPECT_EQ(g_once.state, PthreadOnceState::Done);
}

namespace {

void* PS5_SYSV_ABI Ends(void*) {
    g_shared->stacks.push_back(reinterpret_cast<VAddr>(g_curthread->attr.stackaddr_attr));
    g_shared->ended++;
    return nullptr;
}

void* PS5_SYSV_ABI MainDetaches(void*) {
    PthreadAttr detached = g_curthread->attr;
    detached.flags |= PthreadAttrFlags::Detached;
    detached.stackaddr_attr = nullptr;
    detached.stacksize_attr = ThrStackDefault;
    PthreadAttrT attr = &detached;
    // More than collecting waits for, one at a time.
    for (int i = 0; i < 8; i++) {
        PthreadT thread = nullptr;
        const int before = g_shared->ended;
        EXPECT_EQ(Create()(&thread, &attr, Ends, nullptr, nullptr), PROSPERO_OK);
        while (g_shared->ended == before) {
            std::this_thread::yield();
        }
        // Ends has run, but the thread may still be on its way out: until then it is found,
        // already detached. Once it has exited it is gone.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        s32 ret = 0;
        while ((ret = Detach()(thread)) == static_cast<s32>(PROSPERO_KERNEL_ERROR_EINVAL) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        EXPECT_EQ(ret, static_cast<s32>(PROSPERO_KERNEL_ERROR_ESRCH)) << "detached, ended and gone";
    }
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, DetachedThreadsAreCollected) {
    RunMain(MainDetaches);
    ASSERT_EQ(shared.stacks.size(), 8u);
    const std::set<VAddr> distinct(shared.stacks.begin(), shared.stacks.end());
    EXPECT_LT(distinct.size(), shared.stacks.size()) << "the collected threads' stacks reused";
}

namespace {

void* PS5_SYSV_ABI OverflowsItsStack(void*) {
    // Below the stack is its guard page.
    volatile u8* below = static_cast<u8*>(g_curthread->attr.stackaddr_attr) - 1;
    *below = 1;
    return nullptr;
}

void* PS5_SYSV_ABI MainOverflows(void*) {
    PthreadAttr guarded = g_curthread->attr;
    guarded.stackaddr_attr = nullptr;
    guarded.stacksize_attr = ThrStackDefault;
    guarded.guardsize_attr = ThrGuardDefault;
    PthreadAttrT attr = &guarded;
    PthreadT thread = nullptr;
    // A name the game gives is in its memory.
    char* name = reinterpret_cast<char*>(g_shared->code + 0x4100);
    std::strcpy(name, "Overflowing");
    Create()(&thread, &attr, OverflowsItsStack, nullptr, name);
    Join()(thread, nullptr);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, GuardPageFaultIsReported) {
    EXPECT_DEATH(
        {
            LogToFile();
            RunMain(MainOverflows);
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_NE(log.find("Unhandled access violation: write to"), std::string::npos) << log;
}

TEST_F(PthreadTest, ResetLetsTheThreadsGo) {
    RunMain(Guest(READ_TCB));
    RunMain(MainCreatesChildren);
    ThrState::Instance()->Reset();
    EXPECT_EQ(ThrState::Instance()->total_threads, 0);
    // Another game starts from nothing: its first thread gets the first thread's TLS again.
    auto* tcb = static_cast<Tcb*>(RunMain(Guest(READ_TCB)));
    EXPECT_EQ(reinterpret_cast<VAddr>(tcb), 0x881000000u + TLS_SIZE);
}

namespace {

void* PS5_SYSV_ABI EndsLater(void*) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    g_shared->ended++;
    return reinterpret_cast<void*>(0x99);
}

} // namespace

TEST_F(PthreadTest, JoinWaitsForTheThread) {
    EXPECT_EQ(RunMain(EndsLater), reinterpret_cast<void*>(0x99));
    EXPECT_EQ(shared.ended, 1) << "it ended before join returned";
}

namespace {

// scePthreadAttr*, from the HLE table.
template <typename... Args>
using AttrFn = s32(PS5_SYSV_ABI*)(PthreadAttrT*, Args...);

s32 AttrInit(PthreadAttrT* attr) {
    return Libkernel<AttrFn<>>("nsYoNRywwNg")(attr);
}
s32 AttrDestroy(PthreadAttrT* attr) {
    return Libkernel<AttrFn<>>("62KCwEMmzcM")(attr);
}
s32 AttrGet(PthreadT thread, PthreadAttrT* attr) {
    return Libkernel<s32(PS5_SYSV_ABI*)(PthreadT, PthreadAttrT*)>("x1X76arYMxU")(thread, attr);
}
s32 GetAffinity(PthreadAttrT* attr, u64* mask) {
    return Libkernel<AttrFn<u64*>>("8+s5BzZjxSg")(attr, mask);
}
s32 SetAffinity(PthreadAttrT* attr, u64 mask) {
    return Libkernel<AttrFn<u64>>("3qxgM4ezETA")(attr, mask);
}
s32 GetDetachState(PthreadAttrT* attr, int* state) {
    return Libkernel<AttrFn<int*>>("JaRMy+QcpeU")(attr, state);
}
s32 SetDetachState(PthreadAttrT* attr, int state) {
    return Libkernel<AttrFn<int>>("-Wreprtu0Qs")(attr, state);
}
s32 GetGuardSize(PthreadAttrT* attr, size_t* size) {
    return Libkernel<AttrFn<size_t*>>("txHtngJ+eyc")(attr, size);
}
s32 SetGuardSize(PthreadAttrT* attr, size_t size) {
    return Libkernel<AttrFn<size_t>>("El+cQ20DynU")(attr, size);
}
s32 GetInheritSched(PthreadAttrT* attr, int* inherit) {
    return Libkernel<AttrFn<int*>>("lpMP8HhkBbg")(attr, inherit);
}
s32 SetInheritSched(PthreadAttrT* attr, int inherit) {
    return Libkernel<AttrFn<int>>("eXbUSpEaTsA")(attr, inherit);
}
s32 GetSchedParam(PthreadAttrT* attr, SchedParam* param) {
    return Libkernel<AttrFn<SchedParam*>>("FXPWHNk8Of0")(attr, param);
}
s32 SetSchedParam(PthreadAttrT* attr, SchedParam* param) {
    return Libkernel<AttrFn<SchedParam*>>("DzES9hQF4f4")(attr, param);
}
s32 GetSchedPolicy(PthreadAttrT* attr, SchedPolicy* policy) {
    return Libkernel<AttrFn<SchedPolicy*>>("NMyIQ9WgWbU")(attr, policy);
}
s32 SetSchedPolicy(PthreadAttrT* attr, SchedPolicy policy) {
    return Libkernel<AttrFn<SchedPolicy>>("4+h9EzwKF4I")(attr, policy);
}
s32 GetScope(PthreadAttrT* attr, PthreadAttrFlags* scope) {
    return Libkernel<AttrFn<PthreadAttrFlags*>>("+7B2AEKKns8")(attr, scope);
}
s32 SetScope(PthreadAttrT* attr, PthreadAttrFlags scope) {
    return Libkernel<AttrFn<PthreadAttrFlags>>("YdZfEZfRnPk")(attr, scope);
}
s32 GetStack(PthreadAttrT* attr, void** addr, size_t* size) {
    return Libkernel<AttrFn<void**, size_t*>>("-quPa4SEJUw")(attr, addr, size);
}
s32 SetStack(PthreadAttrT* attr, void* addr, size_t size) {
    return Libkernel<AttrFn<void*, size_t>>("Bvn74vj6oLo")(attr, addr, size);
}
s32 GetStackAddr(PthreadAttrT* attr, void** addr) {
    return Libkernel<AttrFn<void**>>("Ru36fiTtJzA")(attr, addr);
}
s32 SetStackAddr(PthreadAttrT* attr, void* addr) {
    return Libkernel<AttrFn<void*>>("F+yfmduIBB8")(attr, addr);
}
s32 GetStackSize(PthreadAttrT* attr, size_t* size) {
    return Libkernel<AttrFn<size_t*>>("-fA+7ZlGDQs")(attr, size);
}
s32 SetStackSize(PthreadAttrT* attr, size_t size) {
    return Libkernel<AttrFn<size_t>>("UTXzJbWhhTE")(attr, size);
}
s32 SetCreateSuspend(PthreadAttrT* attr) {
    return Libkernel<AttrFn<>>("GZSR0Ooae9Q")(attr);
}

constexpr s32 EINVAL_ = PROSPERO_KERNEL_ERROR_EINVAL;
constexpr s32 ENOTSUP_ = PROSPERO_KERNEL_ERROR_ENOTSUP;

} // namespace

namespace {

// The attribute functions need no guest memory: these tests run under every sanitizer, ASan
// included, which checks the CPU sets are freed.
class PthreadAttrTest : public ::testing::Test {
protected:
    void SetUp() override {
        Libraries::InitHLELibs(&hle);
        g_hle = &hle;
    }
    void TearDown() override {
        g_hle = nullptr;
    }

    Loader::SymbolsResolver hle;
};

} // namespace

TEST_F(PthreadAttrTest, Defaults) {
    PthreadAttrT attr = nullptr;
    ASSERT_EQ(AttrInit(&attr), PROSPERO_OK);
    ASSERT_NE(attr, nullptr);
    int detach = -1, inherit = -1;
    size_t guard = 1, stacksize = 0;
    SchedParam param{};
    SchedPolicy policy{};
    PthreadAttrFlags scope{};
    void* stackaddr = reinterpret_cast<void*>(1);
    EXPECT_EQ(GetDetachState(&attr, &detach), PROSPERO_OK);
    EXPECT_EQ(detach, 0);
    EXPECT_EQ(GetGuardSize(&attr, &guard), PROSPERO_OK);
    EXPECT_EQ(guard, ThrGuardDefault);
    EXPECT_EQ(GetInheritSched(&attr, &inherit), PROSPERO_OK);
    EXPECT_EQ(inherit, PthreadInheritSched);
    EXPECT_EQ(GetSchedParam(&attr, &param), PROSPERO_OK);
    EXPECT_EQ(param.sched_priority, 700);
    EXPECT_EQ(GetSchedPolicy(&attr, &policy), PROSPERO_OK);
    EXPECT_EQ(policy, SchedPolicy::Fifo);
    EXPECT_EQ(GetScope(&attr, &scope), PROSPERO_OK);
    EXPECT_EQ(scope, PthreadAttrFlags::ScopeSystem);
    EXPECT_EQ(GetStack(&attr, &stackaddr, &stacksize), PROSPERO_OK);
    EXPECT_EQ(stackaddr, nullptr);
    EXPECT_EQ(stacksize, 1_MB);
    u64 mask = 0;
    EXPECT_EQ(GetAffinity(&attr, &mask), PROSPERO_OK);
    EXPECT_EQ(mask, ~u64{0}) << "every CPU";
    EXPECT_EQ(AttrDestroy(&attr), PROSPERO_OK);
    EXPECT_EQ(attr, nullptr);
}

TEST_F(PthreadAttrTest, SettersRoundTrip) {
    PthreadAttrT attr = nullptr;
    ASSERT_EQ(AttrInit(&attr), PROSPERO_OK);
    int value = -1;
    EXPECT_EQ(SetDetachState(&attr, 1), PROSPERO_OK);
    GetDetachState(&attr, &value);
    EXPECT_EQ(value, 1);
    EXPECT_EQ(SetDetachState(&attr, 2), EINVAL_);

    size_t size = 0;
    EXPECT_EQ(SetGuardSize(&attr, 32_KB), PROSPERO_OK);
    GetGuardSize(&attr, &size);
    EXPECT_EQ(size, 32_KB);

    EXPECT_EQ(SetInheritSched(&attr, 0), PROSPERO_OK);
    GetInheritSched(&attr, &value);
    EXPECT_EQ(value, 0);
    EXPECT_EQ(SetInheritSched(&attr, 3), ENOTSUP_);

    SchedParam param{300};
    EXPECT_EQ(SetSchedParam(&attr, &param), PROSPERO_OK);
    param.sched_priority = 0;
    GetSchedParam(&attr, &param);
    EXPECT_EQ(param.sched_priority, 300);
    param.sched_priority = 100;
    EXPECT_EQ(SetSchedParam(&attr, &param), ENOTSUP_) << "below FIFO's 256";
    param.sched_priority = 800;
    EXPECT_EQ(SetSchedParam(&attr, &param), ENOTSUP_) << "above FIFO's 767";

    SchedPolicy policy{};
    EXPECT_EQ(SetSchedPolicy(&attr, SchedPolicy::Other), PROSPERO_OK);
    GetSchedPolicy(&attr, &policy);
    EXPECT_EQ(policy, SchedPolicy::Other);
    GetSchedParam(&attr, &param);
    EXPECT_EQ(param.sched_priority, 900) << "the policy's default";
    EXPECT_EQ(SetSchedPolicy(&attr, static_cast<SchedPolicy>(7)), ENOTSUP_);

    PthreadAttrFlags scope{};
    EXPECT_EQ(SetScope(&attr, PthreadAttrFlags::ScopeProcess), PROSPERO_OK);
    GetScope(&attr, &scope);
    EXPECT_EQ(scope, PthreadAttrFlags::ScopeProcess);
    EXPECT_EQ(SetScope(&attr, PthreadAttrFlags::ScopeSystem), PROSPERO_OK);
    GetScope(&attr, &scope);
    EXPECT_EQ(scope, PthreadAttrFlags::ScopeSystem);
    EXPECT_EQ(SetScope(&attr, PthreadAttrFlags::Detached), EINVAL_);

    void* addr = nullptr;
    u8 stack[16_KB];
    EXPECT_EQ(SetStackSize(&attr, 256_KB), PROSPERO_OK);
    GetStackSize(&attr, &size);
    EXPECT_EQ(size, 256_KB);
    EXPECT_EQ(SetStackSize(&attr, 1_KB), EINVAL_) << "below 16 KiB";
    EXPECT_EQ(SetStackAddr(&attr, stack), PROSPERO_OK);
    GetStackAddr(&attr, &addr);
    EXPECT_EQ(addr, stack);
    EXPECT_EQ(SetStack(&attr, stack, sizeof(stack)), PROSPERO_OK);
    GetStack(&attr, &addr, &size);
    EXPECT_EQ(addr, stack);
    EXPECT_EQ(size, sizeof(stack));
    EXPECT_EQ(SetStack(&attr, nullptr, 64_KB), EINVAL_);

    u64 mask = 0;
    EXPECT_EQ(SetAffinity(&attr, 0x5), PROSPERO_OK);
    GetAffinity(&attr, &mask);
    EXPECT_EQ(mask, 0x5u);

    PthreadAttrT none = nullptr;
    EXPECT_EQ(SetStackSize(&none, 64_KB), EINVAL_);
    EXPECT_EQ(GetDetachState(&none, &value), EINVAL_);
    EXPECT_EQ(AttrDestroy(&none), EINVAL_);
    EXPECT_EQ(AttrDestroy(&attr), PROSPERO_OK) << "with its CPU set";
}

namespace {

struct ChildAttr {
    int detach = -1;
    void* stackaddr = nullptr;
    size_t stacksize = 0;
    VAddr local = 0;
    u64 mask = 0;
};

void* PS5_SYSV_ABI ReadsItsAttr(void* arg) {
    auto* out = static_cast<ChildAttr*>(arg);
    int local = 0;
    out->local = reinterpret_cast<VAddr>(&local);
    PthreadAttrT attr = nullptr;
    AttrInit(&attr);
    // The game's own CPU set stays.
    SetAffinity(&attr, 0x3);
    EXPECT_EQ(AttrGet(Self()(), &attr), PROSPERO_OK);
    GetDetachState(&attr, &out->detach);
    GetStack(&attr, &out->stackaddr, &out->stacksize);
    GetAffinity(&attr, &out->mask);
    EXPECT_EQ(AttrDestroy(&attr), PROSPERO_OK);
    g_shared->ended++;
    return nullptr;
}

void* PS5_SYSV_ABI MainUsesAttrs(void* arg) {
    auto* children = static_cast<ChildAttr*>(arg);

    // A smaller stack, joinable, with a CPU set the caller destroys right after.
    PthreadAttrT attr = nullptr;
    AttrInit(&attr);
    SetStackSize(&attr, 256_KB);
    SetAffinity(&attr, 0x5);
    PthreadT thread = nullptr;
    EXPECT_EQ(Create()(&thread, &attr, ReadsItsAttr, &children[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(AttrDestroy(&attr), PROSPERO_OK);
    EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);

    // Detached.
    AttrInit(&attr);
    SetDetachState(&attr, 1);
    EXPECT_EQ(Create()(&thread, &attr, ReadsItsAttr, &children[1], nullptr), PROSPERO_OK);
    AttrDestroy(&attr);
    while (g_shared->ended < 2) {
        std::this_thread::yield();
    }

    // On a stack the game made, which asked to start suspended.
    static std::vector<u8> own_stack(64_KB);
    AttrInit(&attr);
    SetStack(&attr, own_stack.data(), own_stack.size());
    SetCreateSuspend(&attr);
    EXPECT_EQ(Create()(&thread, &attr, ReadsItsAttr, &children[2], nullptr), PROSPERO_OK);
    AttrDestroy(&attr);
    EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK) << "it runs anyway";
    return own_stack.data();
}

} // namespace

TEST_F(PthreadTest, AttrsMakeTheThread) {
    ChildAttr children[3];
    auto* own_stack = static_cast<u8*>(RunMain(MainUsesAttrs, children));

    const auto in = [](const ChildAttr& c) {
        const auto base = reinterpret_cast<VAddr>(c.stackaddr);
        return c.local >= base && c.local < base + c.stacksize;
    };
    EXPECT_EQ(children[0].detach, 0);
    EXPECT_EQ(children[0].stacksize, 256_KB + 128_KB) << "with shadPS4's room for HLE code";
    EXPECT_TRUE(in(children[0])) << "the reported stack is the one it runs on";
    EXPECT_EQ(children[0].mask, 0x3u) << "the game's attributes keep their own CPU set";

    EXPECT_EQ(children[1].detach, 1);
    EXPECT_TRUE(in(children[1]));

    EXPECT_EQ(children[2].stackaddr, own_stack);
    EXPECT_EQ(children[2].stacksize, 64_KB) << "the game's stack, as it is";
    EXPECT_TRUE(in(children[2]));
}

// --- Mutexes ----------------------------------------------------------------------------

namespace {

// The libScePosix function with this NID.
template <typename F>
F Posix(const char* nid) {
    Loader::SymbolResolver wanted{};
    wanted.name = nid;
    wanted.library = "libScePosix";
    wanted.module = "libkernel";
    wanted.library_version = 1;
    const auto* symbol = g_hle->FindSymbol(wanted);
    EXPECT_NE(symbol, nullptr) << nid;
    return symbol ? reinterpret_cast<F>(symbol->virtual_address) : nullptr;
}

using MutexInitFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, const PthreadMutexAttrT*, const char*);
using PosixMutexInitFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, const PthreadMutexAttrT*);
using MutexFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*);
using RelTimedFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, u32);
using AbsTimedFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, const ProsperoKernelTimespec*);
using SetNameFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, const char*);
using GetLoopsFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, int*);
using SetLoopsFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, s32);
using GetCeilingFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, int*);
using SetCeilingFn = s32(PS5_SYSV_ABI*)(PthreadMutexT*, int, int*);
using MutexAttrFn = s32(PS5_SYSV_ABI*)(PthreadMutexAttrT*);
using MutexAttrSetFn = s32(PS5_SYSV_ABI*)(PthreadMutexAttrT*, s32);
using MutexAttrGetFn = s32(PS5_SYSV_ABI*)(PthreadMutexAttrT*, s32*);
using MutexAttrGetKindFn = s32(PS5_SYSV_ABI*)(PthreadMutexAttrT);
using ErrnoFn = s32*(PS5_SYSV_ABI*)();

// scePthreadMutex*: PROSPERO errors.
s32 SceInit(PthreadMutexT* m, const PthreadMutexAttrT* attr, const char* name) {
    return Libkernel<MutexInitFn>("cmo1RIYva9o")(m, attr, name);
}
s32 SceLock(PthreadMutexT* m) {
    return Libkernel<MutexFn>("9UK1vLZQft4")(m);
}
s32 SceUnlock(PthreadMutexT* m) {
    return Libkernel<MutexFn>("tn3VlD0hG60")(m);
}
s32 SceTrylock(PthreadMutexT* m) {
    return Libkernel<MutexFn>("upoVrzMHFeE")(m);
}
s32 SceTimedlock(PthreadMutexT* m, u32 usec) {
    return Libkernel<RelTimedFn>("IafI2PxcPnQ")(m, usec);
}
s32 SceDestroy(PthreadMutexT* m) {
    return Libkernel<MutexFn>("2Of0f+3mhhE")(m);
}
// pthread_mutex_*: POSIX errors.
s32 Lock(PthreadMutexT* m) {
    return Libkernel<MutexFn>("7H0iTOciTLo")(m);
}
s32 Unlock(PthreadMutexT* m) {
    return Libkernel<MutexFn>("2Z+PpY6CaJg")(m);
}
s32 Trylock(PthreadMutexT* m) {
    return Libkernel<MutexFn>("K-jXhbt2gn4")(m);
}
s32 Timedlock(PthreadMutexT* m, const ProsperoKernelTimespec* abstime) {
    return Libkernel<AbsTimedFn>("Io9+nTKXZtA")(m, abstime);
}
s32 Destroy(PthreadMutexT* m) {
    return Libkernel<MutexFn>("ltCfaGr2JGE")(m);
}
s32 IsOwned(PthreadMutexT* m) {
    return Libkernel<MutexFn>("gKqzW-zWhvY")(m);
}

// An attribute of this type.
PthreadMutexAttrT AttrOf(PthreadMutexType type) {
    PthreadMutexAttrT attr = nullptr;
    EXPECT_EQ(Libkernel<MutexAttrFn>("F8bUHwAG284")(&attr), PROSPERO_OK);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("iMp8QpE+XO4")(&attr, static_cast<s32>(type)), PROSPERO_OK);
    return attr;
}
void DestroyAttr(PthreadMutexAttrT* attr) {
    EXPECT_EQ(Libkernel<MutexAttrFn>("smWEktiyyG0")(attr), PROSPERO_OK);
}
PthreadMutexT MutexOf(PthreadMutexType type, const char* name = nullptr) {
    auto attr = AttrOf(type);
    PthreadMutexT m = nullptr;
    EXPECT_EQ(SceInit(&m, &attr, name), PROSPERO_OK);
    DestroyAttr(&attr);
    return m;
}
ProsperoKernelTimespec In(std::chrono::milliseconds ms) {
    const auto at = std::chrono::system_clock::now().time_since_epoch() + ms;
    const auto sec = std::chrono::duration_cast<std::chrono::seconds>(at);
    return {sec.count(), std::chrono::duration_cast<std::chrono::nanoseconds>(at - sec).count()};
}

void* PS5_SYSV_ABI MutexTypes(void*) {
    // Error-checking, the default.
    PthreadMutexT m = nullptr;
    EXPECT_EQ(SceInit(&m, nullptr, "game mutex"), PROSPERO_OK);
    if (m == nullptr) {
        ADD_FAILURE() << "no mutex";
        return nullptr;
    }
    EXPECT_EQ(m->name, "game mutex");
    EXPECT_EQ(m->Type(), PthreadMutexType::ErrorCheck);
    EXPECT_EQ(IsOwned(&m), 0);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);
    EXPECT_EQ(IsOwned(&m), 1);
    EXPECT_EQ(SceLock(&m), PROSPERO_KERNEL_ERROR_EDEADLK);
    EXPECT_EQ(Lock(&m), POSIX_EDEADLK) << "POSIX's errors";
    EXPECT_EQ(SceTrylock(&m), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(SceTimedlock(&m, 1000), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "it sleeps first";
    auto soon = In(std::chrono::milliseconds(1));
    EXPECT_EQ(Timedlock(&m, &soon), POSIX_ETIMEDOUT);
    soon.tv_nsec = 1'000'000'000;
    EXPECT_EQ(Timedlock(&m, &soon), POSIX_EINVAL);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_KERNEL_ERROR_EBUSY) << "locked";
    m->m_flags |= PthreadMutexFlags::Deferred;
    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_FALSE(True(m->m_flags & PthreadMutexFlags::Deferred)) << "cleared by unlocking";
    EXPECT_EQ(SceUnlock(&m), PROSPERO_KERNEL_ERROR_EPERM) << "not the owner";
    int spins = -1;
    EXPECT_EQ(Libkernel<GetLoopsFn>("pOmNmyRKlIE")(&m, &spins), PROSPERO_OK);
    EXPECT_EQ(spins, 0) << "no spinning";
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);
    EXPECT_EQ(m, reinterpret_cast<PthreadMutexT>(2)) << "destroyed";
    EXPECT_EQ(SceLock(&m), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(SceUnlock(&m), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(IsOwned(&m), 0);

    // Recursive: counted.
    m = MutexOf(PthreadMutexType::Recursive);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);
    EXPECT_EQ(SceTrylock(&m), PROSPERO_OK);
    EXPECT_EQ(SceTimedlock(&m, 1000), PROSPERO_OK);
    for (int i = 0; i < 4; i++) {
        EXPECT_EQ(SceUnlock(&m), PROSPERO_OK) << i;
    }
    EXPECT_EQ(SceUnlock(&m), PROSPERO_KERNEL_ERROR_EPERM);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);

    // Normal: a timed lock of its own waits it out; trylock is busy.
    m = MutexOf(PthreadMutexType::Normal);
    ProsperoKernelTimespec bad_time{0, 1'000'000'000};
    EXPECT_EQ(Timedlock(&m, &bad_time), 0) << "free: taken before the timeout is checked";
    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);
    EXPECT_EQ(SceTrylock(&m), PROSPERO_KERNEL_ERROR_EBUSY);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(SceTimedlock(&m, 20000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(20));
    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);

    // Adaptive: spins, and its owner's trylock is EINVAL on PS5.
    m = MutexOf(PthreadMutexType::AdaptiveNp);
    int loops = 0;
    EXPECT_EQ(Libkernel<GetLoopsFn>("pOmNmyRKlIE")(&m, &loops), PROSPERO_OK);
    EXPECT_EQ(loops, 2000);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);
    EXPECT_EQ(SceTrylock(&m), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(SceLock(&m), PROSPERO_KERNEL_ERROR_EDEADLK);
    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_EQ(Libkernel<SetLoopsFn>("42YkUouoMI0")(&m, 7), PROSPERO_OK);
    EXPECT_EQ(Libkernel<SetLoopsFn>("bP+cqFmBW+A")(&m, 9), PROSPERO_OK);
    EXPECT_EQ(Libkernel<GetLoopsFn>("pOmNmyRKlIE")(&m, &loops), PROSPERO_OK);
    EXPECT_EQ(loops, 7);
    EXPECT_EQ(Libkernel<GetLoopsFn>("AWS3NyViL9o")(&m, &loops), PROSPERO_OK);
    EXPECT_EQ(loops, 9);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK) << "after yielding";
    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, MutexTypes) {
    RunMain(MutexTypes);
}

namespace {

void* PS5_SYSV_ABI MutexInitAndNames(void*) {
    // Statically initialised: set up on first use, as libc's own locks.
    PthreadMutexT m = nullptr;
    EXPECT_EQ(Unlock(&m), POSIX_EPERM) << "not set up yet";
    EXPECT_EQ(IsOwned(&m), 0);
    EXPECT_EQ(Destroy(&m), 0) << "nothing to destroy";
    EXPECT_EQ(Lock(&m), 0);
    if (m == nullptr) {
        ADD_FAILURE() << "no mutex";
        return nullptr;
    }
    EXPECT_EQ(m->Type(), PthreadMutexType::ErrorCheck);
    EXPECT_EQ(m->name.rfind("Mutex", 0), 0u) << m->name;
    EXPECT_EQ(Unlock(&m), 0);
    EXPECT_EQ(Destroy(&m), 0);
    PthreadMutexT adaptive = reinterpret_cast<PthreadMutexT>(1);
    EXPECT_EQ(Trylock(&adaptive), 0);
    if (adaptive <= reinterpret_cast<PthreadMutexT>(2)) {
        ADD_FAILURE() << "no mutex";
        return nullptr;
    }
    EXPECT_EQ(adaptive->Type(), PthreadMutexType::AdaptiveNp);
    EXPECT_EQ(adaptive->m_spinloops, 2000);
    EXPECT_EQ(Unlock(&adaptive), 0);
    EXPECT_EQ(Destroy(&adaptive), 0);

    // Names: a mutex is named once.
    m = nullptr;
    EXPECT_EQ(Libkernel<PosixMutexInitFn>("ttHNfU+qDBU")(&m, nullptr), 0);
    EXPECT_EQ(Libkernel<SetNameFn>("nTxZBp8YNGc")(&m, "renamed"), 0);
    EXPECT_EQ(m->name, "renamed");
    EXPECT_EQ(Libkernel<SetNameFn>("nTxZBp8YNGc")(&m, "again"), POSIX_EAGAIN);
    EXPECT_EQ(m->name, "renamed");
    EXPECT_EQ(Destroy(&m), 0);
    EXPECT_EQ(SceInit(&m, nullptr, "named"), PROSPERO_OK);
    EXPECT_EQ(Libkernel<SetNameFn>("nTxZBp8YNGc")(&m, "renamed"), POSIX_EAGAIN);
    EXPECT_EQ(Destroy(&m), 0);
    EXPECT_EQ(SceInit(&m, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(Libkernel<SetNameFn>("nTxZBp8YNGc")(&m, nullptr), 0);
    EXPECT_EQ(m->name, "SceNoNameMutex");
    EXPECT_EQ(Destroy(&m), 0);

    // libc's internal mutex is private.
    EXPECT_EQ(Libkernel<MutexInitFn>("qH1gXoq71RY")(&m, nullptr, "libc"), PROSPERO_OK);
    EXPECT_EQ(m->name, "libc");
    EXPECT_EQ(m->Type(), PthreadMutexType::ErrorCheck);
    EXPECT_TRUE(True(m->m_flags & PthreadMutexFlags::Private));
    EXPECT_EQ(Destroy(&m), 0);

    // Attributes of no type.
    PthreadMutexAttr bad{PthreadMutexType::Max, PthreadMutexProt::None, 0};
    PthreadMutexAttrT bad_attr = &bad;
    m = nullptr;
    EXPECT_EQ(Libkernel<PosixMutexInitFn>("ttHNfU+qDBU")(&m, &bad_attr), POSIX_EINVAL);
    bad.m_type = static_cast<PthreadMutexType>(0);
    EXPECT_EQ(SceInit(&m, &bad_attr, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    bad.m_type = PthreadMutexType::Normal;
    bad.m_protocol = static_cast<PthreadMutexProt>(3);
    EXPECT_EQ(SceInit(&m, &bad_attr, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(m, nullptr);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, MutexInitAndNames) {
    RunMain(MutexInitAndNames);
}

namespace {

// What the threads share: each adds to a plain counter, under the mutex.
struct Counting {
    PthreadMutexType type = PthreadMutexType::ErrorCheck;
    bool yields = false; // yields instead of spinning
    PthreadMutexT mutex = nullptr;
    u64 counter = 0;
    std::atomic<int> inside = 0;
    std::atomic<bool> overlapped = false;
    std::atomic<int> locked = 0;
    std::atomic<bool> release = false;
    static constexpr int ROUNDS = 20000;
};
Counting* g_counting = nullptr;

void* PS5_SYSV_ABI Counts(void*) {
    for (int i = 0; i < Counting::ROUNDS; i++) {
        EXPECT_EQ(SceLock(&g_counting->mutex), PROSPERO_OK);
        if (g_counting->inside.fetch_add(1) != 0) {
            g_counting->overlapped = true;
        }
        const u64 value = g_counting->counter;
        if (i % 64 == 0) {
            std::this_thread::yield();
        }
        g_counting->counter = value + 1;
        g_counting->inside.fetch_sub(1);
        EXPECT_EQ(SceUnlock(&g_counting->mutex), PROSPERO_OK);
    }
    return nullptr;
}

// Holds the mutex until told to let go.
void* PS5_SYSV_ABI Holds(void*) {
    EXPECT_EQ(SceLock(&g_counting->mutex), PROSPERO_OK);
    g_counting->locked = 1;
    while (!g_counting->release) {
        std::this_thread::yield();
    }
    EXPECT_EQ(SceUnlock(&g_counting->mutex), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI MutexBetweenThreads(void*) {
    g_counting->mutex = MutexOf(g_counting->type, "counter");
    if (g_counting->yields) {
        EXPECT_EQ(Libkernel<SetLoopsFn>("42YkUouoMI0")(&g_counting->mutex, 0), PROSPERO_OK);
        EXPECT_EQ(Libkernel<SetLoopsFn>("bP+cqFmBW+A")(&g_counting->mutex, 1000), PROSPERO_OK);
    }
    std::vector<PthreadT> threads(4);
    for (auto& thread : threads) {
        EXPECT_EQ(Create()(&thread, nullptr, Counts, nullptr, "counter"), PROSPERO_OK);
    }
    for (auto& thread : threads) {
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    EXPECT_EQ(g_counting->counter, 4u * Counting::ROUNDS) << "no update lost";
    EXPECT_FALSE(g_counting->overlapped) << "one thread at a time";

    // Held by another thread.
    PthreadT holder = nullptr;
    EXPECT_EQ(Create()(&holder, nullptr, Holds, nullptr, "holder"), PROSPERO_OK);
    while (g_counting->locked == 0) {
        std::this_thread::yield();
    }
    EXPECT_EQ(SceTrylock(&g_counting->mutex), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(SceUnlock(&g_counting->mutex), PROSPERO_KERNEL_ERROR_EPERM) << "not its owner";
    EXPECT_EQ(SceDestroy(&g_counting->mutex), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(IsOwned(&g_counting->mutex), 0);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(SceTimedlock(&g_counting->mutex, 20000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(19));
    const auto past = In(std::chrono::milliseconds(-10));
    EXPECT_EQ(Timedlock(&g_counting->mutex, &past), POSIX_ETIMEDOUT);
    // Released while it waits.
    std::thread later([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        g_counting->release = true;
    });
    const auto soon = In(std::chrono::seconds(10));
    EXPECT_EQ(Timedlock(&g_counting->mutex, &soon), 0);
    later.join();
    EXPECT_EQ(IsOwned(&g_counting->mutex), 1);
    EXPECT_EQ(Unlock(&g_counting->mutex), 0);
    EXPECT_EQ(Join()(holder, nullptr), PROSPERO_OK);
    EXPECT_EQ(SceDestroy(&g_counting->mutex), PROSPERO_OK);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, MutexBetweenThreads) {
    // Error-checking; adaptive, which spins first; and adaptive yielding instead.
    for (int round = 0; round < 3; round++) {
        Counting counting;
        counting.type = round == 0 ? PthreadMutexType::ErrorCheck : PthreadMutexType::AdaptiveNp;
        counting.yields = round == 2;
        g_counting = &counting;
        RunMain(MutexBetweenThreads);
        g_counting = nullptr;
    }
}

namespace {

void* PS5_SYSV_ABI MutexAttributes(void*) {
    PthreadMutexAttrT attr = nullptr;
    EXPECT_EQ(Libkernel<MutexAttrFn>("dQHWEsJtoE4")(&attr), 0);
    s32 value = -1;
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("GZFlI7RhuQo")(&attr, &value), 0);
    EXPECT_EQ(value, static_cast<s32>(PthreadMutexType::ErrorCheck)) << "the default";
    for (s32 type = 1; type <= 4; type++) {
        EXPECT_EQ(Libkernel<MutexAttrSetFn>("mDmgMOGVUqg")(&attr, type), 0);
        EXPECT_EQ(Libkernel<MutexAttrGetFn>("GZFlI7RhuQo")(&attr, &value), 0);
        EXPECT_EQ(value, type);
    }
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("mDmgMOGVUqg")(&attr, 0), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("mDmgMOGVUqg")(&attr, 5), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("iMp8QpE+XO4")(&attr, 5), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("mDmgMOGVUqg")(nullptr, 1), POSIX_EINVAL);

    // The "kind": the type, unchecked.
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("J9rlRuQ8H5s")(&attr, 3), 0);
    EXPECT_EQ(Libkernel<MutexAttrGetKindFn>("U6SNV+RnyLQ")(attr), 3);
    *Libkernel<ErrnoFn>("9BcDykPmo1I")() = 0;
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("J9rlRuQ8H5s")(nullptr, 3), -1);
    EXPECT_EQ(*Libkernel<ErrnoFn>("9BcDykPmo1I")(), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrGetKindFn>("U6SNV+RnyLQ")(nullptr), -1);

    // Process-private only.
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("EXv3ztGqtDM")(&attr, 0), 0);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("EXv3ztGqtDM")(&attr, 1), POSIX_EINVAL);
    value = -1;
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("PmL-TwKUzXI")(&attr, &value), 0);
    EXPECT_EQ(value, 0);

    // Protocols, and a Protect mutex's ceiling.
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("yDaWxUE50s0")(&attr, &value), 0);
    EXPECT_EQ(value, static_cast<s32>(PthreadMutexProt::None));
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("+m8+quqOwhM")(&attr, &value), POSIX_EINVAL)
        << "no ceiling";
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("ZLvf6lVAc4M")(&attr, 300), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("5txKfcMUAok")(&attr, 3), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("5txKfcMUAok")(&attr, 2), 0);
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("yDaWxUE50s0")(&attr, &value), 0);
    EXPECT_EQ(value, static_cast<s32>(PthreadMutexProt::Protect));
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("+m8+quqOwhM")(&attr, &value), 0);
    EXPECT_EQ(value, PROSPERO_KERNEL_PRIO_RR_HIGHEST);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("ZLvf6lVAc4M")(&attr, 255), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("ZLvf6lVAc4M")(&attr, 768), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("ZLvf6lVAc4M")(&attr, 256), 0);
    EXPECT_EQ(Libkernel<MutexAttrGetFn>("+m8+quqOwhM")(&attr, &value), 0);
    EXPECT_EQ(value, 256);
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("ZLvf6lVAc4M")(&attr, 767), 0);

    PthreadMutexT m = nullptr;
    EXPECT_EQ(SceInit(&m, &attr, "protected"), PROSPERO_OK);
    int ceiling = 0, old = 0;
    EXPECT_EQ(Posix<GetCeilingFn>("itv-U5mFPso")(&m, &ceiling), 0);
    EXPECT_EQ(ceiling, 767) << "kept";
    EXPECT_EQ(Posix<SetCeilingFn>("XS3kGVt4q+4")(&m, 300, &old), 0);
    EXPECT_EQ(old, 767);
    EXPECT_EQ(Libkernel<GetCeilingFn>("5mO+cXIAaRI")(&m, &ceiling), PROSPERO_OK);
    EXPECT_EQ(ceiling, 300);
    EXPECT_EQ(Posix<SetCeilingFn>("XS3kGVt4q+4")(&m, 255, &old), POSIX_EINVAL);
    EXPECT_EQ(Posix<SetCeilingFn>("XS3kGVt4q+4")(&m, 768, nullptr), POSIX_EINVAL);
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);
    EXPECT_EQ(Libkernel<SetCeilingFn>("XAzZo12sbN8")(&m, 400, nullptr), PROSPERO_OK) << "its owner";
    EXPECT_EQ(IsOwned(&m), 1) << "still";
    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_EQ(Posix<GetCeilingFn>("itv-U5mFPso")(&m, &ceiling), 0);
    EXPECT_EQ(ceiling, 400);
    EXPECT_EQ(IsOwned(&m), 0) << "taken and let go";

    // Another thread's: it waits for it.
    Counting counting;
    counting.mutex = m;
    g_counting = &counting;
    PthreadT holder = nullptr;
    EXPECT_EQ(Create()(&holder, nullptr, Holds, nullptr, "holder"), PROSPERO_OK);
    while (counting.locked == 0) {
        std::this_thread::yield();
    }
    std::thread later([&counting] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        counting.release = true;
    });
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(Posix<SetCeilingFn>("XS3kGVt4q+4")(&m, 500, nullptr), 0);
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(19));
    later.join();
    EXPECT_EQ(Join()(holder, nullptr), PROSPERO_OK);
    g_counting = nullptr;
    EXPECT_EQ(m->m_ceiling, 500);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);

    // A mutex of another protocol has no ceiling, even if its attribute had one.
    EXPECT_EQ(Libkernel<MutexAttrSetFn>("5txKfcMUAok")(&attr, 1), 0);
    EXPECT_EQ(SceInit(&m, &attr, nullptr), PROSPERO_OK);
    EXPECT_EQ(m->m_ceiling, 0);
    EXPECT_EQ(Posix<GetCeilingFn>("itv-U5mFPso")(&m, &ceiling), POSIX_EINVAL);
    EXPECT_EQ(Posix<SetCeilingFn>("XS3kGVt4q+4")(&m, 300, nullptr), POSIX_EINVAL);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);
    EXPECT_EQ(Posix<GetCeilingFn>("itv-U5mFPso")(&m, &ceiling), POSIX_EINVAL) << "destroyed";
    EXPECT_EQ(Posix<GetCeilingFn>("itv-U5mFPso")(nullptr, &ceiling), POSIX_EINVAL);

    EXPECT_EQ(Libkernel<MutexAttrFn>("HF7lK46xzjY")(&attr), 0);
    EXPECT_EQ(attr, nullptr);
    EXPECT_EQ(Libkernel<MutexAttrFn>("HF7lK46xzjY")(&attr), POSIX_EINVAL);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, MutexAttributes) {
    RunMain(MutexAttributes);
}

// --- Condition variables ------------------------------------------------------------------

namespace {

using CondInitFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, const PthreadCondAttrT*, const char*);
using PosixCondInitFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, const PthreadCondAttrT*);
using CondFn = s32(PS5_SYSV_ABI*)(PthreadCondT*);
using CondWaitFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, PthreadMutexT*);
using CondRelWaitFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, PthreadMutexT*, u64);
using CondAbsWaitFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, PthreadMutexT*,
                                         const ProsperoKernelTimespec*);
using CondSignalToFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, PthreadT);
using CondSetNameFn = s32(PS5_SYSV_ABI*)(PthreadCondT*, const char*);
using CondAttrFn = s32(PS5_SYSV_ABI*)(PthreadCondAttrT*);
using CondAttrSetFn = s32(PS5_SYSV_ABI*)(PthreadCondAttrT*, s32);
using CondAttrGetFn = s32(PS5_SYSV_ABI*)(const PthreadCondAttrT*, s32*);

// scePthreadCond*: PROSPERO errors.
s32 PS5_SYSV_ABI SceCondInit(PthreadCondT* c, const PthreadCondAttrT* attr, const char* name) {
    return Libkernel<CondInitFn>("2Tb92quprl0")(c, attr, name);
}
s32 PS5_SYSV_ABI SceCondWait(PthreadCondT* c, PthreadMutexT* m) {
    return Libkernel<CondWaitFn>("WKAXJ4XBPQ4")(c, m);
}
s32 PS5_SYSV_ABI SceCondTimedwait(PthreadCondT* c, PthreadMutexT* m, u64 usec) {
    return Libkernel<CondRelWaitFn>("BmMjYxmew1w")(c, m, usec);
}
s32 PS5_SYSV_ABI SceCondSignal(PthreadCondT* c) {
    return Libkernel<CondFn>("kDh-NfxgMtE")(c);
}
s32 PS5_SYSV_ABI SceCondBroadcast(PthreadCondT* c) {
    return Libkernel<CondFn>("JGgj7Uvrl+A")(c);
}
s32 PS5_SYSV_ABI SceCondDestroy(PthreadCondT* c) {
    return Libkernel<CondFn>("g+PZd2hiacg")(c);
}
// pthread_cond_*: POSIX errors.
s32 PS5_SYSV_ABI CondTimedwait(PthreadCondT* c, PthreadMutexT* m,
                               const ProsperoKernelTimespec* abstime) {
    return Libkernel<CondAbsWaitFn>("27bAgiJmOh0")(c, m, abstime);
}
s32 PS5_SYSV_ABI CondRelTimedwait(PthreadCondT* c, PthreadMutexT* m, u64 usec) {
    return Libkernel<CondRelWaitFn>("K953PF5u6Pc")(c, m, usec);
}
s32 PS5_SYSV_ABI CondSignal(PthreadCondT* c) {
    return Libkernel<CondFn>("2MOy+rUfuhQ")(c);
}
s32 PS5_SYSV_ABI CondSignalTo(PthreadCondT* c, PthreadT thread) {
    return Libkernel<CondSignalToFn>("CI6Qy73ae10")(c, thread);
}
s32 PS5_SYSV_ABI CondBroadcast(PthreadCondT* c) {
    return Libkernel<CondFn>("mkx2fVhNMsg")(c);
}
s32 PS5_SYSV_ABI CondDestroy(PthreadCondT* c) {
    return Libkernel<CondFn>("RXXqi4CtF8w")(c);
}

// Waiters that each take one token, recording the order they took them in.
struct Waiting {
    PthreadMutexT mutex = nullptr;
    PthreadCondT cond = nullptr;
    int tokens = 0;
    std::atomic<int> waiting = 0;
    std::vector<int> order;
    std::atomic<int> taken = 0;
    std::atomic<int> errors = 0;
    bool recursive = false;
};
Waiting* g_waiting = nullptr;

void* PS5_SYSV_ABI TakesAToken(void* arg) {
    const int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    auto& w = *g_waiting;
    EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    if (w.recursive) {
        EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    }
    w.waiting++;
    while (w.tokens == 0) {
        // Long enough not to time out, short enough to end the test if a wakeup is lost.
        if (const s32 ret = SceCondTimedwait(&w.cond, &w.mutex, 5'000'000); ret != PROSPERO_OK) {
            w.errors++;
            break;
        }
    }
    w.tokens--;
    w.order.push_back(id);
    w.taken++;
    if (w.recursive) {
        EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK) << "still locked twice";
    }
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_KERNEL_ERROR_EPERM);
    return nullptr;
}

// Starts waiters 0 to count - 1, each waiting before the next starts.
std::vector<PthreadT> PS5_SYSV_ABI StartWaiters(int count) {
    auto& w = *g_waiting;
    std::vector<PthreadT> threads(count);
    for (int i = 0; i < count; i++) {
        EXPECT_EQ(Create()(&threads[i], nullptr, TakesAToken,
                           reinterpret_cast<void*>(static_cast<intptr_t>(i)), "waiter"),
                  PROSPERO_OK);
        while (w.waiting <= i) {
            std::this_thread::yield();
        }
        // It let go of the mutex in its wait, so it's on the queue.
        EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
        EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    }
    return threads;
}

void WaitForTaken(int count) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (g_waiting->taken < count && std::chrono::steady_clock::now() < until) {
        std::this_thread::yield();
    }
    EXPECT_EQ(g_waiting->taken, count);
}

void* PS5_SYSV_ABI CondSignalAndBroadcast(void*) {
    auto& w = *g_waiting;
    EXPECT_EQ(SceInit(&w.mutex, nullptr, "tokens"), PROSPERO_OK);
    if (w.recursive) {
        w.mutex = MutexOf(PthreadMutexType::Recursive, "tokens");
    }
    EXPECT_EQ(SceCondInit(&w.cond, nullptr, "more tokens"), PROSPERO_OK);
    EXPECT_EQ(w.cond->name, "more tokens");
    auto threads = StartWaiters(4);

    // Signal wakes the oldest waiter.
    EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    w.tokens++;
    EXPECT_EQ(SceCondSignal(&w.cond), PROSPERO_OK);
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    WaitForTaken(1);

    // signalto_np wakes the one asked for, if it waits.
    EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    w.tokens++;
    EXPECT_EQ(CondSignalTo(&w.cond, threads[2]), 0);
    EXPECT_EQ(CondSignalTo(&w.cond, Self()()), 1) << "not waiting";
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    WaitForTaken(2);

    // Broadcast wakes the rest.
    EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    w.tokens += 2;
    EXPECT_EQ(SceCondBroadcast(&w.cond), PROSPERO_OK);
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    WaitForTaken(4);
    for (auto thread : threads) {
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    EXPECT_EQ(w.errors, 0);
    EXPECT_EQ(w.order.size(), 4u);
    if (w.order.size() == 4) {
        EXPECT_EQ(w.order[0], 0) << "the oldest first";
        EXPECT_EQ(w.order[1], 2) << "the one asked for";
    }
    EXPECT_EQ(CondSignalTo(&w.cond, Self()()), 1) << "no one waits";
    EXPECT_EQ(SceCondSignal(&w.cond), PROSPERO_OK) << "no one waits";
    EXPECT_EQ(SceCondBroadcast(&w.cond), PROSPERO_OK);
    EXPECT_EQ(SceCondDestroy(&w.cond), PROSPERO_OK);
    EXPECT_EQ(SceDestroy(&w.mutex), PROSPERO_OK);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, CondSignalAndBroadcast) {
    // With an error-checking mutex, then a recursive one locked twice.
    for (const bool recursive : {false, true}) {
        Waiting waiting;
        waiting.recursive = recursive;
        g_waiting = &waiting;
        RunMain(CondSignalAndBroadcast);
        g_waiting = nullptr;
    }
}

namespace {

// Signals, holding the mutex: the wakeup waits for the unlock.
void* PS5_SYSV_ABI CondDeferredWakeup(void*) {
    auto& w = *g_waiting;
    EXPECT_EQ(SceInit(&w.mutex, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(SceCondInit(&w.cond, nullptr, nullptr), PROSPERO_OK);
    auto threads = StartWaiters(3);

    EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    w.tokens += 3;
    EXPECT_EQ(SceCondSignal(&w.cond), PROSPERO_OK);
    EXPECT_EQ(SceCondBroadcast(&w.cond), PROSPERO_OK);
    EXPECT_TRUE(True(w.mutex->m_flags & PthreadMutexFlags::Deferred));
    EXPECT_EQ(g_curthread->nwaiter_defer, 3) << "left to the unlock";
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    EXPECT_EQ(g_curthread->nwaiter_defer, 0);
    EXPECT_FALSE(True(w.mutex->m_flags & PthreadMutexFlags::Deferred));
    WaitForTaken(3);
    for (auto thread : threads) {
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    EXPECT_EQ(w.errors, 0) << "woken";

    // A wait wakes the deferred waiters before it sleeps.
    w.waiting = 0;
    w.taken = 0;
    threads = StartWaiters(1);
    EXPECT_EQ(SceLock(&w.mutex), PROSPERO_OK);
    w.tokens++;
    EXPECT_EQ(SceCondSignal(&w.cond), PROSPERO_OK);
    EXPECT_EQ(g_curthread->nwaiter_defer, 1);
    PthreadCondT other = nullptr;
    EXPECT_EQ(SceCondTimedwait(&other, &w.mutex, 1000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(g_curthread->nwaiter_defer, 0);
    EXPECT_EQ(SceUnlock(&w.mutex), PROSPERO_OK);
    WaitForTaken(1);
    EXPECT_EQ(Join()(threads[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(w.errors, 0);
    EXPECT_EQ(SceCondDestroy(&other), PROSPERO_OK);

    EXPECT_EQ(SceCondDestroy(&w.cond), PROSPERO_OK);
    EXPECT_EQ(SceDestroy(&w.mutex), PROSPERO_OK);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, CondDeferredWakeup) {
    Waiting waiting;
    g_waiting = &waiting;
    RunMain(CondDeferredWakeup);
    g_waiting = nullptr;
}

namespace {

std::chrono::milliseconds Since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 start);
}

ProsperoKernelTimespec SteadyIn(std::chrono::milliseconds ms) {
    const auto at = std::chrono::steady_clock::now().time_since_epoch() + ms;
    const auto sec = std::chrono::duration_cast<std::chrono::seconds>(at);
    return {sec.count(), std::chrono::duration_cast<std::chrono::nanoseconds>(at - sec).count()};
}

std::atomic<bool> g_signalled = false;
std::atomic<bool> g_woken = false;

// Signals, a while later, without the mutex: not deferred. It signals again until the waiter
// wakes, as the first signal can come before the waiter waits.
void* PS5_SYSV_ABI SignalsLater(void* cond) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    while (!g_woken) {
        EXPECT_EQ(CondSignal(static_cast<PthreadCondT*>(cond)), 0);
        g_signalled = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return nullptr;
}

void* PS5_SYSV_ABI CondTimedWaits(void*) {
    PthreadMutexT m = nullptr;
    PthreadCondT c = nullptr;
    EXPECT_EQ(SceInit(&m, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(Libkernel<PosixCondInitFn>("0TyVk4MSLt0")(&c, nullptr), 0);
    EXPECT_EQ(c->name.rfind("Cond", 0), 0u) << c->name;

    EXPECT_EQ(SceCondWait(&c, &m), PROSPERO_KERNEL_ERROR_EPERM) << "the mutex isn't held";
    EXPECT_EQ(SceLock(&m), PROSPERO_OK);

    // Relative, then absolute on the realtime clock: they time out, holding the mutex again.
    auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(CondRelTimedwait(&c, &m, 20'000), POSIX_ETIMEDOUT);
    EXPECT_GE(Since(start), std::chrono::milliseconds(19));
    EXPECT_EQ(IsOwned(&m), 1);
    start = std::chrono::steady_clock::now();
    auto at = In(std::chrono::milliseconds(20));
    EXPECT_EQ(CondTimedwait(&c, &m, &at), POSIX_ETIMEDOUT);
    EXPECT_GE(Since(start), std::chrono::milliseconds(19));
    EXPECT_EQ(IsOwned(&m), 1);
    at = In(std::chrono::milliseconds(-10));
    start = std::chrono::steady_clock::now();
    EXPECT_EQ(CondTimedwait(&c, &m, &at), POSIX_ETIMEDOUT) << "already past";
    EXPECT_LT(Since(start), std::chrono::milliseconds(500));
    at.tv_nsec = 1'000'000'000;
    EXPECT_EQ(CondTimedwait(&c, &m, &at), POSIX_EINVAL);
    at.tv_nsec = 0;
    at.tv_sec = -1;
    EXPECT_EQ(CondTimedwait(&c, &m, &at), POSIX_EINVAL);
    EXPECT_EQ(CondTimedwait(&c, &m, nullptr), POSIX_EINVAL);

    // Woken in time, by another thread.
    g_signalled = false;
    g_woken = false;
    PthreadT later = nullptr;
    EXPECT_EQ(Create()(&later, nullptr, SignalsLater, &c, "signaller"), PROSPERO_OK);
    start = std::chrono::steady_clock::now();
    s32 ret = 0;
    do {
        ret = CondRelTimedwait(&c, &m, 10'000'000);
    } while (ret == 0 && !g_signalled);
    g_woken = true;
    EXPECT_EQ(ret, 0);
    EXPECT_LT(Since(start), std::chrono::seconds(5));
    EXPECT_EQ(Join()(later, nullptr), PROSPERO_OK);
    EXPECT_EQ(CondDestroy(&c), 0);

    // On the monotonic clock.
    PthreadCondAttrT attr = nullptr;
    EXPECT_EQ(Libkernel<CondAttrFn>("mKoTx03HRWA")(&attr), 0);
    EXPECT_EQ(Libkernel<CondAttrSetFn>("EjllaAqAPZo")(&attr, 4), 0);
    EXPECT_EQ(SceCondInit(&c, &attr, nullptr), PROSPERO_OK);
    EXPECT_EQ(c->clock_id, ClockId::Monotonic);
    start = std::chrono::steady_clock::now();
    at = SteadyIn(std::chrono::milliseconds(20));
    EXPECT_EQ(CondTimedwait(&c, &m, &at), POSIX_ETIMEDOUT);
    EXPECT_GE(Since(start), std::chrono::milliseconds(19)) << "not the realtime clock";
    EXPECT_LT(Since(start), std::chrono::seconds(5));
    EXPECT_EQ(SceCondDestroy(&c), PROSPERO_OK);
    EXPECT_EQ(Libkernel<CondAttrFn>("dJcuQVn6-Iw")(&attr), 0);

    EXPECT_EQ(SceUnlock(&m), PROSPERO_OK);
    EXPECT_EQ(SceDestroy(&m), PROSPERO_OK);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, CondTimedWaits) {
    RunMain(CondTimedWaits);
}

namespace {

void* PS5_SYSV_ABI CondInitAndAttributes(void*) {
    // Statically initialised: set up on first use.
    PthreadMutexT m = nullptr;
    PthreadCondT c = nullptr;
    EXPECT_EQ(CondDestroy(&c), 0) << "nothing to destroy";
    EXPECT_EQ(CondSignal(&c), 0);
    EXPECT_NE(c, nullptr);
    EXPECT_EQ(CondDestroy(&c), 0);
    EXPECT_EQ(c, reinterpret_cast<PthreadCondT>(1)) << "destroyed";
    EXPECT_EQ(CondSignal(&c), POSIX_EINVAL);
    EXPECT_EQ(CondBroadcast(&c), POSIX_EINVAL);
    EXPECT_EQ(SceCondWait(&c, &m), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CondDestroy(&c), POSIX_EINVAL);
    c = nullptr;
    EXPECT_EQ(Lock(&m), 0);
    EXPECT_EQ(CondRelTimedwait(&c, &m, 1000), POSIX_ETIMEDOUT);
    EXPECT_NE(c, nullptr);
    EXPECT_EQ(Unlock(&m), 0);
    EXPECT_EQ(Libkernel<CondSetNameFn>("EZ8h70dtFLg")(&c, "named"), 0);
    EXPECT_EQ(c->name, "named");
    EXPECT_EQ(Libkernel<CondSetNameFn>("EZ8h70dtFLg")(&c, nullptr), POSIX_EINVAL);
    EXPECT_EQ(CondDestroy(&c), 0);
    EXPECT_EQ(Destroy(&m), 0);

    // Attributes.
    PthreadCondAttrT attr = nullptr;
    EXPECT_EQ(Libkernel<CondAttrFn>("m5-2bsNfv7s")(&attr), PROSPERO_OK);
    s32 value = -1;
    EXPECT_EQ(Libkernel<CondAttrGetFn>("cTDYxTUNPhM")(&attr, &value), 0);
    EXPECT_EQ(value, 0) << "realtime";
    for (const s32 clock : {1, 2, 4, 0}) {
        EXPECT_EQ(Libkernel<CondAttrSetFn>("EjllaAqAPZo")(&attr, clock), 0) << clock;
        EXPECT_EQ(Libkernel<CondAttrGetFn>("cTDYxTUNPhM")(&attr, &value), 0);
        EXPECT_EQ(value, clock);
    }
    EXPECT_EQ(Libkernel<CondAttrSetFn>("EjllaAqAPZo")(&attr, 3), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<CondAttrSetFn>("c-bxj027czs")(&attr, 5), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<CondAttrSetFn>("3BpP850hBT4")(&attr, 0), 0);
    EXPECT_EQ(Libkernel<CondAttrSetFn>("3BpP850hBT4")(&attr, 1), POSIX_EINVAL);
    value = -1;
    EXPECT_EQ(Libkernel<CondAttrGetFn>("h0qUqSuOmC8")(&attr, &value), 0);
    EXPECT_EQ(value, 0);
    EXPECT_EQ(Libkernel<CondAttrSetFn>("EjllaAqAPZo")(nullptr, 0), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<CondAttrGetFn>("cTDYxTUNPhM")(nullptr, &value), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<CondAttrGetFn>("h0qUqSuOmC8")(nullptr, &value), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<CondAttrSetFn>("3BpP850hBT4")(nullptr, 0), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<CondAttrFn>("waPcxYiR3WA")(&attr), PROSPERO_OK);
    EXPECT_EQ(attr, nullptr);
    EXPECT_EQ(Libkernel<CondAttrFn>("dJcuQVn6-Iw")(&attr), POSIX_EINVAL);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, CondInitAndAttributes) {
    RunMain(CondInitAndAttributes);
}

namespace {

std::vector<std::pair<PthreadT, SleepQueue*>>* g_sleepqueues = nullptr;

void* PS5_SYSV_ABI RecordsItsSleepQueue(void*) {
    g_sleepqueues->emplace_back(g_curthread, g_curthread->sleepqueue);
    return nullptr;
}

void* PS5_SYSV_ABI ThreadsOneAfterAnother(void*) {
    for (u32 i = 0; i < ThreadState::GcThreshold * 3; i++) {
        PthreadT thread = nullptr;
        EXPECT_EQ(Create()(&thread, nullptr, RecordsItsSleepQueue, nullptr, "short"), PROSPERO_OK);
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, ReusedThreadsKeepTheirSleepQueues) {
    std::vector<std::pair<PthreadT, SleepQueue*>> sleepqueues;
    g_sleepqueues = &sleepqueues;
    RunMain(ThreadsOneAfterAnother);
    g_sleepqueues = nullptr;
    int reused = 0;
    for (size_t i = 0; i < sleepqueues.size(); i++) {
        EXPECT_NE(sleepqueues[i].second, nullptr);
        for (size_t j = 0; j < i; j++) {
            if (sleepqueues[j].first == sleepqueues[i].first) {
                EXPECT_EQ(sleepqueues[j].second, sleepqueues[i].second) << i;
                reused++;
                break;
            }
        }
    }
    EXPECT_GT(reused, 0) << "the threads were cached and reused";
}

// --- Time ------------------------------------------------------------------------

namespace {

using ClockFn = s32(PS5_SYSV_ABI*)(u32, Libraries::Kernel::ProsperoKernelTimespec*);
using TimeofdayFn = s32(PS5_SYSV_ABI*)(Libraries::Kernel::ProsperoKernelTimeval*,
                                       Libraries::Kernel::ProsperoKernelTimezone*);
using SceTimeofdayFn = s32(PS5_SYSV_ABI*)(Libraries::Kernel::ProsperoKernelTimeval*);
using TimezoneFn = s32(PS5_SYSV_ABI*)(Libraries::Kernel::ProsperoKernelTimezone*);
using NanosleepFn = s32(PS5_SYSV_ABI*)(const Libraries::Kernel::ProsperoKernelTimespec*,
                                       Libraries::Kernel::ProsperoKernelTimespec*);
using UsleepFn = s32(PS5_SYSV_ABI*)(u32);
using ProcessTimeFn = u64(PS5_SYSV_ABI*)();

s64 Ns(const Libraries::Kernel::ProsperoKernelTimespec& ts) {
    return ts.tv_sec * 1'000'000'000 + ts.tv_nsec;
}

s64 SystemNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

namespace {

// On a guest thread: MinGW's GCC can't build these calls in a test's own function.
void* PS5_SYSV_ABI TimeFunctions(void*) {
    using namespace Libraries::Kernel;
    const auto clock_gettime = Libkernel<ClockFn>("lLMT9vJAck0");
    const auto sce_clock_gettime = Libkernel<ClockFn>("QBi7HCK03hw");
    const auto usleep = Libkernel<UsleepFn>("1jfXLRVzisc");
    const auto process_time = Libkernel<ProcessTimeFn>("4J2sUJmuHZQ");

    // The monotonic clocks move with a sleep; the realtime ones are the host's time.
    ProsperoKernelTimespec before{}, after{};
    const u64 process_before = process_time();
    for (const u32 clock :
         {PROSPERO_CLOCK_MONOTONIC, PROSPERO_CLOCK_UPTIME, PROSPERO_CLOCK_MONOTONIC_PRECISE,
          PROSPERO_CLOCK_PROCTIME, PROSPERO_CLOCK_EXT_NETWORK, PROSPERO_CLOCK_BOOTTIME}) {
        EXPECT_EQ(clock_gettime(clock, &before), 0) << clock;
        EXPECT_EQ(usleep(20'000), PROSPERO_OK);
        EXPECT_EQ(sce_clock_gettime(clock, &after), PROSPERO_OK) << clock;
        EXPECT_GE(Ns(after) - Ns(before), 20'000'000) << clock;
        EXPECT_LT(Ns(after) - Ns(before), 2'000'000'000) << clock;
        EXPECT_LT(after.tv_nsec, 1'000'000'000) << clock;
    }
    EXPECT_GE(process_time() - process_before, 80'000u) << "sleeps of 20 ms, in microseconds";
    for (const u32 clock : {PROSPERO_CLOCK_REALTIME, PROSPERO_CLOCK_REALTIME_PRECISE,
                            PROSPERO_CLOCK_SECOND, PROSPERO_CLOCK_EXT_NETWORK}) {
        EXPECT_EQ(clock_gettime(clock, &before), 0) << clock;
        EXPECT_LT(std::abs(Ns(before) - SystemNs()), 1'000'000'000) << clock;
    }
    for (const u32 clock : {PROSPERO_CLOCK_VIRTUAL, PROSPERO_CLOCK_PROF,
                            PROSPERO_CLOCK_THREAD_CPUTIME_ID, PROSPERO_CLOCK_PROCESS_CPUTIME_ID}) {
        EXPECT_EQ(clock_gettime(clock, &before), 0) << clock;
        EXPECT_GE(Ns(before), 0) << clock;
    }

    // Errors: -1 and errno, or the PROSPERO error.
    *__Error() = 0;
    EXPECT_EQ(clock_gettime(3, &before), -1) << "no clock 3";
    EXPECT_EQ(*__Error(), POSIX_EFAULT);
    EXPECT_EQ(clock_gettime(PROSPERO_CLOCK_MONOTONIC, nullptr), -1);
    EXPECT_EQ(sce_clock_gettime(3, &before), PROSPERO_KERNEL_ERROR_EFAULT);

    // Resolutions.
    const auto getres = Libkernel<ClockFn>("smIj7eqzZE8");
    EXPECT_EQ(getres(PROSPERO_CLOCK_MONOTONIC, &before), 0);
    EXPECT_GT(Ns(before), 0);
    EXPECT_EQ(getres(PROSPERO_CLOCK_BOOTTIME, &before), 0);
    EXPECT_GT(Ns(before), 0);
    EXPECT_EQ(getres(PROSPERO_CLOCK_EXT_NETWORK, &before), 0);
    EXPECT_EQ(Ns(before), 1);
    EXPECT_EQ(getres(PROSPERO_CLOCK_VIRTUAL, &before), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<ClockFn>("wRYVA5Zolso")(PROSPERO_CLOCK_VIRTUAL, &before),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(getres(PROSPERO_CLOCK_MONOTONIC, nullptr), -1);

    // The time of day, and the timezone.
    ProsperoKernelTimeval tv{};
    ProsperoKernelTimezone tz{12345, 12345};
    EXPECT_EQ(Libkernel<TimeofdayFn>("n88vx3C5nW8")(&tv, &tz), 0);
    EXPECT_LT(std::abs(tv.tv_sec * 1'000'000'000 + tv.tv_usec * 1000 - SystemNs()), 50'000'000)
        << "to the microsecond";
    EXPECT_LT(tv.tv_usec, 1'000'000);
    EXPECT_NE(tz.tz_minuteswest, 12345);
    EXPECT_TRUE(tz.tz_dsttime == 0 || tz.tz_dsttime == 60);
    tv = {};
    EXPECT_EQ(Libkernel<SceTimeofdayFn>("ejekcaNQNq0")(&tv), PROSPERO_OK);
    EXPECT_GT(tv.tv_sec, 0);
    EXPECT_EQ(Libkernel<SceTimeofdayFn>("ejekcaNQNq0")(nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    ProsperoKernelTimezone tz2{12345, 12345};
    EXPECT_EQ(Libkernel<TimezoneFn>("kOcnerypnQA")(&tz2), PROSPERO_OK);
    EXPECT_EQ(tz2.tz_minuteswest, tz.tz_minuteswest);

    // Sleeps: the bad ones are errors, and an uninterrupted one leaves nothing.
    const auto nanosleep = Libkernel<NanosleepFn>("NhpspxdjEKU");
    ProsperoKernelTimespec remain{7, 7};
    const ProsperoKernelTimespec short_sleep{0, 1'000'000};
    EXPECT_EQ(nanosleep(&short_sleep, &remain), 0);
    EXPECT_EQ(Ns(remain), 0);
    const ProsperoKernelTimespec bad{0, 1'000'000'000};
    const ProsperoKernelTimespec negative{-1, 0};
    EXPECT_EQ(nanosleep(&bad, nullptr), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
    EXPECT_EQ(nanosleep(&negative, nullptr), -1);
    EXPECT_EQ(nanosleep(nullptr, nullptr), -1);
    EXPECT_EQ(Libkernel<NanosleepFn>("QvsZxomvUHs")(&bad, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<UsleepFn>("QcteRwbsnV0")(1000), 0);
    EXPECT_EQ(Libkernel<UsleepFn>("0wu33hunNdE")(0), 0) << "sleep(0)";
    EXPECT_EQ(Libkernel<UsleepFn>("-ZR+hG7aDHw")(0), PROSPERO_OK);
    EXPECT_EQ(clock_gettime(PROSPERO_CLOCK_MONOTONIC, &before), 0);
    EXPECT_EQ(Libkernel<UsleepFn>("QcteRwbsnV0")(1'500'000), 0) << "seconds and microseconds";
    EXPECT_EQ(clock_gettime(PROSPERO_CLOCK_MONOTONIC, &after), 0);
    EXPECT_GE(Ns(after) - Ns(before), 1'500'000'000);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, TimeFunctions) {
    RunMain(TimeFunctions);
}

// --- Kernel semaphores ------------------------------------------------------------

namespace {

using CreateSemaFn = s32(PS5_SYSV_ABI*)(u32*, const char*, u32, s32, s32, const void*);
using WaitSemaFn = s32(PS5_SYSV_ABI*)(u32, s32, u32*);
using SemaCountFn = s32(PS5_SYSV_ABI*)(u32, s32);
using CancelSemaFn = s32(PS5_SYSV_ABI*)(u32, s32, s32*);
using DeleteSemaFn = s32(PS5_SYSV_ABI*)(u32);

CreateSemaFn CreateSema() {
    return Libkernel<CreateSemaFn>("188x57JYp0g");
}
WaitSemaFn WaitSema() {
    return Libkernel<WaitSemaFn>("Zxa0VhQVTsk");
}
SemaCountFn SignalSema() {
    return Libkernel<SemaCountFn>("4czppHBiriw");
}
SemaCountFn PollSema() {
    return Libkernel<SemaCountFn>("12wOHk8ywb0");
}
CancelSemaFn CancelSema() {
    return Libkernel<CancelSemaFn>("4DM06U2BNEY");
}
DeleteSemaFn DeleteSema() {
    return Libkernel<DeleteSemaFn>("R1Jvn8bSCW8");
}

// What the waiting threads share.
struct SemaWaiters {
    u32 sema = 0;
    std::atomic<int> started = 0;
    std::vector<s32> results = std::vector<s32>(4, 1);
    std::vector<int> order;
    std::mutex order_mutex;
};
SemaWaiters* g_sema = nullptr;

// Waits for as many tokens as its number plus 1, then records the result and its order.
void* PS5_SYSV_ABI SemaWaiter(void* arg) {
    const auto index = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    g_sema->started++;
    const s32 result = WaitSema()(g_sema->sema, index == 3 ? 1 : index + 1, nullptr);
    g_sema->results[index] = result;
    std::scoped_lock lock{g_sema->order_mutex};
    g_sema->order.push_back(index);
    return nullptr;
}

std::vector<PthreadT> StartSemaWaiters(std::initializer_list<int> indexes) {
    std::vector<PthreadT> threads;
    for (const int index : indexes) {
        const int before = g_sema->started;
        PthreadT thread = nullptr;
        EXPECT_EQ(Create()(&thread, nullptr, SemaWaiter, reinterpret_cast<void*>(intptr_t{index}),
                           nullptr),
                  PROSPERO_OK);
        threads.push_back(thread);
        while (g_sema->started == before) {
            std::this_thread::yield();
        }
        // Into its wait.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return threads;
}

// Signals the semaphore after 50 ms.
void* PS5_SYSV_ABI SignalsTheSemaLater(void* sema) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    SignalSema()(static_cast<u32>(reinterpret_cast<uintptr_t>(sema)), 1);
    return nullptr;
}

void* PS5_SYSV_ABI KernelSemaphores(void*) {
    auto& w = *g_sema;
    u32 sema = 0;
    // Creation errors.
    EXPECT_EQ(CreateSema()(&sema, nullptr, 1, 0, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateSema()(&sema, "s", 3, 0, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateSema()(&sema, "s", 1, -1, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateSema()(&sema, "s", 1, 2, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateSema()(&sema, "s", 1, 0, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateSema()(nullptr, "s", 1, 0, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    const u64 option = 0;
    EXPECT_EQ(CreateSema()(&sema, "s", 1, 0, 1, &option), PROSPERO_KERNEL_ERROR_EINVAL)
        << "an option parameter";

    // Tokens: polled, waited for, and signalled up to the maximum.
    EXPECT_EQ(CreateSema()(&sema, "tokens", 1, 2, 3, nullptr), PROSPERO_OK);
    EXPECT_NE(sema, 0u);
    EXPECT_EQ(PollSema()(sema, 2), PROSPERO_OK);
    EXPECT_EQ(PollSema()(sema, 1), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(SignalSema()(sema, 3), PROSPERO_OK);
    EXPECT_EQ(SignalSema()(sema, 1), PROSPERO_KERNEL_ERROR_EINVAL) << "past the maximum";
    EXPECT_EQ(WaitSema()(sema, 3, nullptr), PROSPERO_OK);
    EXPECT_EQ(PollSema()(sema, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(PollSema()(sema, 4), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(WaitSema()(sema, 4, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);

    // Timeouts: none left after one runs out.
    u32 timeout = 10'000;
    EXPECT_EQ(WaitSema()(sema, 1, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(timeout, 0u);
    EXPECT_EQ(WaitSema()(sema, 1, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "no time at all";

    // A waiter that needs more lets a smaller one past (FIFO otherwise).
    w.sema = sema;
    auto threads = StartSemaWaiters({1, 0});
    EXPECT_EQ(SignalSema()(sema, 1), PROSPERO_OK);
    while (true) {
        std::scoped_lock lock{w.order_mutex};
        if (!w.order.empty()) {
            break;
        }
    }
    EXPECT_EQ(SignalSema()(sema, 2), PROSPERO_OK);
    for (auto thread : threads) {
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    EXPECT_EQ(w.order, (std::vector<int>{0, 1}));
    EXPECT_EQ(w.results[0], PROSPERO_OK);
    EXPECT_EQ(w.results[1], PROSPERO_OK);

    // A wait with time left gets the rest back.
    threads.clear();
    PthreadT signaller = nullptr;
    EXPECT_EQ(Create()(&signaller, nullptr, SignalsTheSemaLater,
                       reinterpret_cast<void*>(uintptr_t{sema}), nullptr),
              PROSPERO_OK);
    timeout = 5'000'000;
    EXPECT_EQ(WaitSema()(sema, 1, &timeout), PROSPERO_OK);
    EXPECT_GT(timeout, 0u);
    EXPECT_LT(timeout, 5'000'000u - 40'000);
    EXPECT_EQ(Join()(signaller, nullptr), PROSPERO_OK);

    // Cancelling wakes the waiters and sets the count.
    threads = StartSemaWaiters({2});
    s32 waiting = -1;
    EXPECT_EQ(CancelSema()(sema, 4, &waiting), PROSPERO_KERNEL_ERROR_EINVAL) << "past the maximum";
    EXPECT_EQ(CancelSema()(sema, 1, &waiting), PROSPERO_OK);
    EXPECT_EQ(waiting, 1);
    EXPECT_EQ(Join()(threads[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(w.results[2], PROSPERO_KERNEL_ERROR_ECANCELED);
    EXPECT_EQ(PollSema()(sema, 1), PROSPERO_OK) << "the count set";
    EXPECT_EQ(CancelSema()(sema, -1, nullptr), PROSPERO_OK);
    EXPECT_EQ(PollSema()(sema, 2), PROSPERO_OK) << "back to the initial count";

    // Deleting wakes them too, and the handle goes.
    threads = StartSemaWaiters({3});
    EXPECT_EQ(DeleteSema()(sema), PROSPERO_OK);
    EXPECT_EQ(Join()(threads[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(w.results[3], PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(PollSema()(sema, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(DeleteSema()(sema), PROSPERO_KERNEL_ERROR_ESRCH);
    u32 again = 0;
    EXPECT_EQ(CreateSema()(&again, "again", 2, 0, 1, nullptr), PROSPERO_OK);
    EXPECT_EQ(again, sema) << "the handle is used again";

    // Handles that never were.
    for (const u32 bad : {0u, 999u}) {
        EXPECT_EQ(WaitSema()(bad, 1, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(SignalSema()(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(PollSema()(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(CancelSema()(bad, 0, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(DeleteSema()(bad), PROSPERO_KERNEL_ERROR_ESRCH);
    }
    EXPECT_EQ(DeleteSema()(again), PROSPERO_OK);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, KernelSemaphores) {
    SemaWaiters waiters;
    g_sema = &waiters;
    RunMain(KernelSemaphores);
    g_sema = nullptr;
}

// --- The game's memory functions -----------------------------------------------------

namespace {

using MapNamedFn = s32(PS5_SYSV_ABI*)(void**, u64, s32, s32, const char*);
using MapFn = s32(PS5_SYSV_ABI*)(void**, u64, s32, s32);
using ProtectFn = s32(PS5_SYSV_ABI*)(const void*, u64, s32);
using UnmapFn = s32(PS5_SYSV_ABI*)(void*, u64);
using LockFn = s32(PS5_SYSV_ABI*)(const void*, u64);
using QueryFn = s32(PS5_SYSV_ABI*)(const void*, s32, ProsperoVirtualQueryInfo*, u64);
using ErrorFn = s32*(PS5_SYSV_ABI*)();

constexpr s32 READ = 1, READ_WRITE = 3, EXECUTE = 4;
constexpr s32 FIXED_ADDRESS = 0x10;

// Not fixed. SysV, as what it calls: MinGW's GCC fails on a Windows function passing on five
// parameters.
s32 PS5_SYSV_ABI MapNamed(void** addr, u64 len, s32 prot, const char* name) {
    return Libkernel<MapNamedFn>("mL8NDH86iQI")(addr, len, prot, 0, name);
}
s32 Map(void** addr, u64 len, s32 prot, s32 flags) {
    return Libkernel<MapFn>("IWIBBdTHit4")(addr, len, prot, flags);
}
ProsperoVirtualQueryInfo Query(const void* addr) {
    ProsperoVirtualQueryInfo info{};
    EXPECT_EQ(Libkernel<QueryFn>("rVjRvHJ0X6c")(addr, 0, &info, sizeof(info)), PROSPERO_OK);
    return info;
}
s32 Errno() {
    return *Libkernel<ErrorFn>("9BcDykPmo1I")();
}

} // namespace

TEST_F(PthreadTest, FlexibleMemoryFunctions) {
    const u64 free_before = memory->GetAvailableFlexibleSize();
    void* addr = nullptr;
    ASSERT_EQ(MapNamed(&addr, 64_KB, READ_WRITE, "game heap"), PROSPERO_OK);
    ASSERT_NE(addr, nullptr);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), free_before - 64_KB);
    static_cast<u8*>(addr)[64_KB - 1] = 1;
    auto info = Query(addr);
    EXPECT_EQ(info.start, reinterpret_cast<uintptr_t>(addr));
    EXPECT_EQ(info.end - info.start, 64_KB);
    EXPECT_TRUE(info.is_flexible);
    EXPECT_EQ(info.protection, READ_WRITE);
    EXPECT_STREQ(info.name, "game heap");

    // The page-aligned range round the bytes asked for.
    EXPECT_EQ(Libkernel<ProtectFn>("vSMAm3cxYTY")(static_cast<u8*>(addr) + 1, 1, READ),
              PROSPERO_OK);
    EXPECT_EQ(Query(addr).protection, READ);
    EXPECT_EQ(Query(static_cast<u8*>(addr) + 16_KB).protection, READ_WRITE);
    EXPECT_EQ(Libkernel<ProtectFn>("YQOfxL4QfeU")(addr, 16_KB, READ_WRITE), 0) << "posix";
    EXPECT_EQ(Query(addr).protection, READ_WRITE);

    EXPECT_EQ(Libkernel<LockFn>("3k6kx-zOOSQ")(addr, 64_KB), PROSPERO_OK);
    EXPECT_EQ(Libkernel<UnmapFn>("cQke9UuBQOk")(addr, 64_KB), PROSPERO_OK);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), free_before);

    // Without a name, and fixed where asked.
    void* fixed = addr;
    ASSERT_EQ(Map(&fixed, 32_KB, READ_WRITE, FIXED_ADDRESS), PROSPERO_OK);
    EXPECT_EQ(fixed, addr);
    EXPECT_STREQ(Query(fixed).name, "anon");
    EXPECT_EQ(Libkernel<UnmapFn>("UqDGjXA5yUM")(fixed, 32_KB), 0) << "posix";
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), free_before);
}

TEST_F(PthreadTest, FlexibleMemoryFunctionErrors) {
    const u64 free_before = memory->GetAvailableFlexibleSize();
    void* addr = nullptr;
    EXPECT_EQ(Map(&addr, 0, READ_WRITE, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Map(&addr, 16_KB + 1, READ_WRITE, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapNamed(&addr, 16_KB, READ_WRITE, nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(MapNamed(&addr, 16_KB, READ_WRITE, std::string(32, 'n').c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(MapNamed(&addr, 16_KB, READ_WRITE, std::string(31, 'n').c_str()), PROSPERO_OK)
        << "31 characters and the null";
    EXPECT_EQ(Libkernel<UnmapFn>("cQke9UuBQOk")(addr, 16_KB), PROSPERO_OK);
    addr = nullptr;
    EXPECT_EQ(Map(&addr, 16_KB, READ_WRITE, FIXED_ADDRESS), PROSPERO_KERNEL_ERROR_EINVAL)
        << "fixed at 0, which PS5 SDKs refuse";
    EXPECT_EQ(Map(&addr, 16_KB, READ_WRITE, 0x8000), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Map(&addr, 16_KB, READ_WRITE, 0x80000), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Map(&addr, 16_KB, READ_WRITE, 0x100), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Map(&addr, 16_KB, READ_WRITE | 8, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Map(&addr, 16_KB, READ_WRITE, 0x1000000), PROSPERO_KERNEL_ERROR_EINVAL)
        << "alignment bits";
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), free_before);

    // Execute is dropped.
    ASSERT_EQ(Map(&addr, 16_KB, READ | EXECUTE, 0), PROSPERO_OK);
    EXPECT_EQ(Query(addr).protection, READ);
    EXPECT_EQ(Libkernel<UnmapFn>("cQke9UuBQOk")(addr, 16_KB), PROSPERO_OK);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), free_before);

    EXPECT_EQ(Libkernel<UnmapFn>("cQke9UuBQOk")(addr, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    *Libkernel<ErrorFn>("9BcDykPmo1I")() = 0;
    EXPECT_EQ(Libkernel<UnmapFn>("UqDGjXA5yUM")(addr, 0), -1) << "posix";
    EXPECT_EQ(Errno(), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<LockFn>("3k6kx-zOOSQ")(nullptr, 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<LockFn>("3k6kx-zOOSQ")(reinterpret_cast<void*>(~u64{0}), 2),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "wraps round";
}

// --- Direct memory -----------------------------------------------------------------------

namespace {

using SizeFn = u64(PS5_SYSV_ABI*)();
using AllocateFn = s32(PS5_SYSV_ABI*)(s64, s64, u64, u64, s32, s64*);
using AllocateMainFn = s32(PS5_SYSV_ABI*)(u64, u64, s32, s64*);
using AvailableFn = s32(PS5_SYSV_ABI*)(s64, s64, u64, s64*, u64*);
using ReleaseFn = s32(PS5_SYSV_ABI*)(s64, u64);
using MapDirectFn = s32(PS5_SYSV_ABI*)(void**, u64, s32, s32, s64, u64);
using MapDirect2Fn = s32(PS5_SYSV_ABI*)(void**, u64, s32, s32, s32, s64, u64);
using MapNamedDirectFn = s32(PS5_SYSV_ABI*)(void**, u64, s32, s32, s64, u64, const char*);
using DirectQueryFn = s32(PS5_SYSV_ABI*)(s64, s32, ProsperoQueryInfo*, u64);

constexpr s32 GAME_TYPE = 12; // What Dreaming Sarah asks for.

u64 DirectSize() {
    return Libkernel<SizeFn>("pO96TwzOm5E")();
}
s32 Allocate(s64 start, s64 end, u64 len, u64 alignment, s32 type, s64* out) {
    return Libkernel<AllocateFn>("rTXw65xmLIA")(start, end, len, alignment, type, out);
}
s32 Available(s64 start, s64 end, u64 alignment, s64* out, u64* size) {
    return Libkernel<AvailableFn>("C0f7TJcbfac")(start, end, alignment, out, size);
}
s32 Release(s64 start, u64 len) {
    return Libkernel<ReleaseFn>("MBuItvba6z8")(start, len);
}
s32 CheckedRelease(s64 start, u64 len) {
    return Libkernel<ReleaseFn>("hwVSPCmp5tM")(start, len);
}
// SysV, as what it calls: MinGW's GCC fails on a Windows function passing on six parameters.
s32 PS5_SYSV_ABI MapDirect(void** addr, u64 len, s32 prot, s32 flags, s64 phys, u64 align) {
    return Libkernel<MapDirectFn>("L-Q3LEjIbgA")(addr, len, prot, flags, phys, align);
}
s32 PS5_SYSV_ABI MapDirect2(void** addr, u64 len, s32 type, s32 prot, s64 phys) {
    return Libkernel<MapDirect2Fn>("BQQniolj9tQ")(addr, len, type, prot, 0, phys, 0);
}
s32 PS5_SYSV_ABI MapDirect2Flags(void** addr, s32 flags, s64 phys, u64 align) {
    return Libkernel<MapDirect2Fn>("BQQniolj9tQ")(addr, 16_KB, 0, READ_WRITE, flags, phys, align);
}
s32 PS5_SYSV_ABI MapNamedDirect(void** addr, u64 len, s32 flags, s64 phys, const char* name) {
    return Libkernel<MapNamedDirectFn>("NcaWUxfMNIQ")(addr, len, READ_WRITE, flags, phys, 0, name);
}
s32 DirectQuery(s64 offset, s32 flags, ProsperoQueryInfo* info,
                u64 size = sizeof(ProsperoQueryInfo)) {
    return Libkernel<DirectQueryFn>("BHouLQzh0X0")(offset, flags, info, size);
}
s32 Unmap(void* addr, u64 len) {
    return Libkernel<UnmapFn>("cQke9UuBQOk")(addr, len);
}
u64 LargestFree() {
    s64 phys = -1;
    u64 size = 0;
    EXPECT_EQ(Available(0, static_cast<s64>(DirectSize()), 0, &phys, &size), PROSPERO_OK);
    return size;
}

} // namespace

TEST_F(PthreadTest, DirectMemoryFunctions) {
    const u64 total = DirectSize();
    ASSERT_EQ(total, memory->GetTotalDirectSize());
    ASSERT_GE(total, 1_MB);
    s64 phys = -1;
    u64 size = 0;
    ASSERT_EQ(Available(0, static_cast<s64>(total), 0, &phys, &size), PROSPERO_OK);
    EXPECT_EQ(phys, 0);
    EXPECT_EQ(size, total);

    // Two allocations, the second on 256 KB.
    s64 first = -1, second = -1;
    ASSERT_EQ(Allocate(0, static_cast<s64>(total), 64_KB, 0, GAME_TYPE, &first), PROSPERO_OK);
    EXPECT_EQ(first, 0);
    ASSERT_EQ(Allocate(0, static_cast<s64>(total), 32_KB, 256_KB, 0, &second), PROSPERO_OK);
    EXPECT_EQ(second, static_cast<s64>(256_KB));
    EXPECT_EQ(LargestFree(), total - 256_KB - 32_KB);
    ASSERT_EQ(Available(0, static_cast<s64>(128_KB), 0, &phys, &size), PROSPERO_OK)
        << "in a part of direct memory";
    EXPECT_EQ(phys, static_cast<s64>(64_KB));
    EXPECT_EQ(size, 64_KB);

    ProsperoQueryInfo info{};
    ASSERT_EQ(DirectQuery(16_KB, 0, &info), PROSPERO_OK);
    EXPECT_EQ(info.start, 0u);
    EXPECT_EQ(info.end, 64_KB);
    EXPECT_EQ(info.memoryType, GAME_TYPE);
    EXPECT_EQ(DirectQuery(64_KB, 0, &info), PROSPERO_KERNEL_ERROR_EACCES) << "free";
    ASSERT_EQ(DirectQuery(64_KB, 1, &info), PROSPERO_OK) << "the next allocation";
    EXPECT_EQ(info.start, 256_KB);
    EXPECT_EQ(info.end, 256_KB + 32_KB);
    EXPECT_EQ(info.memoryType, 0);
    ASSERT_EQ(DirectQuery(256_KB + 32_KB, 1, &info), PROSPERO_OK) << "past the last allocation";
    EXPECT_EQ(info.start, total);
    EXPECT_EQ(info.end, total);
    EXPECT_EQ(DirectQuery(static_cast<s64>(total), 1, &info), PROSPERO_KERNEL_ERROR_EACCES);

    // Mapped twice: the two views share the memory.
    void* view = nullptr;
    ASSERT_EQ(MapDirect(&view, 64_KB, READ_WRITE, 0, first, 0), PROSPERO_OK);
    ASSERT_NE(view, nullptr);
    void* alias = nullptr;
    ASSERT_EQ(MapDirect(&alias, 32_KB, READ_WRITE, 0, first + static_cast<s64>(32_KB), 0),
              PROSPERO_OK);
    ASSERT_NE(alias, nullptr);
    static_cast<u8*>(view)[32_KB + 5] = 0x5A;
    EXPECT_EQ(static_cast<u8*>(alias)[5], 0x5A);
    auto vinfo = Query(view);
    EXPECT_TRUE(vinfo.is_direct);
    EXPECT_EQ(vinfo.offset, 0u);
    EXPECT_EQ(vinfo.memory_type, GAME_TYPE);
    EXPECT_EQ(vinfo.end - vinfo.start, 64_KB);
    EXPECT_STREQ(vinfo.name, "anon");
    EXPECT_EQ(Query(alias).offset, 32_KB);

    // Named, fixed where the alias was, on the second allocation.
    ASSERT_EQ(Unmap(alias, 32_KB), PROSPERO_OK);
    void* fixed = alias;
    ASSERT_EQ(MapNamedDirect(&fixed, 32_KB, FIXED_ADDRESS, second, "dmem"), PROSPERO_OK);
    EXPECT_EQ(fixed, alias);
    EXPECT_STREQ(Query(fixed).name, "dmem");
    EXPECT_EQ(Query(fixed).offset, 256_KB);
    ASSERT_EQ(Unmap(fixed, 32_KB), PROSPERO_OK);

    // With a memory type of its own.
    void* typed = nullptr;
    ASSERT_EQ(MapDirect2(&typed, 32_KB, 3, READ_WRITE, second), PROSPERO_OK);
    EXPECT_EQ(Query(typed).memory_type, 3);
    ASSERT_EQ(DirectQuery(second, 0, &info), PROSPERO_OK);
    EXPECT_EQ(info.memoryType, 3);

    // Releasing unmaps.
    EXPECT_EQ(Release(first, 64_KB), PROSPERO_OK);
    ProsperoVirtualQueryInfo gone{};
    EXPECT_EQ(Libkernel<QueryFn>("rVjRvHJ0X6c")(view, 0, &gone, sizeof(gone)),
              PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(CheckedRelease(second, 32_KB), PROSPERO_OK);
    EXPECT_EQ(Libkernel<QueryFn>("rVjRvHJ0X6c")(typed, 0, &gone, sizeof(gone)),
              PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(CheckedRelease(second, 32_KB), PROSPERO_KERNEL_ERROR_ENOENT) << "not allocated";
    EXPECT_EQ(Release(second, 32_KB), PROSPERO_OK) << "skips what isn't allocated";
    EXPECT_EQ(LargestFree(), total);

    // From all of direct memory.
    s64 main = -1;
    ASSERT_EQ(Libkernel<AllocateMainFn>("B+vc2AO2Zrc")(16_KB, 0, 0, &main), PROSPERO_OK);
    EXPECT_EQ(main, 0);
    EXPECT_EQ(CheckedRelease(main, 16_KB), PROSPERO_OK);
    EXPECT_EQ(LargestFree(), total);
}

TEST_F(PthreadTest, DirectMemoryFunctionErrors) {
    const s64 total = static_cast<s64>(DirectSize());
    s64 phys = -1;
    EXPECT_EQ(Allocate(-1, total, 16_KB, 0, 0, &phys), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Allocate(64_KB, 64_KB, 16_KB, 0, 0, &phys), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Allocate(0, total, 0, 0, 0, &phys), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Allocate(0, total, 16_KB + 1, 0, 0, &phys), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Allocate(0, total, 16_KB, 4_KB, 0, &phys), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Allocate(0, total, 16_KB, 0, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Allocate(0, 16_KB, 32_KB, 0, 0, &phys), PROSPERO_KERNEL_ERROR_EAGAIN) << "too small";
    EXPECT_EQ(Allocate(0, total, static_cast<u64>(total) + 16_KB, 0, 0, &phys),
              PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(phys, -1);

    u64 size = 1;
    EXPECT_EQ(Available(0, total, 0, nullptr, &size), PROSPERO_OK) << "only the outputs given";
    EXPECT_EQ(size, static_cast<u64>(total));
    EXPECT_EQ(Available(0, total, 0, nullptr, nullptr), PROSPERO_OK);
    size = 1;
    EXPECT_EQ(Available(-1, total, 0, &phys, &size), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(phys, -1) << "not written";
    EXPECT_EQ(size, 1u);
    EXPECT_EQ(Available(0, -1, 0, &phys, &size), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Available(64_KB, 64_KB, 0, &phys, &size), PROSPERO_KERNEL_ERROR_ENOMEM) << "empty";
    EXPECT_EQ(Available(128_KB, 64_KB, 0, &phys, &size), PROSPERO_KERNEL_ERROR_ENOMEM);

    EXPECT_EQ(Release(-static_cast<s64>(16_KB), 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Release(4_KB, 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CheckedRelease(0, 4_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CheckedRelease(0, 0), PROSPERO_OK) << "nothing to release";

    ASSERT_EQ(Allocate(0, total, 64_KB, 0, 0, &phys), PROSPERO_OK);
    void* addr = nullptr;
    EXPECT_EQ(MapDirect(nullptr, 16_KB, READ_WRITE, 0, phys, 0), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(MapDirect(&addr, 0, READ_WRITE, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0, phys + 4_KB, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0, -static_cast<s64>(16_KB), 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0, phys, 12_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0, phys, 48_KB), PROSPERO_KERNEL_ERROR_EINVAL)
        << "not a power of two";
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0, phys, 2_GB), PROSPERO_KERNEL_ERROR_EINVAL);
    // Without a game, SDK 0: libkernel's own checks, where execute is EINVAL.
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ | EXECUTE, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE | 8, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0x100, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0x1000000, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL)
        << "alignment bits";
    void* hint = reinterpret_cast<void*>(4_KB);
    EXPECT_EQ(MapDirect(&hint, 16_KB, READ_WRITE, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL)
        << "an unaligned address, not fixed";
    // The kernel's checks for MapDirectMemory2.
    EXPECT_EQ(MapDirect2(&addr, 16_KB, 0, READ | EXECUTE, phys), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(MapDirect2Flags(&addr, 0x1000000, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect2Flags(&addr, 0, phys, 48_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect2Flags(&addr, 0, phys, 2_GB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, 0, phys + static_cast<s64>(64_KB), 0),
              PROSPERO_KERNEL_ERROR_ENOMEM)
        << "not allocated";
    EXPECT_EQ(MapDirect(&addr, 128_KB, READ_WRITE, 0, phys, 0), PROSPERO_KERNEL_ERROR_ENOMEM)
        << "partly allocated";
    EXPECT_EQ(MapDirect(&addr, 32_KB, READ_WRITE, 0, total - static_cast<s64>(16_KB), 0),
              PROSPERO_KERNEL_ERROR_ENOMEM)
        << "past direct memory";
    EXPECT_EQ(
        MapDirect(&addr, ~u64{0} - 16_KB + 1, READ_WRITE, 0, phys + static_cast<s64>(32_KB), 0),
        PROSPERO_KERNEL_ERROR_ENOMEM)
        << "wraps round";
    EXPECT_EQ(MapDirect(&addr, 16_KB, READ_WRITE, FIXED_ADDRESS, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "fixed at 0";
    EXPECT_EQ(MapNamedDirect(&addr, 16_KB, 0, phys, nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(MapNamedDirect(&addr, 16_KB, 0, phys, std::string(32, 'n').c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(addr, nullptr);

    // A fixed address must be aligned, and in the guest's address space.
    void* free_addr = nullptr;
    ASSERT_EQ(MapDirect(&free_addr, 64_KB, READ_WRITE, 0, phys, 0), PROSPERO_OK);
    ASSERT_EQ(Unmap(free_addr, 64_KB), PROSPERO_OK);
    void* compat = nullptr;
    ASSERT_EQ(MapDirect(&compat, 16_KB, READ_WRITE, 0x400, phys, 0), PROSPERO_OK) << "DmemCompat";
    ASSERT_EQ(Unmap(compat, 16_KB), PROSPERO_OK);
    void* fixed = static_cast<u8*>(free_addr) + 4_KB;
    EXPECT_EQ(MapDirect(&fixed, 16_KB, READ_WRITE, FIXED_ADDRESS, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = static_cast<u8*>(free_addr) + 16_KB;
    EXPECT_EQ(MapDirect(&fixed, 16_KB, READ_WRITE, FIXED_ADDRESS, phys, 32_KB),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "not on the alignment";
    fixed = reinterpret_cast<void*>(~u64{0} - 64_KB + 1);
    EXPECT_EQ(MapDirect(&fixed, 32_KB, READ_WRITE, FIXED_ADDRESS, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = reinterpret_cast<void*>(~u64{0} - 16_KB + 1);
    EXPECT_EQ(MapDirect(&fixed, 32_KB, READ_WRITE, FIXED_ADDRESS, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "wraps round";
    fixed = reinterpret_cast<void*>(~u64{0} - 64_KB + 1);
    EXPECT_EQ(Map(&fixed, 32_KB, READ_WRITE, FIXED_ADDRESS), PROSPERO_KERNEL_ERROR_EINVAL)
        << "flexible memory too";
    fixed = free_addr;
    EXPECT_EQ(Map(&fixed, ~u64{0} - 16_KB + 1, READ_WRITE, FIXED_ADDRESS),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "wraps round";
    ProsperoVirtualQueryInfo vinfo{};
    EXPECT_EQ(Libkernel<QueryFn>("rVjRvHJ0X6c")(free_addr, 0, &vinfo, sizeof(vinfo)),
              PROSPERO_KERNEL_ERROR_EACCES)
        << "nothing mapped";

    ProsperoQueryInfo info{};
    EXPECT_EQ(DirectQuery(-1, 0, &info), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(DirectQuery(phys, 2, &info), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(DirectQuery(phys, 0, &info, sizeof(info) - 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(DirectQuery(phys, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);

    EXPECT_EQ(CheckedRelease(phys, 64_KB), PROSPERO_OK);
}

namespace {

using KeyCreateFn = s32(PS5_SYSV_ABI*)(PthreadKeyT*, PthreadKeyDestructor);
using KeyDeleteFn = s32(PS5_SYSV_ABI*)(PthreadKeyT);
using GetSpecificFn = void*(PS5_SYSV_ABI*)(PthreadKeyT);
using SetSpecificFn = s32(PS5_SYSV_ABI*)(PthreadKeyT, const void*);

KeyCreateFn KeyCreate() {
    return Libkernel<KeyCreateFn>("geDaqgH9lTg");
}
KeyDeleteFn KeyDelete() {
    return Libkernel<KeyDeleteFn>("PrdHuuDekhY");
}
GetSpecificFn GetSpecific() {
    return Libkernel<GetSpecificFn>("eoht7mQOCmo");
}
SetSpecificFn SetSpecific() {
    return Libkernel<SetSpecificFn>("+BzXYkqYeLE");
}

struct Keys {
    PthreadKeyT key = 0;
    std::vector<void*> destroyed;
    // How many more times the destructor sets the value again.
    int resets = 0;
};
Keys* g_keys = nullptr;

void PS5_SYSV_ABI RecordDestroyed(void* value) {
    g_keys->destroyed.push_back(value);
    if (g_keys->resets > 0) {
        g_keys->resets--;
        EXPECT_EQ(SetSpecific()(g_keys->key, value), PROSPERO_OK);
    }
}

void* PS5_SYSV_ABI SetsItsOwnValue(void* value) {
    EXPECT_EQ(GetSpecific()(g_keys->key), nullptr) << "a new thread has no value";
    EXPECT_EQ(SetSpecific()(g_keys->key, value), PROSPERO_OK);
    EXPECT_EQ(GetSpecific()(g_keys->key), value);
    return nullptr;
}

void* PS5_SYSV_ABI KeysPerThread(void*) {
    int mine = 0, theirs = 0;
    EXPECT_EQ(GetSpecific()(g_keys->key), nullptr);
    EXPECT_EQ(SetSpecific()(g_keys->key, &mine), PROSPERO_OK);
    PthreadT child = nullptr;
    EXPECT_EQ(Create()(&child, nullptr, SetsItsOwnValue, &theirs, "child"), PROSPERO_OK);
    EXPECT_EQ(Join()(child, nullptr), PROSPERO_OK);
    EXPECT_EQ(g_keys->destroyed, std::vector<void*>{&theirs}) << "the child's, at its exit";
    EXPECT_EQ(GetSpecific()(g_keys->key), &mine);
    EXPECT_EQ(SetSpecific()(g_keys->key, nullptr), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI SetsAValue(void* value) {
    EXPECT_EQ(SetSpecific()(g_keys->key, value), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI KeyErrors(void*) {
    EXPECT_EQ(KeyDelete()(256), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(SetSpecific()(256, g_keys), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(GetSpecific()(256), nullptr);

    int value = 0;
    EXPECT_EQ(KeyCreate()(&g_keys->key, RecordDestroyed), PROSPERO_OK);
    const PthreadKeyT key = g_keys->key;
    EXPECT_EQ(SetSpecific()(key, &value), PROSPERO_OK);
    EXPECT_EQ(KeyDelete()(key), PROSPERO_OK);
    EXPECT_EQ(GetSpecific()(key), nullptr) << "a deleted key";
    EXPECT_EQ(SetSpecific()(key, &value), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(KeyDelete()(key), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<KeyDeleteFn>("6BpEZuDT7YI")(key), POSIX_EINVAL);
    EXPECT_EQ(Libkernel<KeyDeleteFn>("6BpEZuDT7YI", "libScePosix")(key), POSIX_EINVAL);

    PthreadKeyT again = 0;
    EXPECT_EQ(KeyCreate()(&again, nullptr), PROSPERO_OK);
    EXPECT_EQ(again, key) << "the first free key";
    EXPECT_EQ(GetSpecific()(again), nullptr) << "the value was the deleted key's";
    EXPECT_EQ(KeyDelete()(again), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI FillsTheKeyTable(void*) {
    std::vector<PthreadKeyT> keys;
    PthreadKeyT key = 0;
    while (keys.size() <= 256 && KeyCreate()(&key, nullptr) == PROSPERO_OK) {
        keys.push_back(key);
    }
    EXPECT_EQ(keys.size(), 256u);
    EXPECT_EQ(KeyCreate()(&key, nullptr), PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(Libkernel<KeyCreateFn>("mqULNdimTn0", "libScePosix")(&key, nullptr), POSIX_EAGAIN);
    EXPECT_EQ(keys.front(), 0u);
    EXPECT_EQ(keys.back(), 255u);
    for (const PthreadKeyT k : keys) {
        EXPECT_EQ(KeyDelete()(k), PROSPERO_OK);
    }
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, KeysHoldEachThreadsValue) {
    Keys keys;
    g_keys = &keys;
    ASSERT_EQ(KeyCreate()(&keys.key, RecordDestroyed), PROSPERO_OK);
    RunMain(KeysPerThread);
    EXPECT_EQ(keys.destroyed.size(), 1u) << "none for a value set back to null";
    EXPECT_EQ(KeyDelete()(keys.key), PROSPERO_OK);
    g_keys = nullptr;
}

TEST_F(PthreadTest, ExitRunsKeyDestructorsFourRounds) {
    Keys keys;
    g_keys = &keys;
    keys.resets = 10;
    int value = 0;
    ASSERT_EQ(KeyCreate()(&keys.key, RecordDestroyed), PROSPERO_OK);
    RunMain(SetsAValue, &value);
    EXPECT_EQ(keys.destroyed, (std::vector<void*>(4, &value)));
    EXPECT_EQ(KeyDelete()(keys.key), PROSPERO_OK);
    g_keys = nullptr;
}

TEST_F(PthreadTest, KeyErrorsAndDeletedKeys) {
    Keys keys;
    g_keys = &keys;
    RunMain(KeyErrors);
    EXPECT_TRUE(keys.destroyed.empty()) << "a deleted key's value has no destructor";
    g_keys = nullptr;
}

TEST_F(PthreadTest, AtMost256Keys) {
    RunMain(FillsTheKeyTable);
}

// --- Kernel event flags ------------------------------------------------------------

namespace {

using CreateEventFlagFn = s32(PS5_SYSV_ABI*)(u64*, const char*, u32, u64, const void*);
using WaitEventFlagFn = s32(PS5_SYSV_ABI*)(u64, u64, u32, u64*, u32*);
using PollEventFlagFn = s32(PS5_SYSV_ABI*)(u64, u64, u32, u64*);
using EventFlagBitsFn = s32(PS5_SYSV_ABI*)(u64, u64);
using CancelEventFlagFn = s32(PS5_SYSV_ABI*)(u64, u64, s32*);
using DeleteEventFlagFn = s32(PS5_SYSV_ABI*)(u64);

constexpr u32 EVF_FIFO = 0x01, EVF_PRIO = 0x02, EVF_SINGLE = 0x10, EVF_MULTI = 0x20;
constexpr u32 EVF_AND = 0x01, EVF_OR = 0x02, EVF_CLEAR_ALL = 0x10, EVF_CLEAR_PAT = 0x20;

CreateEventFlagFn CreateEventFlag() {
    return Libkernel<CreateEventFlagFn>("BpFoboUJoZU");
}
WaitEventFlagFn WaitEventFlag() {
    return Libkernel<WaitEventFlagFn>("JTvBflhYazQ");
}
PollEventFlagFn PollEventFlag() {
    return Libkernel<PollEventFlagFn>("9lvj5DjHZiA");
}
EventFlagBitsFn SetEventFlag() {
    return Libkernel<EventFlagBitsFn>("IOnSvHzqu6A");
}
EventFlagBitsFn ClearEventFlag() {
    return Libkernel<EventFlagBitsFn>("7uhBFWRAS60");
}
CancelEventFlagFn CancelEventFlag() {
    return Libkernel<CancelEventFlagFn>("PZku4ZrXJqg");
}
DeleteEventFlagFn DeleteEventFlag() {
    return Libkernel<DeleteEventFlagFn>("8mql9OcQnd4");
}

void* PS5_SYSV_ABI EventFlagBits(void*) {
    u64 flag = 0;
    // Creation errors.
    const u64 option = 0;
    EXPECT_EQ(CreateEventFlag()(&flag, "f", 0, 0, &option), PROSPERO_KERNEL_ERROR_EINVAL)
        << "an option parameter";
    for (const u32 attr : {EVF_FIFO | EVF_PRIO, EVF_SINGLE | EVF_MULTI, 0x4u, 0x100u}) {
        EXPECT_EQ(CreateEventFlag()(&flag, "f", attr, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL)
            << attr;
    }
    EXPECT_EQ(CreateEventFlag()(&flag, nullptr, 0, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateEventFlag()(nullptr, "f", 0, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateEventFlag()(&flag, std::string(32, 'n').c_str(), 0, 0, nullptr),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(CreateEventFlag()(&flag, std::string(31, 'n').c_str(), 0, 0, nullptr), PROSPERO_OK);
    EXPECT_EQ(DeleteEventFlag()(flag), PROSPERO_OK);

    EXPECT_EQ(CreateEventFlag()(&flag, "bits", EVF_PRIO | EVF_MULTI, 0b1010, nullptr), PROSPERO_OK);
    EXPECT_NE(flag, 0u);

    // AND needs every bit, OR any of them, and either gives the bits as they were.
    u64 result = 0;
    EXPECT_EQ(PollEventFlag()(flag, 0b1010, EVF_AND, &result), PROSPERO_OK);
    EXPECT_EQ(result, 0b1010u);
    result = 0;
    EXPECT_EQ(PollEventFlag()(flag, 0b1110, EVF_AND, &result), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(result, 0b1010u);
    EXPECT_EQ(PollEventFlag()(flag, 0b0110, EVF_OR, nullptr), PROSPERO_OK);

    // Clearing what was waited for, or everything.
    EXPECT_EQ(PollEventFlag()(flag, 0b0010, EVF_OR | EVF_CLEAR_PAT, &result), PROSPERO_OK);
    EXPECT_EQ(result, 0b1010u);
    EXPECT_EQ(PollEventFlag()(flag, 0b0010, EVF_OR, &result), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(result, 0b1000u);

    // Set adds bits, and Clear keeps only those in its pattern.
    EXPECT_EQ(SetEventFlag()(flag, 0b0101), PROSPERO_OK);
    EXPECT_EQ(ClearEventFlag()(flag, 0b0111), PROSPERO_OK);
    EXPECT_EQ(PollEventFlag()(flag, ~u64{0}, EVF_OR | EVF_CLEAR_ALL, &result), PROSPERO_OK);
    EXPECT_EQ(result, 0b0101u);
    EXPECT_EQ(PollEventFlag()(flag, ~u64{0}, EVF_OR, &result), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(result, 0u);

    // Timeouts: none left after one runs out.
    u32 timeout = 0;
    EXPECT_EQ(WaitEventFlag()(flag, 1, EVF_OR, nullptr, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    timeout = 10'000;
    EXPECT_EQ(WaitEventFlag()(flag, 1, EVF_OR, &result, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(timeout, 0u);

    // Bad patterns and wait modes.
    EXPECT_EQ(PollEventFlag()(flag, 0, EVF_OR, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    for (const u32 mode :
         {0u, EVF_AND | EVF_OR, EVF_OR | EVF_CLEAR_ALL | EVF_CLEAR_PAT, 0x40u, EVF_OR | 0x100u}) {
        EXPECT_EQ(PollEventFlag()(flag, 1, mode, nullptr), PROSPERO_KERNEL_ERROR_EINVAL) << mode;
        EXPECT_EQ(WaitEventFlag()(flag, 1, mode, nullptr, nullptr), PROSPERO_KERNEL_ERROR_EINVAL)
            << mode;
    }

    // Only a handle's low 32 bits count.
    EXPECT_EQ(SetEventFlag()(flag | (u64{1} << 32), 1), PROSPERO_OK);
    EXPECT_EQ(PollEventFlag()(flag, 1, EVF_OR, nullptr), PROSPERO_OK);

    // A deleted flag's handle goes, and is used again.
    EXPECT_EQ(DeleteEventFlag()(flag), PROSPERO_OK);
    for (const u64 bad : {flag, u64{0}, u64{999}}) {
        EXPECT_EQ(WaitEventFlag()(bad, 1, EVF_OR, nullptr, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(PollEventFlag()(bad, 1, EVF_OR, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(SetEventFlag()(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(ClearEventFlag()(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(CancelEventFlag()(bad, 1, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(DeleteEventFlag()(bad), PROSPERO_KERNEL_ERROR_ESRCH);
    }
    u64 again = 0;
    EXPECT_EQ(CreateEventFlag()(&again, "again", 0, 0, nullptr), PROSPERO_OK);
    EXPECT_EQ(again, flag) << "the handle is used again";
    EXPECT_EQ(DeleteEventFlag()(again), PROSPERO_OK);
    return nullptr;
}

// What the waiting threads share.
struct FlagWaiters {
    u64 flag = 0;
    std::atomic<int> started = 0;
    std::vector<s32> results = std::vector<s32>(4, 1);
    std::vector<u64> patterns = std::vector<u64>(4, 0);
    std::vector<int> order;
    std::mutex order_mutex;
};
FlagWaiters* g_flag = nullptr;

// Waits for its own bit, clearing it, or with number 3, for both bits 0 and 1.
void* PS5_SYSV_ABI FlagWaiter(void* arg) {
    const auto index = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    g_flag->started++;
    u64 pattern = 0;
    const s32 result = index == 3 ? WaitEventFlag()(g_flag->flag, 0b11, EVF_AND, &pattern, nullptr)
                                  : WaitEventFlag()(g_flag->flag, u64{1} << index,
                                                    EVF_OR | EVF_CLEAR_PAT, &pattern, nullptr);
    g_flag->results[index] = result;
    g_flag->patterns[index] = pattern;
    std::scoped_lock lock{g_flag->order_mutex};
    g_flag->order.push_back(index);
    return nullptr;
}

std::vector<PthreadT> StartFlagWaiters(std::initializer_list<int> indexes) {
    std::vector<PthreadT> threads;
    for (const int index : indexes) {
        const int before = g_flag->started;
        PthreadT thread = nullptr;
        EXPECT_EQ(Create()(&thread, nullptr, FlagWaiter, reinterpret_cast<void*>(intptr_t{index}),
                           nullptr),
                  PROSPERO_OK);
        threads.push_back(thread);
        while (g_flag->started == before) {
            std::this_thread::yield();
        }
        // Into its wait.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return threads;
}

// Sets bit 2 after 50 ms.
void* PS5_SYSV_ABI SetsTheFlagLater(void* flag) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    SetEventFlag()(reinterpret_cast<uintptr_t>(flag), 0b100);
    return nullptr;
}

void* PS5_SYSV_ABI EventFlagWaiters(void*) {
    auto& w = *g_flag;
    EXPECT_EQ(CreateEventFlag()(&w.flag, "multi", EVF_FIFO | EVF_MULTI, 0, nullptr), PROSPERO_OK);

    // Setting a bit wakes only who waits for it.
    auto threads = StartFlagWaiters({0, 1});
    EXPECT_EQ(SetEventFlag()(w.flag, 0b10), PROSPERO_OK);
    EXPECT_EQ(Join()(threads[1], nullptr), PROSPERO_OK);
    EXPECT_EQ(SetEventFlag()(w.flag, 0b01), PROSPERO_OK);
    EXPECT_EQ(Join()(threads[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(w.order, (std::vector<int>{1, 0}));
    EXPECT_EQ(w.results[0], PROSPERO_OK);
    EXPECT_EQ(w.results[1], PROSPERO_OK);
    EXPECT_EQ(w.patterns[1], 0b10u);
    EXPECT_EQ(w.patterns[0], 0b01u) << "bit 1 was cleared by its waiter";
    EXPECT_EQ(PollEventFlag()(w.flag, 0b11, EVF_OR, nullptr), PROSPERO_KERNEL_ERROR_EBUSY);

    // A wait with time left gets the rest back.
    PthreadT setter = nullptr;
    EXPECT_EQ(Create()(&setter, nullptr, SetsTheFlagLater,
                       reinterpret_cast<void*>(static_cast<uintptr_t>(w.flag)), nullptr),
              PROSPERO_OK);
    u32 timeout = 5'000'000;
    EXPECT_EQ(WaitEventFlag()(w.flag, 0b100, EVF_OR | EVF_CLEAR_ALL, nullptr, &timeout),
              PROSPERO_OK);
    EXPECT_GT(timeout, 0u);
    EXPECT_LT(timeout, 5'000'000u - 40'000);
    EXPECT_EQ(Join()(setter, nullptr), PROSPERO_OK);
    EXPECT_EQ(DeleteEventFlag()(w.flag), PROSPERO_OK);

    // A single-waiter flag turns a second waiter away.
    EXPECT_EQ(CreateEventFlag()(&w.flag, "single", EVF_SINGLE, 0, nullptr), PROSPERO_OK);
    threads = StartFlagWaiters({2});
    EXPECT_EQ(WaitEventFlag()(w.flag, 1, EVF_OR, nullptr, nullptr), PROSPERO_KERNEL_ERROR_EPERM);
    EXPECT_EQ(PollEventFlag()(w.flag, 1, EVF_OR, nullptr), PROSPERO_KERNEL_ERROR_EPERM);

    // Cancelling wakes the waiter with the bits it sets.
    s32 waiting = -1;
    EXPECT_EQ(CancelEventFlag()(w.flag, 0b1000, &waiting), PROSPERO_OK);
    EXPECT_EQ(waiting, 1);
    EXPECT_EQ(Join()(threads[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(w.results[2], PROSPERO_KERNEL_ERROR_ECANCELED);
    EXPECT_EQ(w.patterns[2], 0b1000u);
    EXPECT_EQ(PollEventFlag()(w.flag, 0b1000, EVF_AND, nullptr), PROSPERO_OK) << "the bits set";

    // Deleting wakes the waiter too.
    threads = StartFlagWaiters({3});
    EXPECT_EQ(DeleteEventFlag()(w.flag), PROSPERO_OK);
    EXPECT_EQ(Join()(threads[0], nullptr), PROSPERO_OK);
    EXPECT_EQ(w.results[3], PROSPERO_KERNEL_ERROR_EACCES);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, EventFlagBits) {
    RunMain(EventFlagBits);
}

TEST_F(PthreadTest, EventFlagWaiters) {
    FlagWaiters waiters;
    g_flag = &waiters;
    RunMain(EventFlagWaiters);
    g_flag = nullptr;
}
