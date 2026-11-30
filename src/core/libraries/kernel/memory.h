// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  The structs the memory manager fills in, from shadPS4's memory.h. The virtual
//               query info has  S5 fields. No PS4 memory sizes, no sceKernel* functions
//               yet.

#pragma once

#include <cstddef>

#include "common/types.h"

namespace Libraries::Kernel {

constexpr u32 ORBIS_KERNEL_MAXIMUM_NAME_LENGTH = 32;

struct OrbisQueryInfo {
    uintptr_t start;
    uintptr_t end;
    s32 memoryType;
};

struct OrbisVirtualQueryInfo {
    uintptr_t start;
    uintptr_t end;
    u64 offset;
    s32 protection;
    s32 memory_type;
    u8 is_flexible : 1;
    u8 is_direct : 1;
    u8 is_stack : 1;
    u8 is_pooled : 1;
    u8 is_committed : 1;
    u8 is_gpu_prt : 1;
    u8 amm_usage : 1;
    u8 reserved : 1;
    char name[ORBIS_KERNEL_MAXIMUM_NAME_LENGTH];
    u8 gpu_mask_id;
    u8 reserved2;
};
static_assert(sizeof(OrbisVirtualQueryInfo) == 72,
              "OrbisVirtualQueryInfo struct size is incorrect");
static_assert(offsetof(OrbisVirtualQueryInfo, name) == 33,
              "OrbisVirtualQueryInfo name offset is incorrect");
static_assert(offsetof(OrbisVirtualQueryInfo, gpu_mask_id) == 65,
              "OrbisVirtualQueryInfo gpu_mask_id offset is incorrect");

struct OrbisKernelMemoryPoolBlockStats {
    s32 available_flushed_blocks;
    s32 available_cached_blocks;
    s32 allocated_flushed_blocks;
    s32 allocated_cached_blocks;
};
static_assert(sizeof(OrbisKernelMemoryPoolBlockStats) == 16,
              "OrbisKernelMemoryPoolBlockStats struct size is incorrect");

// TODO: the batch map and memory pool batch entries, with the sceKernel* functions.

} // namespace Libraries::Kernel
