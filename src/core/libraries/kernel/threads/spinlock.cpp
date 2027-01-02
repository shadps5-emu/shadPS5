// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  The pthread spinlocks, which shadPS4 doesn't have, behaving as PS5's libkernel's.
//   2027-01-01  A raised exception interrupts a thread that spins.

#include <atomic>
#include <new>
#include <thread>

#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/sync/interrupt.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

struct PthreadSpinlock {
    // The thread that has it, or 0.
    std::atomic<s32> owner{};
};
using PthreadSpinlockT = PthreadSpinlock*;

// Looks at a taken lock between yields. libkernel looks 100000 times, on a CPU of its own.
static constexpr int SPIN_LOOPS = 1000;

static bool SpinTake(PthreadSpinlock* lock) {
    s32 free = 0;
    return lock->owner.compare_exchange_strong(
        free, g_curthread->tid.load(), std::memory_order_acquire, std::memory_order_relaxed);
}

static s32 PS5_SYSV_ABI posix_pthread_spin_init(PthreadSpinlockT* lock, s32 pshared) {
    if (lock == nullptr || pshared != 0) {
        return POSIX_EINVAL;
    }
    auto* created = new (std::nothrow) PthreadSpinlock{};
    if (created == nullptr) {
        return POSIX_ENOMEM;
    }
    *lock = created;
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_spin_destroy(PthreadSpinlockT* lock) {
    if (lock == nullptr || *lock == nullptr) {
        return POSIX_EINVAL;
    }
    delete *lock;
    *lock = nullptr;
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_spin_trylock(PthreadSpinlockT* lock) {
    if (lock == nullptr || *lock == nullptr) {
        return POSIX_EINVAL;
    }
    return SpinTake(*lock) ? 0 : POSIX_EBUSY;
}

static s32 PS5_SYSV_ABI posix_pthread_spin_lock(PthreadSpinlockT* lock) {
    if (lock == nullptr || *lock == nullptr) {
        return POSIX_EINVAL;
    }
    PthreadSpinlock* spinlock = *lock;
    if (SpinTake(spinlock)) {
        return 0;
    }
    const InterruptibleWait wait;
    while (!SpinTake(spinlock)) {
        for (int i = 0; spinlock->owner.load(std::memory_order_relaxed) != 0; i++) {
            if (i >= SPIN_LOOPS) {
                std::this_thread::yield();
                i = 0;
            }
        }
    }
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_spin_unlock(PthreadSpinlockT* lock) {
    if (lock == nullptr || *lock == nullptr) {
        return POSIX_EINVAL;
    }
    // Its owner's to unlock.
    s32 self = g_curthread->tid;
    return (*lock)->owner.compare_exchange_strong(self, 0, std::memory_order_release,
                                                  std::memory_order_relaxed)
               ? 0
               : POSIX_EPERM;
}

void RegisterSpinlock(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&posix_pthread_spin_init>("ZMn3clnAGBA");
    lib.Export<&posix_pthread_spin_destroy>("IJIggoPZExk");
    lib.Export<&posix_pthread_spin_lock>("pw+70ClLYlY");
    lib.Export<&posix_pthread_spin_trylock>("rCTGkBIHfPY");
    lib.Export<&posix_pthread_spin_unlock>("LEfMMCT+SlM");
}

} // namespace Libraries::Kernel
