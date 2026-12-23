// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's tls.h: HOST_CALL, for HLE functions.
//   2026-11-24  The TCB, and setting it per thread. macOS keeps it in a pthread key, as Windows
//               keeps it in a TLS slot, instead of shadPS4's LDT. No InitializeTLS yet.
//   2026-12-13  HOST_CALL moved to host_call.h, as in shadPS4.
//   2026-12-13  InitializeTLS, for guest threads.
//   2026-12-23  The PS5's pointer at fs:[0x38], where libSceFiber keeps the running fiber.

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

/// What the pointer at fs:[0x38] points to. Only the fiber's place is known, from libSceFiber.
struct TcbExtension {
    u64 unknown[6];
    void* current_fiber;
    u64 reserved[9];
};
static_assert(offsetof(TcbExtension, current_fiber) == 0x30);
static_assert(sizeof(TcbExtension) == 0x80);

struct Tcb {
    Tcb* tcb_self;
    DtvEntry* tcb_dtv;
    void* tcb_thread;
    void* tcb_spare[2];
    u64 tcb_canary;
    ::Libraries::Fiber::OrbisFiberContext* tcb_fiber;
    TcbExtension* tcb_extension;
};
// Guest code reads these at fixed offsets from fs.
static_assert(offsetof(Tcb, tcb_self) == 0x0);
static_assert(offsetof(Tcb, tcb_dtv) == 0x8);
static_assert(offsetof(Tcb, tcb_thread) == 0x10);
static_assert(offsetof(Tcb, tcb_canary) == 0x28);
static_assert(offsetof(Tcb, tcb_extension) == 0x38);
static_assert(sizeof(Tcb) == 0x40);

#if defined(_WIN32) || defined(__APPLE__)
/// Gets the thread local storage key for the TCB block: a Windows TLS slot, or a macOS pthread
/// key.
u32 GetTcbKey();
#endif

/// Sets the data pointer to the TCB block.
void SetTcbBase(void* image_address);

/// Retrieves Tcb structure for the calling thread.
Tcb* GetTcbBase();

/// Makes sure TLS is initialized for the thread before entering guest.
void InitializeTLS();

} // namespace Core
