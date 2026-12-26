// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's signal_context.h, without GetXmmPointer. GetRegisters is
//               shadPS5's, for crash reports.
//   2026-12-26  SetTsc.

#pragma once

#include "common/types.h"

namespace Common {

void* GetRip(void* ctx);

void IncrementRip(void* ctx, u64 length);

bool IsWriteError(void* ctx);
bool IsExecuteError(void* ctx);

/// The general registers of a signal's context.
struct Registers {
    u64 rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
    u64 r8, r9, r10, r11, r12, r13, r14, r15;
    u64 rip;
};

Registers GetRegisters(void* ctx);

/// What rdtsc leaves: the counter's halves in edx and eax, and with rdtscp the CPU in ecx.
void SetTsc(void* ctx, u64 tsc, const u32* cpu);

} // namespace Common
