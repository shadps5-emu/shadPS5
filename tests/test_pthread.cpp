// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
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
#include "core/debug_state.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/host_call.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/sleepq.h"
#include "core/libraries/kernel/threads/tcb.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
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
		// 0x0E: mov rax, fs:[0x38]; ret
		0x64, 0x48, 0x8B, 0x04, 0x25, 0x38, 0x00, 0x00, 0x00, 0xC3,
		// 0x18: inc qword [rdi+8]; cmp byte [rdi], 0; je 0x18; ret
		0x48, 0xFF, 0x47, 0x08, 0x80, 0x3F, 0x00, 0x74, 0xF7, 0xC3,
	};
// clang-format on
constexpr u64 READ_TCB = 0x00, RETURN_ARG = 0x0A, READ_EXTENSION = 0x0E, COUNT_UNTIL_STOPPED = 0x18;
constexpr u64 TLS_SIZE = 0x30;

// What a test's guest threads share.
struct Shared {
    VAddr code = 0;
    u64 names = 0; // bytes of GuestName's copies
    std::atomic<int> count = 0;
    std::atomic<int> ended = 0;
    std::vector<PthreadT> threads;
    std::vector<VAddr> stacks;
};
Shared* g_shared = nullptr;

// A copy of name in the game's own memory, where a game's names are: the second half of its
// data, past the TLS image.
const char* GuestName(const char* name) {
    constexpr u64 Names = 0xC100, NamesEnd = 0xC200;
    const u64 size = std::strlen(name) + 1;
    EXPECT_LE(Names + g_shared->names + size, NamesEnd);
    char* copy = reinterpret_cast<char*>(g_shared->code + Names + g_shared->names);
    std::memcpy(copy, name, size);
    g_shared->names += size;
    return copy;
}

// The libkernel function with this NID, as the HLE libkernel exports it to the game.
template <typename F>
F Libkernel(const char* nid, const char* library = "libkernel") {
    const auto* module = CurProc().hle_modules.FindModule("libkernel");
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            if (lib.name != library) {
                continue;
            }
            for (const auto& entry : lib.exports) {
                if (std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in " << library;
    return nullptr;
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

// A game with TLS in /app0, loaded with execve and linked as its start links it; every test gives
// back its memory.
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
        TestElf::Ps5Module eboot;
        eboot.code = CODE;
        eboot.tls_size = TLS_SIZE;
        eboot.data.assign(0x200, 0);
        eboot.data[0] = 0x5A; // the TLS image's first byte
        const auto bytes = eboot.Build();
        std::ofstream(game / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(game, "/app0", true);
        Libraries::InitHLELibs(CurProc().hle_modules);
        const std::vector<std::string> args{"/app0/eboot.bin"};
        ASSERT_EQ(KernExecve(CurProc(), "/app0/eboot.bin", args, {}, image), KernelError::Ok);
        ASSERT_EQ(SysDynlibProcessNeededAndRelocate(CurProc()), KernelError::Ok);
        shared.code = CurProc().p_dynlib.libprogram->relocbase;
        g_shared = &shared;
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        ResetSemaphores();
        ResetSyncOnAddress();
        ResetEventFlags();
        ThrState::Instance()->Reset();
        CurProc().p_dynlib.AbortExec();
        if (image.stack.stack_size != 0) {
            memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
        }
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
    ExecveImage image{};
};

} // namespace

TEST_F(PthreadTest, MainThreadRunsGuestCode) {
    const u64 flexible = memory->GetAvailableFlexibleSize();
    auto* tcb = static_cast<Tcb*>(RunMain(Guest(READ_TCB)));
    ASSERT_NE(tcb, nullptr);
    EXPECT_EQ(tcb->tcb_self, tcb);
    // The eboot's static TLS is just before the TCB, as in shadPS4.
    const auto static_tls = CurProc().p_dynlib.tls_static_size;
    ASSERT_GE(static_tls, TLS_SIZE);
    EXPECT_EQ(*(reinterpret_cast<u8*>(tcb) - static_tls), 0x5A) << "the eboot's TLS image";
    EXPECT_EQ(tcb->tcb_dtv[2].pointer, reinterpret_cast<u8*>(tcb) - static_tls);
    // A thread that isn't the primary one has its TLS from the heap, not flexible memory: only
    // its stack is, until the thread is collected.
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), flexible - ThrStackDefault);
}

namespace {

void* PS5_SYSV_ABI ReadsItsExtension(void*) {
    auto* extension =
        reinterpret_cast<TcbExtension*(PS5_SYSV_ABI*)()>(g_shared->code + READ_EXTENSION)();
    EXPECT_NE(extension, nullptr);
    EXPECT_EQ(extension, GetTcbBase()->tcb_extension);
    EXPECT_EQ(extension->current_fiber, nullptr);
    extension->current_fiber = extension;
    return extension;
}

} // namespace

// libSceFiber finds the running fiber through fs:[0x38].
TEST_F(PthreadTest, TcbExtension) {
    EXPECT_NE(RunMain(ReadsItsExtension), nullptr);
    EXPECT_NE(RunMain(ReadsItsExtension), nullptr) << "zeroed for the next thread";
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
        EXPECT_EQ(create(&threads[i], nullptr, ChildRecordsTcb, &tcbs[i], GuestName("child")),
                  PROSPERO_OK);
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

void* PS5_SYSV_ABI ReturnsItsStack(void*) {
    return g_curthread->attr.stackaddr_attr;
}

} // namespace

// The threads' stacks move with the main thread's, which randomization moves.
TEST_F(PthreadTest, StacksFollowTheMainStack) {
    auto& aslr = memory->GetVmMap().GetAslr();
    const auto usual = reinterpret_cast<VAddr>(RunMain(ReturnsItsStack));
    ThrState::Instance()->Reset();
    // Far enough up for the thread not to meet the main stack, which is where it was.
    u64 moved = 0;
    for (u32 seed = 1; moved < 10_MB; seed++) {
        aslr.SetUp(true, seed);
        moved = aslr.StackTop() - Core::DEFAULT_USER_STACK_TOP;
    }
    EXPECT_EQ(reinterpret_cast<VAddr>(RunMain(ReturnsItsStack)), usual + moved);
    aslr.SetUp(false, 0);
}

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
    // Another game starts from nothing: its first thread is the first one again.
    auto* tcb = static_cast<Tcb*>(RunMain(Guest(READ_TCB)));
    ASSERT_NE(tcb, nullptr);
    EXPECT_EQ(tcb->tcb_self, tcb);
    EXPECT_EQ(ThrState::Instance()->total_threads, 1);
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
        Libraries::InitHLELibs(CurProc().hle_modules);
    }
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
    // Its own CPU set, which the thread's CPUs replace.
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
    EXPECT_EQ(children[0].stacksize, 256_KB) << "shadPS4's room for HLE code is below it";
    EXPECT_TRUE(in(children[0])) << "the reported stack is the one it runs on";
    EXPECT_EQ(children[0].mask, 0x5u) << "the affinity it was made with";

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
    return Libkernel<F>(nid, "libScePosix");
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
        EXPECT_EQ(Create()(&thread, nullptr, Counts, nullptr, GuestName("counter")), PROSPERO_OK);
    }
    for (auto& thread : threads) {
        EXPECT_EQ(Join()(thread, nullptr), PROSPERO_OK);
    }
    EXPECT_EQ(g_counting->counter, 4u * Counting::ROUNDS) << "no update lost";
    EXPECT_FALSE(g_counting->overlapped) << "one thread at a time";

    // Held by another thread.
    PthreadT holder = nullptr;
    EXPECT_EQ(Create()(&holder, nullptr, Holds, nullptr, GuestName("holder")), PROSPERO_OK);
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
    EXPECT_EQ(Create()(&holder, nullptr, Holds, nullptr, GuestName("holder")), PROSPERO_OK);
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
                           reinterpret_cast<void*>(static_cast<intptr_t>(i)), GuestName("waiter")),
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
    EXPECT_EQ(Create()(&later, nullptr, SignalsLater, &c, GuestName("signaller")), PROSPERO_OK);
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
        EXPECT_EQ(Create()(&thread, nullptr, RecordsItsSleepQueue, nullptr, GuestName("short")),
                  PROSPERO_OK);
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

// --- Thread-specific data ---------------------------------------------------------------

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
    EXPECT_EQ(Create()(&child, nullptr, SetsItsOwnValue, &theirs, GuestName("child")), PROSPERO_OK);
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

// --- Read-write locks ----------------------------------------------------------------------

namespace {

using RwlockInitFn = s32(PS5_SYSV_ABI*)(PthreadRwlockT*, const PthreadRwlockAttrT*);
using RwlockFn = s32(PS5_SYSV_ABI*)(PthreadRwlockT*);
using RwlockAttrFn = s32(PS5_SYSV_ABI*)(PthreadRwlockAttrT*);
using RwlockAttrTypeFn = s32(PS5_SYSV_ABI*)(const PthreadRwlockAttrT*, int);

struct Rwlocks {
    PthreadRwlockT lock = nullptr;
    std::atomic<int> readers_in = 0;
};
Rwlocks* g_rwlock = nullptr;

void* PS5_SYSV_ABI TriesToRead(void*) {
    // Another thread holds it for writing.
    EXPECT_EQ(Libkernel<RwlockFn>("SFxTMOfuCkE")(&g_rwlock->lock), POSIX_EBUSY);
    return nullptr;
}

void* PS5_SYSV_ABI ReadsWhileOthersRead(void*) {
    EXPECT_EQ(Libkernel<RwlockFn>("iGjsr1WAtI0")(&g_rwlock->lock), 0);
    g_rwlock->readers_in++;
    while (g_rwlock->readers_in < 2) {
        std::this_thread::yield();
    }
    EXPECT_EQ(Libkernel<RwlockFn>("EgmLo6EWgso")(&g_rwlock->lock), 0);
    return nullptr;
}

void* PS5_SYSV_ABI RwlockUse(void*) {
    const auto init = Libkernel<RwlockInitFn>("ytQULN-nhL4");
    const auto rdlock = Libkernel<RwlockFn>("iGjsr1WAtI0");
    const auto wrlock = Libkernel<RwlockFn>("sIlRvQqsN2Y");
    const auto tryrdlock = Libkernel<RwlockFn>("SFxTMOfuCkE");
    const auto trywrlock = Libkernel<RwlockFn>("XhWHn6P5R7U");
    const auto unlock = Libkernel<RwlockFn>("EgmLo6EWgso");
    const auto destroy = Libkernel<RwlockFn>("1471ajPzxh0");
    Pthread* self = g_curthread;
    auto& lock = g_rwlock->lock;

    // A static initializer, set up on first use.
    lock = nullptr;
    EXPECT_EQ(rdlock(&lock), 0);
    EXPECT_NE(lock, nullptr);
    EXPECT_EQ(self->rdlock_count, 1);
    EXPECT_EQ(rdlock(&lock), 0) << "readers share it";
    EXPECT_EQ(self->rdlock_count, 2);
    EXPECT_EQ(trywrlock(&lock), POSIX_EBUSY);
    EXPECT_EQ(unlock(&lock), 0);
    EXPECT_EQ(unlock(&lock), 0);
    EXPECT_EQ(self->rdlock_count, 0);

    // Two threads read at once.
    PthreadT readers[2]{};
    g_rwlock->readers_in = 0;
    for (auto& reader : readers) {
        EXPECT_EQ(Create()(&reader, nullptr, ReadsWhileOthersRead, nullptr, nullptr), PROSPERO_OK);
    }
    for (auto* reader : readers) {
        EXPECT_EQ(Join()(reader, nullptr), PROSPERO_OK);
    }

    // A writer has it alone.
    EXPECT_EQ(wrlock(&lock), 0);
    EXPECT_EQ(lock->owner, self);
    PthreadT reader{};
    EXPECT_EQ(Create()(&reader, nullptr, TriesToRead, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(Join()(reader, nullptr), PROSPERO_OK);
    EXPECT_EQ(unlock(&lock), 0);
    EXPECT_EQ(lock->owner, nullptr);
    EXPECT_EQ(tryrdlock(&lock), 0);
    EXPECT_EQ(unlock(&lock), 0);

    EXPECT_EQ(destroy(&lock), 0);
    EXPECT_EQ(rdlock(&lock), POSIX_EINVAL) << "destroyed";
    EXPECT_EQ(unlock(&lock), POSIX_EINVAL);
    EXPECT_EQ(destroy(&lock), POSIX_EINVAL);
    lock = nullptr;
    EXPECT_EQ(destroy(&lock), 0) << "never used";

    // The PS5 refuses lock types past 2, whatever the SDK.
    const auto attr_init = Libkernel<RwlockAttrFn>("xFebsA4YsFI");
    const auto attr_settype = Libkernel<RwlockAttrTypeFn>("8NuOHiTr1Vw");
    const auto attr_destroy = Libkernel<RwlockAttrFn>("qsdmgXjqSgk");
    PthreadRwlockAttrT attr = nullptr;
    EXPECT_EQ(attr_init(&attr), 0);
    EXPECT_EQ(attr_settype(&attr, 2), 0);
    EXPECT_EQ(init(&lock, &attr), 0);
    EXPECT_EQ(destroy(&lock), 0);
    EXPECT_EQ(attr_settype(&attr, 3), 0);
    EXPECT_EQ(init(&lock, &attr), POSIX_EINVAL);
    EXPECT_EQ(lock, nullptr);
    EXPECT_EQ(attr_destroy(&attr), 0);
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, Rwlocks) {
    Rwlocks rwlocks;
    g_rwlock = &rwlocks;
    RunMain(RwlockUse);
    g_rwlock = nullptr;
}

// --- The primary thread --------------------------------------------------------------------

// As libkernel's start makes it: the calling thread, with the stack execve made and the primary
// thread's TLS in flexible memory.
TEST_F(PthreadTest, PrimaryThread) {
    std::thread([this] {
        const u64 flexible = memory->GetAvailableFlexibleSize();
        Core::NativeThread native;
        InitializePrimaryThread(native, image.stack.stack_start, image.stack.stack_size);
        Pthread* thread = g_curthread;
        ASSERT_NE(thread, nullptr);
        EXPECT_EQ(thread->name, "Game:Main");
        EXPECT_GT(thread->tid.load(), 100000);
        EXPECT_EQ(thread->attr.stackaddr_attr, reinterpret_cast<void*>(image.stack.stack_start));
        EXPECT_EQ(thread->attr.stacksize_attr, image.stack.stack_size);
        EXPECT_TRUE(True(thread->attr.flags & PthreadAttrFlags::StackUser));
        EXPECT_EQ(thread->tcb, nullptr) << "until its TLS is made";
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), flexible);

        InitializePrimaryThreadTls();
        ASSERT_NE(thread->tcb, nullptr);
        EXPECT_EQ(GetTcbBase(), thread->tcb);
        EXPECT_EQ(thread->tcb->tcb_thread, thread);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), flexible - 16_KB) << "flexible memory";
        EXPECT_EQ(*(reinterpret_cast<u8*>(thread->tcb) - CurProc().p_dynlib.tls_static_size), 0x5A);

        // Let it go, as its exit would.
        auto* thread_state = ThrState::Instance();
        thread_state->Unlink(nullptr, thread);
        TcbDtor(thread->tcb);
        thread->tcb = nullptr;
        thread_state->Free(nullptr, thread);
        g_curthread = nullptr;
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), flexible);
    }).join();
}

