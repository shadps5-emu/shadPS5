// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  shadPS4's videodec2.h, whose structures are the PS5's too. VP9, which is new on the
//   PS5.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}
namespace Libraries::Videodec2 {

class VdecDecoder;

using ProsperoVideodec2Decoder = VdecDecoder*;
using ProsperoVideodec2ComputeQueue = void*;

enum class ProsperoVideodec2CodecType : u32 {
    Avc = 1,
    Hevc = 974921,
    Vp9 = 2382845,
};

struct ProsperoVideodec2DecoderConfigInfo {
    u64 this_size;
    u32 resource_type;
    ProsperoVideodec2CodecType codec_type;
    u32 profile;
    u32 max_level;
    s32 max_frame_width;
    s32 max_frame_height;
    s32 max_dpb_frame_count;
    u32 decode_pipeline_depth;
    ProsperoVideodec2ComputeQueue compute_queue;
    u64 cpu_affinity_mask;
    s32 cpu_thread_priority;
    bool optimize_progressive_video;
    bool check_memory_type;
    u8 reserved0;
    u8 reserved1;
    void* extra_config_info;
};
static_assert(sizeof(ProsperoVideodec2DecoderConfigInfo) == 0x48);

struct ProsperoVideodec2DecoderMemoryInfo {
    u64 this_size;
    u64 cpu_memory_size;
    void* cpu_memory;
    u64 gpu_memory_size;
    void* gpu_memory;
    u64 cpu_gpu_memory_size;
    void* cpu_gpu_memory;
    u64 max_frame_buffer_size;
    u32 frame_buffer_alignment;
    u32 reserved0;
};
static_assert(sizeof(ProsperoVideodec2DecoderMemoryInfo) == 0x48);

struct ProsperoVideodec2InputData {
    u64 this_size;
    void* au_data;
    u64 au_size;
    u64 pts_data;
    u64 dts_data;
    u64 attached_data;
};
static_assert(sizeof(ProsperoVideodec2InputData) == 0x30);

struct ProsperoVideodec2OutputInfo {
    u64 this_size;
    bool is_valid;
    bool is_error_frame;
    u8 picture_count;
    ProsperoVideodec2CodecType codec_type;
    u32 frame_width;
    u32 frame_pitch;
    u32 frame_height;
    void* frame_buffer;
    u64 frame_buffer_size;
    u32 frame_format;
    u32 frame_pitch_in_bytes;
};
static_assert(sizeof(ProsperoVideodec2OutputInfo) == 0x38);

struct ProsperoVideodec2FrameBuffer {
    u64 this_size;
    void* frame_buffer;
    u64 frame_buffer_size;
    bool is_accepted;
};
static_assert(sizeof(ProsperoVideodec2FrameBuffer) == 0x20);

struct ProsperoVideodec2DirectMemoryInfo {
    u64 this_size;
    u64 memory_size;
    void* memory_addr;
    u64 reserved;
};
static_assert(sizeof(ProsperoVideodec2DirectMemoryInfo) == 0x20);

struct ProsperoVideodec2ComputeMemoryInfo {
    u64 this_size;
    u64 cpu_gpu_memory_size;
    void* cpu_gpu_memory;
};
static_assert(sizeof(ProsperoVideodec2ComputeMemoryInfo) == 0x18);

struct ProsperoVideodec2ComputeConfigInfo {
    u64 this_size;
    u16 compute_pipe_id;
    u16 compute_queue_id;
    bool check_memory_type;
    u8 reserved0;
    u16 reserved1;
};
static_assert(sizeof(ProsperoVideodec2ComputeConfigInfo) == 0x10);

struct ProsperoVideodec2AvcPictureInfo {
    u64 this_size;

    bool is_valid;

    u64 pts_data;
    u64 dts_data;
    u64 attached_data;

    u8 idr_pictureflag;

    u8 profile_idc;
    u8 level_idc;
    u32 pic_width_in_mbs_minus1;
    u32 pic_height_in_map_units_minus1;
    u8 frame_mbs_only_flag;

