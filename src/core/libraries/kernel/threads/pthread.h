// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's pthread.h: threads, their attributes and pthread_once. Pthread has
//               only what creating, running, joining and exiting threads use. No mutexes,
//               condition variables, rwlocks, barriers, keys, cancellation, signals, sleep
//               queues or suspension yet.
//   2026-11-25  shadPS4's mutexes, with a priority ceiling in the padding. No deferred
//               wakeups yet: they come with condition variables.
//   2026-11-25  shadPS4's condition variables and sleep queues. Without clock_gettime yet, a
//               timed sleep reads the system clock, or the steady clock for the monotonic
//               clocks. Without cancellation yet, a thread is never to be cancelled.
//   2026-12-06  A thread's cleanup handlers are linked through the guest's own records, as
//               libkernel links them.
//   2026-12-06  A mutex remembers whether it has been named.
//   2026-12-06  A timed sleep reads its clock through clock_gettime.
//   2026-12-07  Semaphore registration.
//   2026-12-10  shadPS4's thread-specific data: keys, and a thread's values.
//   2026-12-10  Event flag registration.
//   2026-12-13  Registered as HLE exports, for the new linker; rwlocks, as shadPS4 has them, and
//               the read locks a thread holds. The HLE's stack space below a thread's stack.
//               The primary thread, made by libkernel's start.
//   2026-12-15  The kernel semaphores' functions, RegisterSemaphore and ResetSemaphores.
//   2026-12-22  The pthread semaphores' layout.
//   2026-12-22  The event flags' functions.
//   2026-12-22  A kernel semaphore's handle is 64 bits in the game's memory.
//   2026-12-22  A thread's CPU affinity.
//   2026-12-22  Barriers and spinlocks registered, and the kernel semaphores opened by name.
//   2026-12-24  sceKernelSyncOnAddressWait* and Wake.
//   2026-12-29  _umtx_op.
//   2027-01-01  An exception raised on a thread, until its handler runs.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>

#include "common/enum.h"
#include "common/sx_lock.h"
#include "common/types.h"
#include "core/libraries/kernel/sync/condition.h"
#include "core/libraries/kernel/sync/mutex.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/time.h"
#include "core/thread.h"
#include "core/tls.h"

#define GLOBAL_PID 0xBAD1

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

constexpr int PthreadInheritSched = 4;

constexpr int PROSPERO_KERNEL_PRIO_FIFO_DEFAULT = 700;
constexpr int PROSPERO_KERNEL_PRIO_FIFO_LOWEST = 256;
constexpr int PROSPERO_KERNEL_PRIO_FIFO_HIGHEST = 767;
constexpr int PROSPERO_KERNEL_PRIO_OTHER_DEFAULT = 900;
constexpr int PROSPERO_KERNEL_PRIO_OTHER_LOWEST = 768;
constexpr int PROSPERO_KERNEL_PRIO_OTHER_HIGHEST = 959;
constexpr int PROSPERO_KERNEL_PRIO_RR_DEFAULT = 700;
constexpr int PROSPERO_KERNEL_PRIO_RR_LOWEST = 256;
constexpr int PROSPERO_KERNEL_PRIO_RR_HIGHEST = 767;

struct Pthread;
struct SleepQueue;

enum class PthreadMutexFlags : u32 {
    TypeMask = 0xff,
    Private = 0x100,
    Deferred = 0x200,
};
DECLARE_ENUM_FLAG_OPERATORS(PthreadMutexFlags)

enum class PthreadMutexType : u32 {
    ErrorCheck = 1,
    Recursive = 2,
    Normal = 3,
    AdaptiveNp = 4,
    Max
};

enum class PthreadMutexProt : u32 {
    None = 0,
    Inherit = 1,
    Protect = 2,
};

struct PthreadMutex {
    std::atomic<Pthread*> m_owner;
    int m_count;
    int m_spinloops;
    int m_yieldloops;
    PthreadMutexProt m_protocol;
    // The priority ceiling of a Protect mutex, in the first half of shadPS4's padding.
    int m_ceiling;
    u32 : 32;
    PthreadMutexFlags m_flags;
    TimedMutex m_lock;
    std::string name;
    bool m_named = false;

