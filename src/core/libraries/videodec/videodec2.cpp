// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  shadPS4's videodec2.cpp. libSceAvPlayer, as LLE, decodes with it. Little memory is
//               asked for, as it isn't used.

#include <cstring>
#include <memory>

#include "common/alignment.h"
#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/videodec/videodec2.h"
#include "core/libraries/videodec/videodec2_impl.h"
#include "core/libraries/videodec/videodec_error.h"

namespace Libraries::Videodec2 {

// The decoder is the host's: the game's memory for it is not used, but some must be given.
static constexpr u64 MinimumMemorySize = 64_KB;

static bool IsSupported(ProsperoVideodec2CodecType codec_type) {
    return codec_type == ProsperoVideodec2CodecType::Avc ||
           codec_type == ProsperoVideodec2CodecType::Hevc ||
           codec_type == ProsperoVideodec2CodecType::Vp9;
}

static u64 MaxFrameBufferSize(const ProsperoVideodec2DecoderConfigInfo& config) {
    const bool has_size = config.max_frame_width > 0 && config.max_frame_height > 0;
    const u32 width = has_size ? config.max_frame_width : 3840;
    const u32 height = has_size ? config.max_frame_height : 2160;
    // With room for a picture's information.
    return FrameSize(width, height) + 0x4000;
}

s32 PS5_SYSV_ABI
sceVideodec2QueryComputeMemoryInfo(ProsperoVideodec2ComputeMemoryInfo* compute_mem_info) {
    LOG_INFO(Lib_Vdec2, "called");

    if (!compute_mem_info) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (compute_mem_info->this_size != sizeof(ProsperoVideodec2ComputeMemoryInfo)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }

    compute_mem_info->cpu_gpu_memory = nullptr;
    compute_mem_info->cpu_gpu_memory_size = MinimumMemorySize;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI
sceVideodec2AllocateComputeQueue(const ProsperoVideodec2ComputeConfigInfo* compute_cfg_info,
                                 const ProsperoVideodec2ComputeMemoryInfo* compute_mem_info,
                                 ProsperoVideodec2ComputeQueue* compute_queue) {
    LOG_INFO(Lib_Vdec2, "called");
    if (!compute_cfg_info || !compute_mem_info || !compute_queue) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (compute_cfg_info->this_size != sizeof(ProsperoVideodec2ComputeConfigInfo) ||
        compute_mem_info->this_size != sizeof(ProsperoVideodec2ComputeMemoryInfo)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }
    if (!compute_mem_info->cpu_gpu_memory) {
        LOG_ERROR(Lib_Vdec2, "Invalid memory pointer");
        return PROSPERO_VIDEODEC2_ERROR_MEMORY_POINTER;
    }

    // The real library returns a pointer to memory inside cpuGpuMemory
    *compute_queue = compute_mem_info->cpu_gpu_memory;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI
sceVideodec2ReleaseComputeQueue([[maybe_unused]] ProsperoVideodec2ComputeQueue compute_queue) {
    LOG_INFO(Lib_Vdec2, "called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI
sceVideodec2QueryDecoderMemoryInfo(const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
                                   ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info) {
    LOG_INFO(Lib_Vdec2, "called");

    if (!decoder_cfg_info || !decoder_mem_info) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (decoder_cfg_info->this_size != sizeof(ProsperoVideodec2DecoderConfigInfo) ||
        decoder_mem_info->this_size != sizeof(ProsperoVideodec2DecoderMemoryInfo)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }
    if (!IsSupported(decoder_cfg_info->codec_type)) {
        LOG_ERROR(Lib_Vdec2, "Invalid codec type: {}",
                  static_cast<u32>(decoder_cfg_info->codec_type));
        return PROSPERO_VIDEODEC2_ERROR_CODEC_TYPE;
    }
    decoder_mem_info->cpu_memory = nullptr;
    decoder_mem_info->gpu_memory = nullptr;
    decoder_mem_info->cpu_gpu_memory = nullptr;

    decoder_mem_info->cpu_gpu_memory_size = MinimumMemorySize;
    decoder_mem_info->cpu_memory_size = MinimumMemorySize;
    decoder_mem_info->gpu_memory_size = MinimumMemorySize;

    decoder_mem_info->max_frame_buffer_size = MaxFrameBufferSize(*decoder_cfg_info);
    decoder_mem_info->frame_buffer_alignment = 0x100;

    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideodec2CreateDecoder(
    const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
    const ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info, ProsperoVideodec2Decoder* decoder) {
    LOG_INFO(Lib_Vdec2, "called");

    if (!decoder_cfg_info || !decoder_mem_info || !decoder) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (decoder_cfg_info->this_size != sizeof(ProsperoVideodec2DecoderConfigInfo) ||
        decoder_mem_info->this_size != sizeof(ProsperoVideodec2DecoderMemoryInfo)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }
    if (!IsSupported(decoder_cfg_info->codec_type)) {
        LOG_ERROR(Lib_Vdec2, "Invalid codec type: {}",
                  static_cast<u32>(decoder_cfg_info->codec_type));
        return PROSPERO_VIDEODEC2_ERROR_CODEC_TYPE;
    }

    LOG_INFO(Lib_Vdec2, "codec = {}, max size = {}x{}, max level = {}",
             static_cast<u32>(decoder_cfg_info->codec_type), decoder_cfg_info->max_frame_width,
             decoder_cfg_info->max_frame_height, decoder_cfg_info->max_level);
    auto new_decoder = std::make_unique<VdecDecoder>(*decoder_cfg_info);
    if (!new_decoder->IsOpen()) {
        return PROSPERO_VIDEODEC2_ERROR_API_FAIL;
    }
    *decoder = new_decoder.release();
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideodec2DeleteDecoder(ProsperoVideodec2Decoder decoder) {
    LOG_INFO(Lib_Vdec2, "called");

    if (!decoder) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_DECODER_INSTANCE;
    }

    delete decoder;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideodec2Decode(ProsperoVideodec2Decoder decoder,
                                    const ProsperoVideodec2InputData* input_data,
                                    ProsperoVideodec2FrameBuffer* frame_buffer,
                                    ProsperoVideodec2OutputInfo* output_info) {
    LOG_TRACE(Lib_Vdec2, "called");

    if (!decoder) {
        LOG_ERROR(Lib_Vdec2, "Invalid decoder instance");
        return PROSPERO_VIDEODEC2_ERROR_DECODER_INSTANCE;
    }
    if (!input_data || !frame_buffer || !output_info) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (input_data->this_size != sizeof(ProsperoVideodec2InputData) ||
        frame_buffer->this_size != sizeof(ProsperoVideodec2FrameBuffer)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }

    return decoder->Decode(*input_data, *frame_buffer, *output_info);
}

s32 PS5_SYSV_ABI sceVideodec2Flush(ProsperoVideodec2Decoder decoder,
                                   ProsperoVideodec2FrameBuffer* frame_buffer,
                                   ProsperoVideodec2OutputInfo* output_info) {
    LOG_INFO(Lib_Vdec2, "called");

    if (!decoder) {
        LOG_ERROR(Lib_Vdec2, "Invalid decoder instance");
        return PROSPERO_VIDEODEC2_ERROR_DECODER_INSTANCE;
    }
    if (!frame_buffer || !output_info) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (frame_buffer->this_size != sizeof(ProsperoVideodec2FrameBuffer) ||
        (output_info->this_size | 8) != sizeof(ProsperoVideodec2OutputInfo)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }

    return decoder->Flush(*frame_buffer, *output_info);
}

s32 PS5_SYSV_ABI sceVideodec2Reset(ProsperoVideodec2Decoder decoder) {
    LOG_INFO(Lib_Vdec2, "called");

    if (!decoder) {
        LOG_ERROR(Lib_Vdec2, "Invalid decoder instance");
        return PROSPERO_VIDEODEC2_ERROR_DECODER_INSTANCE;
    }

    return decoder->Reset();
}

s32 PS5_SYSV_ABI sceVideodec2GetPictureInfo(const ProsperoVideodec2OutputInfo* output_info,
                                            void* p_1st_picture_info,
                                            [[maybe_unused]] void* p_2nd_picture_info) {
    LOG_TRACE(Lib_Vdec2, "called");

    if (!output_info) {
        LOG_ERROR(Lib_Vdec2, "Invalid arguments");
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if ((output_info->this_size | 8) != sizeof(ProsperoVideodec2OutputInfo)) {
        LOG_ERROR(Lib_Vdec2, "Invalid struct size");
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }
    if (output_info->picture_count == 0) {
        LOG_ERROR(Lib_Vdec2, "No picture info available");
        return PROSPERO_OK;
    }

    if (p_1st_picture_info) {
        // The decoder put it after the picture. The game's size stays: it may be of an older
        // version of the structure.
        const u64 size = *static_cast<const u64*>(p_1st_picture_info);
        const auto* info =
            static_cast<const u8*>(output_info->frame_buffer) + output_info->frame_buffer_size;
        u64 info_size;
        std::memcpy(&info_size, info, sizeof(info_size));
        if (size < sizeof(u64) || size > info_size) {
            LOG_ERROR(Lib_Vdec2, "Invalid struct size");
            return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
        }
        std::memcpy(static_cast<u8*>(p_1st_picture_info) + sizeof(u64), info + sizeof(u64),
                    size - sizeof(u64));
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideodec2GetAvcPictureInfo(const ProsperoVideodec2OutputInfo* output_info,
                                               void* p_1st_picture_info,
                                               [[maybe_unused]] void* p_2nd_picture_info) {
    LOG_TRACE(Lib_Vdec2, "called");
    return sceVideodec2GetPictureInfo(output_info, p_1st_picture_info, p_2nd_picture_info);
}

s32 PS5_SYSV_ABI sceVideodec2GetHevcPictureInfo(const ProsperoVideodec2OutputInfo* output_info,
                                                ProsperoVideodec2HevcPictureInfo* picture_info) {
    LOG_TRACE(Lib_Vdec2, "called");
    return sceVideodec2GetPictureInfo(output_info, picture_info, nullptr);
}

s32 PS5_SYSV_ABI sceVideodec2MapDirectMemory(ProsperoVideodec2Decoder decoder,
                                             const ProsperoVideodec2DirectMemoryInfo* mem_info) {
    LOG_INFO(Lib_Vdec2, "called, decoder={:p}, mem_info={:p}", static_cast<void*>(decoder),
             static_cast<const void*>(mem_info));
    if (!decoder) {
        return PROSPERO_VIDEODEC2_ERROR_DECODER_INSTANCE;
    }
    if (!mem_info) {
        return PROSPERO_VIDEODEC2_ERROR_ARGUMENT_POINTER;
    }
    if (mem_info->this_size != sizeof(ProsperoVideodec2DirectMemoryInfo)) {
        return PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE;
    }
    if (!mem_info->memory_addr || mem_info->memory_size == 0) {
        return PROSPERO_VIDEODEC2_ERROR_MEMORY_SIZE;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI
sceVideodec2QueryHevcDecoderMemoryInfo(const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
                                       ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info) {
    LOG_TRACE(Lib_Vdec2, "called");
    return sceVideodec2QueryDecoderMemoryInfo(decoder_cfg_info, decoder_mem_info);
}

s32 PS5_SYSV_ABI sceVideodec2CreateHevcDecoder(
    const ProsperoVideodec2DecoderConfigInfo* decoder_cfg_info,
    const ProsperoVideodec2DecoderMemoryInfo* decoder_mem_info, ProsperoVideodec2Decoder* decoder) {
    LOG_TRACE(Lib_Vdec2, "called");
    return sceVideodec2CreateDecoder(decoder_cfg_info, decoder_mem_info, decoder);
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceVideodec2", 1, "libSceVideodec2");
    lib.Export<&sceVideodec2QueryComputeMemoryInfo>("RnDibcGCPKw");
    lib.Export<&sceVideodec2AllocateComputeQueue>("eD+X2SmxUt4");
    lib.Export<&sceVideodec2ReleaseComputeQueue>("UvtA3FAiF4Y");
    lib.Export<&sceVideodec2QueryDecoderMemoryInfo>("qqMCwlULR+E");
    lib.Export<&sceVideodec2QueryHevcDecoderMemoryInfo>("krChT8KBUDU");
    lib.Export<&sceVideodec2CreateDecoder>("CNNRoRYd8XI");
    lib.Export<&sceVideodec2CreateHevcDecoder>("pu4kxXkYz3E");
    lib.Export<&sceVideodec2DeleteDecoder>("jwImxXRGSKA");
    lib.Export<&sceVideodec2Decode>("852F5+q6+iM");
    lib.Export<&sceVideodec2Flush>("l1hXwscLuCY");
    lib.Export<&sceVideodec2Reset>("wJXikG6QFN8");
    lib.Export<&sceVideodec2GetPictureInfo>("NtXRa3dRzU0");
    lib.Export<&sceVideodec2GetAvcPictureInfo>("kjrLbcyhEiw");
    lib.Export<&sceVideodec2GetHevcPictureInfo>("7M+1UFqWOAI");
    lib.Export<&sceVideodec2MapDirectMemory>("hIIZXUsMeI8");
}

} // namespace Libraries::Videodec2
