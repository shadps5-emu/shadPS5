// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  From shadPS4's barrier.cpp. The waiters sleep on the semaphores the other waits do,
//               and a barrier can be named, once, as in PS5's libkernel.

#include <list>
#include <memory>
#include <mutex>
#include <new>

#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

struct PthreadBarrier {
    // Held by the threads in it: the last to arrive may destroy the barrier as the others leave.
    struct State {
        std::mutex mutex;
        std::list<BinarySemaphore*> waiters;
        u32 count{};
        bool is_named{};
    };
    std::shared_ptr<State> state = std::make_shared<State>();
};
using PthreadBarrierT = PthreadBarrier*;

struct PthreadBarrierAttr {
    s32 pshared{};
};
using PthreadBarrierAttrT = PthreadBarrierAttr*;

// What the last thread to arrive gets, the others getting 0.
static constexpr s32 BARRIER_SERIAL_THREAD = -1;

static s32 PS5_SYSV_ABI posix_pthread_barrier_init(PthreadBarrierT* barrier,
                                                   [[maybe_unused]] const PthreadBarrierAttrT* attr,
                                                   u32 count) {
    if (barrier == nullptr || count == 0) {
        return POSIX_EINVAL;
    }
    auto* created = new (std::nothrow) PthreadBarrier{};
    if (created == nullptr) {
        return POSIX_ENOMEM;
    }
    created->state->count = count;
    *barrier = created;
    return 0;
}

static s32 PS5_SYSV_ABI scePthreadBarrierInit(PthreadBarrierT* barrier,
                                              const PthreadBarrierAttrT* attr, u32 count,
                                              const char* name) {
    const s32 ret = posix_pthread_barrier_init(barrier, attr, count);
    if (ret == 0) {
        (*barrier)->state->is_named = name != nullptr;
    }
    return ret;
}

static s32 PS5_SYSV_ABI posix_pthread_barrier_destroy(PthreadBarrierT* barrier) {
    if (barrier == nullptr || *barrier == nullptr) {
        return POSIX_EINVAL;
    }
    {
        std::scoped_lock lk{(*barrier)->state->mutex};
        if (!(*barrier)->state->waiters.empty()) {
            return POSIX_EBUSY;
        }
    }
    delete *barrier;
    *barrier = nullptr;
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_barrier_wait(PthreadBarrierT* barrier) {
    if (barrier == nullptr || *barrier == nullptr) {
        return POSIX_EINVAL;
    }
    const auto state = (*barrier)->state;
    std::unique_lock lk{state->mutex};
    if (state->waiters.size() + 1 >= state->count) {
        // Empty from here, for the threads that come round again.
        for (auto* waiter : state->waiters) {
            waiter->release();
        }
        state->waiters.clear();
        return BARRIER_SERIAL_THREAD;
    }
    BinarySemaphore wake{0};
    state->waiters.push_back(&wake);
    lk.unlock();
    wake.acquire();
    // Until the one that woke it is done with the semaphore.
    lk.lock();
    return 0;
}

// The last thread's -1 isn't an error to turn into a PROSPERO one.
static s32 PS5_SYSV_ABI scePthreadBarrierWait(PthreadBarrierT* barrier) {
    const s32 ret = posix_pthread_barrier_wait(barrier);
    return ret > 0 ? ret + PROSPERO_KERNEL_ERROR_UNKNOWN : ret;
}

static s32 PS5_SYSV_ABI posix_pthread_barrier_setname_np(PthreadBarrierT* barrier,
                                                         const char* name) {
    if (barrier == nullptr || *barrier == nullptr || name == nullptr) {
        return POSIX_EINVAL;
    }
    std::scoped_lock lk{(*barrier)->state->mutex};
    if ((*barrier)->state->is_named) {
        return POSIX_EAGAIN;
    }
    (*barrier)->state->is_named = true;
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_barrierattr_init(PthreadBarrierAttrT* attr) {
    if (attr == nullptr) {
        return POSIX_EINVAL;
    }
    *attr = new (std::nothrow) PthreadBarrierAttr{};
    return *attr != nullptr ? 0 : POSIX_ENOMEM;
}

static s32 PS5_SYSV_ABI posix_pthread_barrierattr_destroy(PthreadBarrierAttrT* attr) {
    if (attr == nullptr || *attr == nullptr) {
        return POSIX_EINVAL;
    }
    // libkernel leaves the pointer. Cleared, a second destroy is EINVAL and frees nothing twice.
    delete *attr;
    *attr = nullptr;
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_barrierattr_getpshared(const PthreadBarrierAttrT* attr,
                                                             s32* pshared) {
    if (attr == nullptr || *attr == nullptr) {
        return POSIX_EINVAL;
    }
    *pshared = (*attr)->pshared;
    return 0;
}

static s32 PS5_SYSV_ABI posix_pthread_barrierattr_setpshared(PthreadBarrierAttrT* attr,
                                                             s32 pshared) {
    // Within the process only.
    if (attr == nullptr || *attr == nullptr || pshared != 0) {
        return POSIX_EINVAL;
    }
    (*attr)->pshared = 0;
    return 0;
}

void RegisterBarrier(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    auto& lib_posix = module.AddLibrary("libScePosix", 1, "libkernel");
    // Posix
    lib_posix.Export<&posix_pthread_barrier_init>("ZsXLFtd2jqQ");
    lib_posix.Export<&posix_pthread_barrier_destroy>("+Pqub9HZCPo");
    lib_posix.Export<&posix_pthread_barrier_wait>("CawZgCYqXWk");
    lib_posix.Export<&posix_pthread_barrierattr_init>("4nqCnLJSvck");
    lib_posix.Export<&posix_pthread_barrierattr_destroy>("AsCQCYTbe80");
    lib_posix.Export<&posix_pthread_barrierattr_getpshared>("a5JZMyjFV68");
    lib_posix.Export<&posix_pthread_barrierattr_setpshared>("jqrGJJxFhmU");

    // Posix-Kernel
    lib.Export<&posix_pthread_barrier_init>("ZsXLFtd2jqQ");
    lib.Export<&posix_pthread_barrier_destroy>("+Pqub9HZCPo");
    lib.Export<&posix_pthread_barrier_wait>("CawZgCYqXWk");
    lib.Export<&posix_pthread_barrier_setname_np>("WwRRAkhjARM");
    lib.Export<&posix_pthread_barrierattr_init>("4nqCnLJSvck");
    lib.Export<&posix_pthread_barrierattr_destroy>("AsCQCYTbe80");
    lib.Export<&posix_pthread_barrierattr_getpshared>("a5JZMyjFV68");
    lib.Export<&posix_pthread_barrierattr_setpshared>("jqrGJJxFhmU");

    // Prospero
    lib.ExportProspero<&scePthreadBarrierInit>("5dgOEPsEGqw");
    lib.ExportProspero<&posix_pthread_barrier_destroy>("HudB2Jv2MPY");
    lib.Export<&scePthreadBarrierWait>("t9vVyTglqHQ");
    lib.ExportProspero<&posix_pthread_barrierattr_init>("SDkV9xhINKI");
    lib.ExportProspero<&posix_pthread_barrierattr_destroy>("oT-j4DqJHY8");
    lib.ExportProspero<&posix_pthread_barrierattr_getpshared>("SkutDtgqJ9g");
    lib.ExportProspero<&posix_pthread_barrierattr_setpshared>("NpfpcLf5PYM");
}

} // namespace Libraries::Kernel
