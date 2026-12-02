// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's tls.h: HOST_CALL, for HLE functions.
//   2026-11-24  The TCB, and setting it per thread. macOS keeps it in a pthread key, as Windows
//               keeps it in a TLS slot, instead of shadPS4's LDT. No InitializeTLS yet.

#pragma once

#include <cstddef>
#include <cstring>
#include "common/types.h"
#ifdef _WIN32
#include <malloc.h>
#endif

namespace Libraries::Fiber {
struct OrbisFiberContext;
}

namespace Core {

union DtvEntry {
    std::size_t counter;
    u8* pointer;
};

struct Tcb {
    Tcb* tcb_self;
    DtvEntry* tcb_dtv;
    void* tcb_thread;
    void* tcb_spare[2];
    u64 tcb_canary;
    ::Libraries::Fiber::OrbisFiberContext* tcb_fiber;
};
// Guest code reads these at fixed offsets from fs.
static_assert(offsetof(Tcb, tcb_self) == 0x0);
static_assert(offsetof(Tcb, tcb_dtv) == 0x8);
static_assert(offsetof(Tcb, tcb_thread) == 0x10);
static_assert(offsetof(Tcb, tcb_canary) == 0x28);
static_assert(sizeof(Tcb) == 0x38);

#if defined(_WIN32) || defined(__APPLE__)
/// Gets the thread local storage key for the TCB block: a Windows TLS slot, or a macOS pthread
/// key.
u32 GetTcbKey();
#endif

/// Sets the data pointer to the TCB block.
void SetTcbBase(void* image_address);

/// Retrieves Tcb structure for the calling thread.
Tcb* GetTcbBase();

// TODO: InitializeTLS, with guest threads.

template <auto f>
struct HostCallWrapperImpl;

template <class ReturnType, class... Args, PS5_SYSV_ABI ReturnType (*func)(Args...)>
struct HostCallWrapperImpl<func> {
    static ReturnType PS5_SYSV_ABI wrap(Args... args) {
        return func(args...);
    }
};

#define HOST_CALL(func) (Core::HostCallWrapperImpl<func>::wrap)

} // namespace Core
