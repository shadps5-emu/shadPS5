// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  libSceAmpr's command buffers and libkernel's APR, for the games that read their
//               files with them: paths resolved to IDs, file reads recorded in a command buffer,
//               submitted and waited on. A submission runs at once, on the submitting thread.

#pragma once

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {
struct ProsperoKernelStat;
}

namespace Libraries::Ampr {

// libSceAmpr's command buffer, as the game allocates it: the APR one has two more words.
struct AmprCommandBuffer {
    u32 type;
    u32 offset;
    s32 num_commands;
    u32 size;
    u64 buffer;
};
static_assert(sizeof(AmprCommandBuffer) == 0x18);

// What sceKernelAprSubmitCommandBufferAndGetResult writes back.
struct AprResult {
    s32 result;
    u32 error_offset;
};
static_assert(sizeof(AprResult) == 0x8);

// libSceAmpr.
s32 PS5_SYSV_ABI sceAmprCommandBufferConstructor(AmprCommandBuffer* command_buffer);
s32 PS5_SYSV_ABI sceAmprCommandBufferDestructor(AmprCommandBuffer* command_buffer);
s32 PS5_SYSV_ABI sceAmprCommandBufferSetBuffer(AmprCommandBuffer* command_buffer, void* buffer,
                                               u32 size);
s32 PS5_SYSV_ABI sceAmprCommandBufferReset(AmprCommandBuffer* command_buffer);
void* PS5_SYSV_ABI sceAmprCommandBufferClearBuffer(AmprCommandBuffer* command_buffer);
u64 PS5_SYSV_ABI sceAmprCommandBufferGetSize(AmprCommandBuffer* command_buffer);
u64 PS5_SYSV_ABI sceAmprCommandBufferGetCurrentOffset(AmprCommandBuffer* command_buffer);
u32 PS5_SYSV_ABI sceAmprCommandBufferGetNumCommands(AmprCommandBuffer* command_buffer);
void* PS5_SYSV_ABI sceAmprCommandBufferGetBufferBaseAddress(AmprCommandBuffer* command_buffer);
s32 PS5_SYSV_ABI sceAmprAprCommandBufferConstructor(AmprCommandBuffer* command_buffer,
                                                    u64* reserved_state0, u64* reserved_state1);
s32 PS5_SYSV_ABI sceAmprAprCommandBufferDestructor(AmprCommandBuffer* command_buffer);
s32 PS5_SYSV_ABI sceAmprAprCommandBufferReadFile(AmprCommandBuffer* command_buffer,
                                                 u64* reserved_state0, u64* reserved_state1,
                                                 u32 file_id, void* destination, u64 size,
                                                 u64 file_offset);
u64 PS5_SYSV_ABI sceAmprMeasureCommandSizeReadFile(u32 file_id, void* destination, u64 size,
                                                   u64 file_offset);

// libkernel's APR: -1 and errno on an error.
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIds(const char* const* paths, u32 count, u32* ids,
                                                   u32* error_index);
s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsAndFileSizes(const char* const* paths, u32 count,
                                                               u32* ids, u64* sizes,
                                                               u32* error_index);
s32 PS5_SYSV_ABI sceKernelAprGetFileSize(u32 file_id, u64* size);
s32 PS5_SYSV_ABI sceKernelAprGetFileStat(u32 file_id, Kernel::ProsperoKernelStat* stat);
s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBuffer(AmprCommandBuffer* command_buffer, u32 priority);
s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetId(AmprCommandBuffer* command_buffer,
                                                         u32 priority, u32* id);
s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetResult(AmprCommandBuffer* command_buffer,
                                                             u32 priority, AprResult* result,
                                                             u32* id);
s32 PS5_SYSV_ABI sceKernelAprWaitCommandBuffer(u32 id);

// Forgets the resolved files and the command buffers, for the next game.
void Reset();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Ampr
