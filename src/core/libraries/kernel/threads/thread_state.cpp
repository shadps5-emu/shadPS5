// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's thread_state.cpp, without sleep queues. The thread heap is mapped on
//               first use instead of when the state is made, and Reset gives it back with the
//               stacks.
//   2026-11-25  Each thread has a sleep queue, kept when the thread is reused and freed with it.
//   2026-12-06  A stack and its guard page get back the protection and name they were mapped with
//               before they are unmapped, so that Windows unmaps them as the one mapping they are.
//               Reset asserts that they are one area.
//   2026-12-10  The threads to reap are a Boost small_vector, as in shadPS4.
//   2026-12-13  On the new memory manager and linker: the thread heap is reserved as shadPS4
//               reserves it, and every thread but the primary one has heap TLS. Reset gives back
//               the HLE's space and the guard below each stack too.

#include <cstring>
#include <memory>
#include <boost/container/small_vector.hpp>
#include "common/alignment.h"
#include "common/assert.h"
#include "common/scope_exit.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/sleepq.h"
#include "core/libraries/kernel/threads/tcb.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/tls.h"

namespace Libraries::Kernel {

thread_local Pthread* g_curthread{};

static constexpr u64 ThrHeapSize =
    Common::AlignUp(sizeof(Pthread) * ThreadState::MaxThreads, 16_KB);

ThreadState::ThreadState() = default;

bool ThreadState::MapHeap() {
    std::scoped_lock lk{heap_map_lock};
    if (heap_addr != 0) {
        return true;
    }
    // Reserve memory for maximum amount of threads allowed.
    // As shadPS4 reserves it: a void mapping in the system's range, backed by host memory.
    auto* memory = Core::Memory::Instance();
    auto& impl = memory->GetAddressSpace();
    VAddr addr = impl.SystemReservedVirtualBase();
    const auto ret = memory->MapMemory(&addr, ThrHeapSize, Core::MemoryProt::NoAccess,
                                       Core::MemoryMapFlags::Void, -1, 0, "ThrHeap");
    if (ret != Core::KernelError::Ok) {
        LOG_ERROR(Lib_Kernel, "Unable to reserve thread heap memory: {}", ret);
        return false;
    }
    if (impl.Map(addr, ThrHeapSize) != reinterpret_cast<void*>(addr)) {
        LOG_ERROR(Lib_Kernel, "Unable to map thread heap memory");
        memory->UnmapMemory(addr, ThrHeapSize);
        return false;
    }
    heap_addr = addr;
    thread_heap.Initialize(reinterpret_cast<void*>(addr), ThrHeapSize);
    return true;
}

void ThreadState::Reset() {
    ASSERT_MSG(active_threads == 0, "{} guest threads are still running", active_threads.load());
    // Threads that ended without being joined or detached, with the others.
    {
        std::scoped_lock lk{thread_list_lock};
        for (Pthread* thread : threads) {
            gc_list.push_back(thread);
        }
        threads.clear();
    }
    for (Pthread* thread : gc_list) {
        // A thread that ran is ending: its tid becomes TidTerminated last.
        for (s32 tid = thread->tid.load(); tid != TidTerminated; tid = thread->tid.load()) {
            thread->tid.wait(tid);
        }
    }
    Collect(nullptr);
    {
        std::scoped_lock lk{free_thread_lock};
        for (Pthread* thread : free_threads) {
            delete thread->sleepqueue;
            thread_heap.Free(thread);
        }
        free_threads.clear();
    }
    total_threads = 0;

    // The stacks, which the cache keeps at their top.
    auto* memory = Core::Memory::Instance();
    const auto unmap = [memory](Stack* stack) {
        const VAddr addr = reinterpret_cast<VAddr>(stack->stackaddr);
        const u64 size = stack->stacksize;
        // Below the stack, its own mappings: the HLE's additional space, and the guard.
        const u64 below = ThrHleStack + stack->guardsize;
        memory->UnmapMemory(addr - below, below);
        // The stack must be unmapped whole: on Windows, a part of an anonymous mapping can't be
        // unmapped on its own. A protection or a thread's name on it splits it into areas of
        // their own, so they get back what they were mapped with, which makes it one area
        // again.
        memory->Protect(addr, size, Core::MemoryProt::CpuReadWrite);
        memory->NameVirtualRange(addr, size, "anon");
        ::Libraries::Kernel::ProsperoVirtualQueryInfo info{};
        ASSERT_MSG(memory->VirtualQuery(addr, 0, &info) == Core::KernelError::Ok &&
                       info.start <= addr && info.end >= addr + size,
                   "The stack at {:#x} is in more than one memory area", addr);
        memory->UnmapMemory(addr, size);
    };
    while (!dstackq.empty()) {
        unmap(dstackq.top());
        dstackq.pop();
    }
    for (Stack* stack : mstackq) {
        unmap(stack);
    }
    mstackq.clear();
    last_stack = 0;

    if (heap_addr != 0) {
        memory->UnmapMemory(heap_addr, ThrHeapSize);
        heap_addr = 0;
        std::destroy_at(&thread_heap);
        std::construct_at(&thread_heap);
    }
}

void ThreadState::Collect(Pthread* curthread) {
    boost::container::small_vector<Pthread*, 8> work_list;
    {
        std::scoped_lock lk{thread_list_lock};
        for (auto it = gc_list.begin(); it != gc_list.end();) {
            Pthread* td = *it;
            if (td->tid != TidTerminated) {
                ++it;
                continue;
            }
            work_list.push_back(td);
            it = gc_list.erase(it);
        }
    }
    for (Pthread* td : work_list) {
        // The host thread may still be on the guest stack, ending.
        if (td->native_thr) {
            td->native_thr->Join();
        }
        {
            std::scoped_lock lk{thread_list_lock};
            FreeStack(&td->attr);
        }
        Free(curthread, td);
    }
}

void ThreadState::TryCollect(Pthread* thread) {
    SCOPE_EXIT {
        thread->lock->unlock();
    };
    if (!thread->ShouldCollect()) {
        return;
    }

    thread->refcount++;
    thread->lock->unlock();
    std::scoped_lock lk{thread_list_lock};
    thread->lock->lock();
    thread->refcount--;
    if (thread->ShouldCollect()) {
        threads.erase(thread);
        gc_list.push_back(thread);
    }
}

Pthread* ThreadState::Alloc(Pthread* curthread, bool primary) {
    Pthread* thread = nullptr;
    // A reused thread's sleep queue, which it keeps.
    SleepQueue* sleepqueue = nullptr;
    if (curthread != nullptr) {
        if (GcNeeded()) {
            Collect(curthread);
        }
        std::scoped_lock lk{free_thread_lock};
        if (!free_threads.empty()) {
            thread = free_threads.back();
            free_threads.pop_back();
            sleepqueue = thread->sleepqueue;
        }
    }
    if (thread == nullptr) {
        if (!MapHeap()) {
            return nullptr;
        }
        total_threads.fetch_add(1);
        thread = thread_heap.Allocate();
        if (thread == nullptr) {
            total_threads.fetch_sub(1);
            return nullptr;
        }
    }
    // Every thread but the primary one has its TLS from the heap, as in shadPS4.
    Core::Tcb* tcb = nullptr;
    if (!primary) {
        std::scoped_lock lk{tcb_lock};
        tcb = TcbCtor(thread, 0 /* not initial tls */);
    }
    if (tcb != nullptr || primary) {
        // Initialize thread struct memory to 0. This is safe since it will be constructed
        // immediately after.
        std::destroy_at(thread);
        std::memset(static_cast<void*>(thread), 0, sizeof(Pthread));
        std::construct_at(thread);
        thread->tcb = tcb;
        thread->sleepqueue = sleepqueue != nullptr ? sleepqueue : new SleepQueue{};
    } else {
        delete sleepqueue;
        thread_heap.Free(thread);
        total_threads.fetch_sub(1);
        thread = nullptr;
    }
    return thread;
}

void ThreadState::Free(Pthread* curthread, Pthread* thread) {
    if (curthread != nullptr) {
        std::scoped_lock lk{tcb_lock};
        TcbDtor(thread->tcb);
    } else {
        TcbDtor(thread->tcb);
    }
    thread->tcb = nullptr;
    bool should_free;
    {
        std::scoped_lock lk{free_thread_lock};
        if (free_threads.size() >= MaxCachedThreads) {
            should_free = true;
        } else {
            should_free = false;
            free_threads.push_back(thread);
        }
    }
    if (should_free) {
        delete thread->sleepqueue;
        thread_heap.Free(thread);
        total_threads.fetch_sub(1);
    }
}

int ThreadState::FindThread(Pthread* thread, const bool include_dead) {
    if (thread == nullptr) {
        return POSIX_EINVAL;
    }
    std::scoped_lock lk{thread_list_lock};
    const auto it = threads.find(thread);
    if (it == threads.end()) {
        return POSIX_ESRCH;
    }
    thread->lock->lock();
    if (!include_dead && thread->state == PthreadState::Dead) {
        thread->lock->unlock();
        return POSIX_ESRCH;
    }
    return 0;
}

int ThreadState::RefAdd(Pthread* thread, bool include_dead) {
    if (thread == nullptr) {
        /* Invalid thread: */
        return POSIX_EINVAL;
    }

    if (int ret = FindThread(thread, include_dead); ret != 0) {
        return ret;
    }

    thread->refcount++;
    thread->lock->unlock();
    return 0;
}

void ThreadState::RefDelete(Pthread* thread) {
    thread->lock->lock();
    thread->refcount--;
    TryCollect(thread);
}

} // namespace Libraries::Kernel
