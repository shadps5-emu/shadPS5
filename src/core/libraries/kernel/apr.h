// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  libkernel's half of APR, the PS5's fast file reads: file ids, and the command
//               buffers that libSceAmpr fills. Written from the libkernel and libSceAmpr modules.

#pragma once

#include "common/types.h"
#include "core/libraries/kernel/equeue.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

struct ProsperoKernelStat;

using ProsperoAprFileId = u32;
using ProsperoAprSubmitId = u32;

constexpr ProsperoAprFileId PROSPERO_APR_FILE_ID_INVALID = 0xFFFFFFFF;

// libSceAmpr's command buffer object.
struct ProsperoAmprCommandBuffer {
    u32 type; // state bits: a gather/scatter follows a read, a map is open
    u32 used; // bytes of commands
    u32 num_commands;
    u32 size;
    const u32* buffer;
};
static_assert(sizeof(ProsperoAmprCommandBuffer) == 0x18);

struct ProsperoAprResult {
    s32 result;
    u32 error_offset; // where in the buffer the command that failed is
};
static_assert(sizeof(ProsperoAprResult) == 8);

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIds(const char* const* paths, u32 count,
                                                   ProsperoAprFileId* ids, u32* error_index);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsAndFileSizes(const char* const* paths, u32 count,
                                                               ProsperoAprFileId* ids, u64* sizes,
                                                               u32* error_index);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIds(const char* prefix,
                                                             const char* const* paths, u32 count,
                                                             ProsperoAprFileId* ids,
                                                             u32* error_index);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes(
    const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids, u64* sizes,
    u32* error_index);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsForEach(const char* const* paths, u32 count,
                                                          ProsperoAprFileId* ids, s32* results);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsAndFileSizesForEach(const char* const* paths,
                                                                      u32 count,
                                                                      ProsperoAprFileId* ids,
                                                                      u64* sizes, s32* results);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIdsForEach(
    const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids, s32* results);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizesForEach(
    const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids, u64* sizes,
    s32* results);
s32 PS5_SYSV_ABI sceKernelAprGetFileSize(ProsperoAprFileId id, u64* size);
s32 PS5_SYSV_ABI sceKernelAprGetFileStat(ProsperoAprFileId id, ProsperoKernelStat* sb);

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBuffer(const ProsperoAmprCommandBuffer* cb, u32 priority);
s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetResult(const ProsperoAmprCommandBuffer* cb,
                                                             u32 priority,
                                                             ProsperoAprResult* result,
                                                             ProsperoAprSubmitId* id);
s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetId(const ProsperoAmprCommandBuffer* cb,
                                                         u32 priority, ProsperoAprSubmitId* id);
s32 PS5_SYSV_ABI sceKernelAprWaitCommandBuffer(ProsperoAprSubmitId id);

s32 PS5_SYSV_ABI sceKernelAddAmprEvent(ProsperoKernelEqueue eq, s32 id, void* udata);
s32 PS5_SYSV_ABI sceKernelDeleteAmprEvent(ProsperoKernelEqueue eq, s32 id);

// Forgets the last game's file and submit ids.
void ResetApr();

void RegisterApr(HleModuleDefinition& module);

} // namespace Libraries::Kernel