// --- Kernel semaphores --------------------------------------------------------

namespace {

// A guest thread waiting on a semaphore: with priority prio when set, a timeout when given.
struct SemaWaiter {
    ProsperoKernelSema sema{};
    s32 need = 1;
    int prio = -1;
    bool timed = false;
    u32 timeout = 0;
    std::atomic<bool> waiting{false};
    std::atomic<s32> result{1};
    std::atomic<int>* order = nullptr;
    int woke_as = -1;
};

void* PS5_SYSV_ABI WaitOnSema(void* arg) {
    auto& waiter = *static_cast<SemaWaiter*>(arg);
    if (waiter.prio >= 0) {
        g_curthread->attr.prio = waiter.prio;
    }
    waiter.waiting = true;
    waiter.waiting.notify_all();
    const s32 result =
        sceKernelWaitSema(waiter.sema, waiter.need, waiter.timed ? &waiter.timeout : nullptr);
    if (waiter.order != nullptr) {
        waiter.woke_as = (*waiter.order)++;
    }
    waiter.result = result;
    return nullptr;
}

PthreadT StartWaiter(SemaWaiter& waiter) {
    PthreadT thread = nullptr;
    EXPECT_EQ(posix_pthread_create_name_np(&thread, nullptr, WaitOnSema, &waiter,
                                           GuestName("SemaWaiter")),
              0);
    waiter.waiting.wait(false);
    // Past the flag, into the wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return thread;
}

void Join(PthreadT thread) {
    EXPECT_EQ(posix_pthread_join(thread, nullptr), 0);
}

} // namespace

