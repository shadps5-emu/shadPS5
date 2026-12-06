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
//   2026-12-06  A thread's cleanup handlers are linked through the guest's own records, as
//               libkernel links them.
//   2026-12-06  A mutex remembers whether it has been named.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>

#include "common/enum.h"
#include "common/types.h"
#include "core/libraries/kernel/sync/mutex.h"
#include "core/libraries/kernel/time.h"
#include "core/thread.h"
#include "core/tls.h"

#define GLOBAL_PID 0xBAD1

namespace Core::Loader {
class SymbolsResolver;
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

constexpr s32 TidTerminated = 1;

struct SchedParam {
    int sched_priority;
};

struct Pthread {
    static constexpr u32 ThrMagic = 0xd09ba115U;

    std::atomic<s32> tid;
    std::unique_ptr<std::mutex> lock = std::make_unique<std::mutex>();
    int refcount;
    PthreadEntryFunc start_routine;
    void* arg;
    std::unique_ptr<Core::NativeThread> native_thr;
    std::atomic_bool native_ready{};
    PthreadAttr attr;
    std::atomic_bool cancelling;
    PthreadState state;
    Pthread* joiner;
    ThreadFlags flags;
    void* ret;
    Core::Tcb* tcb;
    PthreadCleanup* cleanup = nullptr;
    u32 magic;
    std::string name;
    Pthread* join_target{};
    std::mutex join_wait_mutex;
    std::condition_variable join_wait_cv;

    bool ShouldCollect() const noexcept {
        return refcount == 0 && state == PthreadState::Dead && True(flags & ThreadFlags::Detached);
    }
};

using PthreadT = Pthread*;

extern thread_local Pthread* g_curthread;

void PS5_SYSV_ABI posix_pthread_exit(void* status);

int PS5_SYSV_ABI posix_pthread_create_name_np(PthreadT* thread, const PthreadAttrT* attr,
                                              PthreadEntryFunc start_routine, void* arg,
                                              const char* name);
int PS5_SYSV_ABI posix_pthread_join(PthreadT pthread, void** thread_return);

int PS5_SYSV_ABI posix_pthread_mutex_init(PthreadMutexT* mutex,
                                          const PthreadMutexAttrT* mutex_attr);
int PS5_SYSV_ABI posix_pthread_mutex_lock(PthreadMutexT* mutex);
int PS5_SYSV_ABI posix_pthread_mutex_unlock(PthreadMutexT* mutex);
int PS5_SYSV_ABI posix_pthread_mutex_destroy(PthreadMutexT* mutex);

void RegisterThreadAttr(Core::Loader::SymbolsResolver* sym);
void RegisterThread(Core::Loader::SymbolsResolver* sym);
void RegisterMutex(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
