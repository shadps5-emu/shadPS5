// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's exception.h: a signal set, and what the games' libc.prx calls.
//   2026-12-29  From shadPS4's exception.h: a signal's context, and the exception handlers.
//   2027-01-01  A raised exception doesn't interrupt the emulator's own code.

#pragma once

#include <cstddef>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

struct Pthread;

constexpr s32 POSIX_SIGHUP = 1;
constexpr s32 POSIX_SIGILL = 4;
constexpr s32 POSIX_SIGFPE = 8;
constexpr s32 POSIX_SIGKILL = 9;
constexpr s32 POSIX_SIGBUS = 10;
constexpr s32 POSIX_SIGSEGV = 11;
constexpr s32 POSIX_SIGSTOP = 17;
constexpr s32 POSIX_SIGUSR1 = 30;
constexpr s32 POSIX_SIGNAL_MAX = 128;

constexpr s32 POSIX_SIG_BLOCK = 1;
constexpr s32 POSIX_SIG_UNBLOCK = 2;
constexpr s32 POSIX_SIG_SETMASK = 3;

struct Sigset {
    u32 bits[4];
};
static_assert(sizeof(Sigset) == 0x10);

struct Mcontext {
    u64 mc_onstack;
    u64 mc_rdi;
    u64 mc_rsi;
    u64 mc_rdx;
    u64 mc_rcx;
    u64 mc_r8;
    u64 mc_r9;
    u64 mc_rax;
    u64 mc_rbx;
    u64 mc_rbp;
    u64 mc_r10;
    u64 mc_r11;
    u64 mc_r12;
    u64 mc_r13;
    u64 mc_r14;
    u64 mc_r15;
    s32 mc_trapno;
    u16 mc_fs;
    u16 mc_gs;
    u64 mc_addr;
    s32 mc_flags;
    u16 mc_es;
    u16 mc_ds;
    u64 mc_err;
    u64 mc_rip;
    u64 mc_cs;
    u64 mc_rflags;
    u64 mc_rsp;
    u64 mc_ss;
    u64 mc_len;
    u64 mc_fpformat;
    u64 mc_ownedfp;
    u64 mc_lbrfrom;
    u64 mc_lbrto;
    u64 mc_aux1;
    u64 mc_aux2;
    u64 mc_fpstate[104];
    u64 mc_fsbase;
    u64 mc_gsbase;
    u64 mc_spare[6];
};

struct Ucontext {
    Sigset uc_sigmask;
    s32 reserved[12];
    Mcontext uc_mcontext;
    u8 rest[0x40];
};
static_assert(offsetof(Ucontext, uc_mcontext.mc_rsp) == 0xF8);
static_assert(sizeof(Ucontext) == 0x500);

using ProsperoKernelExceptionHandler = PS5_SYSV_ABI void (*)(s32 sig, void* context);

using SigHandler = PS5_SYSV_ABI void (*)(s32 sig);

// Whether the code at pc is what a signal handler returns to.
s32 PS5_SYSV_ABI _is_signal_return(VAddr pc);
s32 PS5_SYSV_ABI _sigprocmask(s32 how, const Sigset* set, Sigset* oset);
SigHandler PS5_SYSV_ABI posix_signal(s32 sig, SigHandler func);

// One handler for each signal. Only SIGUSR1's runs, by sceKernelRaiseException.
s32 PS5_SYSV_ABI sceKernelInstallExceptionHandler(s32 sig, ProsperoKernelExceptionHandler handler);
s32 PS5_SYSV_ABI sceKernelRemoveExceptionHandler(s32 sig);
// Interrupts the thread, to run SIGUSR1's handler on it. Inside one of the emulator's functions, it
// runs as the thread leaves it, or once it waits for another of the game's threads.
s32 PS5_SYSV_ABI sceKernelRaiseException(Pthread* thread, s32 sig);
// Forgets the handlers, for the next game.
void ResetExceptionHandlers();

// For an error a game can't go on after: it ends here.
s32 PS5_SYSV_ABI sceKernelDebugRaiseException(u32 error, s64 unk);
// For one it can, exit() among them.
s32 PS5_SYSV_ABI sceKernelDebugRaiseExceptionOnReleaseMode(u32 error, s64 unk);

void RegisterException(HleModuleDefinition& module);

} // namespace Libraries::Kernel
