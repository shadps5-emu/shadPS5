// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Added only sceLibcHeapGetTraceInfo,
//               which the game's libc.prx calls as it starts.

#pragma once

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::LibcInternal {

struct HeapTraceInfo {
    u64 size;
    u32 unknown1;
    u32 trace_enabled;
    u64* mspace_atomic_id_mask;
    u64* mstate_table;
};
static_assert(sizeof(HeapTraceInfo) == 32);
constexpr size_t MstateTableSize = 65;

void PS5_SYSV_ABI sceLibcHeapGetTraceInfo(HeapTraceInfo* info);

void Reset();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::LibcInternal