    [[nodiscard]] PthreadMutexType Type() const noexcept {
        return static_cast<PthreadMutexType>(m_flags & PthreadMutexFlags::TypeMask);
    }

    int SelfTryLock();
    int SelfLock(const ProsperoKernelTimespec* abstime, u64 usec);

    int TryLock();
    int Lock(const ProsperoKernelTimespec* abstime, u64 usec = 0);

    int CvLock(int recurse) {
        const int error = Lock(nullptr);
        if (error == 0) {
            m_count = recurse;
        }
        return error;
    }

    int Unlock();

    int CvUnlock(int* recurse) {
        *recurse = m_count;
        m_count = 0;
        return Unlock();
    }

    int IsOwned(Pthread* curthread) const;
};
using PthreadMutexT = PthreadMutex*;

// libc and libSceLibcInternal modify the m_flags of a mutex, make sure it's in the right spot.
static_assert(offsetof(PthreadMutex, m_flags) == 0x20, "Incorrect offset for mutex flags");

struct PthreadMutexAttr {
    PthreadMutexType m_type;
    PthreadMutexProt m_protocol;
    int m_ceiling;
};
using PthreadMutexAttrT = PthreadMutexAttr*;

// A timed lock's timeout, relative, in microseconds.
#define THR_RELTIME (const ProsperoKernelTimespec*)-1

enum class PthreadCondFlags : u32 {
    Private = 1,
    Inited = 2,
    Busy = 4,
};

enum class ClockId : u32 {
    Realtime = 0,
    Virtual = 1,
    Prof = 2,
    Monotonic = 4,
    Uptime = 5,
    UptimePrecise = 7,
    UptimeFast = 8,
    RealtimePrecise = 9,
    RealtimeFast = 10,
    MonotonicPrecise = 11,
    MonotonicFast = 12,
    Second = 13,
    ThreadCputimeID = 14,
};

// The time on a clock, from clock_gettime.
inline ProsperoKernelTimespec ClockNow(ClockId clock_id) {
    ProsperoKernelTimespec now{};
    posix_clock_gettime(static_cast<u32>(clock_id), &now);
    return now;
}

struct PthreadCond {
    bool has_user_waiters;
    bool has_kern_waiters;
    u32 flags;
    ClockId clock_id;
    std::string name;

    int Wait(PthreadMutexT* mutex, const ProsperoKernelTimespec* abstime, u64 usec = 0);

    int Signal(Pthread* thread);
    int Broadcast();
};
using PthreadCondT = PthreadCond*;

struct PthreadCondAttr {
    int c_pshared;
    ClockId c_clockid;
};
using PthreadCondAttrT = PthreadCondAttr*;

using PthreadCleanupFunc = void PS5_SYSV_ABI (*)(void*);

struct PthreadCleanup {
    PthreadCleanup* next;
    PthreadCleanupFunc routine;
    void* routine_arg;
    int onheap;
};

static_assert(offsetof(PthreadCleanup, routine) == 8);
static_assert(offsetof(PthreadCleanup, routine_arg) == 16);
static_assert(offsetof(PthreadCleanup, onheap) == 24);
static_assert(sizeof(PthreadCleanup) <= 64 && alignof(PthreadCleanup) <= 8);

enum class PthreadAttrFlags : u32 {
    ScopeProcess = 0,
    Detached = 1,
    ScopeSystem = 2,
    InheritSched = 4,
    NoFloat = 8,
    StackUser = 0x100,
};
DECLARE_ENUM_FLAG_OPERATORS(PthreadAttrFlags)

enum class SchedPolicy : u32 {
    Fifo = 1,
    Other = 2,
    RoundRobin = 3,
};

struct Cpuset {
    u64 bits;
    u64 _reserved;
};

struct PthreadAttr {
    SchedPolicy sched_policy;
    int sched_inherit;
    int prio;
    int suspend;
    PthreadAttrFlags flags;
    void* stackaddr_attr;
    size_t stacksize_attr;
    size_t guardsize_attr;
    size_t cpusetsize;
    Cpuset* cpuset;
};
using PthreadAttrT = PthreadAttr*;

