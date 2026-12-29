// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's cpu_patches.h: the guest's fs accesses only. Modules can be
//               unregistered, and PrePatchInstructions says how many instructions it patched.
//               No trampoline area, SSE4a, RCP/RSQRT, TSC or red-zone patches yet.
//   2026-12-05  The trampoline area.
//   2026-12-26  PatchTscReads.
//   2026-12-26  FindTcbAccesses.
//   2026-12-28  FindBitFieldInstructions.
//   2026-12-28  ProtectRedZones.
//   2026-12-29  WriteCode and WriteReadOnly, for the memory patches.

#pragma once

#include <span>
#include <vector>

#include "common/types.h"
#include "core/red_zone.h"

namespace Core {

/// Registers a module for patching, with the area after it where trampolines go.
void RegisterPatchModule(void* module_ptr, u64 module_size, void* trampoline_area_ptr,
                         u64 trampoline_area_size);

/// Forgets a module, before its memory goes.
void UnregisterPatchModule(void* module_ptr);

/// Patches CPU instructions in a registered module's code ahead of time, where the host can't run
/// them as they are. Returns how many it patched.
u64 PrePatchInstructions(u64 segment_addr, u64 segment_size);

/// Where code may have an instruction on fs:[disp], inside the TCB. They're looked for by their
/// bytes, so what's there has to be checked.
std::vector<u64> FindTcbAccesses(std::span<const u8> code);

/// Where code may have an extrq or insertq whose length and index are constants. They're looked for
/// by their bytes too.
std::vector<u64> FindBitFieldInstructions(std::span<const u8> code);

/// Makes the rdtsc and rdtscp in a registered module's code read the host's TSC scaled by
/// multiplier, a 32.32 fixed point ratio, as sceKernelReadTsc scales it. Before the code runs, and
/// while it's writable. Returns how many it patched.
u64 PatchTscReads(u64 segment_addr, u64 segment_size, u64 multiplier);

/// Keeps what a registered module's functions have below their stack pointers from being
/// overwritten when they access memory that faults: see RedZone::Protect. After the other patches,
/// before the code runs, and while it's writable. segments is what's loaded of the module.
RedZone::Result ProtectRedZones(u64 segment_addr, u64 segment_size,
                                std::span<const VAddr> functions,
                                std::span<const std::span<const u8>> segments);

/// Writes to a registered module's code while the game may be running it: its threads are paused
/// meanwhile. False, with nothing written, if it can't be, or if it's only a part of what was
/// patched for the host.
bool WriteCode(u8* code, std::span<const u8> bytes);

/// Writes to memory that the game can only read.
bool WriteReadOnly(u8* data, std::span<const u8> bytes);

} // namespace Core
