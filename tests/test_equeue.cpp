// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "elf_builder.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace Core;
using namespace Libraries::Kernel;

namespace {

// The libkernel function with this NID, as the HLE libkernel exports it to the game.
template <typename F>
F Libkernel(const char* nid) {
    const auto* module = CurProc().hle_modules.FindModule("libkernel");
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            if (lib.name != "libkernel") {
                continue;
            }
            for (const auto& entry : lib.exports) {
                if (std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in libkernel";
    return nullptr;
}

using CreateFn = s32(PS5_SYSV_ABI*)(PthreadT*, const PthreadAttrT*, PthreadEntryFunc, void*,
                                    const char*);
using JoinFn = s32(PS5_SYSV_ABI*)(PthreadT, void**);

// scePthreadCreate and scePthreadJoin.
inline CreateFn Create() {
    return Libkernel<CreateFn>("6UgtwV+0zb4");
}
inline JoinFn Join() {
    return Libkernel<JoinFn>("onNY9Byn-W8");
}

using CreateEqueueFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue*, const char*);
using DeleteEqueueFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue);
using WaitEqueueFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, ProsperoKernelEvent*, int, int*,
                                        ProsperoKernelUseconds*);

inline CreateEqueueFn CreateEqueue() {
    return Libkernel<CreateEqueueFn>("D0OdFMjp46I");
}
inline DeleteEqueueFn DeleteEqueue() {
    return Libkernel<DeleteEqueueFn>("jpFjmgAC5AE");
}
inline WaitEqueueFn WaitEqueue() {
    return Libkernel<WaitEqueueFn>("fzyMKs9kim0");
}

// Waits for one event; the result, and in out how many came. Sysv, as MinGW's GCC fails on
// the call otherwise.
inline s32 PS5_SYSV_ABI WaitOne(ProsperoKernelEqueue eq, ProsperoKernelEvent* ev, int* out,
                                u32 timeout_us) {
    *out = -1;
    return WaitEqueue()(eq, ev, 1, out, &timeout_us);
}

class EqueueTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_equeue_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        game = root / fmt::format("game{}", ProcessId());
        fs::remove_all(game);
        fs::create_directories(game);
        TestElf::Ps5Module eboot;
        eboot.code = {0xC3}; // ret
        eboot.data.assign(0x200, 0);
        const auto bytes = eboot.Build();
        std::ofstream(game / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(game, "/app0", true);
        Libraries::InitHLELibs(CurProc().hle_modules);
        const std::vector<std::string> args{"/app0/eboot.bin"};
        ASSERT_EQ(KernExecve(CurProc(), "/app0/eboot.bin", args, {}, image), KernelError::Ok);
        ASSERT_EQ(SysDynlibProcessNeededAndRelocate(CurProc()), KernelError::Ok);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        ResetEqueues();
        ThrState::Instance()->Reset();
        CurProc().p_dynlib.AbortExec();
        if (image.stack.stack_size != 0) {
            memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
        }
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
    ExecveImage image{};
};

using UserEventFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, int);
using TriggerUserEventFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, int, void*);
using AddTimerFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, int, ProsperoKernelUseconds, void*);
using AddHrTimerFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, int, ProsperoKernelTimespec*, void*);
using EventU64Fn = u64(PS5_SYSV_ABI*)(const ProsperoKernelEvent*);
using EventS64Fn = s64(PS5_SYSV_ABI*)(const ProsperoKernelEvent*);
using EventIntFn = int(PS5_SYSV_ABI*)(const ProsperoKernelEvent*);
using EventPtrFn = void*(PS5_SYSV_ABI*)(const ProsperoKernelEvent*);

UserEventFn AddUserEvent() {
    return Libkernel<UserEventFn>("4R6-OvI2cEA");
}
UserEventFn AddUserEventEdge() {
    return Libkernel<UserEventFn>("WDszmSbWuDk");
}
UserEventFn DeleteUserEvent() {
    return Libkernel<UserEventFn>("LJDwdSNTnDg");
}
TriggerUserEventFn TriggerUserEvent() {
    return Libkernel<TriggerUserEventFn>("F6e0kwo4cnk");
}
AddTimerFn AddTimerEvent() {
    return Libkernel<AddTimerFn>("57ZK+ODEXWY");
}
UserEventFn DeleteTimerEvent() {
    return Libkernel<UserEventFn>("YWQFUyXIVdU");
}
AddHrTimerFn AddHrTimerEvent() {
    return Libkernel<AddHrTimerFn>("R74tt43xP6k");
}
UserEventFn DeleteHrTimerEvent() {
    return Libkernel<UserEventFn>("J+LF6LwObXU");
}

