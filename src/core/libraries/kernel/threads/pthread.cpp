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

#include <algorithm>
#include <bit>
#include <cstring>
#include <thread>
#include <fmt/format.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/memory.h"

#if defined(ARCH_X86_64) || defined(__arm64__) || defined(__aarch64__)
extern "C" void* PS5_SYSV_ABI _runOnAnotherStack(void* arg, void* func,
                                                 void* stackb) asm("_runOnAnotherStack");
#else
void* PS5_SYSV_ABI _runOnAnotherStack(void* arg, void* func, void* stackb) {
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

static int JoinThread(PthreadT pthread, void** thread_return) {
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
    pthread->join_wait_cv.wait(
        wait_lock, [&] { return pthread->tid.load(std::memory_order_acquire) == TidTerminated; });
    wait_lock.unlock();

    if (curthread != nullptr) {
        std::scoped_lock lock{*curthread->lock};
        curthread->join_target = nullptr;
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
    return JoinThread(pthread, thread_return);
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
    Common::SetCurrentThreadName(curthread->name.c_str());
    Core::InitializeTLS();

    curthread->native_thr->Initialize();

    /* Run the current thread's start routine with argument: */
    auto* const stack =
        (void*)(((size_t)curthread->attr.stackaddr_attr + curthread->attr.stacksize_attr) & (~15));
    void* ret = _runOnAnotherStack(curthread->arg, (void*)curthread->start_routine, stack);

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
        // TODO: apply it to the thread, with the affinity.
        new_thread->attr.cpusetsize = 0;
        new_thread->attr.cpuset = nullptr;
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

    if (new_thread->attr.stackaddr_attr == nullptr) {
        /* Add additional stack space for HLE */
        static constexpr size_t AdditionalStack = 128_KB;
        new_thread->attr.stacksize_attr += AdditionalStack;
    }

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

    // The emulator names the game's first thread from the host.
    auto* memory = Core::Memory::Instance();
    if (name && (curthread == nullptr || memory->IsValidMapping(reinterpret_cast<VAddr>(name)))) {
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
                once_control->state.wait(PthreadOnceState::Wait);
            }
        } else if (state == PthreadOnceState::Wait) {
            once_control->state.wait(state);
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

        once_control2->state.store(PthreadOnceState::NeverDone, std::memory_order_release);
        once_control2->state.notify_all();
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
    once_control->state.store(PthreadOnceState::Done);
    once_control->state.notify_all();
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

void RegisterThread(Core::Loader::SymbolsResolver* sym) {
    // Posix
    LIB_FUNCTION("Z4QosVuAsA0", "libScePosix", 1, "libkernel", posix_pthread_once);
    LIB_FUNCTION("7Xl257M4VNI", "libScePosix", 1, "libkernel", posix_pthread_equal);
    LIB_FUNCTION("EotR8a3ASf4", "libScePosix", 1, "libkernel", posix_pthread_self);
    LIB_FUNCTION("B5GmVDKwpn0", "libScePosix", 1, "libkernel", posix_pthread_yield);
    LIB_FUNCTION("+U1R4WtXvoc", "libScePosix", 1, "libkernel", posix_pthread_detach);
    LIB_FUNCTION("FJrT5LuUBAU", "libScePosix", 1, "libkernel", posix_pthread_exit);
    LIB_FUNCTION("h9CcP3J0oVM", "libScePosix", 1, "libkernel", posix_pthread_join);
    LIB_FUNCTION("OxhIB8LB-PQ", "libScePosix", 1, "libkernel", posix_pthread_create);
    LIB_FUNCTION("Jmi+9w9u0E4", "libScePosix", 1, "libkernel", posix_pthread_create_name_np);
    LIB_FUNCTION("9vyP6Z7bqzc", "libScePosix", 1, "libkernel", posix_pthread_rename_np);
    LIB_FUNCTION("6XG4B33N09g", "libScePosix", 1, "libkernel", sched_yield);
    LIB_FUNCTION("HoLVWNanBBc", "libScePosix", 1, "libkernel", posix_getpid);

    // Posix-Kernel
    LIB_FUNCTION("Z4QosVuAsA0", "libkernel", 1, "libkernel", posix_pthread_once);
    LIB_FUNCTION("EotR8a3ASf4", "libkernel", 1, "libkernel", posix_pthread_self);
    LIB_FUNCTION("OxhIB8LB-PQ", "libkernel", 1, "libkernel", posix_pthread_create);
    LIB_FUNCTION("Jmi+9w9u0E4", "libkernel", 1, "libkernel", posix_pthread_create_name_np);
    LIB_FUNCTION("9vyP6Z7bqzc", "libkernel", 1, "libkernel", posix_pthread_rename_np);
    LIB_FUNCTION("+U1R4WtXvoc", "libkernel", 1, "libkernel", posix_pthread_detach);
    LIB_FUNCTION("7Xl257M4VNI", "libkernel", 1, "libkernel", posix_pthread_equal);
    LIB_FUNCTION("h9CcP3J0oVM", "libkernel", 1, "libkernel", posix_pthread_join);
    LIB_FUNCTION("FJrT5LuUBAU", "libkernel", 1, "libkernel", posix_pthread_exit);
    LIB_FUNCTION("3eqs37G74-s", "libkernel", 1, "libkernel", posix_pthread_getthreadid_np);
    LIB_FUNCTION("1xvtUVx1-Sg", "libkernel", 1, "libkernel", posix_pthread_cleanup_push_imp);
    LIB_FUNCTION("iWsFlYMf3Kw", "libkernel", 1, "libkernel", posix_pthread_cleanup_pop_imp);

    // Prospero
    LIB_FUNCTION("14bOACANTBo", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_once));
    LIB_FUNCTION("GBUY7ywdULE", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_rename_np));
    LIB_FUNCTION("6UgtwV+0zb4", "libkernel", 1, "libkernel",
                 PROSPERO(posix_pthread_create_name_np));
    LIB_FUNCTION("4qGrR6eoP9Y", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_detach));
    LIB_FUNCTION("onNY9Byn-W8", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_join));
    LIB_FUNCTION("How7B8Oet6k", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_getname_np));
    LIB_FUNCTION("9HzfhdtESio", "libkernel", 1, "libkernel", posix_pthread_getname_np);
    LIB_FUNCTION("3kg7rT0NQIs", "libkernel", 1, "libkernel", posix_pthread_exit);
    LIB_FUNCTION("aI+OeCz8xrQ", "libkernel", 1, "libkernel", posix_pthread_self);
    LIB_FUNCTION("oxMp8uPqa+U", "libkernel", 1, "libkernel", posix_pthread_set_name_np);
    LIB_FUNCTION("3PtV6p3QNX4", "libkernel", 1, "libkernel", posix_pthread_equal);
    LIB_FUNCTION("T72hz6ffq08", "libkernel", 1, "libkernel", posix_pthread_yield);
    LIB_FUNCTION("EI-5-jlq2dE", "libkernel", 1, "libkernel", posix_pthread_getthreadid_np);
    LIB_FUNCTION("rNhWz+lvOMU", "libkernel", 1, "libkernel", _sceKernelSetThreadDtors);
    LIB_FUNCTION("6XG4B33N09g", "libkernel", 1, "libkernel", sched_yield);
    LIB_FUNCTION("HoLVWNanBBc", "libkernel", 1, "libkernel", posix_getpid);
}

} // namespace Libraries::Kernel
