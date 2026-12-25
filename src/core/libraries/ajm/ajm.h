// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  A dummy libSceAjm, for libSceAudiodec.native as LLE. The structures are shadPS4's.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Ajm {

enum class AjmCodecType : u32 {
    Mp3Dec = 0,
    At9Dec = 1,
    M4aacDec = 2,
};

struct AjmBatchInfo {
    void* buffer;
    u64 offset;
    u64 size;
};

struct AjmBatchError {
    s32 error_code;
    const void* job_addr;
    u32 cmd_offset;
    const void* job_ra;
};

struct AjmSidebandResult {
    s32 result;
    s32 internal_result;
};

struct AjmSidebandStream {
    s32 input_consumed;
    s32 output_written;
    u64 total_decoded_samples;
};

struct AjmSidebandFormat {
    u32 num_channels;
    u32 channel_mask;
    u32 sampl_freq;
    u32 sample_encoding;
    u32 bitrate;
    u32 reserved;
};

s32 PS5_SYSV_ABI sceAjmInitialize(s64 reserved, u32* out_context);
s32 PS5_SYSV_ABI sceAjmFinalize(u32 context);
s32 PS5_SYSV_ABI sceAjmModuleRegister(u32 context, u32 codec_type, s64 reserved);
s32 PS5_SYSV_ABI sceAjmModuleUnregister(u32 context, u32 codec_type);
s32 PS5_SYSV_ABI sceAjmInstanceCreate(u32 context, u32 codec_type, u64 flags, u32* out_instance);
s32 PS5_SYSV_ABI sceAjmInstanceDestroy(u32 context, u32 instance);
u32 PS5_SYSV_ABI sceAjmInstanceCodecType(u32 instance);
s32 PS5_SYSV_ABI sceAjmBatchInitialize(void* buffer, u64 size, AjmBatchInfo* info);
s32 PS5_SYSV_ABI sceAjmBatchJobControl(AjmBatchInfo* info, u32 instance, u64 flags,
                                       const void* sideband_input, u64 sideband_input_size,
                                       void* sideband_output, u64 sideband_output_size);
s32 PS5_SYSV_ABI sceAjmBatchJobRun(AjmBatchInfo* info, u32 instance, u64 flags, const void* input,
                                   u64 input_size, void* output, u64 output_size,
                                   void* sideband_output, u64 sideband_output_size);
s32 PS5_SYSV_ABI sceAjmBatchStart(u32 context, AjmBatchInfo* info, s32 priority,
                                  AjmBatchError* error, u32* out_batch);
s32 PS5_SYSV_ABI sceAjmBatchWait(u32 context, u32 batch, u32 timeout, AjmBatchError* error);

void RegisterLib(HleModuleDefinition& module);
// libSceAjmi, a module of its own.
void RegisterInternalLib(HleModuleDefinition& module);

} // namespace Libraries::Ajm