static constexpr u32 ThrStackDefault = 1_MB;
static constexpr u32 ThrStackInitial = 2_MB;
static constexpr u32 ThrPageSize = 16_KB;
static constexpr u32 ThrGuardDefault = ThrPageSize;
// Stack space for the HLE functions, below a thread's stack, as shadPS4 adds it.
static constexpr u64 ThrHleStack = 128_KB;

struct PthreadRwlockAttr {
    int pshared;
    int type;
};
using PthreadRwlockAttrT = PthreadRwlockAttr*;

struct PthreadRwlock {
    Common::SxLock lock;
    Pthread* owner;
    std::string name;

    int Wrlock(const ProsperoKernelTimespec* abstime);
    int Rdlock(const ProsperoKernelTimespec* abstime);
};
using PthreadRwlockT = PthreadRwlock*;

enum class PthreadState : u32 { Running, Dead };

enum class PthreadOnceState : u32 {
    NeverDone = 0,
    Done = 1,
    InProgress = 2,
    Wait = 3,
};

struct PthreadOnce {
    std::atomic<PthreadOnceState> state;
    void* mutex; // TODO: PthreadMutexT, with the mutexes.
};

enum class ThreadFlags : u32 {
    Private = 1,
    NeedSuspend = 2,
    Suspended = 4,
    Detached = 8,
};
DECLARE_ENUM_FLAG_OPERATORS(ThreadFlags)

enum class ThreadListFlags : u32 {
    GcSafe = 1,
    InTdList = 2,
    InGcList = 4,
};

using PthreadEntryFunc = void* PS5_SYSV_ABI (*)(void*);

using PthreadKeyT = u32;
using PthreadKeyDestructor = void PS5_SYSV_ABI (*)(void*);

struct PthreadKey {
    std::atomic<int> allocated;
    int seqno;
    PthreadKeyDestructor destructor;
};

// A thread's value for a key, 16 bytes as in libkernel.
struct PthreadSpecificElem {
    void* data;
    int seqno;
};
static_assert(sizeof(PthreadSpecificElem) == 16);

constexpr s32 TidTerminated = 1;

struct SchedParam {
    int sched_priority;
};

// The CPUs a PS5 game's threads may run on, 13 of them.
constexpr u64 PROSPERO_KERNEL_CPUMASK_DEFAULT = 0x1FFF;

struct Pthread {
    static constexpr u32 ThrMagic = 0xd09ba115U;
    static constexpr s32 MaxDeferWaiters = 50;

    std::atomic<s32> tid;
    std::unique_ptr<std::mutex> lock = std::make_unique<std::mutex>();
    std::atomic_int locklevel;
    int refcount;
    PthreadEntryFunc start_routine;
    void* arg;
    std::unique_ptr<Core::NativeThread> native_thr;
    std::atomic_bool native_ready{};
    // An exception was raised on it, and its handler hasn't started.
    std::atomic_bool exception_pending{};
    // It was interrupted for one, and hasn't noticed yet.
    std::atomic_bool interrupt_queued{};
    PthreadAttr attr;
    // The CPUs it may run on. What the game is told: the host's threads run on any CPU.
    std::atomic<u64> affinity{PROSPERO_KERNEL_CPUMASK_DEFAULT};
    std::atomic_bool cancel_point;
    std::atomic_bool cancelling;
    // Read locks of rwlocks the thread holds.
    int rdlock_count;
    PthreadState state;
    Pthread* joiner;
    ThreadFlags flags;
    void* ret;
    Core::Tcb* tcb;
    PthreadCleanup* cleanup = nullptr;
    PthreadSpecificElem* specific = nullptr;
    int specific_data_count = 0;
    u32 magic;
    std::string name;
    WakeSemaphore wake_sema{0};
    SleepQueue* sleepqueue;
    void* wchan;
    PthreadMutex* mutex_obj;
    bool will_sleep;
    int nwaiter_defer;
    WakeSemaphore* defer_waiters[MaxDeferWaiters]{};
    Pthread* join_target{};
    std::mutex join_wait_mutex;
    Condition join_wait_cv;

    bool ShouldCollect() const noexcept {
        return refcount == 0 && state == PthreadState::Dead && True(flags & ThreadFlags::Detached);
    }

