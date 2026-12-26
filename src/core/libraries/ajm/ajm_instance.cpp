// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  libSceAjm's instances: they run a job on their decoder, as shadPS4's do.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "common/logging/log.h"
#include "core/libraries/ajm/ajm_error.h"
#include "core/libraries/ajm/ajm_instance.h"

namespace Libraries::Ajm {

namespace {

u32 SampleSize(AjmFormatEncoding encoding) {
    return encoding == AjmFormatEncoding::S16 ? sizeof(s16) : sizeof(u32);
}

template <typename T>
bool Take(std::span<const u8>& data, T& out) {
    if (data.size() < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, data.data(), sizeof(T));
    data = data.subspan(sizeof(T));
    return true;
}

// A part that is cut is one that doesn't fit. A game may leave the last ones out.
template <typename T>
bool Put(std::span<u8>& data, const T& part) {
    if (data.empty()) {
        return true;
    }
    const u64 size = std::min(data.size(), sizeof(T));
    std::memcpy(data.data(), &part, size);
    data = data.subspan(size);
    return size == sizeof(T);
}

template <typename T>
void Convert(float sample, u8* out) {
    T value;
    if constexpr (std::is_same_v<T, float>) {
        value = sample;
    } else {
        constexpr double Scale = -static_cast<double>(std::numeric_limits<T>::min());
        value = static_cast<T>(std::clamp(std::nearbyint(sample * Scale), -Scale, Scale - 1));
    }
    std::memcpy(out, &value, sizeof(T));
}

} // namespace

// The lowest 4 bits of the flags are the most channels, unlike the PS4's, whose lowest 3 are a
// version. 3 bits of the samples' encoding are at the same place.
Instance::Instance(AjmCodecType type, u64 flags)
    : encoding{static_cast<AjmFormatEncoding>(flags >> 7 & 7)},
      is_gapless_loop{(flags >> 10 & 1) != 0},
      codec{CreateCodec(type, static_cast<u32>(flags >> 32), static_cast<u32>(flags & 0xF))} {}

s32 Instance::SetGapless(const AjmSidebandGaplessDecode& value) {
    // What was output or left out already counts.
    s32 result = 0;
    if (value.total_samples != 0 || value.skip_samples == 0) {
        const u32 output = gapless.init.total_samples - gapless.current.total_samples;
        if (value.total_samples >= output) {
            gapless.init.total_samples = value.total_samples;
            gapless.current.total_samples = value.total_samples - output;
        } else {
            result = PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
    }
    if (value.skip_samples != 0 || value.total_samples == 0) {
        const u32 skipped = gapless.init.skip_samples - gapless.current.skip_samples;
        if (value.skip_samples >= skipped) {
            gapless.init.skip_samples = value.skip_samples;
            gapless.current.skip_samples = static_cast<u16>(value.skip_samples - skipped);
        } else {
            result = PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
    }
    return result;
}

s32 Instance::Control(const Job& job) {
    if ((job.flags & ControlReset) != 0) {
        total_samples = 0;
        gapless.Reset();
        codec->Reset();
    }
    s32 result = 0;
    auto data = job.sideband_input;
    if ((job.flags & SidebandFormat) != 0) {
        AjmSidebandFormat format;
        if (Take(data, format)) {
            LOG_ERROR(Lib_Ajm, "(STUBBED) a format is set");
        }
    }
    if ((job.flags & SidebandGapless) != 0) {
        AjmSidebandGaplessDecode value;
        if (Take(data, value)) {
            result |= SetGapless(value);
        }
    }
    if ((job.flags & ControlResample) != 0) {
        u64 parameters;
        Take(data, parameters);
        LOG_ERROR(Lib_Ajm, "(STUBBED) resampling is set");
    }
    if ((job.flags & ControlCodecParameters) != 0) {
        // Opus has some: its gain, and what to do for a packet that is lost.
        LOG_ERROR(Lib_Ajm, "(STUBBED) the decoder's parameters are set");
    }
    if ((job.flags & ControlInitialize) != 0) {
        total_samples = 0;
        result |= codec->Initialize(data);
    }
    return result;
}

u64 Instance::NextOutputSize() const {
    const u32 frame = codec->FrameSamples();
    u32 samples = frame - std::min<u32>(gapless.current.skip_samples, frame);
    if (gapless.init.total_samples != 0) {
        samples = std::min(samples, gapless.current.total_samples);
    }
    return u64{samples} * codec->NumChannels() * SampleSize(encoding);
}

u32 Instance::Output(std::vector<std::span<u8>>& outputs, bool& has_room) {
    const u32 skipped = std::min<u32>(gapless.current.skip_samples, pcm.num_samples);
    u32 samples = pcm.num_samples - skipped;
    if (gapless.init.total_samples != 0) {
        samples = std::min(samples, gapless.current.total_samples);
        gapless.current.total_samples -= samples;
    }
    gapless.current.skip_samples -= static_cast<u16>(skipped);
    gapless.current.skipped_samples += static_cast<u16>(pcm.num_samples - samples);

    const u32 sample_size = SampleSize(encoding);
    const u32 channels = pcm.num_channels;
    converted.resize(size_t{samples} * channels * sample_size);
    const bool is_planar = codec->IsPlanar();
    for (u32 channel = 0; channel < channels; ++channel) {
        const float* in = pcm.samples.data() + size_t{channel} * pcm.num_samples + skipped;
        u8* out = converted.data() + size_t{channel} * sample_size * (is_planar ? samples : 1);
        const size_t step = is_planar ? sample_size : size_t{channels} * sample_size;
        for (u32 i = 0; i < samples; ++i, ++in, out += step) {
            switch (encoding) {
            case AjmFormatEncoding::S16:
                Convert<s16>(*in, out);
                break;
            case AjmFormatEncoding::S32:
                Convert<s32>(*in, out);
                break;
            case AjmFormatEncoding::Float:
                Convert<float>(*in, out);
                break;
            }
        }
    }

    std::span<const u8> data{converted};
    for (auto& output : outputs) {
        const u64 size = std::min(data.size(), output.size());
        if (size != 0) {
            std::memcpy(output.data(), data.data(), size);
        }
        data = data.subspan(size);
        output = output.subspan(size);
    }
    has_room = data.empty();
    return channels != 0
               ? static_cast<u32>((converted.size() - data.size()) / (channels * sample_size))
               : 0;
}

void Instance::Run(const Job& job) {
    s32 result = Control(job);
    s32 internal_result = 0;

    // The input as one, which it nearly always is.
    std::vector<u8> joined;
    std::span<const u8> input;
    if (job.inputs.size() == 1) {
        input = job.inputs.front();
    } else {
        for (const auto& part : job.inputs) {
            joined.insert(joined.end(), part.begin(), part.end());
        }
        input = joined;
    }
    const u64 input_size = input.size();
    auto outputs = job.outputs;
    const auto room = [&outputs] {
        u64 size = 0;
        for (const auto& output : outputs) {
            size += output.size();
        }
        return size;
    };
    const u64 output_size = room();
    u32 num_frames = 0;

    while (input_size != 0 && result == 0) {
        if (is_gapless_loop && gapless.IsEnd()) {
            gapless.Reset();
            total_samples = 0;
        }
        if (room() < NextOutputSize()) {
            result |= PROSPERO_AJM_RESULT_NOT_ENOUGH_ROOM;
        }
        if (input.size() < codec->MinimumInput()) {
            result |= PROSPERO_AJM_RESULT_PARTIAL_INPUT;
        }
        if (result != 0) {
            break;
        }
        pcm.num_samples = 0;
        const auto decoded = codec->Decode(input, gapless, pcm);
        input = input.subspan(std::min<u64>(decoded.input_consumed, input.size()));
        if (decoded.is_restarted) {
            total_samples = 0;
        }
        result |= decoded.result;
        internal_result = decoded.internal_result;
        if (internal_result != 0) {
            const auto first = std::ranges::find_if(input, [](u8 value) { return value != 0; });
            LOG_ERROR(Lib_Ajm,
                      "In instance {:#x}, flags {:#x}, {} inputs of {:#x} bytes at {}, at offset "
                      "{:#x} with {:#x} zeros, after {} frames of the job and {} samples. Gapless: "
                      "{} samples of {}, skips {} of {}. Output {:#x}",
                      job.instance, job.flags, job.inputs.size(), input_size,
                      static_cast<const void*>(job.inputs.front().data()),
                      input_size - input.size(), first - input.begin(), num_frames, total_samples,
                      gapless.current.total_samples, gapless.init.total_samples,
                      gapless.current.skip_samples, gapless.init.skip_samples, output_size);
        }
        if (result != 0) {
            break;
        }
        ++num_frames;
        if (pcm.num_samples != 0) {
            bool has_room = true;
            total_samples += Output(outputs, has_room);
            if (!has_room) {
                result |= PROSPERO_AJM_RESULT_NOT_ENOUGH_ROOM;
            }
        }
        if ((job.flags & RunMultipleFrames) == 0) {
            break;
        }
    }

    auto sideband = job.sideband_output;
    if (sideband.empty()) {
        return;
    }
    auto after_result = sideband.subspan(std::min(sideband.size(), sizeof(AjmSidebandResult)));
    bool fits = true;
    if ((job.flags & SidebandStream) != 0) {
        fits &= Put(after_result,
                    AjmSidebandStream{.input_consumed = static_cast<s32>(input_size - input.size()),
                                      .output_written = static_cast<s32>(output_size - room()),
                                      .total_decoded_samples = total_samples});
    }
    if ((job.flags & SidebandFormat) != 0) {
        auto format = codec->Format();
        format.sample_encoding = encoding;
        fits &= Put(after_result, format);
    }
    if ((job.flags & SidebandGapless) != 0) {
        fits &= Put(after_result, gapless.current);
    }
    if ((job.flags & RunMultipleFrames) != 0) {
        fits &= Put(after_result, AjmSidebandMFrame{.num_frames = num_frames, .reserved = 0});
    }
    if ((job.flags & RunCodecInfo) != 0 && !after_result.empty()) {
        fits &= codec->WriteInfo(after_result);
    }
    if (!fits) {
        result |= PROSPERO_AJM_RESULT_SIDEBAND_TRUNCATED;
    }
    Put(sideband, AjmSidebandResult{.result = result, .internal_result = internal_result});
}

} // namespace Libraries::Ajm
