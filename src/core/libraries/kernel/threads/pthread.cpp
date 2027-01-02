// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's pthread.cpp: creating, running, joining, detaching and exiting
//               threads, pthread_once, and the thread's ID and name. A host thread (the
//               emulator) can join and name a guest thread, and the last guest thread may exit. No
//               cancellation, thread-specific data, timed join, priorities, affinity, signals,
//               suspension or user contexts yet.
//   2026-11-24  A thread doesn't keep its creator's CPU set, and a thread asked to start
//               suspended starts running, with a warning.
//   2026-11-24  A thread's end wakes whoever waits for the game's last thread.
//   2026-12-06  Thread IDs start after 100001, as in shadPS4.
//   2026-12-06  The guest's cleanup push and pop; pthread_once and pthread_exit use them. POSIX
//               sched_yield returns 0. No stack unwinding on exit.
//   2026-12-10  An exiting thread's thread-specific data is cleaned up first, as in libkernel.
//   2026-12-11  A thread renaming itself is named so in the log too.
//   2026-12-13  On the new linker: registered as HLE exports, threads run on their stack with its
//               limits known, as in shadPS4, whose stack code adds the HLE's space below the
//               stack. The primary thread is made by libkernel's start, with shadPS4's
//               InitializePrimaryThread.
//   2026-12-15  A guest thread creating a thread with a name outside the game's memory gets EFAULT,
//               and no thread, as from shadPS4: the PS5's thr_new fails to copy the name in.
//   2026-12-22  A thread's priority, scheduling and CPU affinity, from shadPS4's, with what PS5's
//               libkernel does differently: scheduling can't be set to SchedPolicy::Other,
//               scePthreadGetprio fails with ESRCH alone, and a new thread has its attributes'
//               affinity, or its creator's. A priority out of range is EINVAL, as the kernel is
//               taken to have it. As in shadPS4, the host's threads don't get them: the priority
//               orders who a semaphore or an event flag wakes.
//   2026-12-22  A join that gives up at a time.
//   2026-12-29  shadPS4's list of the game's threads, for pausing them.
//   2027-01-01  A raised exception interrupts a join, and a wait for pthread_once.

#include <algorithm>
#include <bit>
#include <cstring>
#include <thread>
#include <fmt/format.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"

#if defined(ARCH_X86_64) || defined(__arm64__) || defined(__aarch64__)
extern "C" void* PS5_SYSV_ABI _runOnAnotherStack(void* arg, void* func, void* stack_pointer,
                                                 void* stack_limit,
                                                 void* stack_base) asm("_runOnAnotherStack");
#else
void* PS5_SYSV_ABI _runOnAnotherStack(void* arg, void* func, void* stack_pointer, void* stack_limit,
                                      void* stack_base) {
    UNREACHABLE_MSG("_runOnAnotherStack not implemented on target architecture.");
}
#endif

