// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  A dummy libSceAjm, for libSceAudiodec.native as LLE. The structures are shadPS4's.
//   2026-12-25  The whole library: the functions that fill a batch by themselves, and the ones that
//               look into the sound.
//   2026-12-26  The functions with a job each, which FMOD decodes with, and their results.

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
    OpusDec = 24,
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

struct AjmBuffer {
    u8* address;
    u64 size;
};

enum class AjmFormatEncoding : u32 {
    S16 = 0,
    S32 = 1,
    Float = 2,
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
    AjmFormatEncoding sample_encoding;
    u32 bitrate;
    u32 reserved;
};

struct AjmSidebandGaplessDecode {
    u32 total_samples;
    u16 skip_samples;
    u16 skipped_samples;
};

struct AjmSidebandMFrame {
    u32 num_frames;
    u32 reserved;
};

struct AjmDecAt9ConfigData {
    u32 channels;
    u32 sample_rate;
    u32 frame_samples;
    u32 superframe_samples;
    u32 superframe_bytes;
};

// What the functions with a job each give.
struct AjmDecodeResult {
    AjmSidebandResult result;
    AjmSidebandStream stream;
    AjmSidebandMFrame frames;
};
static_assert(sizeof(AjmDecodeResult) == 32);

struct AjmDecodeSingleResult {
    AjmSidebandResult result;
    AjmSidebandStream stream;
};

struct AjmGetInfoResult {
    AjmSidebandResult result;
    AjmSidebandFormat format;
};

struct AjmGetGaplessDecodeResult {
    AjmSidebandResult result;
    AjmSidebandGaplessDecode gapless;
};

enum class AjmDecMp3OflType : u32 {
    None = 0,
    Lame = 1,
    Vbri = 2,
    Fgh = 3,
    VbriAndFgh = 4,
};

struct AjmDecMp3ParseFrame {
    u64 frame_size;
    u32 num_channels;
    u32 samples_per_channel;
    u32 bitrate;
    u32 sample_rate;
    u32 encoder_delay;
    u32 num_frames;
    u32 total_samples;
    AjmDecMp3OflType ofl_type;
};

s32 PS5_SYSV_ABI sceAjmInitialize(s64 flags, u32* out_context);
s32 PS5_SYSV_ABI sceAjmFinalize(u32 context_id);
s32 PS5_SYSV_ABI sceAjmModuleRegister(u32 context_id, u32 codec_type, s64 reserved);
s32 PS5_SYSV_ABI sceAjmModuleUnregister(u32 context_id, u32 codec_type);
s32 PS5_SYSV_ABI sceAjmMemoryRegister(u32 context_id, void* address, u64 num_pages);
s32 PS5_SYSV_ABI sceAjmMemoryUnregister(u32 context_id, void* address);
s32 PS5_SYSV_ABI sceAjmInstanceCreate(u32 context_id, u32 codec_type, u64 flags, u32* out_instance);
s32 PS5_SYSV_ABI sceAjmInstanceDestroy(u32 context_id, u32 instance);
u32 PS5_SYSV_ABI sceAjmInstanceCodecType(u32 instance);

s32 PS5_SYSV_ABI sceAjmBatchInitialize(void* buffer, u64 size, AjmBatchInfo* info);
s32 PS5_SYSV_ABI sceAjmBatchJobControl(AjmBatchInfo* info, u32 instance, u64 flags,
                                       const void* sideband_input, u64 sideband_input_size,
                                       void* sideband_output, u64 sideband_output_size);
s32 PS5_SYSV_ABI sceAjmBatchJobRun(AjmBatchInfo* info, u32 instance, u64 flags, const void* input,
                                   u64 input_size, void* output, u64 output_size,
                                   void* sideband_output, u64 sideband_output_size);
s32 PS5_SYSV_ABI sceAjmBatchJobRunSplit(AjmBatchInfo* info, u32 instance, u64 flags,
                                        const AjmBuffer* inputs, u64 num_inputs,
                                        const AjmBuffer* outputs, u64 num_outputs,
                                        void* sideband_output, u64 sideband_output_size);