    // TODO: cancellation.
    bool ShouldCancel() const noexcept {
        return false;
    }

    void WakeAll() {
        for (int i = 0; i < nwaiter_defer; i++) {
            WakeSemaphore* waiter = defer_waiters[i];
            defer_waiters[i] = nullptr;
            if (waiter != nullptr) {
                waiter->release();
            }
        }
        nwaiter_defer = 0;
    }

    void ClearWake() {
        while (wake_sema.try_acquire()) {
        }
    }

    bool Sleep(const ProsperoKernelTimespec* abstime, u64 usec,
               ClockId clock_id = ClockId::Realtime) {
        will_sleep = false;
        if (nwaiter_defer > 0) {
            WakeAll();
        }
        if (abstime == THR_RELTIME) {
            constexpr u64 MaxUsec =
                static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::nanoseconds::max())
                                     .count());
            const auto timeout = std::chrono::microseconds(std::min(usec, MaxUsec));
            return wake_sema.try_acquire_for(timeout);
        } else if (abstime != nullptr) {
            const ProsperoKernelTimespec now = ClockNow(clock_id);
            if (abstime->tv_sec < now.tv_sec ||
                (abstime->tv_sec == now.tv_sec && abstime->tv_nsec <= now.tv_nsec)) {
                return wake_sema.try_acquire();
            }

            s64 seconds = abstime->tv_sec - now.tv_sec;
            s64 nanoseconds = abstime->tv_nsec - now.tv_nsec;
            if (nanoseconds < 0) {
                --seconds;
                nanoseconds += 1'000'000'000;
            }

            constexpr auto MaxTimeout = std::chrono::nanoseconds::max();
            constexpr s64 MaxSeconds =
                std::chrono::duration_cast<std::chrono::seconds>(MaxTimeout).count();
            const auto seconds_part = std::chrono::seconds(std::min(seconds, MaxSeconds));
            const auto max_nanoseconds = MaxTimeout - seconds_part;
            const auto timeout =
                seconds > MaxSeconds || std::chrono::nanoseconds(nanoseconds) > max_nanoseconds
                    ? MaxTimeout
                    : seconds_part + std::chrono::nanoseconds(nanoseconds);
            return wake_sema.try_acquire_for(timeout);
        } else {
            wake_sema.acquire();
            return true;
        }
    }
};

using PthreadT = Pthread*;

extern thread_local Pthread* g_curthread;

// Makes the calling thread, the game's main thread on the stack execve made, the primary thread.
void InitializePrimaryThread(Core::NativeThread& native_thread, VAddr stack_start,
                             size_t stack_size);

// TODO: cancellation. Until then there is nothing to act on.
inline void PthreadTestCancel() {}
inline void PthreadCancelInterrupt() noexcept {}

void PS5_SYSV_ABI posix_pthread_exit(void* status);

// Runs the exiting thread's destructors for its thread-specific data, and frees its values.
void CleanupSpecific();

int PS5_SYSV_ABI posix_pthread_create_name_np(PthreadT* thread, const PthreadAttrT* attr,
                                              PthreadEntryFunc start_routine, void* arg,
                                              const char* name);
int PS5_SYSV_ABI posix_pthread_join(PthreadT pthread, void** thread_return);

int PS5_SYSV_ABI posix_pthread_mutex_init(PthreadMutexT* mutex,
                                          const PthreadMutexAttrT* mutex_attr);
int PS5_SYSV_ABI posix_pthread_mutex_lock(PthreadMutexT* mutex);
int PS5_SYSV_ABI posix_pthread_mutex_unlock(PthreadMutexT* mutex);
int PS5_SYSV_ABI posix_pthread_mutex_destroy(PthreadMutexT* mutex);

void RegisterThreadAttr(HleModuleDefinition& module);
void RegisterThread(HleModuleDefinition& module);
void RegisterMutex(HleModuleDefinition& module);
void RegisterCond(HleModuleDefinition& module);
void RegisterSpec(HleModuleDefinition& module);
void RegisterRwlock(HleModuleDefinition& module);
void RegisterBarrier(HleModuleDefinition& module);
void RegisterSpinlock(HleModuleDefinition& module);

