// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's exception.h: a signal set, and what the games' libc.prx calls.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

constexpr s32 POSIX_SIGKILL = 9;
constexpr s32 POSIX_SIGSTOP = 17;
constexpr s32 POSIX_SIGNAL_MAX = 128;

constexpr s32 POSIX_SIG_BLOCK = 1;
constexpr s32 POSIX_SIG_UNBLOCK = 2;
constexpr s32 POSIX_SIG_SETMASK = 3;

struct Sigset {
    u32 bits[4];
};
static_assert(sizeof(Sigset) == 0x10);

using SigHandler = PS5_SYSV_ABI void (*)(s32 sig);

// Whether the code at pc is what a signal handler returns to.
s32 PS5_SYSV_ABI _is_signal_return(VAddr pc);
s32 PS5_SYSV_ABI _sigprocmask(s32 how, const Sigset* set, Sigset* oset);
SigHandler PS5_SYSV_ABI posix_signal(s32 sig, SigHandler func);

// For an error a game can't go on after: it ends here.
s32 PS5_SYSV_ABI sceKernelDebugRaiseException(u32 error, s64 unk);
// For one it can, exit() among them.
s32 PS5_SYSV_ABI sceKernelDebugRaiseExceptionOnReleaseMode(u32 error, s64 unk);

void RegisterException(HleModuleDefinition& module);

} // namespace Libraries::Kernel