    u8 frame_cropping_flag;
    u32 frame_crop_left_offset;
    u32 frame_crop_right_offset;
    u32 frame_crop_top_offset;
    u32 frame_crop_bottom_offset;

    u8 aspect_ratio_info_present_flag;
    u8 aspect_ratio_idc;
    u16 sar_width;
    u16 sar_height;

    u8 video_signal_type_present_flag;
    u8 video_format;
    u8 video_full_range_flag;
    u8 colour_description_present_flag;
    u8 colour_primaries;
    u8 transfer_characteristics;
    u8 matrix_coefficients;

    u8 timing_info_present_flag;
    u32 num_units_in_tick;
    u32 time_scale;
    u8 fixed_frame_rate_flag;

    u8 bitstream_restriction_flag;
    u8 max_dec_frame_buffering;

    u8 pic_struct_present_flag;
    u8 pic_struct;
    u8 field_pic_flag;
    u8 bottom_field_flag;

    u8 sequence_parameter_set_present_flag;
    u8 picture_parameter_set_present_flag;
    u8 au_delimiter_present_flag;
    u8 end_of_sequence_present_flag;
    u8 end_of_stream_present_flag;
    u8 filler_data_present_flag;
    u8 picture_timing_sei_present_flag;
    u8 buffering_period_sei_present_flag;

