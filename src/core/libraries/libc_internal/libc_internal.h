// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Added only sceLibcHeapGetTraceInfo,
//               which the game's libc.prx calls as it starts.
//   2026-12-22  Registered as a HLE module. memcpy, memmove, memset and strlen, which system
//               modules loaded as LLE import.
//   2026-12-24  What libSceHttp imports.

#pragma once

#include <cstddef>
#include "common/types.h"

namespace Libraries {
struct HleLibraryDefinition;
struct HleModuleDefinition;
} // namespace Libraries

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

struct MallocManagedSize {
    u16 size;
    u16 version;
    u32 reserved;
    u64 max_system_size;
    u64 current_system_size;
    u64 max_inuse_size;
    u64 current_inuse_size;
};
static_assert(sizeof(MallocManagedSize) == 0x28);

void RegisterMemory(HleLibraryDefinition& lib);
void RegisterStr(HleLibraryDefinition& lib);
void RegisterCtype(HleLibraryDefinition& lib);
void RegisterIo(HleLibraryDefinition& lib);

// Forgets the last game's mspaces.
void ResetMemory();
// Clears the heap tracing tables the last game's libc wrote to, its mspaces and exit functions.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::LibcInternal