TEST_F(PthreadTest, SemaCreateChecks) {
    ProsperoKernelSema sema = 0;
    const int opt = 0;
    EXPECT_EQ(sceKernelCreateSema(&sema, "s", 1, 0, 1, &opt), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCreateSema(nullptr, "s", 1, 0, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCreateSema(&sema, nullptr, 1, 0, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCreateSema(&sema, "s", 3, 0, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCreateSema(&sema, "s", 1, -1, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCreateSema(&sema, "s", 1, 0, 0, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCreateSema(&sema, "s", 1, 2, 1, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sema, 0u) << "untouched";

    // Handles from 1; a deleted one's handle is reused, and gone until then.
    ProsperoKernelSema first = 0, second = 0, third = 0;
    EXPECT_EQ(sceKernelCreateSema(&first, "first", 1, 0, 1, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelCreateSema(&second, "second", 2, 1, 1, nullptr), PROSPERO_OK);
    EXPECT_EQ(first, 1u);
    EXPECT_EQ(second, 2u);
    EXPECT_EQ(sceKernelDeleteSema(first), PROSPERO_OK);
    EXPECT_EQ(sceKernelDeleteSema(first), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelPollSema(first, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelCreateSema(&third, "third", 0, 0, 1, nullptr), PROSPERO_OK);
    EXPECT_EQ(third, 1u);
    for (const ProsperoKernelSema bad : {0u, 3u, 0xFFFFu}) {
        EXPECT_EQ(sceKernelWaitSema(bad, 1, nullptr), PROSPERO_KERNEL_ERROR_ESRCH) << bad;
        EXPECT_EQ(sceKernelSignalSema(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH) << bad;
        EXPECT_EQ(sceKernelPollSema(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH) << bad;
        EXPECT_EQ(sceKernelCancelSema(bad, 0, nullptr), PROSPERO_KERNEL_ERROR_ESRCH) << bad;
        EXPECT_EQ(sceKernelDeleteSema(bad), PROSPERO_KERNEL_ERROR_ESRCH) << bad;
    }

    // Reset deletes them all.
    ResetSemaphores();
    EXPECT_EQ(sceKernelPollSema(second, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelCreateSema(&first, "again", 1, 0, 1, nullptr), PROSPERO_OK);
    EXPECT_EQ(first, 1u);
}

TEST_F(PthreadTest, SemaCountsAndPolls) {
    ProsperoKernelSema sema = 0;
    ASSERT_EQ(sceKernelCreateSema(&sema, "counts", 1, 2, 5, nullptr), PROSPERO_OK);

    // A count below 1 or past the maximum is EINVAL, for waits too.
    for (const s32 bad : {0, -1, 6}) {
        EXPECT_EQ(sceKernelPollSema(sema, bad), PROSPERO_KERNEL_ERROR_EINVAL) << bad;
        EXPECT_EQ(sceKernelWaitSema(sema, bad, nullptr), PROSPERO_KERNEL_ERROR_EINVAL) << bad;
    }
    EXPECT_EQ(sceKernelPollSema(sema, 3), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(sceKernelPollSema(sema, 2), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollSema(sema, 1), PROSPERO_KERNEL_ERROR_EBUSY);

    // Signals add up to the maximum, not past it.
    EXPECT_EQ(sceKernelSignalSema(sema, 5), PROSPERO_OK);
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelPollSema(sema, 5), PROSPERO_OK);

    // A wait that needn't block takes what it needs at once, and so does a timed one, whose
    // time is left alone.
    EXPECT_EQ(sceKernelSignalSema(sema, 3), PROSPERO_OK);
    EXPECT_EQ(sceKernelWaitSema(sema, 2, nullptr), PROSPERO_OK);
    u32 timeout = 1000;
    EXPECT_EQ(sceKernelWaitSema(sema, 1, &timeout), PROSPERO_OK);
    EXPECT_EQ(timeout, 1000u);
    EXPECT_EQ(sceKernelPollSema(sema, 1), PROSPERO_KERNEL_ERROR_EBUSY);

    // Cancel sets the count, or back to the initial one when negative; past the maximum is
    // EINVAL.
    s32 waiters = -1;
    EXPECT_EQ(sceKernelCancelSema(sema, 6, &waiters), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(waiters, -1);
    EXPECT_EQ(sceKernelCancelSema(sema, 4, &waiters), PROSPERO_OK);
    EXPECT_EQ(waiters, 0);
    EXPECT_EQ(sceKernelPollSema(sema, 4), PROSPERO_OK);
    EXPECT_EQ(sceKernelCancelSema(sema, -1, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollSema(sema, 3), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(sceKernelPollSema(sema, 2), PROSPERO_OK);
}

TEST_F(PthreadTest, SemaWaitsWakeAndTimeOut) {
    ProsperoKernelSema sema = 0;
    ASSERT_EQ(sceKernelCreateSema(&sema, "waits", 1, 0, 4, nullptr), PROSPERO_OK);

    // A waiter wakes once there's enough for it.
    SemaWaiter waiter{.sema = sema, .need = 2};
    auto thread = StartWaiter(waiter);
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(waiter.result.load(), 1) << "1 isn't enough";
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_OK);
    Join(thread);
    EXPECT_EQ(waiter.result.load(), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollSema(sema, 1), PROSPERO_KERNEL_ERROR_EBUSY) << "it took both";

    // Signalled in time, it keeps what's left of its time.
    SemaWaiter timed{.sema = sema, .timed = true, .timeout = 5'000'000};
    thread = StartWaiter(timed);
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_OK);
    Join(thread);
    EXPECT_EQ(timed.result.load(), PROSPERO_OK);
    EXPECT_LT(timed.timeout, 5'000'000u);
    EXPECT_GT(timed.timeout, 0u);

    // Not, it times out with no time left.
    SemaWaiter late{.sema = sema, .timed = true, .timeout = 20'000};
    thread = StartWaiter(late);
    Join(thread);
    EXPECT_EQ(late.result.load(), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(late.timeout, 0u);
    s32 waiters = -1;
    EXPECT_EQ(sceKernelCancelSema(sema, 0, &waiters), PROSPERO_OK);
    EXPECT_EQ(waiters, 0) << "a waiter that timed out is no longer waiting";
    // A zero timeout times out at once.
    u32 zero = 0;
    EXPECT_EQ(sceKernelWaitSema(sema, 1, &zero), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    // The timed-out waiter is gone: a signal stays in the count.
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollSema(sema, 1), PROSPERO_OK);
}

TEST_F(PthreadTest, SemaCancelAndDelete) {
    ProsperoKernelSema sema = 0;
    ASSERT_EQ(sceKernelCreateSema(&sema, "cancel", 1, 0, 3, nullptr), PROSPERO_OK);

    // Cancel wakes every waiter with ECANCELED and tells how many there were.
    SemaWaiter a{.sema = sema}, b{.sema = sema, .need = 3};
    auto ta = StartWaiter(a);
    auto tb = StartWaiter(b);
    s32 waiters = -1;
    EXPECT_EQ(sceKernelCancelSema(sema, 2, &waiters), PROSPERO_OK);
    Join(ta);
    Join(tb);
    EXPECT_EQ(waiters, 2);
    EXPECT_EQ(a.result.load(), PROSPERO_KERNEL_ERROR_ECANCELED);
    EXPECT_EQ(b.result.load(), PROSPERO_KERNEL_ERROR_ECANCELED);
    EXPECT_EQ(sceKernelPollSema(sema, 2), PROSPERO_OK) << "the count it was set to";

    // Delete wakes them with EACCES, and the semaphore lives until they're out.
    SemaWaiter c{.sema = sema};
    auto tc = StartWaiter(c);
    EXPECT_EQ(sceKernelDeleteSema(sema), PROSPERO_OK);
    Join(tc);
    EXPECT_EQ(c.result.load(), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_KERNEL_ERROR_ESRCH);

    // So does resetting them for the next game.
    ASSERT_EQ(sceKernelCreateSema(&sema, "reset", 1, 0, 1, nullptr), PROSPERO_OK);
    SemaWaiter d{.sema = sema};
    auto td = StartWaiter(d);
    ResetSemaphores();
    Join(td);
    EXPECT_EQ(d.result.load(), PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(PthreadTest, SemaWakeOrder) {
    // FIFO (attribute 1): in the order they came, whatever their priorities.
    std::atomic<int> order{0};
    ProsperoKernelSema fifo = 0;
    ASSERT_EQ(sceKernelCreateSema(&fifo, "fifo", 1, 0, 2, nullptr), PROSPERO_OK);
    SemaWaiter low{.sema = fifo, .prio = 900, .order = &order};
    SemaWaiter high{.sema = fifo, .prio = 100, .order = &order};
    auto tl = StartWaiter(low);
    auto th = StartWaiter(high);
    EXPECT_EQ(sceKernelSignalSema(fifo, 1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(low.result.load(), PROSPERO_OK);
    EXPECT_EQ(high.result.load(), 1);
    EXPECT_EQ(sceKernelSignalSema(fifo, 1), PROSPERO_OK);
    Join(tl);
    Join(th);
    EXPECT_EQ(low.woke_as, 0);
    EXPECT_EQ(high.woke_as, 1);

    // By priority (attribute 2): the higher one (the lower number) first, though it came last.
    order = 0;
    ProsperoKernelSema prio = 0;
    ASSERT_EQ(sceKernelCreateSema(&prio, "prio", 2, 0, 2, nullptr), PROSPERO_OK);
    SemaWaiter plow{.sema = prio, .prio = 900, .order = &order};
    SemaWaiter phigh{.sema = prio, .prio = 100, .order = &order};
    tl = StartWaiter(plow);
    th = StartWaiter(phigh);
    EXPECT_EQ(sceKernelSignalSema(prio, 1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(phigh.result.load(), PROSPERO_OK);
    EXPECT_EQ(plow.result.load(), 1);
    EXPECT_EQ(sceKernelSignalSema(prio, 1), PROSPERO_OK);
    Join(tl);
    Join(th);
    EXPECT_EQ(phigh.woke_as, 0);
    EXPECT_EQ(plow.woke_as, 1);

    // A waiter that needs more than there is lets one that needs less go by.
    order = 0;
    SemaWaiter big{.sema = prio, .need = 2, .order = &order};
    SemaWaiter small{.sema = prio, .need = 1, .order = &order};
    auto tbig = StartWaiter(big);
    auto tsmall = StartWaiter(small);
    EXPECT_EQ(sceKernelSignalSema(prio, 1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(small.result.load(), PROSPERO_OK);
    EXPECT_EQ(big.result.load(), 1);
    EXPECT_EQ(sceKernelSignalSema(prio, 2), PROSPERO_OK);
    Join(tbig);
    Join(tsmall);
    EXPECT_EQ(big.result.load(), PROSPERO_OK);
}

TEST_F(PthreadTest, SemaDeletedIsGone) {
    // Signals, polls, waits and cancels on a deleted semaphore are ESRCH.
    ProsperoKernelSema sema = 0;
    ASSERT_EQ(sceKernelCreateSema(&sema, "gone", 1, 1, 1, nullptr), PROSPERO_OK);
    ASSERT_EQ(sceKernelDeleteSema(sema), PROSPERO_OK);
    EXPECT_EQ(sceKernelSignalSema(sema, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelCancelSema(sema, 0, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelPollSema(sema, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    u32 timeout = 1000;
    EXPECT_EQ(sceKernelWaitSema(sema, 1, &timeout), PROSPERO_KERNEL_ERROR_ESRCH);
}

TEST_F(PthreadTest, CreateRefusesANameOutsideTheGame) {
    struct Result {
        int code = -1;
        PthreadT thread = reinterpret_cast<PthreadT>(1);
    };
    static Result result;
    // From a guest thread: EFAULT, and no thread.
    RunMain([](void*) PS5_SYSV_ABI -> void* {
        result.code = posix_pthread_create_name_np(&result.thread, nullptr, Guest(RETURN_ARG),
                                                   nullptr, reinterpret_cast<const char*>(0x1000));
        return nullptr;
    });
    EXPECT_EQ(result.code, POSIX_EFAULT);
    EXPECT_EQ(result.thread, reinterpret_cast<PthreadT>(1)) << "untouched";

    // The emulator names the game's first thread from the host.
    PthreadT thread = nullptr;
    ASSERT_EQ(posix_pthread_create_name_np(&thread, nullptr, Guest(RETURN_ARG), nullptr,
                                           "GAME_MainThread"),
              0);
    EXPECT_EQ(thread->name, "GAME_MainThread");
    Join(thread);
}

namespace {

using SemInitFn = s32(PS5_SYSV_ABI*)(PthreadSem*, s32, u32, const char*);
using SemFn = s32(PS5_SYSV_ABI*)(PthreadSem*);
using SemTimedFn = s32(PS5_SYSV_ABI*)(PthreadSem*, u32);
using SemValueFn = s32(PS5_SYSV_ABI*)(PthreadSem*, s32*);
using PosixSemInitFn = s32(PS5_SYSV_ABI*)(PthreadSem*, s32, u32);
using PosixSemTimedFn = s32(PS5_SYSV_ABI*)(PthreadSem*, const ProsperoKernelTimespec*);

// scePthreadSem*: PROSPERO errors.
s32 SemInit(PthreadSem* sem, s32 flag, u32 value) {
    return Libkernel<SemInitFn>("GEnUkDZoUwY")(sem, flag, value, nullptr);
}
s32 SemDestroy(PthreadSem* sem) {
    return Libkernel<SemFn>("Vwc+L05e6oE")(sem);
}
s32 SemWait(PthreadSem* sem) {
    return Libkernel<SemFn>("C36iRE0F5sE")(sem);
}
s32 SemTrywait(PthreadSem* sem) {
    return Libkernel<SemFn>("H2a+IN9TP0E")(sem);
}
s32 SemTimedwait(PthreadSem* sem, u32 usec) {
    return Libkernel<SemTimedFn>("fjN6NQHhK8k")(sem, usec);
}
s32 SemPost(PthreadSem* sem) {
    return Libkernel<SemFn>("aishVAiFaYM")(sem);
}
s32 SemGetvalue(PthreadSem* sem, s32* value) {
    return Libkernel<SemValueFn>("DjpBvGlaWbQ")(sem, value);
}

} // namespace

TEST_F(PthreadTest, PthreadSemCounts) {
    PthreadSem sem{};
    s32 value = -1;
    // Not made yet, or not made: EINVAL.
    EXPECT_EQ(SemWait(&sem), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(SemInit(&sem, 1, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    // As libkernel has it, from sem_init's -1.
    EXPECT_EQ(SemInit(&sem, 0, 0x80000000), static_cast<s32>(0x8001FFFF));
    EXPECT_EQ(sem.magic, 0) << "untouched";
    // Whatever was in its memory isn't followed.
    std::memset(static_cast<void*>(&sem), 0xCC, sizeof(sem));
    for (const auto call : {SemWait, SemTrywait, SemPost, SemDestroy}) {
        EXPECT_EQ(call(&sem), PROSPERO_KERNEL_ERROR_EINVAL);
    }

    ASSERT_EQ(SemInit(&sem, 0, 2), PROSPERO_OK);
    EXPECT_EQ(SemWait(&sem), PROSPERO_OK);
    EXPECT_EQ(SemTrywait(&sem), PROSPERO_OK);
    EXPECT_EQ(SemTrywait(&sem), PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(SemTimedwait(&sem, 1000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(SemGetvalue(&sem, &value), PROSPERO_OK);
    EXPECT_EQ(value, 0);
    EXPECT_EQ(SemPost(&sem), PROSPERO_OK);
    EXPECT_EQ(SemGetvalue(&sem, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);
    EXPECT_EQ(SemTimedwait(&sem, 1000), PROSPERO_OK);
    EXPECT_EQ(SemDestroy(&sem), PROSPERO_OK);
    EXPECT_EQ(SemDestroy(&sem), PROSPERO_KERNEL_ERROR_EINVAL);

    // Past the maximum.
    ASSERT_EQ(SemInit(&sem, 0, 0x7FFFFFFF), PROSPERO_OK);
    EXPECT_EQ(SemPost(&sem), PROSPERO_KERNEL_ERROR_EOVERFLOW);
    EXPECT_EQ(SemDestroy(&sem), PROSPERO_OK);
}

TEST_F(PthreadTest, PthreadSemIsAPythonLock) {
    // Python's locks are semaphores of 1, and threading.Condition asks whether its lock is held
    // by trying to take it: One Night Stand stopped at "cannot notify on un-acquired lock".
    PthreadSem lock{};
    ASSERT_EQ(SemInit(&lock, 0, 1), PROSPERO_OK);
    const auto is_owned = [&] {
        if (SemTrywait(&lock) == PROSPERO_OK) {
            EXPECT_EQ(SemPost(&lock), PROSPERO_OK);
            return false;
        }
        return true;
    };
    EXPECT_FALSE(is_owned());
    EXPECT_EQ(SemWait(&lock), PROSPERO_OK);
    EXPECT_TRUE(is_owned());
    EXPECT_EQ(SemPost(&lock), PROSPERO_OK);
    EXPECT_FALSE(is_owned());
    EXPECT_EQ(SemDestroy(&lock), PROSPERO_OK);
}

TEST_F(PthreadTest, PthreadSemBetweenThreads) {
    struct State {
        PthreadSem lock{};
        PthreadSem start{};
        int count = 0;
    } state;
    ASSERT_EQ(SemInit(&state.lock, 0, 1), PROSPERO_OK);
    ASSERT_EQ(SemInit(&state.start, 0, 0), PROSPERO_OK);
    constexpr int Threads = 4, Rounds = 2000;
    std::vector<PthreadT> threads(Threads);
    for (auto& thread : threads) {
        ASSERT_EQ(posix_pthread_create_name_np(
                      &thread, nullptr,
                      [](void* arg) PS5_SYSV_ABI -> void* {
                          auto& state = *static_cast<State*>(arg);
                          EXPECT_EQ(SemWait(&state.start), PROSPERO_OK);
                          for (int i = 0; i < Rounds; i++) {
                              EXPECT_EQ(SemWait(&state.lock), PROSPERO_OK);
                              state.count++;
                              EXPECT_EQ(SemPost(&state.lock), PROSPERO_OK);
                          }
                          return nullptr;
                      },
                      &state, GuestName("Sem")),
                  0);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(SemWait(&state.lock), PROSPERO_OK);
    EXPECT_EQ(state.count, 0) << "they wait to start";
    EXPECT_EQ(SemPost(&state.lock), PROSPERO_OK);
    for (int i = 0; i < Threads; i++) {
        EXPECT_EQ(SemPost(&state.start), PROSPERO_OK);
    }
    for (const auto thread : threads) {
        Join(thread);
    }
    EXPECT_EQ(state.count, Threads * Rounds);
    EXPECT_EQ(SemDestroy(&state.lock), PROSPERO_OK);
    EXPECT_EQ(SemDestroy(&state.start), PROSPERO_OK);
}

TEST_F(PthreadTest, PosixSemSetsErrno) {
    const auto posix = [](const char* nid) { return Libkernel<SemFn>(nid, "libScePosix"); };
    const auto timedwait = Libkernel<PosixSemTimedFn>("w5IHyvahg-o", "libScePosix");
    PthreadSem sem{};
    ASSERT_EQ(Libkernel<PosixSemInitFn>("pDuPEf3m4fI", "libScePosix")(&sem, 0, 1), 0);
    EXPECT_EQ(posix("YCV5dGGBcCo")(&sem), 0);
    EXPECT_EQ(posix("WBWzsRifCEA")(&sem), -1);
    EXPECT_EQ(*__Error(), POSIX_EAGAIN);
    const ProsperoKernelTimespec past{1, 0}, bad{1, 1000000000};
    EXPECT_EQ(timedwait(&sem, &past), -1);
    EXPECT_EQ(*__Error(), POSIX_ETIMEDOUT);
    EXPECT_EQ(timedwait(&sem, &bad), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
    EXPECT_EQ(posix("IKP8typ0QUk")(&sem), 0);
    EXPECT_EQ(timedwait(&sem, &bad), 0) << "not checked when it needn't wait";
    s32 value = -1;
    EXPECT_EQ(Libkernel<SemValueFn>("Bq+LRV-N6Hk", "libScePosix")(&sem, &value), 0);
    EXPECT_EQ(value, 0);
    EXPECT_EQ(Libkernel<SemTimedFn>("4SbrhCozqQU", "libScePosix")(&sem, 1000), -1);
    EXPECT_EQ(*__Error(), POSIX_ETIMEDOUT);

    // The largest time waits, and doesn't wrap into the past.
    PthreadT poster = nullptr;
    ASSERT_EQ(posix_pthread_create_name_np(
                  &poster, nullptr,
                  [](void* arg) PS5_SYSV_ABI -> void* {
                      std::this_thread::sleep_for(std::chrono::milliseconds(50));
                      EXPECT_EQ(SemPost(static_cast<PthreadSem*>(arg)), PROSPERO_OK);
                      return nullptr;
                  },
                  &sem, GuestName("Poster")),
              0);
    const ProsperoKernelTimespec forever{std::numeric_limits<s64>::max(), 0};
    EXPECT_EQ(timedwait(&sem, &forever), 0);
    Join(poster);

    // scePthreadSem* set errno too, and libkernel has sem_* as libScePosix does.
    *__Error() = 0;
    EXPECT_EQ(SemTrywait(&sem), PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(*__Error(), POSIX_EAGAIN);
    for (const char* nid : {"pDuPEf3m4fI", "cDW233RAwWo", "YCV5dGGBcCo", "WBWzsRifCEA",
                            "w5IHyvahg-o", "4SbrhCozqQU", "IKP8typ0QUk", "Bq+LRV-N6Hk"}) {
        EXPECT_NE(Libkernel<SemFn>(nid), nullptr);
    }
    EXPECT_EQ(posix("cDW233RAwWo")(&sem), 0);
    EXPECT_EQ(posix("cDW233RAwWo")(&sem), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
}

TEST_F(PthreadTest, PthreadSemLayoutAndNames) {
    PthreadSem sem{};
    ASSERT_EQ(SemInit(&sem, 0, 3), PROSPERO_OK);
    const std::array<u32, 4> expected{0xFFFF736D, 0, 3, 0};
    EXPECT_EQ(std::memcmp(static_cast<const void*>(&sem), expected.data(), sizeof(sem)), 0);

    // Named once.
    using SetSemNameFn = s32(PS5_SYSV_ABI*)(PthreadSem*, const char*);
    const auto set_name = Libkernel<SetSemNameFn>("-wUggz2S5yk");
    EXPECT_EQ(set_name(&sem, "name"), 0);
    EXPECT_EQ(set_name(&sem, "again"), -1);
    EXPECT_EQ(*__Error(), POSIX_EAGAIN);
    EXPECT_NE(Libkernel<SetSemNameFn>("-wUggz2S5yk", "libkernel_psmkit"), nullptr);
}

TEST_F(PthreadTest, PthreadSemFreedAfterItsWait) {
    // A semaphore on the waiter's stack, gone as soon as the wait returns.
    static std::atomic<PthreadSem*> posted;
    posted = nullptr;
    constexpr int Rounds = 2000;
    PthreadT poster = nullptr;
    ASSERT_EQ(posix_pthread_create_name_np(
                  &poster, nullptr,
                  [](void*) PS5_SYSV_ABI -> void* {
                      for (int i = 0; i < Rounds; i++) {
                          PthreadSem* sem = nullptr;
                          while ((sem = posted.exchange(nullptr)) == nullptr) {
                              std::this_thread::yield();
                          }
                          EXPECT_EQ(SemPost(sem), PROSPERO_OK);
                      }
                      return nullptr;
                  },
                  nullptr, GuestName("Poster")),
              0);
    for (int i = 0; i < Rounds; i++) {
        PthreadSem sem{};
        EXPECT_EQ(SemInit(&sem, 0, 0), PROSPERO_OK);
        posted = &sem;
        EXPECT_EQ(i % 2 != 0 ? SemWait(&sem) : SemTimedwait(&sem, 10'000'000), PROSPERO_OK);
        std::memset(static_cast<void*>(&sem), 0xCC, sizeof(sem));
    }
    Join(poster);
}

TEST_F(PthreadTest, PthreadSemTimeoutsLoseNoPosts) {
    // Waits that time out as posts arrive: each post is taken once, or still there at the end.
    struct State {
        PthreadSem sem{};
        std::atomic<int> taken = 0;
        std::atomic<bool> done = false;
    } state;
    ASSERT_EQ(SemInit(&state.sem, 0, 0), PROSPERO_OK);
    std::vector<PthreadT> threads(3);
    for (auto& thread : threads) {
        ASSERT_EQ(posix_pthread_create_name_np(
                      &thread, nullptr,
                      [](void* arg) PS5_SYSV_ABI -> void* {
                          auto& state = *static_cast<State*>(arg);
                          while (!state.done) {
                              if (SemTimedwait(&state.sem, 50) == PROSPERO_OK) {
                                  state.taken++;
                              }
                          }
                          return nullptr;
                      },
                      &state, GuestName("Timed")),
                  0);
    }
    constexpr int Posts = 2000;
    for (int i = 0; i < Posts; i++) {
        EXPECT_EQ(SemPost(&state.sem), PROSPERO_OK);
        std::this_thread::sleep_for(std::chrono::microseconds(i % 100));
    }
    state.done = true;
    for (const auto thread : threads) {
        Join(thread);
    }
    s32 left = -1;
    EXPECT_EQ(SemGetvalue(&state.sem, &left), PROSPERO_OK);
    EXPECT_EQ(state.taken + left, Posts);
}

namespace {

constexpr u32 EvfFifo = 0x01, EvfPrio = 0x02, EvfSingle = 0x10, EvfMulti = 0x20;
constexpr u32 EvfAnd = 0x01, EvfOr = 0x02, EvfClearAll = 0x10, EvfClearPat = 0x20;

struct EvfWaiter {
    ProsperoKernelEventFlag ef{};
    u64 pattern = 1;
    u32 mode = EvfOr;
    int prio = -1;
    u32* timeout = nullptr;
    std::atomic<int>* order = nullptr;
    std::atomic<bool> waiting{false};
    std::atomic<s32> result{1};
    u64 bits = 0;
    int woke_as = -1;
};

PthreadT StartWaiter(EvfWaiter& waiter) {
    PthreadT thread = nullptr;
    EXPECT_EQ(posix_pthread_create_name_np(
                  &thread, nullptr,
                  [](void* arg) PS5_SYSV_ABI -> void* {
                      auto& waiter = *static_cast<EvfWaiter*>(arg);
                      if (waiter.prio >= 0) {
                          g_curthread->attr.prio = waiter.prio;
                      }
                      waiter.waiting = true;
                      waiter.waiting.notify_all();
                      const s32 result = sceKernelWaitEventFlag(
                          waiter.ef, waiter.pattern, waiter.mode, &waiter.bits, waiter.timeout);
                      if (waiter.order != nullptr) {
                          waiter.woke_as = (*waiter.order)++;
                      }
                      waiter.result = result;
                      return nullptr;
                  },
                  &waiter, GuestName("Evf")),
              0);
    waiter.waiting.wait(false);
    // Past the flag, into the wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return thread;
}

ProsperoKernelEventFlag MakeEvf(u32 attr, u64 bits = 0) {
    ProsperoKernelEventFlag ef = 0;
    EXPECT_EQ(sceKernelCreateEventFlag(&ef, "evf", attr, bits, nullptr), PROSPERO_OK);
    return ef;
}

} // namespace

TEST_F(PthreadTest, EventFlagCreateChecks) {
    ProsperoKernelEventFlag ef = 0x1234;
    const int opt = 0;
    const auto create = [&](const char* name, u32 attr, const void* param = nullptr) {
        return sceKernelCreateEventFlag(&ef, name, attr, 0, param);
    };
    EXPECT_EQ(create("e", 0, &opt), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(create(nullptr, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    for (const u32 attr : {0x03u, 0x04u, 0x30u, 0x40u, 0x100u}) {
        EXPECT_EQ(create("e", attr), PROSPERO_KERNEL_ERROR_EINVAL) << attr;
    }
    EXPECT_EQ(create("12345678901234567890123456789012", 0), PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(ef, 0x1234u) << "untouched";

    // The whole 64 bits are written, and the lower half is the handle.
    ef = ~0ull;
    EXPECT_EQ(create("1234567890123456789012345678901", 0), PROSPERO_OK);
    EXPECT_EQ(ef, 1u);
    EXPECT_EQ(sceKernelSetEventFlag(ef | 0xFFFFFFFF00000000, 1), PROSPERO_OK);

    // A deleted one's handle is reused, and gone until then.
    EXPECT_EQ(sceKernelDeleteEventFlag(ef), PROSPERO_OK);
    u64 bits = 7;
    for (const ProsperoKernelEventFlag bad : {ef, ProsperoKernelEventFlag{0}, ef + 5}) {
        EXPECT_EQ(sceKernelDeleteEventFlag(bad), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(sceKernelSetEventFlag(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(sceKernelClearEventFlag(bad, 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(sceKernelCancelEventFlag(bad, 1, nullptr), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(sceKernelPollEventFlag(bad, 1, EvfOr, &bits), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(sceKernelWaitEventFlag(bad, 1, EvfOr, &bits, nullptr),
                  PROSPERO_KERNEL_ERROR_ESRCH);
    }
    EXPECT_EQ(bits, 7u) << "untouched";
    EXPECT_EQ(create("again", EvfPrio | EvfMulti), PROSPERO_OK);
    EXPECT_EQ(ef, 1u);

    // The game finds them.
    for (const char* nid : {"BpFoboUJoZU", "8mql9OcQnd4", "JTvBflhYazQ", "9lvj5DjHZiA",
                            "IOnSvHzqu6A", "7uhBFWRAS60", "PZku4ZrXJqg"}) {
        EXPECT_NE(Libkernel<SemFn>(nid), nullptr);
    }
}

TEST_F(PthreadTest, EventFlagPollsAndClears) {
    const auto ef = MakeEvf(0, 0b0101);
    u64 bits = 0;
    for (const u32 mode : {0u, 0x03u, 0x04u, 0x31u, 0x41u, 0x101u}) {
        EXPECT_EQ(sceKernelPollEventFlag(ef, 1, mode, &bits), PROSPERO_KERNEL_ERROR_EINVAL) << mode;
        EXPECT_EQ(sceKernelWaitEventFlag(ef, 1, mode, &bits, nullptr), PROSPERO_KERNEL_ERROR_EINVAL)
            << mode;
    }
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0, EvfOr, &bits), PROSPERO_KERNEL_ERROR_EINVAL);

    // AND wants every bit, OR any of them; a poll that fails gives the bits too.
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0b0111, EvfAnd, &bits), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(bits, 0b0101u);
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0b0101, EvfAnd, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0b1010, EvfOr, nullptr), PROSPERO_KERNEL_ERROR_EBUSY);

    // The result is from before the bits are cleared: the pattern's, or all of them.
    bits = 0;
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0b0110, EvfOr | EvfClearPat, &bits), PROSPERO_OK);
    EXPECT_EQ(bits, 0b0101u);
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0b0001, EvfOr | EvfClearAll, &bits), PROSPERO_OK);
    EXPECT_EQ(bits, 0b0001u);
    EXPECT_EQ(sceKernelPollEventFlag(ef, ~0ull, EvfOr, &bits), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(bits, 0u);

    // Clear keeps the bits it is given.
    EXPECT_EQ(sceKernelSetEventFlag(ef, 0xFF00000000000001), PROSPERO_OK);
    EXPECT_EQ(sceKernelClearEventFlag(ef, 0x0F00000000000001), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollEventFlag(ef, 1, EvfOr, &bits), PROSPERO_OK);
    EXPECT_EQ(bits, 0x0F00000000000001u);

    // A wait that needn't sleep leaves its time alone; one that runs out of it gives the bits.
    u32 timeout = 1000;
    EXPECT_EQ(sceKernelWaitEventFlag(ef, 1, EvfOr, &bits, &timeout), PROSPERO_OK);
    EXPECT_EQ(timeout, 1000u);
    bits = 0;
    EXPECT_EQ(sceKernelWaitEventFlag(ef, 2, EvfOr, &bits, &timeout),
              PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(timeout, 0u);
    EXPECT_EQ(bits, 0x0F00000000000001u);
    EXPECT_EQ(sceKernelWaitEventFlag(ef, 2, EvfOr, &bits, &timeout),
              PROSPERO_KERNEL_ERROR_ETIMEDOUT);
}

TEST_F(PthreadTest, EventFlagWakesWaiters) {
    const auto ef = MakeEvf(EvfFifo | EvfSingle);
    u32 timeout = 60'000'000;
    EvfWaiter waiter{.ef = ef, .pattern = 0b11, .mode = EvfAnd | EvfClearPat, .timeout = &timeout};
    const auto thread = StartWaiter(waiter);
    // One thread at a time.
    EXPECT_EQ(sceKernelWaitEventFlag(ef, 1, EvfOr, nullptr, nullptr), PROSPERO_KERNEL_ERROR_EPERM);
    EXPECT_EQ(sceKernelSetEventFlag(ef, 0b101), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(waiter.result.load(), 1) << "half of its bits";
    EXPECT_EQ(sceKernelSetEventFlag(ef, 0b010), PROSPERO_OK);
    // It isn't a waiter any more, whether or not it has run yet.
    u64 bits = 0;
    EXPECT_EQ(sceKernelPollEventFlag(ef, 0b11, EvfOr, &bits), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(bits, 0b100u);
    Join(thread);
    EXPECT_EQ(waiter.result.load(), PROSPERO_OK);
    EXPECT_EQ(waiter.bits, 0b111u);
    EXPECT_GT(timeout, 0u);
    EXPECT_LT(timeout, 60'000'000u);
}

TEST_F(PthreadTest, EventFlagWakeOrder) {
    // A lower number is a higher priority. Each takes the bit, so a set wakes one.
    const auto run = [](u32 attr, int first_wakes) {
        const auto ef = MakeEvf(attr);
        std::atomic<int> order = 0;
        EvfWaiter low{.ef = ef, .mode = EvfOr | EvfClearPat, .prio = 750, .order = &order};
        EvfWaiter high{.ef = ef, .mode = EvfOr | EvfClearPat, .prio = 300, .order = &order};
        const auto tlow = StartWaiter(low);
        const auto thigh = StartWaiter(high);
        EXPECT_EQ(sceKernelSetEventFlag(ef, 1), PROSPERO_OK);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        EXPECT_EQ(order.load(), 1);
        EXPECT_EQ(sceKernelSetEventFlag(ef, 1), PROSPERO_OK);
        Join(tlow);
        Join(thigh);
        EXPECT_EQ(low.woke_as, first_wakes);
        EXPECT_EQ(high.woke_as, 1 - first_wakes);
    };
    run(EvfPrio | EvfMulti, 1);
    run(EvfFifo | EvfMulti, 0);

    // Without clearing, one set wakes them all.
    const auto ef = MakeEvf(EvfMulti);
    EvfWaiter a{.ef = ef}, b{.ef = ef};
    const auto ta = StartWaiter(a);
    const auto tb = StartWaiter(b);
    EXPECT_EQ(sceKernelSetEventFlag(ef, 1), PROSPERO_OK);
    Join(ta);
    Join(tb);
    EXPECT_EQ(a.result.load(), PROSPERO_OK);
    EXPECT_EQ(b.result.load(), PROSPERO_OK);
}

TEST_F(PthreadTest, EventFlagCancelAndDelete) {
    const auto ef = MakeEvf(EvfMulti);
    EvfWaiter a{.ef = ef}, b{.ef = ef};
    auto ta = StartWaiter(a);
    auto tb = StartWaiter(b);
    s32 waiters = -1;
    // Canceled even if the new bits are what they wait for.
    EXPECT_EQ(sceKernelCancelEventFlag(ef, 0b11, &waiters), PROSPERO_OK);
    EXPECT_EQ(waiters, 2);
    Join(ta);
    Join(tb);
    for (const auto* waiter : {&a, &b}) {
        EXPECT_EQ(waiter->result.load(), PROSPERO_KERNEL_ERROR_ECANCELED);
        EXPECT_EQ(waiter->bits, 0b11u);
    }
    EXPECT_EQ(sceKernelCancelEventFlag(ef, 0, &waiters), PROSPERO_OK);
    EXPECT_EQ(waiters, 0);

    EvfWaiter c{.ef = ef};
    const auto tc = StartWaiter(c);
    EXPECT_EQ(sceKernelDeleteEventFlag(ef), PROSPERO_OK);
    Join(tc);
    EXPECT_EQ(c.result.load(), PROSPERO_KERNEL_ERROR_EACCES);

    // Reset wakes the last game's waiters.
    EvfWaiter d{.ef = MakeEvf(0)};
    const auto td = StartWaiter(d);
    ResetEventFlags();
    Join(td);
    EXPECT_EQ(d.result.load(), PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(PthreadTest, EventFlagLosesNoSets) {
    // Two threads pass a bit back and forth, each clearing the one it takes.
    struct State {
        ProsperoKernelEventFlag ef;
        int rounds = 0;
    } state{.ef = MakeEvf(EvfMulti)};
    constexpr int Rounds = 5000;
    PthreadT thread = nullptr;
    ASSERT_EQ(posix_pthread_create_name_np(
                  &thread, nullptr,
                  [](void* arg) PS5_SYSV_ABI -> void* {
                      auto& state = *static_cast<State*>(arg);
                      for (int i = 0; i < Rounds; i++) {
                          EXPECT_EQ(sceKernelWaitEventFlag(state.ef, 1, EvfAnd | EvfClearPat,
                                                           nullptr, nullptr),
                                    PROSPERO_OK);
                          state.rounds++;
                          EXPECT_EQ(sceKernelSetEventFlag(state.ef, 2), PROSPERO_OK);
                      }
                      return nullptr;
                  },
                  &state, GuestName("Pong")),
              0);
    for (int i = 0; i < Rounds; i++) {
        EXPECT_EQ(sceKernelSetEventFlag(state.ef, 1), PROSPERO_OK);
        u32 timeout = 10'000'000;
        ASSERT_EQ(sceKernelWaitEventFlag(state.ef, 2, EvfAnd | EvfClearPat, nullptr, &timeout),
                  PROSPERO_OK);
        EXPECT_EQ(state.rounds, i + 1);
    }
    Join(thread);
}

TEST_F(PthreadTest, EventFlagOpenAndClose) {
    ProsperoKernelEventFlag made = 0, opened = ~0ull, again = 0;
    ASSERT_EQ(sceKernelCreateEventFlag(&made, "shared", EvfMulti, 0, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelOpenEventFlag(nullptr, "shared"), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelOpenEventFlag(&opened, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelOpenEventFlag(&opened, "12345678901234567890123456789012"),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(sceKernelOpenEventFlag(&opened, "other"), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(opened, ~0ull) << "untouched";

    // Another handle for the same event flag.
    using OpenFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEventFlag*, const char*);
    using CloseFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEventFlag);
    const auto open = Libkernel<OpenFn>("1vDaenmJtyA");
    const auto close = Libkernel<CloseFn>("s9-RaxukuzQ");
    ASSERT_EQ(open(&opened, "shared"), PROSPERO_OK);
    EXPECT_NE(opened, made);
    EXPECT_EQ(opened >> 32, 0u);
    EXPECT_EQ(sceKernelSetEventFlag(opened, 1), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollEventFlag(made, 1, EvfAnd | EvfClearAll, nullptr), PROSPERO_OK);

    // Closing one leaves the event flag, and a thread waiting by that handle.
    EvfWaiter waiter{.ef = opened};
    const auto thread = StartWaiter(waiter);
    EXPECT_EQ(close(opened), PROSPERO_OK);
    EXPECT_EQ(close(opened), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelSetEventFlag(opened, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(waiter.result.load(), 1);
    EXPECT_EQ(sceKernelSetEventFlag(made, 1), PROSPERO_OK);
    Join(thread);
    EXPECT_EQ(waiter.result.load(), PROSPERO_OK);

    // The handle it was made with is deleted, not closed.
    EXPECT_EQ(close(made), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(close(0), PROSPERO_KERNEL_ERROR_ESRCH);

    // Deleted, it is gone by its name and by its other handles, which can still be closed.
    ASSERT_EQ(open(&opened, "shared"), PROSPERO_OK);
    EXPECT_EQ(sceKernelDeleteEventFlag(made), PROSPERO_OK);
    EXPECT_EQ(sceKernelSetEventFlag(opened, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(open(&again, "shared"), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(close(opened), PROSPERO_OK);

    // A handle that was opened and is made again isn't an opened one.
    ASSERT_EQ(sceKernelCreateEventFlag(&made, "new", 0, 0, nullptr), PROSPERO_OK);
    ASSERT_EQ(sceKernelCreateEventFlag(&again, "newer", 0, 0, nullptr), PROSPERO_OK);
    EXPECT_EQ(close(made), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(close(again), PROSPERO_KERNEL_ERROR_ESRCH);
}

TEST_F(PthreadTest, SemaHandleIs64Bits) {
    // The game's variable is written whole, and only its lower half is the handle.
    ProsperoKernelSema sema = ~0ull;
    ASSERT_EQ(sceKernelCreateSema(&sema, "wide", 1, 1, 2, nullptr), PROSPERO_OK);
    EXPECT_EQ(sema, 1u);
    const ProsperoKernelSema upper = sema | 0xFFFFFFFF00000000;
    EXPECT_EQ(sceKernelWaitSema(upper, 1, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollSema(upper, 1), PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(sceKernelSignalSema(upper, 1), PROSPERO_OK);
    EXPECT_EQ(sceKernelCancelSema(upper, 0, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelDeleteSema(upper), PROSPERO_OK);
    EXPECT_EQ(sceKernelDeleteSema(sema), PROSPERO_KERNEL_ERROR_ESRCH);
}

namespace {

using PrioSetFn = s32(PS5_SYSV_ABI*)(PthreadT, int);
using PrioGetFn = s32(PS5_SYSV_ABI*)(PthreadT, int*);
using SchedSetFn = s32(PS5_SYSV_ABI*)(PthreadT, SchedPolicy, const SchedParam*);
using SchedGetFn = s32(PS5_SYSV_ABI*)(PthreadT, SchedPolicy*, SchedParam*);
using MaskSetFn = s32(PS5_SYSV_ABI*)(PthreadT, u64);
using MaskGetFn = s32(PS5_SYSV_ABI*)(PthreadT, u64*);
using CurrentCpuFn = s32(PS5_SYSV_ABI*)();

s32 SetPrio(PthreadT thread, int prio) {
    return Libkernel<PrioSetFn>("W0Hpm2X0uPE")(thread, prio);
}
int PrioOf(PthreadT thread) {
    int prio = -1;
    EXPECT_EQ(Libkernel<PrioGetFn>("1tKyG7RlMJo")(thread, &prio), PROSPERO_OK);
    return prio;
}
s32 SetMask(PthreadT thread, u64 mask) {
    return Libkernel<MaskSetFn>("bt3CTBKmGyI")(thread, mask);
}
u64 MaskOf(PthreadT thread) {
    u64 mask = 0;
    EXPECT_EQ(Libkernel<MaskGetFn>("rcrVFJsQWRY")(thread, &mask), PROSPERO_OK);
    return mask;
}

} // namespace

TEST_F(PthreadTest, PriorityAndScheduling) {
    RunMain([](void*) PS5_SYSV_ABI -> void* {
        const PthreadT self = Self()();
        EXPECT_EQ(PrioOf(self), 700);
        EXPECT_EQ(SetPrio(self, 256), PROSPERO_OK);
        EXPECT_EQ(SetPrio(self, 767), PROSPERO_OK);
        EXPECT_EQ(PrioOf(self), 767);
        for (const int bad : {255, 768, 0, -1}) {
            EXPECT_EQ(SetPrio(self, bad), PROSPERO_KERNEL_ERROR_EINVAL) << bad;
        }
        EXPECT_EQ(PrioOf(self), 767) << "kept";

        // Not a thread: get says so of a null one too.
        const auto bogus = reinterpret_cast<PthreadT>(0x1000);
        int prio = 5;
        const auto get = Libkernel<PrioGetFn>("1tKyG7RlMJo");
        EXPECT_EQ(get(nullptr, &prio), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(get(bogus, &prio), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(prio, 5) << "untouched";
        EXPECT_EQ(SetPrio(nullptr, 700), PROSPERO_KERNEL_ERROR_EINVAL);
        EXPECT_EQ(SetPrio(bogus, 700), PROSPERO_KERNEL_ERROR_ESRCH);
        using PosixGetFn = s32(PS5_SYSV_ABI*)(PthreadT);
        const auto posix_get = Libkernel<PosixGetFn>("aO+WS2xWuo4", "libScePosix");
        EXPECT_EQ(posix_get(self), 767);
        EXPECT_EQ(posix_get(bogus), -1);
        EXPECT_EQ(*__Error(), POSIX_ESRCH);

        // Fifo and round-robin only.
        const auto set_sched = Libkernel<SchedSetFn>("oIRFTjoILbg");
        const auto get_sched = Libkernel<SchedGetFn>("P41kTWUS3EI");
        SchedParam param{300};
        EXPECT_EQ(set_sched(self, SchedPolicy::RoundRobin, &param), PROSPERO_OK);
        for (const auto policy : {SchedPolicy::Other, SchedPolicy{0}, SchedPolicy{4}}) {
            EXPECT_EQ(set_sched(self, policy, &param), PROSPERO_KERNEL_ERROR_EINVAL);
        }
        param.sched_priority = 900;
        EXPECT_EQ(set_sched(self, SchedPolicy::Fifo, &param), PROSPERO_KERNEL_ERROR_EINVAL);
        SchedPolicy policy{};
        EXPECT_EQ(get_sched(self, &policy, &param), PROSPERO_OK);
        EXPECT_EQ(policy, SchedPolicy::RoundRobin);
        EXPECT_EQ(param.sched_priority, 300);
        EXPECT_EQ(get_sched(self, nullptr, &param), PROSPERO_KERNEL_ERROR_EINVAL);

        using LimitFn = s32(PS5_SYSV_ABI*)(SchedPolicy);
        const auto max = Libkernel<LimitFn>("CBNtXOoef-E", "libScePosix");
        const auto min = Libkernel<LimitFn>("m0iS6jNsXds");
        EXPECT_EQ(max(SchedPolicy::Fifo), 767);
        EXPECT_EQ(min(SchedPolicy::RoundRobin), 256);
        EXPECT_EQ(max(SchedPolicy::Other), -1);

        // A child inherits it.
        PthreadT child = nullptr;
        EXPECT_EQ(posix_pthread_create_name_np(&child, nullptr, Guest(RETURN_ARG), nullptr,
                                               GuestName("Child")),
                  0);
        EXPECT_EQ(child->attr.prio, 300);
        Join(child);
        return nullptr;
    });
}

TEST_F(PthreadTest, AffinityOfThreads) {
    RunMain([](void*) PS5_SYSV_ABI -> void* {
        const PthreadT self = Self()();
        const auto current_cpu = Libkernel<CurrentCpuFn>("g0VTBxfJyu0");
        EXPECT_EQ(MaskOf(self), 0x1FFFu) << "13 CPUs";
        EXPECT_EQ(current_cpu(), 0);
        EXPECT_EQ(SetMask(self, 1u << 5), PROSPERO_OK);
        EXPECT_EQ(MaskOf(self), 1u << 5);
        EXPECT_EQ(current_cpu(), 5) << "the one it is kept on";
        EXPECT_EQ(SetMask(self, 0), PROSPERO_KERNEL_ERROR_EINVAL);
        EXPECT_EQ(SetMask(nullptr, 1), PROSPERO_KERNEL_ERROR_EINVAL);
        EXPECT_EQ(SetMask(reinterpret_cast<PthreadT>(0x1000), 1), PROSPERO_KERNEL_ERROR_ESRCH);
        EXPECT_EQ(MaskOf(self), 1u << 5) << "kept";

        // The whole set is written, and nothing past it.
        using CpusetGetFn = s32(PS5_SYSV_ABI*)(PthreadT, size_t, Cpuset*);
        const auto get = Libkernel<CpusetGetFn>("Jb2uGFMr688");
        std::array<u64, 3> set{~0ull, ~0ull, ~0ull};
        auto* cpuset = reinterpret_cast<Cpuset*>(set.data());
        EXPECT_EQ(get(self, 4, cpuset), POSIX_ERANGE);
        EXPECT_EQ(get(self, 16, cpuset), 0);
        EXPECT_EQ(set, (std::array<u64, 3>{1u << 5, 0, ~0ull}));

        // A child has its creator's, or its attributes'.
        const auto child_mask = [](PthreadAttrT* attr) {
            PthreadT child = nullptr;
            void* mask = nullptr;
            EXPECT_EQ(posix_pthread_create_name_np(
                          &child, attr,
                          [](void*) PS5_SYSV_ABI -> void* {
                              return reinterpret_cast<void*>(MaskOf(Self()()));
                          },
                          nullptr, GuestName("Child")),
                      0);
            EXPECT_EQ(posix_pthread_join(child, &mask), 0);
            return reinterpret_cast<u64>(mask);
        };
        EXPECT_EQ(child_mask(nullptr), 1u << 5);
        PthreadAttrT attr = nullptr;
        AttrInit(&attr);
        EXPECT_EQ(child_mask(&attr), 1u << 5);
        SetAffinity(&attr, 0x6);
        EXPECT_EQ(child_mask(&attr), 0x6u);
        EXPECT_EQ(AttrGet(self, &attr), PROSPERO_OK);
        u64 mask = 0;
        GetAffinity(&attr, &mask);
        EXPECT_EQ(mask, 1u << 5);
        EXPECT_EQ(AttrDestroy(&attr), PROSPERO_OK);

        // Both at once.
        using BestEffortFn = s32(PS5_SYSV_ABI*)(PthreadT, int, u64);
        const auto best_effort = Libkernel<BestEffortFn>("i3tB6CuvHb4");
        EXPECT_EQ(best_effort(self, 760, 0), PROSPERO_KERNEL_ERROR_EINVAL);
        EXPECT_EQ(PrioOf(self), 700);
        EXPECT_EQ(best_effort(self, 760, 0x3), PROSPERO_OK);
        EXPECT_EQ(PrioOf(self), 760);
        EXPECT_EQ(MaskOf(self), 0x3u);
        return nullptr;
    });
}

TEST_F(PthreadTest, PriorityOrdersWakes) {
    // Threads that set their own priority, as a game does, then wait.
    struct Waiter {
        ProsperoKernelEventFlag ef;
        int prio;
        std::atomic<int>* order;
        std::atomic<bool> ready{false};
        int woke_as = -1;
    };
    const auto ef = MakeEvf(EvfPrio | EvfMulti);
    std::atomic<int> order = 0;
    Waiter low{.ef = ef, .prio = 750, .order = &order},
        high{.ef = ef, .prio = 300, .order = &order};
    std::vector<PthreadT> threads;
    for (auto* waiter : {&low, &high}) {
        ASSERT_EQ(posix_pthread_create_name_np(
                      &threads.emplace_back(), nullptr,
                      [](void* arg) PS5_SYSV_ABI -> void* {
                          auto& waiter = *static_cast<Waiter*>(arg);
                          EXPECT_EQ(SetPrio(Self()(), waiter.prio), PROSPERO_OK);
                          waiter.ready = true;
                          waiter.ready.notify_all();
                          EXPECT_EQ(sceKernelWaitEventFlag(waiter.ef, 1, EvfOr | EvfClearPat,
                                                           nullptr, nullptr),
                                    PROSPERO_OK);
                          waiter.woke_as = (*waiter.order)++;
                          return nullptr;
                      },
                      waiter, GuestName("Prio")),
                  0);
        waiter->ready.wait(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    // From another thread too.
    EXPECT_EQ(PrioOf(threads[0]), 750);
    EXPECT_EQ(SetPrio(threads[0], 760), PROSPERO_OK);
    EXPECT_EQ(PrioOf(threads[0]), 760);
    EXPECT_EQ(sceKernelSetEventFlag(ef, 1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(sceKernelSetEventFlag(ef, 1), PROSPERO_OK);
    for (const auto thread : threads) {
        Join(thread);
    }
    EXPECT_EQ(high.woke_as, 0);
    EXPECT_EQ(low.woke_as, 1);
}

namespace {

// A barrier or a spinlock: a pointer in the game's memory.
using HandleT = void*;
using HandleFn = s32(PS5_SYSV_ABI*)(HandleT*);
using HandleIntFn = s32(PS5_SYSV_ABI*)(HandleT*, s32);
using HandleOutFn = s32(PS5_SYSV_ABI*)(HandleT*, s32*);
using HandleNameFn = s32(PS5_SYSV_ABI*)(HandleT*, const char*);
using BarrierInitFn = s32(PS5_SYSV_ABI*)(HandleT*, const HandleT*, u32, const char*);

s32 BarrierInit(HandleT* barrier, u32 count, const char* name = nullptr) {
    return Libkernel<BarrierInitFn>("5dgOEPsEGqw")(barrier, nullptr, count, name);
}
s32 BarrierWait(HandleT* barrier) {
    return Libkernel<HandleFn>("t9vVyTglqHQ")(barrier);
}
s32 BarrierDestroy(HandleT* barrier) {
    return Libkernel<HandleFn>("HudB2Jv2MPY")(barrier);
}

PthreadT Start(PthreadEntryFunc entry, void* arg, const char* name) {
    PthreadT thread = nullptr;
    EXPECT_EQ(posix_pthread_create_name_np(&thread, nullptr, entry, arg, GuestName(name)), 0);
    return thread;
}

} // namespace

TEST_F(PthreadTest, BarrierChecks) {
    HandleT barrier = nullptr;
    EXPECT_EQ(BarrierInit(&barrier, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(BarrierInit(nullptr, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(BarrierWait(&barrier), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(BarrierDestroy(&barrier), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<HandleFn>("CawZgCYqXWk", "libScePosix")(&barrier), POSIX_EINVAL);

    // Alone, it is the last to arrive every time, which isn't an error.
    ASSERT_EQ(BarrierInit(&barrier, 1), PROSPERO_OK);
    EXPECT_EQ(BarrierWait(&barrier), -1);
    EXPECT_EQ(BarrierWait(&barrier), -1);
    const auto set_name = Libkernel<HandleNameFn>("WwRRAkhjARM");
    EXPECT_EQ(set_name(&barrier, "name"), 0);
    EXPECT_EQ(set_name(&barrier, "again"), POSIX_EAGAIN);
    EXPECT_EQ(BarrierDestroy(&barrier), PROSPERO_OK);
    EXPECT_EQ(barrier, nullptr);
    ASSERT_EQ(BarrierInit(&barrier, 1, "named"), PROSPERO_OK);
    EXPECT_EQ(set_name(&barrier, "again"), POSIX_EAGAIN);
    EXPECT_EQ(BarrierDestroy(&barrier), PROSPERO_OK);

    HandleT attr = nullptr;
    s32 pshared = -1;
    EXPECT_EQ(Libkernel<HandleFn>("SDkV9xhINKI")(&attr), PROSPERO_OK);
    EXPECT_EQ(Libkernel<HandleIntFn>("NpfpcLf5PYM")(&attr, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Libkernel<HandleIntFn>("NpfpcLf5PYM")(&attr, 0), PROSPERO_OK);
    EXPECT_EQ(Libkernel<HandleOutFn>("SkutDtgqJ9g")(&attr, &pshared), PROSPERO_OK);
    EXPECT_EQ(pshared, 0);
    EXPECT_EQ(Libkernel<HandleFn>("oT-j4DqJHY8")(&attr), PROSPERO_OK);
    EXPECT_EQ(Libkernel<HandleFn>("oT-j4DqJHY8")(&attr), PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(PthreadTest, BarrierHoldsThreadsTogether) {
    static constexpr int Threads = 4, Rounds = 500;
    struct State {
        HandleT barrier = nullptr;
        std::atomic<int> arrived = 0;
        std::atomic<int> serial = 0;
        std::atomic<int> early = 0;
    } state;
    ASSERT_EQ(BarrierInit(&state.barrier, Threads), PROSPERO_OK);
    const auto body = [](void* arg) PS5_SYSV_ABI -> void* {
        auto& state = *static_cast<State*>(arg);
        for (int i = 1; i <= Rounds; i++) {
            state.arrived++;
            const s32 ret = BarrierWait(&state.barrier);
            if (state.arrived < i * Threads) {
                state.early++;
            }
            if (ret == -1) {
                state.serial++;
            } else {
                EXPECT_EQ(ret, 0);
            }
            // Back together before the next round adds to the count.
            BarrierWait(&state.barrier);
        }
        return nullptr;
    };
    std::vector<PthreadT> threads;
    for (int i = 0; i < Threads - 1; i++) {
        threads.push_back(Start(body, &state, "Barrier"));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(state.serial, 0) << "one is missing";
    EXPECT_EQ(BarrierDestroy(&state.barrier), PROSPERO_KERNEL_ERROR_EBUSY);
    threads.push_back(Start(body, &state, "Barrier"));
    for (const auto thread : threads) {
        Join(thread);
    }
    EXPECT_EQ(state.early, 0);
    EXPECT_EQ(state.serial, Rounds) << "one each round";
    EXPECT_EQ(BarrierDestroy(&state.barrier), PROSPERO_OK);
}

TEST_F(PthreadTest, BarrierDestroyedByTheLast) {
    // The last to arrive may destroy it while the others are still leaving.
    const auto body = [](void* arg) PS5_SYSV_ABI -> void* {
        auto* barrier = static_cast<HandleT*>(arg);
        if (BarrierWait(barrier) == -1) {
            EXPECT_EQ(BarrierDestroy(barrier), PROSPERO_OK);
        }
        return nullptr;
    };
    const char* name = GuestName("Last");
    for (int i = 0; i < 100; i++) {
        HandleT barrier = nullptr;
        ASSERT_EQ(BarrierInit(&barrier, 3), PROSPERO_OK);
        std::vector<PthreadT> threads(3);
        for (auto& thread : threads) {
            ASSERT_EQ(posix_pthread_create_name_np(&thread, nullptr, body, &barrier, name), 0);
        }
        for (const auto thread : threads) {
            Join(thread);
        }
        EXPECT_EQ(barrier, nullptr);
    }
}

TEST_F(PthreadTest, Spinlocks) {
    static HandleFn lock, trylock, unlock;
    lock = Libkernel<HandleFn>("pw+70ClLYlY");
    trylock = Libkernel<HandleFn>("rCTGkBIHfPY");
    unlock = Libkernel<HandleFn>("LEfMMCT+SlM");
    const auto init = Libkernel<HandleIntFn>("ZMn3clnAGBA");
    const auto destroy = Libkernel<HandleFn>("IJIggoPZExk");
    struct State {
        HandleT spin = nullptr;
        int count = 0;
    } state;
    EXPECT_EQ(init(&state.spin, 1), POSIX_EINVAL);
    for (const auto call : {lock, trylock, unlock, destroy}) {
        EXPECT_EQ(call(&state.spin), POSIX_EINVAL);
    }
    ASSERT_EQ(init(&state.spin, 0), 0);
    RunMain(
        [](void* arg) PS5_SYSV_ABI -> void* {
            auto& state = *static_cast<State*>(arg);
            EXPECT_EQ(unlock(&state.spin), POSIX_EPERM) << "nobody has it";
            EXPECT_EQ(lock(&state.spin), 0);
            EXPECT_EQ(trylock(&state.spin), POSIX_EBUSY) << "its owner too";
            Join(Start(
                [](void* arg) PS5_SYSV_ABI -> void* {
                    auto& state = *static_cast<State*>(arg);
                    EXPECT_EQ(trylock(&state.spin), POSIX_EBUSY);
                    EXPECT_EQ(unlock(&state.spin), POSIX_EPERM) << "not its own";
                    return nullptr;
                },
                arg, "Other"));
            EXPECT_EQ(unlock(&state.spin), 0);
            EXPECT_EQ(trylock(&state.spin), 0);
            EXPECT_EQ(unlock(&state.spin), 0);
            return nullptr;
        },
        &state);
    constexpr int Threads = 4;
    static constexpr int Rounds = 20000;
    std::vector<PthreadT> threads;
    for (int i = 0; i < Threads; i++) {
        threads.push_back(Start(
            [](void* arg) PS5_SYSV_ABI -> void* {
                auto& state = *static_cast<State*>(arg);
                for (int i = 0; i < Rounds; i++) {
                    lock(&state.spin);
                    state.count++;
                    unlock(&state.spin);
                }
                return nullptr;
            },
            &state, "Spin"));
    }
    for (const auto thread : threads) {
        Join(thread);
    }
    EXPECT_EQ(state.count, Threads * Rounds);
    EXPECT_EQ(destroy(&state.spin), 0);
    EXPECT_EQ(state.spin, nullptr);
}

TEST_F(PthreadTest, TimedJoin) {
    using TimedJoinFn = s32(PS5_SYSV_ABI*)(PthreadT, void**, const ProsperoKernelTimespec*);
    const auto timed_join = Libkernel<TimedJoinFn>("HLUSF4Oi7Pc");
    PthreadSem stop{};
    ASSERT_EQ(SemInit(&stop, 0, 0), PROSPERO_OK);
    const auto thread = Start(
        [](void* arg) PS5_SYSV_ABI -> void* {
            SemWait(static_cast<PthreadSem*>(arg));
            return reinterpret_cast<void*>(0x77);
        },
        &stop, "Timed");
    void* ret = nullptr;
    const ProsperoKernelTimespec past{1, 0}, bad{1, 1000000000}, negative{-1, 0},
        forever{std::numeric_limits<s64>::max(), 0};
    for (const auto* time :
         std::initializer_list<const ProsperoKernelTimespec*>{nullptr, &bad, &negative}) {
        EXPECT_EQ(timed_join(thread, &ret, time), PROSPERO_KERNEL_ERROR_EINVAL);
    }
    EXPECT_EQ(timed_join(thread, &ret, &past), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(timed_join(thread, &ret, &past), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "it has no joiner left";
    EXPECT_EQ(ret, nullptr) << "untouched";
    EXPECT_EQ(SemPost(&stop), PROSPERO_OK);
    EXPECT_EQ(timed_join(thread, &ret, &forever), PROSPERO_OK);
    EXPECT_EQ(ret, reinterpret_cast<void*>(0x77));
}

TEST_F(PthreadTest, SemaOpenAndClose) {
    using OpenFn = s32(PS5_SYSV_ABI*)(ProsperoKernelSema*, const char*);
    using CloseFn = s32(PS5_SYSV_ABI*)(ProsperoKernelSema);
    const auto open = Libkernel<OpenFn>("MwhHNKdBXq8");
    const auto close = Libkernel<CloseFn>("HBkUky2PZPA");
    ProsperoKernelSema made = 0, opened = ~0ull;
    ASSERT_EQ(sceKernelCreateSema(&made, "shared", 1, 0, 5, nullptr), PROSPERO_OK);
    EXPECT_EQ(open(&opened, "other"), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(open(nullptr, "shared"), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(opened, ~0ull) << "untouched";
    ASSERT_EQ(open(&opened, "shared"), PROSPERO_OK);
    EXPECT_NE(opened, made);
    EXPECT_EQ(sceKernelSignalSema(opened, 1), PROSPERO_OK);
    EXPECT_EQ(sceKernelPollSema(made, 1), PROSPERO_OK);
    EXPECT_EQ(close(made), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(close(opened), PROSPERO_OK);
    EXPECT_EQ(close(opened), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(sceKernelSignalSema(opened, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    ASSERT_EQ(open(&opened, "shared"), PROSPERO_OK);
    EXPECT_EQ(sceKernelDeleteSema(made), PROSPERO_OK);
    EXPECT_EQ(sceKernelSignalSema(opened, 1), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(open(&made, "shared"), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(close(opened), PROSPERO_OK);
}

TEST_F(PthreadTest, NamedSems) {
    using SemOpenFn = PthreadSem*(PS5_SYSV_ABI*)(const char*, s32, u32, u32);
    using SemNameFn = s32(PS5_SYSV_ABI*)(const char*);
    const auto open = Libkernel<SemOpenFn>("+P6FRnQJc1E");
    const auto close = Libkernel<SemFn>("5gXnxR+pdUo");
    const auto unlink = Libkernel<SemNameFn>("OiunYlyJUvc", "libScePosix");
    constexpr s32 Creat = 0x200, Excl = 0x800;
    const auto fails = [&](const char* name, s32 flags, s32 error) {
        *__Error() = 0;
        EXPECT_EQ(open(name, flags, 0777, 1), nullptr);
        EXPECT_EQ(*__Error(), error);
    };
    fails("name", Creat, POSIX_EINVAL);
    fails("/name", Creat | 1, POSIX_EINVAL);
    fails("/name", 0, POSIX_ENOENT);
    const std::string longest(1014, 'n');
    fails(("/" + longest + "nn").c_str(), Creat, POSIX_ENAMETOOLONG);

    PthreadSem* sem = open("/name", Creat | Excl, 0777, 2);
    ASSERT_NE(sem, nullptr);
    EXPECT_EQ(sem->flags, 3u);
    // Open already: the same one, whatever the flags and the value.
    EXPECT_EQ(open("/name", Creat | Excl, 0777, 7), sem);
    EXPECT_EQ(SemWait(sem), PROSPERO_OK);
    EXPECT_EQ(SemDestroy(sem), PROSPERO_KERNEL_ERROR_EINVAL) << "it is closed instead";
    EXPECT_EQ(close(sem), 0);
    EXPECT_EQ(close(sem), 0);
    EXPECT_EQ(close(sem), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);

    // Its count is kept while it is closed.
    fails("/name", Creat | Excl, POSIX_EEXIST);
    sem = open("/name", 0, 0, 0);
    ASSERT_NE(sem, nullptr);
    s32 value = -1;
    EXPECT_EQ(SemGetvalue(sem, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);

    // Unlinked, it stays for those that have it open.
    EXPECT_EQ(unlink("/name"), 0);
    EXPECT_EQ(unlink("/name"), -1);
    EXPECT_EQ(*__Error(), POSIX_ENOENT);
    EXPECT_EQ(unlink("name"), -1);
    EXPECT_EQ(*__Error(), POSIX_ENOENT);
    EXPECT_EQ(SemWait(sem), PROSPERO_OK);
    EXPECT_EQ(close(sem), 0);
    fails("/name", 0, POSIX_ENOENT);

    PthreadSem unnamed{};
    ASSERT_EQ(SemInit(&unnamed, 0, 0), PROSPERO_OK);
    EXPECT_EQ(close(&unnamed), -1);
}

namespace {

using SyncWaitFn = s32(PS5_SYSV_ABI*)(const void*, u32, u32*, const char*);
using SyncWakeFn = s32(PS5_SYSV_ABI*)(const void*, s32);

SyncWaitFn SyncWait() {
    return Libkernel<SyncWaitFn>("Hc4CaR6JBL0", "libkernel_sync_on_address");
}
SyncWakeFn SyncWake() {
    return Libkernel<SyncWakeFn>("q2y-wDIVWZA", "libkernel_sync_on_address");
}

// A guest thread waiting for a word to change.
struct AddressWait {
    std::atomic<u32>* word = nullptr;
    u32* timeout = nullptr;
    std::atomic<s32> result{1};
    std::atomic<int>* order = nullptr;
    int woke_as = -1;
};

void* PS5_SYSV_ABI WaitOnWord(void* arg) {
    auto& wait = *static_cast<AddressWait*>(arg);
    const s32 result = SyncWait()(wait.word, wait.word->load(), wait.timeout, "word");
    if (wait.order != nullptr) {
        wait.woke_as = (*wait.order)++;
    }
    wait.result = result;
    return nullptr;
}

PthreadT StartAddressWait(AddressWait& wait) {
    PthreadT thread = nullptr;
    EXPECT_EQ(posix_pthread_create_name_np(&thread, nullptr, WaitOnWord, &wait, nullptr), 0);
    // Into the wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return thread;
}

} // namespace

TEST_F(PthreadTest, SyncOnAddressChecks) {
    using namespace std::chrono;
    std::atomic<u32> word{5};
    u32 timeout = 2000;
    EXPECT_EQ(SyncWait()(&word, 4, &timeout, "word"), PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(SyncWait()(&word, 4, nullptr, nullptr), PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(SyncWait()(nullptr, 0, &timeout, "word"), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(timeout, 2000u) << "untouched";
    const auto start = steady_clock::now();
    EXPECT_EQ(SyncWait()(&word, 5, &timeout, "word"), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_GE(steady_clock::now() - start, microseconds(1900));
    EXPECT_EQ(timeout, 0u);
    EXPECT_EQ(SyncWait()(&word, 5, &timeout, "word"), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(SyncWake()(&word, 1), 0) << "the waits that timed out are gone";
}

TEST_F(PthreadTest, SyncOnAddressComparesItsSize) {
    alignas(8) const u64 value = 0x1122334455667788;
    u32 timeout = 1000;
    const auto times_out = [&](s32 result) {
        timeout = 1000;
        return result == PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    };
    EXPECT_TRUE(times_out(sceKernelSyncOnAddressWait8(&value, 0x88, &timeout, nullptr)));
    EXPECT_TRUE(times_out(sceKernelSyncOnAddressWait16(&value, 0x7788, &timeout, nullptr)));
    EXPECT_TRUE(times_out(sceKernelSyncOnAddressWait32(&value, 0x55667788, &timeout, nullptr)));
    EXPECT_TRUE(times_out(sceKernelSyncOnAddressWait(&value, 0x55667788, &timeout, nullptr)));
    EXPECT_TRUE(times_out(sceKernelSyncOnAddressWait64(&value, value, &timeout, nullptr)));
    EXPECT_EQ(sceKernelSyncOnAddressWait64(&value, 0x55667788, &timeout, nullptr),
              PROSPERO_KERNEL_ERROR_EAGAIN);
}

TEST_F(PthreadTest, SyncOnAddressWakesOldestFirst) {
    std::atomic<u32> word{0};
    std::atomic<u32> other{0};
    std::atomic<int> order{0};
    std::array<AddressWait, 5> waits;
    std::array<PthreadT, 5> threads;
    for (size_t i = 0; i < waits.size(); i++) {
        waits[i].word = &word;
        waits[i].order = &order;
        threads[i] = StartAddressWait(waits[i]);
    }
    EXPECT_EQ(SyncWake()(&other, 1), 0);
    EXPECT_EQ(order, 0);
    // 0, less and 1 wake one thread each.
    const std::array<s32, 3> counts{0, -1, 1};
    for (size_t i = 0; i < counts.size(); i++) {
        EXPECT_EQ(SyncWake()(&word, counts[i]), 1);
        Join(threads[i]);
        EXPECT_EQ(waits[i].woke_as, static_cast<int>(i));
        EXPECT_EQ(waits[i].result, PROSPERO_OK);
    }
    EXPECT_EQ(SyncWake()(&word, 0x7FFFFFFF), 2) << "the rest";
    Join(threads[3]);
    Join(threads[4]);
    EXPECT_EQ(SyncWake()(&word, 1), 0);
}

TEST_F(PthreadTest, SyncOnAddressGivesTheTimeLeft) {
    std::atomic<u32> word{0};
    u32 timeout = 10'000'000;
    AddressWait wait{.word = &word, .timeout = &timeout};
    const auto thread = StartAddressWait(wait);
    EXPECT_EQ(SyncWake()(&word, 1), 1);
    Join(thread);
    EXPECT_EQ(wait.result, PROSPERO_OK);
    EXPECT_GT(timeout, 0u);
    EXPECT_LT(timeout, 10'000'000u);
}

namespace {

// A thread stopped as a garbage collector stops it: the handler says it's there, then waits.
struct StopTheWorld {
    std::atomic<u32> stopped{0};
    std::atomic<u32> resume{0};
    std::atomic<u64> rsp{0};
    std::atomic<PthreadT> thread{nullptr};
    std::atomic<int> times{0};
} g_stop;

void PS5_SYSV_ABI StopHandler(s32 sig, void* context) {
    EXPECT_EQ(sig, POSIX_SIGUSR1);
    g_stop.rsp = static_cast<Ucontext*>(context)->uc_mcontext.mc_rsp;
    g_stop.thread = g_curthread;
    *__Error() = 77;
    g_stop.times++;
    g_stop.stopped = 1;
    while (g_stop.resume == 0) {
        SyncWait()(&g_stop.resume, 0, nullptr, "resume");
    }
}

bool WaitForStop() {
    for (int i = 0; i < 5000 && g_stop.stopped == 0; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return g_stop.stopped == 1;
}

void Resume() {
    g_stop.resume = 1;
    SyncWake()(&g_stop.resume, 0x7FFFFFFF);
}

// As COUNT_UNTIL_STOPPED has them.
struct SpinningThread {
    std::atomic<bool> stop{false};
    alignas(8) std::atomic<u64> count{0};
    s32 error = 0;
};
static_assert(offsetof(SpinningThread, count) == 8);

// In the game's code.
void* PS5_SYSV_ABI Spin(void* arg) {
    auto& spin = *static_cast<SpinningThread*>(arg);
    *__Error() = 5;
    Guest(COUNT_UNTIL_STOPPED)(&spin);
    spin.error = *__Error();
    return nullptr;
}

// In a function of the emulator's.
std::mutex g_host_mutex;

s32 PS5_SYSV_ABI SpinInHost(SpinningThread* spin) {
    std::scoped_lock lock{g_host_mutex};
    while (!spin->stop) {
        spin->count++;
    }
    return 0;
}

void* PS5_SYSV_ABI CallSpinInHost(void* arg) {
    using Fn = s32(PS5_SYSV_ABI*)(SpinningThread*);
    reinterpret_cast<Fn>(HleFunctionAddress<&SpinInHost>())(static_cast<SpinningThread*>(arg));
    return nullptr;
}

// A wait of a guest thread's, for what the one that made it has until end.
struct GuestWait {
    const char* name;
    std::function<void()> wait;
    std::function<void()> end;
    std::atomic<bool> ended{false};
};

void* PS5_SYSV_ABI WaitAsGuest(void* arg) {
    auto& wait = *static_cast<GuestWait*>(arg);
    wait.wait();
    wait.ended = true;
    return nullptr;
}

std::atomic<bool> g_go_on{false};

void* PS5_SYSV_ABI SleepUntilGoOn(void*) {
    while (!g_go_on) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return nullptr;
}

PthreadOnce g_interrupted_once{};

void PS5_SYSV_ABI OnceRoutine() {
    SleepUntilGoOn(nullptr);
}

void* PS5_SYSV_ABI RunOnce(void*) {
    Once()(&g_interrupted_once, OnceRoutine);
    return nullptr;
}

PthreadT StartGuest(PthreadEntryFunc start, void* arg = nullptr) {
    PthreadT thread = nullptr;
    EXPECT_EQ(posix_pthread_create_name_np(&thread, nullptr, start, arg, nullptr), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return thread;
}

// It stops in the wait, then goes on waiting.
void InterruptWait(GuestWait wait_for) {
    SCOPED_TRACE(wait_for.name);
    g_stop.stopped = g_stop.resume = 0;
    const PthreadT thread = StartGuest(WaitAsGuest, &wait_for);
    EXPECT_EQ(sceKernelRaiseException(thread, POSIX_SIGUSR1), PROSPERO_OK);
    EXPECT_TRUE(WaitForStop());
    Resume();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(wait_for.ended);
    wait_for.end();
    EXPECT_EQ(Join()(thread, nullptr), 0);
}

void* PS5_SYSV_ABI InterruptsWaits(void*) {
    PthreadMutexT mutex = nullptr;
    EXPECT_EQ(posix_pthread_mutex_init(&mutex, nullptr), 0);
    EXPECT_EQ(posix_pthread_mutex_lock(&mutex), 0);
    InterruptWait({"mutex",
                   [&] {
                       EXPECT_EQ(posix_pthread_mutex_lock(&mutex), 0);
                       EXPECT_EQ(posix_pthread_mutex_unlock(&mutex), 0);
                   },
                   [&] { EXPECT_EQ(posix_pthread_mutex_unlock(&mutex), 0); }});
    EXPECT_EQ(posix_pthread_mutex_destroy(&mutex), 0);

    PthreadRwlockT rwlock = nullptr;
    const auto unlock = Libkernel<RwlockFn>("EgmLo6EWgso");
    for (const char* lock : {"iGjsr1WAtI0", "sIlRvQqsN2Y"}) {
        EXPECT_EQ(Libkernel<RwlockFn>("sIlRvQqsN2Y")(&rwlock), 0);
        InterruptWait({lock,
                       [&] {
                           EXPECT_EQ(Libkernel<RwlockFn>(lock)(&rwlock), 0);
                           EXPECT_EQ(unlock(&rwlock), 0);
                       },
                       [&] { EXPECT_EQ(unlock(&rwlock), 0); }});
    }

    using SpinFn = s32(PS5_SYSV_ABI*)(void**);
    void* spinlock = nullptr;
    EXPECT_EQ((Libkernel<s32(PS5_SYSV_ABI*)(void**, s32)>("ZMn3clnAGBA")(&spinlock, 0)), 0);
    const auto spin_lock = Libkernel<SpinFn>("pw+70ClLYlY");
    const auto spin_unlock = Libkernel<SpinFn>("LEfMMCT+SlM");
    EXPECT_EQ(spin_lock(&spinlock), 0);
    InterruptWait({"spinlock",
                   [&] {
                       EXPECT_EQ(spin_lock(&spinlock), 0);
                       EXPECT_EQ(spin_unlock(&spinlock), 0);
                   },
                   [&] { EXPECT_EQ(spin_unlock(&spinlock), 0); }});
    EXPECT_EQ(Libkernel<SpinFn>("IJIggoPZExk")(&spinlock), 0);

    g_go_on = false;
    g_interrupted_once.state = PthreadOnceState::NeverDone;
    PthreadT other = StartGuest(RunOnce);
    InterruptWait({"once", [] { RunOnce(nullptr); }, [] { g_go_on = true; }});
    EXPECT_EQ(Join()(other, nullptr), 0);

    g_go_on = false;
    other = StartGuest(SleepUntilGoOn);
    InterruptWait({"join", [&] { EXPECT_EQ(Join()(other, nullptr), 0); }, [] { g_go_on = true; }});

    ProsperoKernelEqueue equeue{};
    EXPECT_EQ(sceKernelCreateEqueue(&equeue, "interrupted"), PROSPERO_OK);
    InterruptWait({"equeue",
                   [&] {
                       ProsperoKernelEvent event{};
                       int count = 0;
                       EXPECT_EQ(sceKernelWaitEqueue(equeue, &event, 1, &count, nullptr),
                                 PROSPERO_KERNEL_ERROR_EBADF);
                   },
                   [&] { EXPECT_EQ(sceKernelDeleteEqueue(equeue), PROSPERO_OK); }});
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, RaisedExceptionsStopAThread) {
    ResetExceptionHandlers();
    EXPECT_EQ(sceKernelInstallExceptionHandler(2, StopHandler), PROSPERO_KERNEL_ERROR_EINVAL);
    ASSERT_EQ(sceKernelInstallExceptionHandler(POSIX_SIGUSR1, StopHandler), PROSPERO_OK);
    EXPECT_EQ(sceKernelInstallExceptionHandler(POSIX_SIGUSR1, StopHandler),
              PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(sceKernelRaiseException(nullptr, POSIX_SIGUSR1), PROSPERO_KERNEL_ERROR_ESRCH);

    // One that runs doesn't get further until it's resumed.
    g_stop.stopped = g_stop.resume = 0;
    SpinningThread spin;
    PthreadT thread = nullptr;
    ASSERT_EQ(posix_pthread_create_name_np(&thread, nullptr, Spin, &spin, nullptr), 0);
    while (spin.count == 0) {
        std::this_thread::yield();
    }
    EXPECT_EQ(sceKernelRaiseException(thread, POSIX_SIGSEGV), PROSPERO_KERNEL_ERROR_EINVAL);
    ASSERT_EQ(sceKernelRaiseException(thread, POSIX_SIGUSR1), PROSPERO_OK);
    ASSERT_TRUE(WaitForStop());
    EXPECT_EQ(g_stop.thread, thread);
    const auto stack = reinterpret_cast<u64>(thread->attr.stackaddr_attr);
    EXPECT_GT(g_stop.rsp, stack);
    EXPECT_LT(g_stop.rsp, stack + thread->attr.stacksize_attr);
    const u64 count = spin.count;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(spin.count, count);
    Resume();
    while (spin.count == count) {
        std::this_thread::yield();
    }
    spin.stop = true;
    Join(thread);
    EXPECT_EQ(spin.error, 5) << "the handler's errno isn't the thread's";

    // One that waits goes on waiting.
    g_stop.stopped = g_stop.resume = 0;
    std::atomic<u32> word{0};
    AddressWait wait{.word = &word};
    thread = StartAddressWait(wait);
    ASSERT_EQ(sceKernelRaiseException(thread, POSIX_SIGUSR1), PROSPERO_OK);
    ASSERT_TRUE(WaitForStop());
    Resume();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(wait.result, 1) << "still in it";
    EXPECT_EQ(SyncWake()(&word, 1), 1);
    Join(thread);
    EXPECT_EQ(wait.result, PROSPERO_OK);

    EXPECT_EQ(sceKernelRemoveExceptionHandler(POSIX_SIGUSR1), PROSPERO_OK);
    EXPECT_EQ(sceKernelInstallExceptionHandler(POSIX_SIGUSR1, StopHandler), PROSPERO_OK);
    ResetExceptionHandlers();
}

// A lock of the emulator's that a stopped thread has would stop the others too.
TEST_F(PthreadTest, RaisedExceptionsWaitForTheEndOfAHostCall) {
    ResetExceptionHandlers();
    ASSERT_EQ(sceKernelInstallExceptionHandler(POSIX_SIGUSR1, StopHandler), PROSPERO_OK);
    g_stop.stopped = g_stop.resume = 0;
    g_stop.times = 0;
    SpinningThread spin;
    const PthreadT thread = StartGuest(CallSpinInHost, &spin);
    EXPECT_EQ(sceKernelRaiseException(thread, POSIX_SIGUSR1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(g_stop.stopped, 0u);
    spin.stop = true;
    EXPECT_TRUE(WaitForStop());
    EXPECT_TRUE(g_host_mutex.try_lock());
    g_host_mutex.unlock();

    // Another one comes after the handler.
    EXPECT_EQ(sceKernelRaiseException(thread, POSIX_SIGUSR1), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(g_stop.times, 1);
    Resume();
    Join(thread);
    EXPECT_EQ(g_stop.times, 2);
    ResetExceptionHandlers();
}

TEST_F(PthreadTest, RaisedExceptionsInterruptWaits) {
    ResetExceptionHandlers();
    ASSERT_EQ(sceKernelInstallExceptionHandler(POSIX_SIGUSR1, StopHandler), PROSPERO_OK);
    RunMain(InterruptsWaits);
    ResetExceptionHandlers();
}

TEST_F(PthreadTest, UmtxOpWaitsAndWakes) {
    using namespace std::chrono;
    constexpr s32 WAIT = 2, WAKE = 3, WAIT_UINT = 11, WAIT_UINT_PRIVATE = 15, WAKE_PRIVATE = 16;
    constexpr s32 NWAKE_PRIVATE = 21;
    alignas(8) u64 value = 0x1122334455667788;
    ProsperoKernelTimespec time{0, 2'000'000};
    auto* time_size = reinterpret_cast<void*>(sizeof(time));

    // Another value is no error, and doesn't wait.
    EXPECT_EQ(_umtx_op(&value, WAIT, 0x55667788, nullptr, nullptr), 0);
    EXPECT_EQ(_umtx_op(&value, WAIT_UINT, 1, nullptr, nullptr), 0);
    for (const s32 op : {WAIT, WAIT_UINT, WAIT_UINT_PRIVATE}) {
        const auto start = steady_clock::now();
        *__Error() = 0;
        EXPECT_EQ(_umtx_op(&value, op, value, time_size, &time), -1);
        EXPECT_EQ(*__Error(), POSIX_ETIMEDOUT);
        EXPECT_GE(steady_clock::now() - start, microseconds(1900));
    }
    // A time that has passed.
    struct {
        ProsperoKernelTimespec time{1, 0};
        u32 flags = 1;
        u32 clock = 4;
    } absolute;
    EXPECT_EQ(_umtx_op(&value, WAIT, value, reinterpret_cast<void*>(sizeof(absolute)), &absolute),
              -1);
    EXPECT_EQ(*__Error(), POSIX_ETIMEDOUT);
    time.tv_nsec = 1'000'000'000;
    EXPECT_EQ(_umtx_op(&value, WAIT, value, time_size, &time), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
    EXPECT_EQ(_umtx_op(nullptr, WAIT, 0, nullptr, nullptr), -1);
    EXPECT_EQ(*__Error(), POSIX_EFAULT);
    EXPECT_EQ(_umtx_op(&value, 5, 0, nullptr, nullptr), -1) << "a mutex";

    void* wake_all[] = {&value};
    for (const s32 op : {WAKE, WAKE_PRIVATE, NWAKE_PRIVATE}) {
        std::atomic<bool> done{false};
        std::thread waiter{[&] {
            EXPECT_EQ(_umtx_op(&value, WAIT, 0x1122334455667788, nullptr, nullptr), 0);
            done = true;
        }};
        while (!done) {
            EXPECT_EQ(_umtx_op(op == NWAKE_PRIVATE ? static_cast<void*>(wake_all) : &value, op, 1,
                               nullptr, nullptr),
                      0);
            std::this_thread::sleep_for(milliseconds(1));
        }
        waiter.join();
    }
}

TEST_F(PthreadTest, SyncOnAddressWaitersWakeForTheNextGame) {
    std::atomic<u32> word{0};
    AddressWait wait{.word = &word};
    const auto thread = StartAddressWait(wait);
    ResetSyncOnAddress();
    Join(thread);
    EXPECT_EQ(wait.result, PROSPERO_OK);
}

// A lock made of them, as Unity's: 0 is free, 1 held, 2 held with threads waiting. A wake that got
// lost would leave a thread asleep for good.
TEST_F(PthreadTest, SyncOnAddressMakesALock) {
    struct State {
        std::atomic<u32> lock{0};
        u64 total = 0;
        SyncWaitFn wait = SyncWait();
        SyncWakeFn wake = SyncWake();
    } state;
    constexpr int Rounds = 20000;
    const auto run = [](void* arg) PS5_SYSV_ABI -> void* {
        auto& s = *static_cast<State*>(arg);
        for (int i = 0; i < Rounds; i++) {
            u32 seen = 0;
            if (!s.lock.compare_exchange_strong(seen, 1)) {
                while (s.lock.exchange(2) != 0) {
                    s.wait(&s.lock, 2, nullptr, "lock");
                }
            }
            s.total++;
            if (s.lock.exchange(0) == 2) {
                s.wake(&s.lock, 1);
            }
        }
        return nullptr;
    };
    std::array<PthreadT, 6> threads;
    for (auto& thread : threads) {
        ASSERT_EQ(posix_pthread_create_name_np(&thread, nullptr, run, &state, nullptr), 0);
    }
    for (auto* thread : threads) {
        Join(thread);
    }
    EXPECT_EQ(state.total, threads.size() * Rounds);
}

// --- The emulator's pause --------------------------------------------------------------------

namespace {

std::atomic<bool> g_pause_test_ends;
std::atomic<int> g_sleep_result;

void* PS5_SYSV_ABI CountsUntilTheEnd(void* counter) {
    while (!g_pause_test_ends) {
        static_cast<std::atomic<u64>*>(counter)->fetch_add(1);
    }
    return nullptr;
}

using NanosleepFn = s32(PS5_SYSV_ABI*)(const ProsperoKernelTimespec*, ProsperoKernelTimespec*);

void* PS5_SYSV_ABI SleepsThroughAPause(void*) {
    const ProsperoKernelTimespec time{.tv_sec = 0, .tv_nsec = 300'000'000};
    ProsperoKernelTimespec left{.tv_sec = 9, .tv_nsec = 9};
    g_sleep_result = -1;
    const s32 ret = Libkernel<NanosleepFn>("NhpspxdjEKU")(&time, &left);
    g_sleep_result = ret == 0 && left.tv_sec == 0 && left.tv_nsec == 0 ? 1 : 2;
    return nullptr;
}

} // namespace

TEST_F(PthreadTest, PausedThreadsStandStill) {
    using namespace std::chrono_literals;
    g_pause_test_ends = false;
    std::array<std::atomic<u64>, 4> counters{};
    std::array<PthreadT, 4> threads{};
    const auto create = [&](size_t i) {
        ASSERT_EQ(posix_pthread_create_name_np(&threads[i], nullptr, CountsUntilTheEnd,
                                               &counters[i], nullptr),
                  0);
    };
    const auto counts = [&] {
        return std::array<u64, 4>{counters[0], counters[1], counters[2], counters[3]};
    };
    create(0);
    create(1);
    create(2);
    while (counters[0] == 0 || counters[1] == 0 || counters[2] == 0) {
        std::this_thread::yield();
    }

    // Often, and with little between, as a second pause may find a thread still waking up.
    for (int i = 0; i < 200; i++) {
        DebugState.PauseGuestThreads();
        ASSERT_TRUE(DebugState.IsGuestThreadsPaused());
        const auto before = counts();
        std::this_thread::sleep_for(500us);
        ASSERT_EQ(counts(), before) << "pause " << i;
        DebugState.ResumeGuestThreads();
    }
    const auto resumed = counts();
    const auto until = std::chrono::steady_clock::now() + 10s;
    while ((counters[0] == resumed[0] || counters[1] == resumed[1] || counters[2] == resumed[2]) &&
           std::chrono::steady_clock::now() < until) {
        std::this_thread::yield();
    }
    for (int i = 0; i < 3; i++) {
        EXPECT_NE(counters[i], resumed[i]) << "goes on";
    }

    // A thread that starts meanwhile waits too, and twice is the same as once.
    DebugState.PauseGuestThreads();
    DebugState.PauseGuestThreads();
    create(3);
    const u64 time = sceKernelGetProcessTime();
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(counters[3], 0u);
    EXPECT_EQ(sceKernelGetProcessTime(), time) << "it stands still";
    DebugState.ResumeGuestThreads();
    DebugState.ResumeGuestThreads();
    EXPECT_LT(sceKernelGetProcessTime() - time, 100'000u) << "the pause isn't process time";

    while (counters[3] == 0 && std::chrono::steady_clock::now() < until + 10s) {
        std::this_thread::yield();
    }
    EXPECT_NE(counters[3], 0u) << "it runs once resumed";

    g_pause_test_ends = true;
    for (const auto thread : threads) {
        EXPECT_EQ(posix_pthread_join(thread, nullptr), 0);
    }
}

TEST_F(PthreadTest, PauseDoesntInterruptASleep) {
    using namespace std::chrono_literals;
    g_sleep_result = 0;
    PthreadT thread = nullptr;
    ASSERT_EQ(posix_pthread_create_name_np(&thread, nullptr, SleepsThroughAPause, nullptr, nullptr),
              0);
    while (g_sleep_result == 0) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(50ms);
    DebugState.PauseGuestThreads();
    std::this_thread::sleep_for(20ms);
    DebugState.ResumeGuestThreads();
    EXPECT_EQ(posix_pthread_join(thread, nullptr), 0);
    EXPECT_EQ(g_sleep_result, 1);
}