// Each writes a control or a run job, with the flags for what it does.
s32 PS5_SYSV_ABI sceAjmBatchJobInitialize(AjmBatchInfo* info, u32 instance, const void* parameters,
                                          u64 parameters_size, AjmSidebandResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobClearContext(AjmBatchInfo* info, u32 instance,
                                            AjmSidebandResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobSetGaplessDecode(AjmBatchInfo* info, u32 instance,
                                                const AjmSidebandGaplessDecode* gapless, s32 reset,
                                                AjmSidebandResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobDecode(AjmBatchInfo* info, u32 instance, const void* input,
                                      u64 input_size, void* output, u64 output_size,
                                      AjmDecodeResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobDecodeSingle(AjmBatchInfo* info, u32 instance, const void* input,
                                            u64 input_size, void* output, u64 output_size,
                                            AjmDecodeSingleResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobDecodeSplit(AjmBatchInfo* info, u32 instance,
                                           const AjmBuffer* inputs, u64 num_inputs,
                                           const AjmBuffer* outputs, u64 num_outputs,
                                           AjmDecodeResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobGetInfo(AjmBatchInfo* info, u32 instance, AjmGetInfoResult* result);
s32 PS5_SYSV_ABI sceAjmBatchJobGetCodecInfo(AjmBatchInfo* info, u32 instance, void* result,
                                            u64 result_size);
s32 PS5_SYSV_ABI sceAjmBatchJobGetGaplessDecode(AjmBatchInfo* info, u32 instance,
                                                AjmGetGaplessDecodeResult* result);
s32 PS5_SYSV_ABI sceAjmBatchErrorDump(const AjmBatchInfo* info, const AjmBatchError* error);
s32 PS5_SYSV_ABI sceAjmBatchStart(u32 context_id, AjmBatchInfo* info, s32 priority,
                                  AjmBatchError* error, u32* out_batch);

// The PS4's way: the game has the batch's buffer, and each returns where the next job goes.
void* PS5_SYSV_ABI sceAjmBatchJobControlBufferRa(void* buffer, u32 instance, u64 flags,
                                                 const void* sideband_input,
                                                 u64 sideband_input_size, void* sideband_output,
                                                 u64 sideband_output_size,
                                                 const void* return_address);
void* PS5_SYSV_ABI sceAjmBatchJobInlineBuffer(void* buffer, const void* data, u64 size,
                                              const void** out_address);
void* PS5_SYSV_ABI sceAjmBatchJobRunBufferRa(void* buffer, u32 instance, u64 flags,
                                             const void* input, u64 input_size, void* output,
                                             u64 output_size, void* sideband_output,
                                             u64 sideband_output_size, const void* return_address);
void* PS5_SYSV_ABI sceAjmBatchJobRunSplitBufferRa(void* buffer, u32 instance, u64 flags,
                                                  const AjmBuffer* inputs, u64 num_inputs,
                                                  const AjmBuffer* outputs, u64 num_outputs,
                                                  void* sideband_output, u64 sideband_output_size,
                                                  const void* return_address);
s32 PS5_SYSV_ABI sceAjmBatchStartBuffer(u32 context_id, u8* batch, u32 batch_size, s32 priority,
                                        AjmBatchError* error, u32* out_batch);

s32 PS5_SYSV_ABI sceAjmBatchWait(u32 context_id, u32 batch, u32 timeout, AjmBatchError* error);
s32 PS5_SYSV_ABI sceAjmBatchCancel(u32 context_id, u32 batch);

s32 PS5_SYSV_ABI sceAjmDecAt9ParseConfigData(const void* config_data, AjmDecAt9ConfigData* out);
s32 PS5_SYSV_ABI sceAjmDecMp3ParseFrame(const u8* stream, u32 stream_size, s32 parse_ofl,
                                        AjmDecMp3ParseFrame* out);
const char* PS5_SYSV_ABI sceAjmStrError(s32 error);

void RegisterLib(HleModuleDefinition& module);
// libSceAjmi, a module of its own.
void RegisterInternalLib(HleModuleDefinition& module);

} // namespace Libraries::Ajm
