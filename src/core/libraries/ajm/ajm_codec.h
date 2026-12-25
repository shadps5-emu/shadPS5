// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  libSceAjm's decoders: AAC and MP3 on FFmpeg, and ATRAC9 on LibAtrac9. What they
//   take and tell is as
//               shadPS4's do.

#pragma once

#include <memory>
#include <span>
#include <vector>

#include "common/types.h"
#include "core/libraries/ajm/ajm.h"

namespace Libraries::Ajm {

// Decoded samples from -1 to 1, one channel after the other.
struct Pcm {
    u32 num_channels{};
    u32 num_samples{}; // of a channel
    std::vector<float> samples;
};

// What a stream says of its ends: the samples to leave out at the start, and how many follow.
struct Gapless {
    AjmSidebandGaplessDecode init{};
    AjmSidebandGaplessDecode current{};

    bool IsEnd() const {
        return init.total_samples != 0 && current.total_samples == 0;
    }
    void Reset() {
        current = {.total_samples = init.total_samples,
                   .skip_samples = init.skip_samples,
                   .skipped_samples = 0};
    }
};

struct DecodeResult {
    s32 result{}; // PROSPERO_AJM_RESULT_*
    s32 internal_result{};
    u32 input_consumed{};
    // The stream started again, by a header of its own.
    bool is_restarted{};
};

class Codec {
public:
    virtual ~Codec() = default;

    // Returns bits of a job's result.
    virtual s32 Initialize(std::span<const u8> parameters) = 0;
    virtual void Reset() = 0;
    // The fewest bytes to decode the next frame with, as far as it's known.
    virtual u32 MinimumInput() const = 0;
    // One frame. The samples may be none: a decoder can have a delay.
    virtual DecodeResult Decode(std::span<const u8> input, Gapless& gapless, Pcm& pcm) = 0;
    // The samples of a channel in a frame and the channels, or 0 before there was one.
    virtual u32 FrameSamples() const = 0;
    virtual u32 NumChannels() const = 0;
    // Without the encoding.
    virtual AjmSidebandFormat Format() const = 0;
    // The codec's part of a sideband. Returns false if it doesn't fit.
    virtual bool WriteInfo(std::span<u8> out) const = 0;
    // Whether the output is one channel after the other, rather than interleaved.
    virtual bool IsPlanar() const {
        return false;
    }
};

u32 ChannelMask(u32 num_channels);

// Null for a codec that there's no decoder for.
std::unique_ptr<Codec> CreateCodec(AjmCodecType type, u32 codec_flags, u32 max_channels);

s32 ParseAt9Config(std::span<const u8, 4> data, AjmDecAt9ConfigData& out);
s32 ParseMp3Frame(std::span<const u8> stream, bool parse_ofl, AjmDecMp3ParseFrame& out);

} // namespace Libraries::Ajm