ProsperoKernelEqueue g_waited_queue = 0;

// Waits on g_waited_queue with no timeout: its result.
void* PS5_SYSV_ABI WaitsOnTheQueue(void*) {
    ProsperoKernelEvent ev{};
    int out = -1;
    const s32 result = WaitEqueue()(g_waited_queue, &ev, 1, &out, nullptr);
    return reinterpret_cast<void*>(intptr_t{result});
}

void* PS5_SYSV_ABI EventQueueUserEvents(void*) {
    // Creation errors.
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(nullptr, "q"), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateEqueue()(&eq, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(CreateEqueue()(&eq, std::string(33, 'q').c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(CreateEqueue()(&eq, std::string(32, 'q').c_str()), PROSPERO_KERNEL_ERROR_ENAMETOOLONG)
        << "32 bytes hold the terminator too";
    EXPECT_EQ(CreateEqueue()(&eq, std::string(31, 'q').c_str()), PROSPERO_OK) << "31 is the most";
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(CreateEqueue()(&eq, "user"), PROSPERO_OK);

    // Wait errors.
    ProsperoKernelEvent ev[2]{};
    int out = -1;
    u32 no_time = 0;
    EXPECT_EQ(WaitEqueue()(eq + 1000, ev, 1, &out, &no_time), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(out, 0) << "every error zeroes it";
    out = -1;
    EXPECT_EQ(WaitEqueue()(eq, nullptr, 1, &out, &no_time), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(out, 0);
    out = -1;
    EXPECT_EQ(WaitEqueue()(eq + 1000, ev, 0, &out, &no_time), PROSPERO_KERNEL_ERROR_EINVAL)
        << "the count is checked first";
    EXPECT_EQ(out, 0);
    EXPECT_EQ(WaitOne(eq, ev, &out, 0), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "a poll of nothing";
    EXPECT_EQ(out, 0);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(WaitOne(eq, ev, &out, 20'000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(19));

    // A level event: delivered at every wait until deleted, with its argument.
    EXPECT_EQ(TriggerUserEvent()(eq, 1, nullptr), PROSPERO_KERNEL_ERROR_ENOENT) << "not added";
    EXPECT_EQ(AddUserEvent()(eq + 1000, 1), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(AddUserEvent()(eq, 1), PROSPERO_OK);
    EXPECT_EQ(WaitOne(eq, ev, &out, 0), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "not triggered";
    int value = 0;
    EXPECT_EQ(TriggerUserEvent()(eq, 1, &value), PROSPERO_OK);
    for (int i = 0; i < 2; i++) {
        ev[0] = {};
        EXPECT_EQ(WaitOne(eq, ev, &out, 0), PROSPERO_OK) << i;
        EXPECT_EQ(out, 1);
        EXPECT_EQ(Libkernel<EventU64Fn>("mJ7aghmgvfc")(ev), 1u);
        EXPECT_EQ(Libkernel<EventIntFn>("23CPPI1tyBY")(ev), ProsperoKernelEvent::Filter::User);
        EXPECT_EQ(Libkernel<EventPtrFn>("vz+pg2zdopI")(ev), &value);
        EXPECT_EQ(Libkernel<EventS64Fn>("kwGyyjohI50")(ev), reinterpret_cast<intptr_t>(&value));
        EXPECT_EQ(Libkernel<EventIntFn>("Uu-iDFC9aUc")(ev), 0);
        EXPECT_EQ(Libkernel<EventU64Fn>("Q0qr9AyqJSk")(ev), 0u);
        EXPECT_EQ(ev[0].flags & ProsperoKernelEvent::Flags::Clear, 0);
    }

    // An edge event: delivered once per trigger.
    EXPECT_EQ(AddUserEventEdge()(eq, 2), PROSPERO_OK);
    EXPECT_EQ(DeleteUserEvent()(eq, 1), PROSPERO_OK);
    EXPECT_EQ(DeleteUserEvent()(eq, 1), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(DeleteUserEvent()(eq + 1000, 1), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(TriggerUserEvent()(eq, 1, nullptr), PROSPERO_KERNEL_ERROR_ENOENT) << "deleted";
    EXPECT_EQ(TriggerUserEvent()(eq + 1000, 2, nullptr), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(TriggerUserEvent()(eq, 2, nullptr), PROSPERO_OK);
    EXPECT_EQ(WaitOne(eq, ev, &out, 0), PROSPERO_OK);
    EXPECT_EQ(ev[0].ident, 2u);
    EXPECT_EQ(ev[0].flags & ProsperoKernelEvent::Flags::Clear, ProsperoKernelEvent::Flags::Clear);
    EXPECT_EQ(WaitOne(eq, ev, &out, 0), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "cleared";

    // Two events in one wait, no more than asked for.
    EXPECT_EQ(AddUserEventEdge()(eq, 3), PROSPERO_OK);
    EXPECT_EQ(AddUserEventEdge()(eq, 4), PROSPERO_OK);
    EXPECT_EQ(TriggerUserEvent()(eq, 2, nullptr), PROSPERO_OK);
    EXPECT_EQ(TriggerUserEvent()(eq, 3, nullptr), PROSPERO_OK);
    EXPECT_EQ(TriggerUserEvent()(eq, 4, nullptr), PROSPERO_OK);
    EXPECT_EQ(WaitEqueue()(eq, ev, 2, &out, &no_time), PROSPERO_OK);
    EXPECT_EQ(out, 2);
    EXPECT_EQ(ev[0].ident, 2u);
    EXPECT_EQ(ev[1].ident, 3u);
    EXPECT_EQ(WaitEqueue()(eq, ev, 2, &out, &no_time), PROSPERO_OK);
    EXPECT_EQ(out, 1);
    EXPECT_EQ(ev[0].ident, 4u);

    // A wait with no timeout ends when another thread triggers the event.
    g_waited_queue = eq;
    PthreadT waiter = nullptr;
    EXPECT_EQ(Create()(&waiter, nullptr, WaitsOnTheQueue, nullptr, nullptr), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_EQ(TriggerUserEvent()(eq, 3, nullptr), PROSPERO_OK);
    void* result = nullptr;
    EXPECT_EQ(Join()(waiter, &result), PROSPERO_OK);
    EXPECT_EQ(reinterpret_cast<intptr_t>(result), PROSPERO_OK);

    // Deleting the queue wakes its waiters.
    EXPECT_EQ(Create()(&waiter, nullptr, WaitsOnTheQueue, nullptr, nullptr), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    EXPECT_EQ(Join()(waiter, &result), PROSPERO_OK);
    EXPECT_EQ(reinterpret_cast<intptr_t>(result), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(AddUserEvent()(eq, 1), PROSPERO_KERNEL_ERROR_EBADF);
    return nullptr;
}

void* PS5_SYSV_ABI EventQueueTimers(void*) {
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "timers"), PROSPERO_OK);
    ProsperoKernelEvent ev{};
    int out = -1;

    // A periodic timer counts its periods, and is cleared when delivered.
    int value = 0;
    EXPECT_EQ(AddTimerEvent()(eq + 1000, 1, 10'000, nullptr), PROSPERO_KERNEL_ERROR_EBADF);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(AddTimerEvent()(eq, 1, 10'000, &value), PROSPERO_OK);
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(9));
    EXPECT_EQ(ev.ident, 1u);
    EXPECT_EQ(ev.filter, ProsperoKernelEvent::Filter::Timer);
    EXPECT_EQ(ev.udata, &value);
    EXPECT_GE(ev.data, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    EXPECT_EQ(WaitOne(eq, &ev, &out, 0), PROSPERO_OK);
    EXPECT_GE(ev.data, 3) << "the periods since the last wait";
    // At most the periods since it was added, less the one already delivered. A sleep can run
    // long on a busy machine.
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    EXPECT_LE(ev.data, elapsed.count() / 10 - 1);
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK) << "and again";
    EXPECT_EQ(DeleteTimerEvent()(eq, 1), PROSPERO_OK);
    EXPECT_EQ(DeleteTimerEvent()(eq, 1), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(DeleteTimerEvent()(eq + 1000, 1), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(WaitOne(eq, &ev, &out, 30'000), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "deleted";

    // One under a millisecond is a millisecond, and still periodic.
    EXPECT_EQ(AddTimerEvent()(eq, 7, 0, nullptr), PROSPERO_OK);
    for (int i = 0; i < 2; i++) {
        EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK) << i;
        EXPECT_EQ(ev.ident, 7u);
    }
    EXPECT_EQ(DeleteTimerEvent()(eq, 7), PROSPERO_OK);

    // An HR timer fires once.
    ProsperoKernelTimespec ts{0, 20'000'000};
    EXPECT_EQ(AddHrTimerEvent()(eq, 2, nullptr, nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    ProsperoKernelTimespec bad{0, 1'000'000'000};
    EXPECT_EQ(AddHrTimerEvent()(eq, 2, &bad, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    bad = {-1, 0};
    EXPECT_EQ(AddHrTimerEvent()(eq, 2, &bad, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    bad = {0, -1};
    EXPECT_EQ(AddHrTimerEvent()(eq, 2, &bad, nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(AddHrTimerEvent()(eq + 1000, 2, &ts, nullptr), PROSPERO_KERNEL_ERROR_EBADF);
    const auto hr_start = std::chrono::steady_clock::now();
    EXPECT_EQ(AddHrTimerEvent()(eq, 2, &ts, &value), PROSPERO_OK);
    EXPECT_EQ(WaitOne(eq, &ev, &out, 0), PROSPERO_KERNEL_ERROR_ETIMEDOUT) << "not yet";
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
    EXPECT_GE(std::chrono::steady_clock::now() - hr_start, std::chrono::milliseconds(19));
    EXPECT_EQ(ev.ident, 2u);
    EXPECT_EQ(ev.filter, ProsperoKernelEvent::Filter::HrTimer);
    EXPECT_EQ(ev.udata, &value);
    EXPECT_EQ(DeleteHrTimerEvent()(eq, 2), PROSPERO_KERNEL_ERROR_ENOENT) << "gone once delivered";

    // One deleted before it fires doesn't.
    EXPECT_EQ(AddHrTimerEvent()(eq, 3, &ts, nullptr), PROSPERO_OK);
    EXPECT_EQ(DeleteHrTimerEvent()(eq, 3), PROSPERO_OK);
    EXPECT_EQ(WaitOne(eq, &ev, &out, 40'000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);

    // A timer added while a wait has nothing to wait for wakes it.
    g_waited_queue = eq;
    PthreadT waiter = nullptr;
    EXPECT_EQ(Create()(&waiter, nullptr, WaitsOnTheQueue, nullptr, nullptr), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ts = {0, 20'000'000};
    EXPECT_EQ(AddHrTimerEvent()(eq, 6, &ts, nullptr), PROSPERO_OK);
    void* result = nullptr;
    EXPECT_EQ(Join()(waiter, &result), PROSPERO_OK);
    EXPECT_EQ(reinterpret_cast<intptr_t>(result), PROSPERO_OK);

    // A short one spins, with the other events.
    ts = {0, 500'000};
    EXPECT_EQ(AddHrTimerEvent()(eq, 4, &ts, nullptr), PROSPERO_OK);
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
    EXPECT_EQ(ev.ident, 4u);
    EXPECT_EQ(ev.filter, ProsperoKernelEvent::Filter::HrTimer);
    EXPECT_EQ(ev.data, 1) << "it fired once";
    EXPECT_EQ(AddUserEventEdge()(eq, 8), PROSPERO_OK);
    EXPECT_EQ(TriggerUserEvent()(eq, 8, nullptr), PROSPERO_OK);
    EXPECT_EQ(AddHrTimerEvent()(eq, 4, &ts, nullptr), PROSPERO_OK);
    ProsperoKernelEvent two[2]{};
    u32 second = 1'000'000;
    EXPECT_EQ(WaitEqueue()(eq, two, 2, &out, &second), PROSPERO_OK);
    EXPECT_TRUE(two[0].ident == 8u || (out == 2 && two[1].ident == 8u)) << "not only the timer";
    EXPECT_EQ(DeleteUserEvent()(eq, 8), PROSPERO_OK);
    DeleteHrTimerEvent()(eq, 4); // Gone if it fired in that wait.

    // Deleting a long one finds it while a short one waits.
    EXPECT_EQ(AddHrTimerEvent()(eq, 5, &ts, nullptr), PROSPERO_OK);
    ProsperoKernelTimespec long_ts{10, 0};
    EXPECT_EQ(AddHrTimerEvent()(eq, 9, &long_ts, nullptr), PROSPERO_OK);
    EXPECT_EQ(DeleteHrTimerEvent()(eq, 9), PROSPERO_OK);
    EXPECT_EQ(DeleteHrTimerEvent()(eq, 5), PROSPERO_OK);
    EXPECT_EQ(DeleteHrTimerEvent()(eq, 5), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(DeleteHrTimerEvent()(eq + 1000, 5), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    return nullptr;
}

using CloseFn = s32(PS5_SYSV_ABI*)(s32);
using FstatFn = s32(PS5_SYSV_ABI*)(s32, ProsperoKernelStat*);

void* PS5_SYSV_ABI EventQueueHandles(void*) {
    // Handles 0 to 2 are the standard ones, which close refuses.
    std::vector<ProsperoKernelEqueue> low;
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "handle"), PROSPERO_OK);
    while (eq < 3) {
        low.push_back(eq);
        EXPECT_EQ(CreateEqueue()(&eq, "handle"), PROSPERO_OK);
    }

    // fstat says a queue is a FIFO.
    ProsperoKernelStat st{};
    st.st_size = 1234;
    EXPECT_EQ(Libkernel<FstatFn>("kBwCPsYX-m4")(eq, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_mode, 0010000u);
    EXPECT_EQ(st.st_size, 0) << "the rest is cleared";
    EXPECT_EQ(FstatEqueue(eq, nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(FstatEqueue(eq + 1000, &st), PROSPERO_KERNEL_ERROR_EBADF);

    // Closing its handle closes the queue, and wakes who waits on it.
    g_waited_queue = eq;
    PthreadT waiter = nullptr;
    EXPECT_EQ(Create()(&waiter, nullptr, WaitsOnTheQueue, nullptr, nullptr), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(Libkernel<CloseFn>("UK2Tl2DWUns")(eq), PROSPERO_OK);
    void* result = nullptr;
    EXPECT_EQ(Join()(waiter, &result), PROSPERO_OK);
    EXPECT_EQ(static_cast<s32>(reinterpret_cast<intptr_t>(result)), PROSPERO_KERNEL_ERROR_EBADF);
    EXPECT_EQ(GetEqueue(eq), nullptr);
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_KERNEL_ERROR_EBADF) << "already closed";
    EXPECT_FALSE(CloseEqueue(eq));
    for (const auto queue : low) {
        EXPECT_EQ(DeleteEqueue()(queue), PROSPERO_OK);
    }
    return nullptr;
}

using DupFn = s32(PS5_SYSV_ABI*)(s32);
using Dup2Fn = s32(PS5_SYSV_ABI*)(s32, s32);

// A queue lives as long as one of its handles does.
void* PS5_SYSV_ABI EventQueueDuplicates(void*) {
    const auto close = Libkernel<CloseFn>("UK2Tl2DWUns");
    const auto dup = Libkernel<DupFn>("iiQjzvfWDq0");
    const auto dup2 = Libkernel<Dup2Fn>("wdUufa9g-D8");
    std::vector<ProsperoKernelEqueue> low;
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "dup"), PROSPERO_OK);
    while (eq < 3) {
        low.push_back(eq);
        EXPECT_EQ(CreateEqueue()(&eq, "dup"), PROSPERO_OK);
    }

    // The duplicate is the same queue.
    const s32 copy = dup(static_cast<s32>(eq));
    EXPECT_GE(copy, 3);
    EXPECT_EQ(AddUserEvent()(copy, 1), PROSPERO_OK);
    EXPECT_EQ(TriggerUserEvent()(eq, 1, nullptr), PROSPERO_OK);
    ProsperoKernelEvent ev{};
    int out = -1;
    EXPECT_EQ(WaitOne(copy, &ev, &out, 0), PROSPERO_OK);

    // It outlives the original, and closing it last removes the queue.
    const std::weak_ptr<EqueueInternal> queue = GetEqueue(eq);
    EXPECT_EQ(close(static_cast<s32>(eq)), PROSPERO_OK);
    EXPECT_EQ(GetEqueue(eq), nullptr);
    EXPECT_EQ(WaitOne(copy, &ev, &out, 0), PROSPERO_OK);
    EXPECT_EQ(close(copy), PROSPERO_OK);
    EXPECT_TRUE(queue.expired());

    // dup2 over a queue's only handle closes it.
    ProsperoKernelEqueue first = 0;
    ProsperoKernelEqueue second = 0;
    EXPECT_EQ(CreateEqueue()(&first, "first"), PROSPERO_OK);
    EXPECT_EQ(CreateEqueue()(&second, "second"), PROSPERO_OK);
    const std::weak_ptr<EqueueInternal> replaced = GetEqueue(second);
    EXPECT_EQ(dup2(static_cast<s32>(first), static_cast<s32>(second)), second);
    EXPECT_TRUE(replaced.expired());
    EXPECT_EQ(GetEqueue(second), GetEqueue(first));
    EXPECT_EQ(DeleteEqueue()(first), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(second), PROSPERO_OK);

    for (const auto handle : low) {
        EXPECT_EQ(DeleteEqueue()(handle), PROSPERO_OK);
    }
    return nullptr;
}

} // namespace

TEST_F(EqueueTest, UserEvents) {
    RunMain(EventQueueUserEvents);
}

TEST_F(EqueueTest, Timers) {
    RunMain(EventQueueTimers);
}

TEST_F(EqueueTest, Handles) {
    RunMain(EventQueueHandles);
}

TEST_F(EqueueTest, Duplicates) {
    RunMain(EventQueueDuplicates);
}
