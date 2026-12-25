// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  A dummy, for libSceAudiodec.native as LLE: nothing is decoded. A job is done when
//               it is put in a batch. AAC's gives silence, as long as the sound would be, for the
//               game's timing; MP3's and AT9's take their input and give nothing.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <span>
#include <unordered_map>

#include "common/logging/log.h"
#include "core/libraries/ajm/ajm.h"
#include "core/libraries/ajm/ajm_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"

namespace Libraries::Ajm {

namespace {

// An instance's number has its codec above, which sceAjmInstanceCodecType takes from it.
constexpr u32 CodecShift = 14;
constexpr u32 CodecMask = 0x1F;

// In a job's flags.
constexpr u64 ControlInitialize = 1ull << 14;
constexpr u64 SidebandFormat = 1ull << 46;
constexpr u64 SidebandStream = 1ull << 47;

constexpr u32 AacFrameSamples = 1024;

struct Instance {
    AjmCodecType codec_type{};
    // The most that there may be. How many there are is in the sound.
    u32 max_channels{};
    u32 encoding{}; // 0 is 16 bits, 1 is 32, 2 is float
    u32 frequency{48000};
    u64 total_samples{};
};

std::mutex g_mutex;
std::unordered_map<u32, Instance> g_instances;
u32 g_next_instance = 1;
std::atomic<u32> g_next_context{1};
std::atomic<u32> g_next_batch{1};

bool IsKnown(u32 codec_type) {
    return codec_type <= static_cast<u32>(AjmCodecType::M4aacDec);
}

// The channels of AAC without headers, by its first element that isn't filling. More than two are
// taken for one, as they start as mono does, and what follows is only found by decoding.
u32 AacChannels(std::span<const u8> input) {
    u64 position = 0;
    const auto read = [&](u32 bits) {
        u32 value = 0;
        for (; bits != 0; --bits, ++position) {
            const u8 byte = position / 8 < input.size() ? input[position / 8] : 0xFF;
            value = value << 1 | (byte >> (7 - position % 8) & 1);
        }
        return value;
    };
    constexpr u32 Pair = 1;
    constexpr u32 Data = 4;
    constexpr u32 Fill = 6;
    while (position / 8 < input.size()) {
        const u32 element = read(3);
        if (element == Fill) {
            u32 count = read(4);
            count += count == 15 ? read(8) - 1 : 0;
            position += u64{count} * 8;
        } else if (element == Data) {
            read(4);
            const bool is_aligned = read(1) != 0;
            u32 count = read(8);
            count += count == 255 ? read(8) : 0;
            position = is_aligned ? (position + 7) / 8 * 8 : position;
            position += u64{count} * 8;
        } else {
            return element == Pair ? 2 : 1;
        }
    }
    return 1;
}

// Appends a part to a sideband, if it's asked for and there's room.
template <typename T>
void Put(u8*& sideband, u64& size, const T& part) {
    if (size >= sizeof(T)) {
        std::memcpy(sideband, &part, sizeof(T));
        sideband += sizeof(T);
        size -= sizeof(T);
    }
}

} // namespace

s32 PS5_SYSV_ABI sceAjmInitialize(s64 reserved, u32* out_context) {
    LOG_WARNING(Lib_Ajm, "(DUMMY) called");
    if (out_context == nullptr || reserved != 0) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    *out_context = g_next_context++;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmFinalize(u32 context) {
    LOG_INFO(Lib_Ajm, "(DUMMY) context = {}", context);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmModuleRegister(u32 context, u32 codec_type, [[maybe_unused]] s64 reserved) {
    LOG_WARNING(Lib_Ajm, "(DUMMY) context = {}, codec_type = {}", context, codec_type);
    return IsKnown(codec_type) ? PROSPERO_OK : PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED;
}

s32 PS5_SYSV_ABI sceAjmModuleUnregister(u32 context, u32 codec_type) {
    LOG_INFO(Lib_Ajm, "(DUMMY) context = {}, codec_type = {}", context, codec_type);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmInstanceCreate(u32 context, u32 codec_type, u64 flags, u32* out_instance) {
    LOG_WARNING(Lib_Ajm, "(DUMMY) context = {}, codec_type = {}, flags = {:#x}", context,
                codec_type, flags);
    if (out_instance == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    if (!IsKnown(codec_type)) {
        return PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED;
    }
    // The channels are the lowest bits, unlike the PS4's, which has a version there.
    std::scoped_lock lock{g_mutex};
    const u32 number = g_next_instance++ & ((1u << CodecShift) - 1);
    const u32 instance = codec_type << CodecShift | number;
    g_instances[instance] = {
        .codec_type = static_cast<AjmCodecType>(codec_type),
        .max_channels = static_cast<u32>(flags & 0xF),
        .encoding = static_cast<u32>(flags >> 7 & 0x7),
    };
    *out_instance = instance;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmInstanceDestroy(u32 context, u32 instance) {
    LOG_INFO(Lib_Ajm, "(DUMMY) context = {}, instance = {:#x}", context, instance);
    std::scoped_lock lock{g_mutex};
    return g_instances.erase(instance) != 0 ? PROSPERO_OK : PROSPERO_AJM_ERROR_INVALID_INSTANCE;
}

u32 PS5_SYSV_ABI sceAjmInstanceCodecType(u32 instance) {
    return instance >> CodecShift & CodecMask;
}

s32 PS5_SYSV_ABI sceAjmBatchInitialize(void* buffer, u64 size, AjmBatchInfo* info) {
    if (info == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    *info = {.buffer = buffer, .offset = 0, .size = size};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchJobControl([[maybe_unused]] AjmBatchInfo* info, u32 instance, u64 flags,
                                       const void* sideband_input, u64 sideband_input_size,
                                       void* sideband_output, u64 sideband_output_size) {
    LOG_TRACE(Lib_Ajm, "(DUMMY) instance = {:#x}, flags = {:#x}", instance, flags);
    std::scoped_lock lock{g_mutex};
    const auto it = g_instances.find(instance);
    if (it == g_instances.end()) {
        return PROSPERO_AJM_ERROR_INVALID_INSTANCE;
    }
    auto& state = it->second;
    state.total_samples = 0;
    if ((flags & ControlInitialize) != 0 && state.codec_type == AjmCodecType::M4aacDec &&
        sideband_input != nullptr && sideband_input_size >= 2 * sizeof(u32)) {
        // AAC's are its framing and the index of its frequency.
        static constexpr std::array<u32, 12> Frequencies{96000, 88200, 64000, 48000, 44100, 32000,
                                                         24000, 22050, 16000, 12000, 11025, 8000};
        u32 frequency_index;
        std::memcpy(&frequency_index, static_cast<const u8*>(sideband_input) + sizeof(u32),
                    sizeof(frequency_index));
        if (frequency_index < Frequencies.size()) {
            state.frequency = Frequencies[frequency_index];
        }
    }
    if (sideband_output != nullptr) {
        std::memset(sideband_output, 0, sideband_output_size);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchJobRun([[maybe_unused]] AjmBatchInfo* info, u32 instance, u64 flags,
                                   const void* input, u64 input_size, void* output, u64 output_size,
                                   void* sideband_output, u64 sideband_output_size) {
    LOG_TRACE(Lib_Ajm, "(DUMMY) instance = {:#x}, flags = {:#x}, input_size = {:#x}", instance,
              flags, input_size);
    std::scoped_lock lock{g_mutex};
    const auto it = g_instances.find(instance);
    if (it == g_instances.end()) {
        return PROSPERO_AJM_ERROR_INVALID_INSTANCE;
    }
    auto& state = it->second;

    // TODO: decode. This is where the input becomes the output.
    u64 written = 0;
    u32 num_channels = 0;
    if (state.codec_type == AjmCodecType::M4aacDec && input != nullptr) {
        num_channels =
            std::min(AacChannels({static_cast<const u8*>(input), input_size}), state.max_channels);
        const u32 frame_size = num_channels * (state.encoding == 0 ? 2 : 4);
        written = u64{AacFrameSamples} * frame_size;
        if (output == nullptr || written > output_size) {
            return PROSPERO_AJM_ERROR_JOB_CREATION;
        }
        std::memset(output, 0, written);
        state.total_samples += AacFrameSamples;
    }

    if (sideband_output != nullptr) {
        std::memset(sideband_output, 0, sideband_output_size);
        auto* sideband = static_cast<u8*>(sideband_output);
        Put(sideband, sideband_output_size, AjmSidebandResult{});
        if ((flags & SidebandStream) != 0) {
            Put(sideband, sideband_output_size,
                AjmSidebandStream{.input_consumed = static_cast<s32>(input_size),
                                  .output_written = static_cast<s32>(written),
                                  .total_decoded_samples = state.total_samples});
        }
        if ((flags & SidebandFormat) != 0) {
            Put(sideband, sideband_output_size,
                AjmSidebandFormat{.num_channels = num_channels,
                                  .channel_mask = (1u << num_channels) - 1,
                                  .sampl_freq = state.frequency,
                                  .sample_encoding = state.encoding,
                                  .bitrate = 0,
                                  .reserved = 0});
        }
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchStart([[maybe_unused]] u32 context, AjmBatchInfo* info,
                                  [[maybe_unused]] s32 priority, AjmBatchError* error,
                                  u32* out_batch) {
    if (info == nullptr || out_batch == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    if (error != nullptr) {
        *error = {};
    }
    // Its jobs are done.
    *out_batch = g_next_batch++;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchWait([[maybe_unused]] u32 context, [[maybe_unused]] u32 batch,
                                 [[maybe_unused]] u32 timeout, AjmBatchError* error) {
    if (error != nullptr) {
        *error = {};
    }
    return PROSPERO_OK;
}

// libSceAjmi, for the codecs that games don't have. Its functions' names aren't known.
static s32 PS5_SYSV_ABI AjmiModuleRegister(u32 context, u32 codec_type,
                                           [[maybe_unused]] s64 reserved) {
    LOG_ERROR(Lib_Ajm, "(DUMMY) context = {}, unsupported codec_type = {}", context, codec_type);
    return PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED;
}

// Called with every instance that is decoded with. What it returns isn't used.
static s32 PS5_SYSV_ABI AjmiInstance([[maybe_unused]] u32 instance) {
    return PROSPERO_OK;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAjm", 1, "libSceAjm");
    lib.Export<&sceAjmInitialize>("dl+4eHSzUu4");
    lib.Export<&sceAjmFinalize>("MHur6qCsUus");
    lib.Export<&sceAjmModuleRegister>("Q3dyFuwGn64");
    lib.Export<&sceAjmModuleUnregister>("Wi7DtlLV+KI");
    lib.Export<&sceAjmInstanceCreate>("AxoDrINp4J8");
    lib.Export<&sceAjmInstanceDestroy>("RbLbuKv8zho");
    lib.Export<&sceAjmInstanceCodecType>("diXjQNiMu-s");
    lib.Export<&sceAjmBatchInitialize>("MmpF1XsQiHw");
    lib.Export<&sceAjmBatchJobControl>("7FZsbyVRM4U");
    lib.Export<&sceAjmBatchJobRun>("jVCWcthifr8");
    lib.Export<&sceAjmBatchStart>("5tOfnaClcqM");
    lib.Export<&sceAjmBatchWait>("-qLsfDAywIY");
}

void RegisterInternalLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAjmi", 1, "libSceAjmi");
    lib.Export<&sceAjmInitialize>("QhA7rTjJbro");
    lib.Export<&sceAjmFinalize>("BD002VBfhuE");
    lib.Export<&AjmiModuleRegister>("dmwcwCeItmE");
    lib.Export<&sceAjmModuleUnregister>("6fY-ci3au2U");
    lib.Export<&AjmiInstance>("Uqtj4RSP-JQ");
}

} // namespace Libraries::Ajm
