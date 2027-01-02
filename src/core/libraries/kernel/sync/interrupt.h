// SPDX-FileCopyrightText: Copyright 2027 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2027-01-01  When a thread may run an exception handler: in the game's code, as it leaves a
//               function of the emulator's, and in the waits marked here.

#pragma once

#include <atomic>

#include "common/types.h"

namespace Libraries::Kernel {

// The current thread's. Atomic, as what interrupts it sets them, on the thread itself.
// An exception handler is to run as soon as the thread can.
inline constinit thread_local std::atomic<bool> g_interrupt_pending{false};
// The thread is in an InterruptibleWait.
inline constinit thread_local std::atomic<bool> g_interruptible{false};
inline constinit thread_local std::atomic<bool> g_in_exception_handler{false};
// How many exception handlers it has run.
inline constinit thread_local std::atomic<u32> g_num_interrupts{0};

// Runs the exception handler the thread was interrupted for.
void RunPendingInterrupt();

// Only where none of the emulator's locks is held: the handler may wait for another thread, which
// may need the lock.
inline void CheckInterrupt() {
    if (g_interrupt_pending.load(std::memory_order_relaxed)) [[unlikely]] {
        RunPendingInterrupt();
    }
}

// Around a wait that only another of the game's threads ends: a raised exception interrupts it, and
// it goes on waiting after the handler. As with CheckInterrupt, no lock may be held.
class InterruptibleWait {
public:
    InterruptibleWait() : previous{g_interruptible.load(std::memory_order_relaxed)} {
        g_interruptible.store(true, std::memory_order_relaxed);
        // An interrupt is either seen here or comes after, and runs the handler itself.
        std::atomic_signal_fence(std::memory_order_seq_cst);
        CheckInterrupt();
    }
    ~InterruptibleWait() {
        g_interruptible.store(previous, std::memory_order_relaxed);
    }
    InterruptibleWait(const InterruptibleWait&) = delete;
    InterruptibleWait& operator=(const InterruptibleWait&) = delete;

private:
    const bool previous;
};

} // namespace Libraries::Kernel