// The pthread semaphores: scePthreadSem* and sem_*. In the game's memory, as PS5's libkernel
// lays it out.
struct PthreadSem {
    u16 magic;
    s16 name_id;
    u32 has_waiters;
    std::atomic<s32> count;
    u32 flags;
};
static_assert(sizeof(PthreadSem) == 16);

// The kernel semaphores, by handle.
using ProsperoKernelSema = u64;

s32 PS5_SYSV_ABI sceKernelCreateSema(ProsperoKernelSema* sem, const char* pName, u32 attr,
                                     s32 initCount, s32 maxCount, const void* pOptParam);
s32 PS5_SYSV_ABI sceKernelWaitSema(ProsperoKernelSema sem, s32 needCount, u32* pTimeout);
s32 PS5_SYSV_ABI sceKernelSignalSema(ProsperoKernelSema sem, s32 signalCount);
s32 PS5_SYSV_ABI sceKernelPollSema(ProsperoKernelSema sem, s32 needCount);
s32 PS5_SYSV_ABI sceKernelCancelSema(ProsperoKernelSema sem, s32 setCount, s32* pNumWaitThreads);
s32 PS5_SYSV_ABI sceKernelDeleteSema(ProsperoKernelSema sem);
s32 PS5_SYSV_ABI sceKernelOpenSema(ProsperoKernelSema* sem, const char* pName);
s32 PS5_SYSV_ABI sceKernelCloseSema(ProsperoKernelSema sem);

// Deletes every semaphore, waking its waiters, for the next game.
void ResetSemaphores();
void RegisterSemaphore(HleModuleDefinition& module);

// The event flags, by handle.
using ProsperoKernelEventFlag = u64;

s32 PS5_SYSV_ABI sceKernelCreateEventFlag(ProsperoKernelEventFlag* ef, const char* pName, u32 attr,
                                          u64 initPattern, const void* pOptParam);
s32 PS5_SYSV_ABI sceKernelDeleteEventFlag(ProsperoKernelEventFlag ef);
s32 PS5_SYSV_ABI sceKernelOpenEventFlag(ProsperoKernelEventFlag* ef, const char* pName);
s32 PS5_SYSV_ABI sceKernelCloseEventFlag(ProsperoKernelEventFlag ef);
s32 PS5_SYSV_ABI sceKernelWaitEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern, u32 waitMode,
                                        u64* pResultPat, u32* pTimeout);
s32 PS5_SYSV_ABI sceKernelPollEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern, u32 waitMode,
                                        u64* pResultPat);
s32 PS5_SYSV_ABI sceKernelSetEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern);
s32 PS5_SYSV_ABI sceKernelClearEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern);
s32 PS5_SYSV_ABI sceKernelCancelEventFlag(ProsperoKernelEventFlag ef, u64 setPattern,
                                          s32* pNumWaitThreads);

// Deletes every event flag, waking its waiters, for the next game.
void ResetEventFlags();
void RegisterEventFlag(HleModuleDefinition& module);

// Waits while the value at address is the expected one, for a wake or until the timeout, in
// microseconds. The time left is written back. The name is for debuggers.
s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait(const void* address, u32 expected, u32* timeout,
                                            const char* name);
s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait8(const void* address, u8 expected, u32* timeout,
                                             const char* name);
s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait16(const void* address, u16 expected, u32* timeout,
                                              const char* name);
s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait32(const void* address, u32 expected, u32* timeout,
                                              const char* name);
s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait64(const void* address, u64 expected, u32* timeout,
                                              const char* name);
// Wakes up to count of the threads waiting on address, oldest first, and returns how many.
s32 PS5_SYSV_ABI sceKernelSyncOnAddressWake(const void* ptr, s32 count);
// FreeBSD's wait on an address, its waits and wakes only. -1 with the reason in errno.
s32 PS5_SYSV_ABI _umtx_op(void* obj, s32 op, u64 value, void* uaddr, void* uaddr2);

// Wakes every thread waiting on an address, for the next game.
void ResetSyncOnAddress();
void RegisterSyncOnAddress(HleModuleDefinition& module);

} // namespace Libraries::Kernel
