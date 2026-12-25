// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  shadPS4's decoder, on FFmpeg. The frames are converted straight to the game's
//   buffer.

#pragma once

#include <memory>
#include <queue>

#include "core/libraries/videodec/videodec2.h"

struct AVCodecContext;
struct AVFrame;
struct SwsContext;

namespace Libraries::Videodec2 {

// The bytes of a picture of this size, NV12 in rows of the PS5's 256 bytes.
u64 FrameSize(u32 width, u32 height);

class VdecDecoder {
public:
    explicit VdecDecoder(const ProsperoVideodec2DecoderConfigInfo& config_info);
    ~VdecDecoder();

    // Whether FFmpeg took the codec.
    bool IsOpen() const;

    s32 Decode(const ProsperoVideodec2InputData& input_data,
               ProsperoVideodec2FrameBuffer& frame_buffer,
               ProsperoVideodec2OutputInfo& output_info);
    s32 Flush(ProsperoVideodec2FrameBuffer& frame_buffer, ProsperoVideodec2OutputInfo& output_info);
    s32 Reset();

private:
    struct FrameDeleter {
        void operator()(AVFrame* frame) const;
    };
    struct CodecContextDeleter {
        void operator()(AVCodecContext* context) const;
    };
    struct SwsContextDeleter {
        void operator()(SwsContext* context) const;
    };
    using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

    void DrainFrames();
    // The oldest decoded picture, if there is one, to the game's buffer.
    s32 OutputFrame(ProsperoVideodec2FrameBuffer& frame_buffer,
                    ProsperoVideodec2OutputInfo& output_info);
    bool ConvertFrame(const AVFrame& frame, u8* dst);

    std::unique_ptr<AVCodecContext, CodecContextDeleter> codec_context;
    std::unique_ptr<SwsContext, SwsContextDeleter> sws_context;
    std::queue<FramePtr> frame_queue;
    ProsperoVideodec2DecoderConfigInfo config_info{};
};

} // namespace Libraries::Videodec2
