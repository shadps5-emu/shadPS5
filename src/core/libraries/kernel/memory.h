// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  The structs the memory manager fills in, from shadPS4's memory.h. The virtual
//               query info has  S5 fields. No PS4 memory sizes, no sceKernel* functions
//               yet.
//   2026-12-01  Added the memory types, batch map and memory pool batch entries, PRT aperture
//               range and query flags.
//   2026-12-13  The libkernel memory functions shadPS5 has.
//   2026-12-13  RegisterMemory takes the HLE module definition, for the new linker.
//   2026-12-23  What the games' libc.prx asks as it starts.
//   2026-12-25  shadPS4's batch map and PRT aperture functions.

#pragma once

#include <cstddef>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

constexpr u32 PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH = 32;

// OrbisKernelMemoryType
constexpr s32 PROSPERO_KERNEL_MTYPE_C = 11;
constexpr s32 PROSPERO_KERNEL_MTYPE_C_SHARED = 12;
constexpr s32 PROSPERO_KERNEL_MEMORY_TYPE_END = 21;

// Flags of OrbisKernelVirtualQuery and OrbisKernelDirectMemoryQuery.
constexpr s32 PROSPERO_KERNEL_VQ_FIND_NEXT = 1;
// Unnamed in the SDK: the query shows the system's mappings too.
constexpr s32 PROSPERO_KERNEL_VQ_SHOW_SYSTEM = 0x10000;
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

s32 PS5_SYSV_ABI sceKernelVirtualQuery(const void* addr, s32 flags, ProsperoVirtualQueryInfo* info,
                                       u64 infoSize);
s32 PS5_SYSV_ABI sceKernelQueryMemoryProtection(void* addr, void** start, void** end, s32* prot);
s32 PS5_SYSV_ABI sceKernelIsStack(void* addr, void** start, void** end);
s32 PS5_SYSV_ABI sceKernelSetVirtualRangeName(const void* addr, u64 len, const char* name);
s32 PS5_SYSV_ABI sceKernelClearVirtualRangeName(const void* addr, u64 len);
s32 PS5_SYSV_ABI sceKernelMapNamedFlexibleMemory(void** addr_in_out, u64 len, s32 prot, s32 flags,
                                                 const char* name);
s32 PS5_SYSV_ABI sceKernelMapNamedSystemFlexibleMemory(void** addr_in_out, u64 len, s32 prot,
                                                       s32 flags, const char* name);
s32 PS5_SYSV_ABI sceKernelMapFlexibleMemory(void** addr_in_out, u64 len, s32 prot, s32 flags);
s32 PS5_SYSV_ABI sceKernelReserveVirtualRange(void** addr_in_out, u64 len, s32 flags,
                                              u64 alignment);
void* PS5_SYSV_ABI posix_mmap(void* addr, u64 len, s32 prot, s32 flags, s32 fd, s64 offset);
s32 PS5_SYSV_ABI sceKernelMmap(void* addr, u64 len, s32 prot, s32 flags, s32 fd, s64 offset,
                               void** res);
s32 PS5_SYSV_ABI sceKernelMtypeprotect(const void* addr, u64 size, s32 type, s32 prot);
s32 PS5_SYSV_ABI sceKernelMprotect(const void* addr, u64 size, s32 prot);
s32 PS5_SYSV_ABI posix_mprotect(const void* addr, u64 size, s32 prot);
s32 PS5_SYSV_ABI sceKernelMunmap(void* addr, u64 len);
s32 PS5_SYSV_ABI posix_munmap(void* addr, u64 len);
s32 PS5_SYSV_ABI posix_mlock(const void* addr, u64 len);
s32 PS5_SYSV_ABI sceKernelMlock(void* addr, u64 len);
s32 PS5_SYSV_ABI sceKernelReleaseFlexibleMemory(void* addr, u64 len);
s32 PS5_SYSV_ABI sceKernelAvailableFlexibleMemorySize(u64* size_out);
s32 PS5_SYSV_ABI sceKernelConfiguredFlexibleMemorySize(u64* size_out);
u64 PS5_SYSV_ABI sceKernelGetDirectMemorySize();
s32 PS5_SYSV_ABI sceKernelAllocateDirectMemory(s64 search_start, s64 search_end, u64 len,
                                               u64 alignment, s32 memory_type, s64* phys_addr_out);
s32 PS5_SYSV_ABI sceKernelAllocateMainDirectMemory(u64 len, u64 alignment, s32 memory_type,
                                                   s64* phys_addr_out);
s32 PS5_SYSV_ABI sceKernelAvailableDirectMemorySize(s64 search_start, s64 search_end, u64 alignment,
                                                    s64* phys_addr_out, u64* size_out);
s32 PS5_SYSV_ABI sceKernelCheckedReleaseDirectMemory(s64 start, u64 len);
s32 PS5_SYSV_ABI sceKernelReleaseDirectMemory(s64 start, u64 len);
s32 PS5_SYSV_ABI sceKernelGetDirectMemoryType(s64 start, s32* memory_type, s64* region_start,
                                              s64* region_end);
// Where libc keeps its heap's traces: an address of 0 for nowhere.
struct ProsperoKernelModuleSegmentInfo {
    u64 address;
    u64 size;
};

u32 PS5_SYSV_ABI sceKernelIsAddressSanitizerEnabled();
// The functions a sanitizer has in place of malloc's and new's, or null.
const void* PS5_SYSV_ABI sceKernelGetSanitizerMallocReplaceExternal();
const void* PS5_SYSV_ABI sceKernelGetSanitizerNewReplaceExternal();
const void* PS5_SYSV_ABI sceKernelGetSanitizerMallocReplace();
const void* PS5_SYSV_ABI sceKernelGetSanitizerNewReplace();
s32 PS5_SYSV_ABI sceKernelInternalMemoryGetModuleSegmentInfo(ProsperoKernelModuleSegmentInfo* info);
s32 PS5_SYSV_ABI sceKernelMapNamedDirectMemory(void** addr, u64 len, s32 prot, s32 flags,
                                               s64 phys_addr, u64 alignment, const char* name);
s32 PS5_SYSV_ABI sceKernelMapDirectMemory(void** addr, u64 len, s32 prot, s32 flags, s64 phys_addr,
                                          u64 alignment);
s32 PS5_SYSV_ABI sceKernelMapDirectMemory2(void** addr, u64 len, s32 type, s32 prot, s32 flags,
                                           s64 phys_addr, u64 alignment);
s32 PS5_SYSV_ABI sceKernelDirectMemoryQuery(s64 offset, s32 flags, ProsperoQueryInfo* query_info,
                                            u64 info_size);
// Does the entries in order up to one that fails, whose error it returns. num_entries_out, which
// may be null, is how many were done. sceKernelBatchMap's mappings are fixed.
s32 PS5_SYSV_ABI sceKernelBatchMap(ProsperoKernelBatchMapEntry* entries, s32 num_entries,
                                   s32* num_entries_out);
s32 PS5_SYSV_ABI sceKernelBatchMap2(ProsperoKernelBatchMapEntry* entries, s32 num_entries,
                                    s32* num_entries_out, s32 flags);
s32 PS5_SYSV_ABI sceKernelSetPrtAperture(s32 index, void* addr, u64 len);
s32 PS5_SYSV_ABI sceKernelGetPrtAperture(s32 index, void** addr, u64* len);

void RegisterMemory(HleModuleDefinition& module);

} // namespace Libraries::Kernel
