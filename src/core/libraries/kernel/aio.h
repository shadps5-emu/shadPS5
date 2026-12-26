// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-26  libkernel's asynchronous reads and writes, after shadPS4's aio.h.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

enum ProsperoKernelAioState : u32 {
    PROSPERO_KERNEL_AIO_STATE_SUBMITTED = 1,
    PROSPERO_KERNEL_AIO_STATE_PROCESSING = 2,
    PROSPERO_KERNEL_AIO_STATE_COMPLETED = 3,
    PROSPERO_KERNEL_AIO_STATE_ABORTED = 4,
};

enum ProsperoKernelAioWaitMode : u32 {
    PROSPERO_KERNEL_AIO_WAIT_AND = 1,
    PROSPERO_KERNEL_AIO_WAIT_OR = 2,
};

constexpr s32 PROSPERO_KERNEL_AIO_MAX_REQUESTS = 128; // and ids

using ProsperoKernelAioSubmitId = s32;

struct ProsperoKernelAioResult {
    s64 return_value; // the bytes, or an error
    u32 state;
};
static_assert(sizeof(ProsperoKernelAioResult) == 0x10);

struct ProsperoKernelAioRWRequest {
    s64 offset;
    u64 nbyte;
    void* buf;
    ProsperoKernelAioResult* result;
    s32 fd;
};
static_assert(sizeof(ProsperoKernelAioRWRequest) == 0x28);

struct ProsperoKernelAioSchedulingParam {
    s32 scheduling_window_size;
    s32 delayed_count_limit;
    u32 enable_split;
    u32 split_size;
    u32 split_chunk_size;
};

struct ProsperoKernelAioParam {
    ProsperoKernelAioSchedulingParam low;
    ProsperoKernelAioSchedulingParam mid;
    ProsperoKernelAioSchedulingParam high;
};
static_assert(sizeof(ProsperoKernelAioParam) == 0x3C);

s32 PS5_SYSV_ABI sceKernelAioInitializeImpl(const ProsperoKernelAioParam* param, s32 size);
void PS5_SYSV_ABI sceKernelAioInitializeParam(ProsperoKernelAioParam* param);
s32 PS5_SYSV_ABI sceKernelAioSetParam(ProsperoKernelAioSchedulingParam* param, s32 window_size,
                                      s32 delayed_count, u32 enable_split, u32 split_size,
                                      u32 split_chunk_size);
s32 PS5_SYSV_ABI sceKernelAioSubmitReadCommands(ProsperoKernelAioRWRequest* requests, s32 count,
                                                s32 priority, ProsperoKernelAioSubmitId* id);
s32 PS5_SYSV_ABI sceKernelAioSubmitReadCommandsMultiple(ProsperoKernelAioRWRequest* requests,
                                                        s32 count, s32 priority,
                                                        ProsperoKernelAioSubmitId* ids);
s32 PS5_SYSV_ABI sceKernelAioSubmitWriteCommands(ProsperoKernelAioRWRequest* requests, s32 count,
                                                 s32 priority, ProsperoKernelAioSubmitId* id);
s32 PS5_SYSV_ABI sceKernelAioSubmitWriteCommandsMultiple(ProsperoKernelAioRWRequest* requests,
                                                         s32 count, s32 priority,
                                                         ProsperoKernelAioSubmitId* ids);
s32 PS5_SYSV_ABI sceKernelAioWaitRequest(ProsperoKernelAioSubmitId id, s32* state, u32* usec);
s32 PS5_SYSV_ABI sceKernelAioWaitRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                          s32* states, u32 mode, u32* usec);
s32 PS5_SYSV_ABI sceKernelAioPollRequest(ProsperoKernelAioSubmitId id, s32* state);
s32 PS5_SYSV_ABI sceKernelAioPollRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                          s32* states);
s32 PS5_SYSV_ABI sceKernelAioCancelRequest(ProsperoKernelAioSubmitId id, s32* state);
s32 PS5_SYSV_ABI sceKernelAioCancelRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                            s32* states);
s32 PS5_SYSV_ABI sceKernelAioDeleteRequest(ProsperoKernelAioSubmitId id, s32* result);
s32 PS5_SYSV_ABI sceKernelAioDeleteRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                            s32* results);

void RegisterAio(HleModuleDefinition& module);

} // namespace Libraries::Kernel
