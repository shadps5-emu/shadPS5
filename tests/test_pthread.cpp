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
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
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
    EXPECT_EQ(Rename()(self, "Renamed"), PROSPERO_OK);
    std::memset(name, 0, sizeof(name));
    GetName()(self, name);
    EXPECT_STREQ(name, "Renamed");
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
