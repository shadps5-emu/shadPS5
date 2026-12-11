// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/time.h"
#include "guest_test.h"

using namespace Guest;

namespace {

class EqueueTest : public GameTest {};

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
    EXPECT_EQ(CreateEqueue()(&eq, std::string(32, 'q').c_str()), PROSPERO_OK) << "32 is the most";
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
    EXPECT_EQ(Create()(&waiter, nullptr, WaitsOnTheQueue, nullptr, "waiter"), PROSPERO_OK);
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
