// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Added only sceLibcHeapGetTraceInfo,
//               which the game's libc.prx calls as it starts.
//   2026-12-22  Registered as a HLE module. memcpy, memmove, memset and strlen, which system
//               modules loaded as LLE import.

#pragma once

#include <cstddef>
#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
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

void* PS5_SYSV_ABI internal_memcpy(void* dest, const void* src, size_t n);
void* PS5_SYSV_ABI internal_memmove(void* dest, const void* src, size_t n);
void* PS5_SYSV_ABI internal_memset(void* s, int c, size_t n);
size_t PS5_SYSV_ABI internal_strlen(const char* str);

// Clears the heap tracing tables the last game's libc wrote to.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::LibcInternal