namespace Libraries::Kernel {

extern PthreadAttr PthreadAttrDefault;

using ThreadDtor = void PS5_SYSV_ABI (*)();
static ThreadDtor ThreadDtors{};

void PS5_SYSV_ABI _sceKernelSetThreadDtors(ThreadDtor dtor) {
    ThreadDtors = dtor;
}

void PS5_SYSV_ABI posix_pthread_cleanup_push_imp(PthreadCleanupFunc routine, void* arg,
                                                 PthreadCleanup* record) {
    std::construct_at(record, PthreadCleanup{g_curthread->cleanup, routine, arg, 0});
    g_curthread->cleanup = record;
}

void PS5_SYSV_ABI posix_pthread_cleanup_pop_imp(int execute) {
    PthreadCleanup* record = g_curthread->cleanup;
    if (record == nullptr) {
        return;
    }
    g_curthread->cleanup = record->next;
    if (execute != 0) {
        record->routine(record->routine_arg);
    }
    if (record->onheap) {
        delete record;
    }
}

static void ExitThread() {
    Pthread* curthread = g_curthread;

    if (curthread->specific != nullptr) {
        CleanupSpecific();
    }
    DebugState.RemoveCurrentThreadFromGuestList();

    auto* thread_state = ThrState::Instance();
    if (thread_state->active_threads.fetch_sub(1) == 1) {
        // shadPS4 asserts. Here the emulator, which waits for the game, sees it.
        LOG_INFO(Lib_Kernel, "The game's last thread, {}, exited", curthread->name);
    }
    thread_state->active_threads.notify_all();

    curthread->lock->lock();
    curthread->state = PthreadState::Dead;
    ASSERT(False(curthread->flags & ThreadFlags::NeedSuspend));

    // Drop the running thread's reference so it can be collected once detached.
    curthread->refcount--;
    thread_state->TryCollect(curthread); /* thread lock released */

    /*
     * Kernel will do wakeup at the address, so joiner thread
     * will be resumed if it is sleeping at the address.
     */
    {
        std::scoped_lock wait_lock{curthread->join_wait_mutex};
        curthread->tid.store(TidTerminated, std::memory_order_release);
    }
    curthread->tid.notify_all();
    curthread->join_wait_cv.notify_all();

    curthread->native_thr->Exit();
    UNREACHABLE();
    /* Never reach! */
}

void PS5_SYSV_ABI posix_pthread_exit(void* status) {
    Pthread* curthread = g_curthread;

    /* Check if this thread is already in the process of exiting: */
    ASSERT_MSG(!curthread->cancelling, "Thread {} has called pthread_exit from a destructor",
               fmt::ptr(curthread));

    /* Flag this thread as exiting. */
    curthread->cancelling = true;

    /* Save the return value: */
    curthread->ret = status;
    while (curthread->cleanup != nullptr) {
        posix_pthread_cleanup_pop_imp(1);
    }
    if (ThreadDtors) {
        (ThreadDtors)();
    }
    ExitThread();
}

// The clock's own limit is before the largest time a game can give, for "forever".
static std::chrono::system_clock::time_point HostTime(const ProsperoKernelTimespec& time) {
    constexpr s64 MaxSeconds = 0xFFFFFFFF;
    return ProsperoKernelTimespec{std::min(time.tv_sec, MaxSeconds), time.tv_nsec}.TimePoint();
}

static int JoinThread(PthreadT pthread, void** thread_return,
                      const ProsperoKernelTimespec* abstime) {
    // Null on a host thread: the emulator waiting for the game.
    Pthread* curthread = g_curthread;

    if (pthread == nullptr) {
        return POSIX_EINVAL;
    }

    if (pthread == curthread) {
        return POSIX_EDEADLK;
    }

    auto* thread_state = ThrState::Instance();
    if (int ret = thread_state->FindThread(pthread, true); ret != 0) {
        return POSIX_ESRCH;
    }

    int ret = 0;
    if (True(pthread->flags & ThreadFlags::Detached)) {
        ret = POSIX_EINVAL;
    } else if (pthread->joiner != nullptr) {
        /* Multiple joiners are not supported. */
        ret = POSIX_ENOTSUP;
    }
    if (ret) {
        pthread->lock->unlock();
        return ret;
    }
    /* Set the running thread to be the joiner: */
    // A host thread has no Pthread: the thread itself marks that it has a joiner.
    pthread->joiner = curthread != nullptr ? curthread : pthread;
    if (curthread != nullptr) {
        std::scoped_lock lock{*curthread->lock};
        curthread->join_target = pthread;
    }
    pthread->lock->unlock();

    // TODO: a cancellation point, with the cancellation.
    std::unique_lock wait_lock{pthread->join_wait_mutex};
    const auto has_ended = [&] {
        return pthread->tid.load(std::memory_order_acquire) == TidTerminated;
    };
    bool ended = true;
    if (abstime == nullptr) {
        pthread->join_wait_cv.wait(wait_lock, has_ended);
    } else {
        ended = pthread->join_wait_cv.wait_until(wait_lock, HostTime(*abstime), has_ended);
    }
    wait_lock.unlock();

    if (curthread != nullptr) {
        std::scoped_lock lock{*curthread->lock};
        curthread->join_target = nullptr;
    }

    if (!ended) {
        // It can be joined again, by any thread.
        std::scoped_lock lock{*pthread->lock};
        pthread->joiner = nullptr;
        return POSIX_ETIMEDOUT;
    }

    void* tmp = pthread->ret;
    pthread->lock->lock();
    pthread->flags |= ThreadFlags::Detached;
    pthread->joiner = nullptr;
    thread_state->TryCollect(pthread); /* thread lock released */
    if (thread_return != nullptr) {
        *thread_return = tmp;
    }

    return 0;
}

int PS5_SYSV_ABI posix_pthread_join(PthreadT pthread, void** thread_return) {
    return JoinThread(pthread, thread_return, nullptr);
}

int PS5_SYSV_ABI posix_pthread_timedjoin_np(PthreadT pthread, void** thread_return,
                                            const ProsperoKernelTimespec* abstime) {
    if (abstime == nullptr || abstime->tv_sec < 0 || abstime->tv_nsec < 0 ||
        abstime->tv_nsec >= 1000000000) {
        return POSIX_EINVAL;
    }
    return JoinThread(pthread, thread_return, abstime);
}

int PS5_SYSV_ABI posix_pthread_detach(PthreadT pthread) {
    if (pthread == nullptr) {
        return POSIX_EINVAL;
    }

    auto* thread_state = ThrState::Instance();
    if (int ret = thread_state->FindThread(pthread, true); ret != 0) {
        return ret;
    }

    /* Check if the thread is already detached or has a joiner. */
    if (True(pthread->flags & ThreadFlags::Detached) || pthread->joiner != nullptr) {
        pthread->lock->unlock();
        return POSIX_EINVAL;
    }

    /* Flag the thread as detached. */
    pthread->flags |= ThreadFlags::Detached;
    thread_state->TryCollect(pthread); /* thread lock released */
    return 0;
}

#ifdef WIN32
static DWORD RunThread(void* arg) {
#else
static void* RunThread(void* arg) {
#endif
    auto* curthread = static_cast<Pthread*>(arg);
    curthread->native_ready.wait(false);
    g_curthread = curthread;
    // An interrupt before this had no thread to clear it for.
    curthread->interrupt_queued = false;
    Common::SetCurrentThreadName(curthread->name.c_str());
    Core::InitializeTLS();

    curthread->native_thr->Initialize();
    DebugState.AddCurrentThreadToGuestList();

    /* Run the current thread's start routine with argument: */
    auto* const stack =
        (void*)(((size_t)curthread->attr.stackaddr_attr + curthread->attr.stacksize_attr) & (~15));
    auto* const stack_base =
        static_cast<char*>(curthread->attr.stackaddr_attr) + curthread->attr.stacksize_attr;
    void* ret = _runOnAnotherStack(curthread->arg, (void*)curthread->start_routine, stack,
                                   curthread->attr.stackaddr_attr, stack_base);

    posix_pthread_exit(ret);
#ifdef WIN32
    return 0;
#else
    return nullptr;
#endif
}

int PS5_SYSV_ABI posix_pthread_create_name_np(PthreadT* thread, const PthreadAttrT* attr,
                                              PthreadEntryFunc start_routine, void* arg,
                                              const char* name) {
    if (thread == nullptr || start_routine == nullptr) {
        return POSIX_EINVAL;
    }
    Pthread* curthread = g_curthread;
    // A name outside the game's memory is EFAULT, as the PS5 kernel's thr_new fails to copy it,
    // and as shadPS4 returns it. The emulator names the game's first thread from the host.
    auto* memory = Core::Memory::Instance();
    if (name && curthread != nullptr && !memory->IsValidMapping(reinterpret_cast<VAddr>(name))) {
        return POSIX_EFAULT;
    }
    auto* thread_state = ThrState::Instance();
    Pthread* new_thread = thread_state->Alloc(curthread);
    if (new_thread == nullptr) {
        return POSIX_EAGAIN;
    }

    if (attr == nullptr || *attr == nullptr) {
        new_thread->attr = PthreadAttrDefault;
    } else {
        new_thread->attr = *(*attr);
        // The CPU set is the caller's, which it may destroy: the thread doesn't keep it.
        new_thread->attr.cpusetsize = 0;
        new_thread->attr.cpuset = nullptr;
    }
    if (attr != nullptr && *attr != nullptr && (*attr)->cpuset != nullptr) {
        new_thread->affinity = (*attr)->cpuset->bits;
    } else if (curthread != nullptr) {
        new_thread->affinity = curthread->affinity.load();
    }
    if (curthread != nullptr && new_thread->attr.sched_inherit == PthreadInheritSched) {
        if (True(curthread->attr.flags & PthreadAttrFlags::ScopeSystem)) {
            new_thread->attr.flags |= PthreadAttrFlags::ScopeSystem;
        } else {
            new_thread->attr.flags &= ~PthreadAttrFlags::ScopeSystem;
        }
        new_thread->attr.prio = curthread->attr.prio;
        new_thread->attr.sched_policy = curthread->attr.sched_policy;
    }

    static std::atomic<int> TidCounter = 100001;
    new_thread->tid = ++TidCounter;

    if (thread_state->CreateStack(&new_thread->attr) != 0) {
        /* Insufficient memory to create a stack: */
        thread_state->Free(curthread, new_thread);
        return POSIX_EAGAIN;
    }

    /*
     * Write a magic value to the thread structure
     * to help identify valid ones:
     */
    new_thread->magic = Pthread::ThrMagic;
    new_thread->start_routine = start_routine;
    new_thread->arg = arg;

    if (name) {
        new_thread->name = name;
    } else {
        new_thread->name = fmt::format("Thread{}", new_thread->tid.load());
    }

    if (new_thread->attr.suspend != 0) {
        // TODO: suspended threads. shadPS4 asserts.
        LOG_WARNING(Lib_Kernel, "Thread {} asked to start suspended; it starts running",
                    new_thread->name);
    }
    new_thread->state = PthreadState::Running;

    if (True(new_thread->attr.flags & PthreadAttrFlags::Detached)) {
        new_thread->flags |= ThreadFlags::Detached;
    }

    /* Add the new thread. */
    // Keep the thread alive until the creator has published its native handle.
    new_thread->refcount = 2;
    thread_state->Link(curthread, new_thread);

    /* Return thread pointer eariler so that new thread can use it. */
    (*thread) = new_thread;

    /* Create thread */
    new_thread->native_thr = std::make_unique<Core::NativeThread>(Core::NativeThread());
    int ret = new_thread->native_thr->Create(RunThread, new_thread);
    if (ret) {
        LOG_ERROR(Lib_Kernel, "Failed to create host thread: {}", ret);
        *thread = nullptr;
        thread_state->Unlink(curthread, new_thread);
        {
            std::scoped_lock lk{thread_state->thread_list_lock};
            thread_state->FreeStack(&new_thread->attr);
        }
        thread_state->Free(curthread, new_thread);
        return POSIX_EAGAIN;
    }
    new_thread->native_ready.store(true);
    new_thread->native_ready.notify_one();
    thread_state->RefDelete(new_thread);
    return 0;
}

void InitializePrimaryThread(Core::NativeThread& native_thread, VAddr stack_start,
                             size_t stack_size) {
    ASSERT_MSG(g_curthread == nullptr, "Primary libkernel thread is already initialized");
    auto* thread_state = ThrState::Instance();
    Pthread* thread = thread_state->Alloc(nullptr, true);
    ASSERT_MSG(thread, "Unable to allocate the primary libkernel thread record");

    static std::atomic<int> TidCounter = 100000;
    thread->tid = ++TidCounter;
    thread->magic = Pthread::ThrMagic;
    thread->name = "Game:Main";
    thread->attr = PthreadAttrDefault;
    thread->attr.stackaddr_attr = reinterpret_cast<void*>(stack_start);
    thread->attr.stacksize_attr = stack_size;
    thread->attr.guardsize_attr = 0;
    thread->attr.flags |= PthreadAttrFlags::StackUser;
    thread->native_thr = std::make_unique<Core::NativeThread>(native_thread);
    thread->native_ready = true;
    thread->state = PthreadState::Running;
    thread->refcount = 1;
    thread_state->Link(nullptr, thread);
    g_curthread = thread;
}

int PS5_SYSV_ABI posix_pthread_create(PthreadT* thread, const PthreadAttrT* attr,
                                      PthreadEntryFunc start_routine, void* arg) {
    return posix_pthread_create_name_np(thread, attr, start_routine, arg, nullptr);
}

int PS5_SYSV_ABI posix_pthread_getthreadid_np() {
    return g_curthread->tid;
}

int PS5_SYSV_ABI posix_pthread_getname_np(PthreadT thread, char* name) {
    if (thread == g_curthread) {
        // Can skip locking and reference logic if thread is curthread.
        std::memcpy(name, thread->name.data(), std::min<size_t>(thread->name.size(), 32));
        return PROSPERO_OK;
    }

    // Find the thread in the list of active threads.
    auto* thread_state = ThrState::Instance();
    if (int ret = thread_state->RefAdd(thread, false); ret != 0) {
        return POSIX_ESRCH;
    }

    // Lock the thread.
    thread->lock->lock();

    // Get the thread name
    if (thread->state != PthreadState::Dead) {
        std::memcpy(name, thread->name.data(), std::min<size_t>(thread->name.size(), 32));
    }

    // Unlock and remove reference.
    thread->lock->unlock();
    thread_state->RefDelete(thread);
    return PROSPERO_OK;
}

int PS5_SYSV_ABI posix_pthread_equal(PthreadT thread1, PthreadT thread2) {
    return (thread1 == thread2 ? 1 : 0);
}

PthreadT PS5_SYSV_ABI posix_pthread_self() {
    return g_curthread;
}

void PS5_SYSV_ABI posix_pthread_yield() {
    std::this_thread::yield();
}

int PS5_SYSV_ABI sched_yield() {
    std::this_thread::yield();
    return 0;
}

int PS5_SYSV_ABI posix_getpid() {
    return GLOBAL_PID;
}

// For every pthread_once, as a game's has no room for them.
static std::mutex g_once_mutex;
static Condition g_once_changed;

static void WaitForOnce(const PthreadOnce* once_control) {
    std::unique_lock lock{g_once_mutex};
    g_once_changed.wait(lock, [&] { return once_control->state.load() != PthreadOnceState::Wait; });
}

static void EndOnce(PthreadOnce* once_control, PthreadOnceState state) {
    std::scoped_lock lock{g_once_mutex};
    once_control->state.store(state);
    g_once_changed.notify_all();
}

int PS5_SYSV_ABI posix_pthread_once(PthreadOnce* once_control,
                                    void PS5_SYSV_ABI (*init_routine)()) {
    for (;;) {
        auto state = once_control->state.load();
        if (state == PthreadOnceState::Done) {
            return 0;
        }
        if (state == PthreadOnceState::NeverDone) {
            if (once_control->state.compare_exchange_strong(state, PthreadOnceState::InProgress,
                                                            std::memory_order_acquire)) {
                break;
            }
        } else if (state == PthreadOnceState::InProgress) {
            if (once_control->state.compare_exchange_strong(state, PthreadOnceState::Wait,
                                                            std::memory_order_acquire)) {
                WaitForOnce(once_control);
            }
        } else if (state == PthreadOnceState::Wait) {
            WaitForOnce(once_control);
        } else {
            return POSIX_EINVAL;
        }
    }

    const auto once_cancel_handler = [](void* arg) PS5_SYSV_ABI {
        auto* once_control2 = static_cast<PthreadOnce*>(arg);
        auto state = PthreadOnceState::InProgress;
        if (once_control2->state.compare_exchange_strong(state, PthreadOnceState::NeverDone,
                                                         std::memory_order_release)) {
            return;
        }

        EndOnce(once_control2, PthreadOnceState::NeverDone);
    };

    PthreadCleanup cup;
    posix_pthread_cleanup_push_imp(once_cancel_handler, once_control, &cup);
    init_routine();
    posix_pthread_cleanup_pop_imp(0);

    auto state = PthreadOnceState::InProgress;
    if (once_control->state.compare_exchange_strong(state, PthreadOnceState::Done,
                                                    std::memory_order_release)) {
        return 0;
    }
    EndOnce(once_control, PthreadOnceState::Done);
    return 0;
}

int PS5_SYSV_ABI posix_pthread_rename_np(PthreadT thread, const char* name) {
    LOG_INFO(Lib_Kernel, "name = {}", name ? name : "(null)");
    auto* thread_state = ThrState::Instance();
    auto* memory = Core::Memory::Instance();

    // TODO: another thread's host name, with Common::SetThreadName.
    if (thread == g_curthread) {
        // If the requested thread is curthread, skip locking and reference logic.
        thread->name = name ? name : std::string{""};
        // The log names the thread by its new name.
        Common::SetCurrentThreadName(thread->name.c_str());
        if (name && False(thread->attr.flags & PthreadAttrFlags::StackUser)) {
            VAddr stack_addr = std::bit_cast<VAddr>(thread->attr.stackaddr_attr);
            memory->NameVirtualRange(stack_addr, thread->attr.stacksize_attr, name);
        }
        return PROSPERO_OK;
    }

    // Find the thread in the list of active threads.
    if (int ret = thread_state->RefAdd(thread, false); ret != 0) {
        return POSIX_ESRCH;
    }

    // Lock the thread.
    thread->lock->lock();

    // Set the thread and thread stack names.
    if (thread->state != PthreadState::Dead) {
        thread->name = name ? name : std::string{""};
        if (name && False(thread->attr.flags & PthreadAttrFlags::StackUser)) {
            VAddr stack_addr = std::bit_cast<VAddr>(thread->attr.stackaddr_attr);
            memory->NameVirtualRange(stack_addr, thread->attr.stacksize_attr, name);
        }
    }

    // Unlock and remove reference.
    thread->lock->unlock();
    thread_state->RefDelete(thread);
    return PROSPERO_OK;
}

void PS5_SYSV_ABI posix_pthread_set_name_np(PthreadT thread, const char* name) {
    posix_pthread_rename_np(thread, name);
}

// Locks a thread that hasn't ended.
static int LockThread(PthreadT thread) {
    if (thread != nullptr && thread == g_curthread) {
        thread->lock->lock();
        return 0;
    }
    return ThrState::Instance()->FindThread(thread, /*include dead*/ false);
}

static bool IsRealtimePrio(int prio) {
    return prio >= PROSPERO_KERNEL_PRIO_FIFO_LOWEST && prio <= PROSPERO_KERNEL_PRIO_FIFO_HIGHEST;
}

int PS5_SYSV_ABI posix_sched_get_priority_max(SchedPolicy policy) {
    if (policy != SchedPolicy::Fifo && policy != SchedPolicy::RoundRobin) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    return PROSPERO_KERNEL_PRIO_FIFO_HIGHEST;
}

int PS5_SYSV_ABI posix_sched_get_priority_min(SchedPolicy policy) {
    if (policy != SchedPolicy::Fifo && policy != SchedPolicy::RoundRobin) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    return PROSPERO_KERNEL_PRIO_FIFO_LOWEST;
}

int PS5_SYSV_ABI posix_pthread_getschedparam(PthreadT thread, SchedPolicy* policy,
                                             SchedParam* param) {
    if (policy == nullptr || param == nullptr) {
        return POSIX_EINVAL;
    }
    if (const int ret = LockThread(thread); ret != 0) {
        return ret;
    }
    *policy = thread->attr.sched_policy;
    param->sched_priority = thread->attr.prio;
    thread->lock->unlock();
    return 0;
}

int PS5_SYSV_ABI posix_pthread_setschedparam(PthreadT thread, SchedPolicy policy,
                                             const SchedParam* param) {
    if ((policy != SchedPolicy::Fifo && policy != SchedPolicy::RoundRobin) || param == nullptr) {
        return POSIX_EINVAL;
    }
    if (const int ret = LockThread(thread); ret != 0) {
        return ret;
    }
    const bool is_valid = IsRealtimePrio(param->sched_priority);
    if (is_valid) {
        thread->attr.sched_policy = policy;
        thread->attr.prio = param->sched_priority;
    }
    thread->lock->unlock();
    return is_valid ? 0 : POSIX_EINVAL;
}

int PS5_SYSV_ABI posix_pthread_setprio(PthreadT thread, int prio) {
    if (const int ret = LockThread(thread); ret != 0) {
        return ret;
    }
    // Kept without being looked at when the thread isn't a realtime one.
    const bool is_valid = thread->attr.sched_policy == SchedPolicy::Other || IsRealtimePrio(prio);
    if (is_valid) {
        thread->attr.prio = prio;
    }
    thread->lock->unlock();
    return is_valid ? 0 : POSIX_EINVAL;
}

int PS5_SYSV_ABI posix_pthread_getprio(PthreadT thread) {
    SchedPolicy policy{};
    SchedParam param{};
    if (const int ret = posix_pthread_getschedparam(thread, &policy, &param); ret != 0) {
        *__Error() = ret;
        return -1;
    }
    return param.sched_priority;
}

int PS5_SYSV_ABI scePthreadGetprio(PthreadT thread, int* prio) {
    SchedPolicy policy{};
    SchedParam param{};
    // Whatever went wrong.
    if (posix_pthread_getschedparam(thread, &policy, &param) != 0) {
        return POSIX_ESRCH;
    }
    *prio = param.sched_priority;
    return 0;
}

// The CPUs are in the first 64 bits, and there are no more of them.
int PS5_SYSV_ABI posix_pthread_getaffinity_np(PthreadT thread, size_t cpusetsize, Cpuset* cpuset) {
    if (cpuset == nullptr) {
        return POSIX_EINVAL;
    }
    if (cpusetsize < sizeof(cpuset->bits)) {
        return POSIX_ERANGE;
    }
    if (const int ret = LockThread(thread); ret != 0) {
        return ret;
    }
    const u64 bits = thread->affinity;
    thread->lock->unlock();
    std::memset(static_cast<void*>(cpuset), 0, cpusetsize);
    cpuset->bits = bits;
    return 0;
}

int PS5_SYSV_ABI posix_pthread_setaffinity_np(PthreadT thread, size_t cpusetsize,
                                              const Cpuset* cpuset) {
    if (cpuset == nullptr) {
        return POSIX_EINVAL;
    }
    if (cpusetsize < sizeof(cpuset->bits)) {
        return POSIX_ERANGE;
    }
    if (const int ret = LockThread(thread); ret != 0) {
        return ret;
    }
    // CPUs a game doesn't have are kept, as in shadPS4; none at all can't be.
    const bool is_valid = cpuset->bits != 0;
    if (is_valid) {
        thread->affinity = cpuset->bits;
    }
    thread->lock->unlock();
    return is_valid ? 0 : POSIX_EINVAL;
}

int PS5_SYSV_ABI scePthreadGetaffinity(PthreadT thread, u64* mask) {
    Cpuset cpuset{};
    const int ret = posix_pthread_getaffinity_np(thread, sizeof(cpuset), &cpuset);
    if (ret == 0) {
        *mask = cpuset.bits;
    }
    return ret;
}

int PS5_SYSV_ABI scePthreadSetaffinity(PthreadT thread, u64 mask) {
    const Cpuset cpuset{.bits = mask, ._reserved = 0};
    return posix_pthread_setaffinity_np(thread, sizeof(cpuset), &cpuset);
}

// A priority and an affinity in one.
int PS5_SYSV_ABI scePthreadSetBesteffort(PthreadT thread, int prio, u64 mask) {
    if (mask == 0) {
        return POSIX_EINVAL;
    }
    if (const int ret = posix_pthread_setprio(thread, prio); ret != 0) {
        return ret;
    }
    return scePthreadSetaffinity(thread, mask);
}

void RegisterThread(HleModuleDefinition& module) {
    auto& lib_posix = module.AddLibrary("libScePosix", 1, "libkernel");
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    // Posix
    lib_posix.Export<&posix_pthread_once>("Z4QosVuAsA0");
    lib_posix.Export<&posix_pthread_equal>("7Xl257M4VNI");
    lib_posix.Export<&posix_pthread_self>("EotR8a3ASf4");
    lib_posix.Export<&posix_pthread_yield>("B5GmVDKwpn0");
    lib_posix.Export<&posix_pthread_detach>("+U1R4WtXvoc");
    lib_posix.Export<&posix_pthread_exit>("FJrT5LuUBAU");
    lib_posix.Export<&posix_pthread_join>("h9CcP3J0oVM");
    lib_posix.Export<&posix_pthread_create>("OxhIB8LB-PQ");
    lib_posix.Export<&posix_pthread_create_name_np>("Jmi+9w9u0E4");
    lib_posix.Export<&posix_pthread_rename_np>("9vyP6Z7bqzc");
    lib_posix.Export<&sched_yield>("6XG4B33N09g");
    lib_posix.Export<&posix_getpid>("HoLVWNanBBc");
    lib_posix.Export<&posix_sched_get_priority_max>("CBNtXOoef-E");
    lib_posix.Export<&posix_sched_get_priority_min>("m0iS6jNsXds");
    lib_posix.Export<&posix_pthread_getschedparam>("FIs3-UQT9sg");
    lib_posix.Export<&posix_pthread_setschedparam>("Xs9hdiD7sAA");
    lib_posix.Export<&posix_pthread_getprio>("aO+WS2xWuo4");
    lib_posix.Export<&posix_pthread_setprio>("a2P9wYGeZvc");

    // Posix-Kernel
    lib.Export<&posix_pthread_once>("Z4QosVuAsA0");
    lib.Export<&posix_pthread_self>("EotR8a3ASf4");
    lib.Export<&posix_pthread_create>("OxhIB8LB-PQ");
    lib.Export<&posix_pthread_create_name_np>("Jmi+9w9u0E4");
    lib.Export<&posix_pthread_rename_np>("9vyP6Z7bqzc");
    lib.Export<&posix_pthread_detach>("+U1R4WtXvoc");
    lib.Export<&posix_pthread_equal>("7Xl257M4VNI");
    lib.Export<&posix_pthread_join>("h9CcP3J0oVM");
    lib.Export<&posix_pthread_timedjoin_np>("PkS44IGrDkM");
    lib.Export<&posix_pthread_exit>("FJrT5LuUBAU");
    lib.Export<&posix_pthread_getthreadid_np>("3eqs37G74-s");
    lib.Export<&posix_pthread_cleanup_push_imp>("1xvtUVx1-Sg");
    lib.Export<&posix_pthread_cleanup_pop_imp>("iWsFlYMf3Kw");
    lib.Export<&posix_sched_get_priority_max>("CBNtXOoef-E");
    lib.Export<&posix_sched_get_priority_min>("m0iS6jNsXds");
    lib.Export<&posix_pthread_getschedparam>("FIs3-UQT9sg");
    lib.Export<&posix_pthread_setschedparam>("Xs9hdiD7sAA");
    lib.Export<&posix_pthread_getprio>("aO+WS2xWuo4");
    lib.Export<&posix_pthread_setprio>("a2P9wYGeZvc");
    lib.Export<&posix_pthread_getaffinity_np>("Jb2uGFMr688");
    lib.Export<&posix_pthread_setaffinity_np>("5KWrg7-ZqvE");

    // Prospero
    lib.ExportProspero<&posix_pthread_once>("14bOACANTBo");
    lib.ExportProspero<&posix_pthread_rename_np>("GBUY7ywdULE");
    lib.ExportProspero<&posix_pthread_create_name_np>("6UgtwV+0zb4");
    lib.ExportProspero<&posix_pthread_detach>("4qGrR6eoP9Y");
    lib.ExportProspero<&posix_pthread_join>("onNY9Byn-W8");
    lib.ExportProspero<&posix_pthread_timedjoin_np>("HLUSF4Oi7Pc");
    lib.ExportProspero<&posix_pthread_getname_np>("How7B8Oet6k");
    lib.ExportProspero<&posix_pthread_getschedparam>("P41kTWUS3EI");
    lib.ExportProspero<&posix_pthread_setschedparam>("oIRFTjoILbg");
    lib.ExportProspero<&scePthreadGetprio>("1tKyG7RlMJo");
    lib.ExportProspero<&posix_pthread_setprio>("W0Hpm2X0uPE");
    lib.ExportProspero<&scePthreadGetaffinity>("rcrVFJsQWRY");
    lib.ExportProspero<&scePthreadSetaffinity>("bt3CTBKmGyI");
    lib.ExportProspero<&scePthreadSetBesteffort>("i3tB6CuvHb4");
    lib.Export<&posix_pthread_getname_np>("9HzfhdtESio");
    lib.Export<&posix_pthread_exit>("3kg7rT0NQIs");
    lib.Export<&posix_pthread_self>("aI+OeCz8xrQ");
    lib.Export<&posix_pthread_set_name_np>("oxMp8uPqa+U");
    lib.Export<&posix_pthread_equal>("3PtV6p3QNX4");
    lib.Export<&posix_pthread_yield>("T72hz6ffq08");
    lib.Export<&posix_pthread_getthreadid_np>("EI-5-jlq2dE");
    lib.Export<&_sceKernelSetThreadDtors>("rNhWz+lvOMU");
    lib.Export<&sched_yield>("6XG4B33N09g");
    lib.Export<&posix_getpid>("HoLVWNanBBc");
}

} // namespace Libraries::Kernel
