// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's thread_state.h. The thread heap is mapped on first use, and Reset
//               gives back the heap and the stacks, for the next game.
//   2026-12-13  Alloc makes heap TLS for every thread but the primary one, as in shadPS4.

#pragma once

#include <atomic>
#include <list>
#include <mutex>
#include <set>
#include <stack>
#include "common/singleton.h"
#include "common/slab_heap.h"
#include "common/types.h"

namespace Libraries::Kernel {

struct Pthread;
struct PthreadAttr;

struct Stack {
    size_t stacksize; /* Stack size (rounded up). */
    size_t guardsize; /* Guard size. */
    void* stackaddr;  /* Stack address. */
};

struct ThreadState {
    static constexpr size_t GcThreshold = 5;
    static constexpr size_t MaxThreads = 100000;
    static constexpr size_t MaxCachedThreads = 100;

    explicit ThreadState();

    /// Collects the threads that ended, and gives back the thread heap and the stacks. No guest
    /// thread may be running.
    void Reset();

    bool GcNeeded() noexcept {
        std::scoped_lock lk{thread_list_lock};
        return gc_list.size() >= GcThreshold;
    }

    void Collect(Pthread* curthread);

    void TryCollect(Pthread* thread);

    // A thread record and its TCB. The primary thread's TCB is made later, by libkernel's start.
    Pthread* Alloc(Pthread* curthread, bool primary = false);

    void Free(Pthread* curthread, Pthread* thread);

    int FindThread(Pthread* thread, bool include_dead);

    int RefAdd(Pthread* thread, bool include_dead);

    void RefDelete(Pthread* thread);

    int CreateStack(PthreadAttr* attr);

    void FreeStack(PthreadAttr* attr);

    void Link([[maybe_unused]] Pthread* curthread, Pthread* thread) {
        {
            std::scoped_lock lk{thread_list_lock};
            threads.insert(thread);
        }
        active_threads.fetch_add(1);
    }

    void Unlink([[maybe_unused]] Pthread* curthread, Pthread* thread) {
        {
            std::scoped_lock lk{thread_list_lock};
            threads.erase(thread);
        }
        active_threads.fetch_sub(1);
    }

    Common::SlabHeap<Pthread> thread_heap;
    std::set<Pthread*> threads;
    std::list<Pthread*> free_threads;
    std::list<Pthread*> gc_list;
    std::mutex free_thread_lock;
    std::mutex heap_map_lock;
    std::mutex tcb_lock;
    std::mutex thread_list_lock;
    std::atomic<s32> total_threads{};
    std::atomic<s32> active_threads{};
    std::stack<Stack*> dstackq;
    std::list<Stack*> mstackq;
    VAddr last_stack = 0;

private:
    /// Maps the thread heap, if it isn't.
    bool MapHeap();

    VAddr heap_addr = 0;
};

using ThrState = Common::Singleton<ThreadState>;

} // namespace Libraries::Kernel