    u8 constraint_set0_flag;
    u8 constraint_set1_flag;
    u8 constraint_set2_flag;
    u8 constraint_set3_flag;
    u8 constraint_set4_flag;
    u8 constraint_set5_flag;
};
static_assert(sizeof(ProsperoVideodec2AvcPictureInfo) == 0x78);

struct ProsperoVideodec2HevcPictureInfo {
    u64 this_size;
    bool is_valid;
    u64 pts_data;
    u64 dts_data;
    u64 attached_data;
    u32 pic_width_in_luma_samples;
    u32 pic_height_in_luma_samples;
    u8 bit_depth_luma_minus8;
    u8 bit_depth_chroma_minus8;
    u8 timing_info_present_flag;
    u32 num_units_in_tick;
    u32 time_scale;
    u32 aspect_ratio_info_present_flag;
    u8 aspect_ratio_idc;
    u16 sar_width;
    u16 sar_height;
    u8 video_signal_type_present_flag;
    u8 video_format;
    u8 video_full_range_flag;
    u8 colour_description_present_flag;
    u8 colour_primaries;
    u8 transfer_characteristics;
    u8 matrix_coeffs;
    u8 frame_field_info_present_flag;
    u32 pic_struct;
    u32 source_scan_type;
    u32 duplicate_flag;
    u32 conformance_window_flag;
    u32 conf_win_left_offset;
    u32 conf_win_right_offset;
    u32 conf_win_top_offset;
    u32 conf_win_bottom_offset;
    u32 default_display_window_flag;
    u32 def_disp_win_left_offset;
    u32 def_disp_win_right_offset;
    u32 def_disp_win_top_offset;
    u32 def_disp_win_bottom_offset;
    u8 chroma_loc_info_present_flag;
    u8 chroma_sample_loc_type_top_field;
    u8 chroma_sample_loc_type_bottom_field;
    u8 field_seq_flag;
    u8 video_parameter_set_present_flag;
    u8 sequence_parameter_set_present_flag;
    u8 picture_parameter_set_present_flag;
    u8 au_delimiter_present_flag;
    u8 end_of_sequence_present_flag;
    u8 end_of_stream_present_flag;
    u8 filler_data_present_flag;
    u8 picture_timing_sei_present_flag;
    u8 buffering_period_sei_present_flag;
    u8 frame_packing_arrangement_sei_present_flag;
    u8 alternative_transfer_characteristics_sei_present_flag;
    u8 idr_pictureflag;
    u8 irap_picture_flag;
    u8 general_profile_space;
    u8 general_tier_flag;
    u8 general_profile_idc;
    u8 general_progressive_source_flag;
    u8 general_interlaced_source_flag;
    u8 general_frame_only_constraint_flag;
    u8 general_level_idc;
    u8 sub_layer_profile_present_flag;
    u8 sub_layer_level_present_flag;
    u8 sub_layer_profile_space;
    u8 sub_layer_tier_flag;
    u8 sub_layer_profile_idc;
    u8 sub_layer_level_idc;
    u8 sub_layer_ordering_info_present_flag;
    u8 max_dec_pic_buffering_minus1;
    u8 preferred_transfer_characteristics;
    u8 frame_cropping_flag;
    u32 frame_crop_left_offset;
    u32 frame_crop_right_offset;
    u32 frame_crop_top_offset;
    u32 frame_crop_bottom_offset;
};
static_assert(sizeof(ProsperoVideodec2HevcPictureInfo) == 0xB8);

struct ProsperoVideodec2Vp9PictureInfo {
    u64 this_size;
    bool is_valid;
    u64 pts_data;
    u64 dts_data;
    u64 attached_data;
    u32 unknown0[4];
    u8 bit_depth;
    u8 unknown1[0x1F];
};
static_assert(sizeof(ProsperoVideodec2Vp9PictureInfo) == 0x58);

s32 PS5_SYSV_ABI
sceVideodec2QueryComputeMemoryInfo(ProsperoVideodec2ComputeMemoryInfo* compute_mem_info);

s32 PS5_SYSV_ABI
sceVideodec2AllocateComputeQueue(const ProsperoVideodec2ComputeConfigInfo* compute_cfg_info,
                                 const ProsperoVideodec2ComputeMemoryInfo* compute_mem_info,
                                 ProsperoVideodec2ComputeQueue* compute_queue);

s32 PS5_SYSV_ABI sceVideodec2ReleaseComputeQueue(ProsperoVideodec2ComputeQueue compute_queue);

s32 PS5_SYSV_ABI
sceVideodec2QueryDecoderMemoryInfo(const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
                                   ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info);

s32 PS5_SYSV_ABI
sceVideodec2QueryHevcDecoderMemoryInfo(const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
                                       ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info);

s32 PS5_SYSV_ABI sceVideodec2CreateDecoder(
    const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
    const ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info, ProsperoVideodec2Decoder* decoder);

s32 PS5_SYSV_ABI sceVideodec2CreateHevcDecoder(
    const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
    const ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info, ProsperoVideodec2Decoder* decoder);

s32 PS5_SYSV_ABI sceVideodec2DeleteDecoder(ProsperoVideodec2Decoder decoder);

s32 PS5_SYSV_ABI sceVideodec2Decode(ProsperoVideodec2Decoder decoder,
                                    const ProsperoVideodec2InputData* input_data,
                                    ProsperoVideodec2FrameBuffer* frame_buffer,
                                    ProsperoVideodec2OutputInfo* output_info);

s32 PS5_SYSV_ABI sceVideodec2Flush(ProsperoVideodec2Decoder decoder,
                                   ProsperoVideodec2FrameBuffer* frame_buffer,
                                   ProsperoVideodec2OutputInfo* output_info);

s32 PS5_SYSV_ABI sceVideodec2Reset(ProsperoVideodec2Decoder decoder);

s32 PS5_SYSV_ABI sceVideodec2GetPictureInfo(const ProsperoVideodec2OutputInfo* output_info,
                                            void* p1st_picture_info, void* p2nd_picture_info);

s32 PS5_SYSV_ABI sceVideodec2GetAvcPictureInfo(const ProsperoVideodec2OutputInfo* output_info,
                                               void* p_1st_picture_info, void* p_2nd_picture_info);

s32 PS5_SYSV_ABI sceVideodec2GetHevcPictureInfo(const ProsperoVideodec2OutputInfo* p_output_info,
                                                ProsperoVideodec2HevcPictureInfo* p_picture_info);

s32 PS5_SYSV_ABI sceVideodec2MapDirectMemory(ProsperoVideodec2Decoder decoder,
                                             const ProsperoVideodec2DirectMemoryInfo* mem_info);

void RegisterLib(HleModuleDefinition& module);
} // namespace Libraries::Videodec2
