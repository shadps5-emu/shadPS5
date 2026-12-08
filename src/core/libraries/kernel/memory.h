// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  The structs the memory manager fills in, from shadPS4's memory.h. The virtual
//               query info has  S5 fields. No PS4 memory sizes, no sceKernel* functions
//               yet.
//   2026-12-01  Added the memory types, batch map and memory pool batch entries, PRT aperture
//               range and query flags.
//   2026-12-08  shadPS4's memory types, for the memory map.

#pragma once

#include <cstddef>

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {

enum MemoryTypes : u32 {
    PROSPERO_KERNEL_WB_ONION = 0,  // write - back mode (Onion bus)
    PROSPERO_KERNEL_WC_GARLIC = 3, // write - combining mode (Garlic bus)
    PROSPERO_KERNEL_WB_GARLIC = 10 // write - back mode (Garlic bus)
};

constexpr u32 PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH = 32;

// ProsperoKernelMemoryType
constexpr s32 PROSPERO_KERNEL_MTYPE_C = 11;
constexpr s32 PROSPERO_KERNEL_MTYPE_C_SHARED = 12;
constexpr s32 PROSPERO_KERNEL_MEMORY_TYPE_END = 21;

// Flags of ProsperoKernelVirtualQuery and ProsperoKernelDirectMemoryQuery.
constexpr s32 PROSPERO_KERNEL_VQ_FIND_NEXT = 1;
constexpr s32 PROSPERO_KERNEL_DMQ_FIND_NEXT = 1;

constexpr u64 PROSPERO_KERNEL_FIXED_PRT_APERTURE_START_ADDR = 0x0f00000000ULL;
constexpr u64 PROSPERO_KERNEL_FIXED_PRT_APERTURE_SIZE = 0x0010000000ULL;
constexpr u64 PROSPERO_KERNEL_FIXED_PRT_APERTURE_END_ADDR =
    PROSPERO_KERNEL_FIXED_PRT_APERTURE_START_ADDR + PROSPERO_KERNEL_FIXED_PRT_APERTURE_SIZE;
constexpr s32 PROSPERO_KERNEL_MAX_PRT_APERTURE_INDEX = 2;

struct ProsperoQueryInfo {
    uintptr_t start;
    uintptr_t end;
    s32 memoryType;
};

struct ProsperoVirtualQueryInfo {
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
    char name[PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH];
    u8 gpu_mask_id;
    u8 reserved2;
};
static_assert(sizeof(ProsperoVirtualQueryInfo) == 72,
              "ProsperoVirtualQueryInfo struct size is incorrect");
static_assert(offsetof(ProsperoVirtualQueryInfo, name) == 33,
              "ProsperoVirtualQueryInfo name offset is incorrect");
static_assert(offsetof(ProsperoVirtualQueryInfo, gpu_mask_id) == 65,
              "ProsperoVirtualQueryInfo gpu_mask_id offset is incorrect");

struct ProsperoKernelMemoryPoolBlockStats {
    s32 available_flushed_blocks;
    s32 available_cached_blocks;
    s32 allocated_flushed_blocks;
    s32 allocated_cached_blocks;
};
static_assert(sizeof(ProsperoKernelMemoryPoolBlockStats) == 16,
              "ProsperoKernelMemoryPoolBlockStats struct size is incorrect");

// ProsperoKernelMapEntryOperation
enum class ProsperoKernelMapEntryOperation : s32 {
    MapDirect = 0,
    Unmap = 1,
    Protect = 2,
    MapFlexible = 3,
    TypeProtect = 4,
};

struct ProsperoKernelBatchMapEntry {
    uintptr_t start;
    s64 offset;
    u64 length;
    s8 protection;
    s8 type;
    s16 pad1;
    s32 operation;
};
static_assert(sizeof(ProsperoKernelBatchMapEntry) == 32,
              "ProsperoKernelBatchMapEntry struct size is incorrect");
static_assert(offsetof(ProsperoKernelBatchMapEntry, operation) == 28,
              "ProsperoKernelBatchMapEntry operation offset is incorrect");

constexpr u32 PROSPERO_KERNEL_MEMORY_POOL_OP_COMMIT = 1;
constexpr u32 PROSPERO_KERNEL_MEMORY_POOL_OP_DECOMMIT = 2;
constexpr u32 PROSPERO_KERNEL_MEMORY_POOL_OP_PROTECT = 3;
constexpr u32 PROSPERO_KERNEL_MEMORY_POOL_OP_TYPE_PROTECT = 4;
constexpr u32 PROSPERO_KERNEL_MEMORY_POOL_OP_MOVE = 5;

struct ProsperoKernelMemoryPoolBatchEntry {
    u32 op;
    u32 flags;
    union {
        struct {
            uintptr_t addr;
            u64 len;
            u8 prot;
            u8 type;
        } commit;
        struct {
            uintptr_t addr;
            u64 len;
        } decommit;
        struct {
            uintptr_t addr;
            u64 len;
            u8 prot;
        } protect;
        struct {
            uintptr_t addr;
            u64 len;
            u8 prot;
            u8 type;
        } type_protect;
        struct {
            uintptr_t dst;
            uintptr_t src;
            u64 len;
        } move;
        uintptr_t padding[3];
    };
};
static_assert(sizeof(ProsperoKernelMemoryPoolBatchEntry) == 32,
              "ProsperoKernelMemoryPoolBatchEntry struct size is incorrect");

void PS5_SYSV_ABI _sceKernelRtldSetApplicationHeapAPI(void* func[]);

void RegisterMemory(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
