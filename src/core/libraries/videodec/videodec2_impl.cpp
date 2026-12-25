// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  shadPS4's decoder. The rows are of 256 bytes, not of the PS4's 64, as the PS5's
//               linear textures are. VP9. The colors' description is the stream's. A frame that the
//               game's buffer is too small for, or that is broken, is an error for the game.

#include <array>
#include <climits>
#include <cstring>

#include "common/alignment.h"
#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/videodec/videodec2_impl.h"
#include "core/libraries/videodec/videodec_error.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

namespace Libraries::Videodec2 {

namespace {

constexpr u32 PitchAlignment = 256;
constexpr u32 SizeAlignment = 16;

u32 FramePitch(u32 width) {
    return Common::AlignUp(width, PitchAlignment);
}

AVCodecID CodecId(ProsperoVideodec2CodecType type) {
    switch (type) {
    case ProsperoVideodec2CodecType::Hevc:
        return AV_CODEC_ID_HEVC;
    case ProsperoVideodec2CodecType::Vp9:
        return AV_CODEC_ID_VP9;
    default:
        return AV_CODEC_ID_H264;
    }
}

u64 PictureInfoSize(ProsperoVideodec2CodecType type) {
    switch (type) {
    case ProsperoVideodec2CodecType::Hevc:
        return sizeof(ProsperoVideodec2HevcPictureInfo);
    case ProsperoVideodec2CodecType::Vp9:
        return sizeof(ProsperoVideodec2Vp9PictureInfo);
    default:
        return sizeof(ProsperoVideodec2AvcPictureInfo);
    }
}

// The full range formats of FFmpeg's are the others with a range, which isn't to be converted.
AVPixelFormat PlainFormat(int format) {
    switch (format) {
    case AV_PIX_FMT_YUVJ420P:
        return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P:
        return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P:
        return AV_PIX_FMT_YUV444P;
    default:
        return static_cast<AVPixelFormat>(format);
    }
}

// What the information of every codec starts with.
template <typename T>
T MakePictureInfo(const AVFrame& frame) {
    T info{};
    info.this_size = sizeof(T);
    info.is_valid = true;
    info.pts_data = frame.pts;
    info.dts_data = frame.pkt_dts;
    info.attached_data = reinterpret_cast<u64>(frame.opaque);
    return info;
}

void SetColors(auto& info, const AVFrame& frame) {
    const bool full_range = frame.color_range == AVCOL_RANGE_JPEG;
    const bool described = frame.color_primaries != AVCOL_PRI_UNSPECIFIED ||
                           frame.color_trc != AVCOL_TRC_UNSPECIFIED ||
                           frame.colorspace != AVCOL_SPC_UNSPECIFIED;
    info.video_signal_type_present_flag = full_range || described;
    info.video_format = 5; // unspecified
    info.video_full_range_flag = full_range;
    info.colour_description_present_flag = described;
    info.colour_primaries = static_cast<u8>(frame.color_primaries);
    info.transfer_characteristics = static_cast<u8>(frame.color_trc);
}

void SetCrop(auto& info, const AVFrame& frame) {
    info.frame_cropping_flag = 1;
    // Of the frame's width, not of its pitch: libSceAvPlayer adds the difference.
    info.frame_crop_right_offset = Common::AlignUp<u32>(frame.width, SizeAlignment) - frame.width;
    info.frame_crop_bottom_offset =
        Common::AlignUp<u32>(frame.height, SizeAlignment) - frame.height;
}

// Repeats a plane's last column and row up to its buffer's size, for what samples across the edge.
void ExtendPlane(u8* plane, u32 width, u32 height, u32 pitch, u32 rows, u32 pixel_size) {
    for (u32 y = 0; y < height; ++y) {
        u8* const row = plane + u64{y} * pitch;
        for (u32 x = width; x < pitch; ++x) {
            row[x] = row[x - pixel_size];
        }
    }
    const u8* const last = plane + u64{height - 1} * pitch;
    for (u32 y = height; y < rows; ++y) {
        std::memcpy(plane + u64{y} * pitch, last, pitch);
    }
}

} // namespace

u64 FrameSize(u32 width, u32 height) {
    return u64{FramePitch(width)} * Common::AlignUp(height, SizeAlignment) * 3 / 2;
}

void VdecDecoder::FrameDeleter::operator()(AVFrame* frame) const {
    av_frame_free(&frame);
}

void VdecDecoder::CodecContextDeleter::operator()(AVCodecContext* context) const {
    avcodec_free_context(&context);
}

void VdecDecoder::SwsContextDeleter::operator()(SwsContext* context) const {
    sws_freeContext(context);
}

VdecDecoder::VdecDecoder(const ProsperoVideodec2DecoderConfigInfo& config_info_)
    : config_info{config_info_} {
    const AVCodec* codec = avcodec_find_decoder(CodecId(config_info.codec_type));
    if (codec == nullptr) {
        LOG_ERROR(Lib_Vdec2, "FFmpeg has no decoder for codec {}",
                  static_cast<u32>(config_info.codec_type));
        return;
    }
    codec_context.reset(avcodec_alloc_context3(codec));
    if (!codec_context) {
        return;
    }
    // A frame gets its packet's opaque: the game's attached data.
    codec_context->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
    if (const int result = avcodec_open2(codec_context.get(), codec, nullptr); result < 0) {
        LOG_ERROR(Lib_Vdec2, "Could not open the {} decoder: {}", codec->name, result);
        codec_context.reset();
    }
}

VdecDecoder::~VdecDecoder() = default;

bool VdecDecoder::IsOpen() const {
    return codec_context != nullptr;
}

void VdecDecoder::DrainFrames() {
    while (true) {
        FramePtr frame{av_frame_alloc()};
        if (!frame || avcodec_receive_frame(codec_context.get(), frame.get()) != 0) {
            return;
        }
        frame_queue.push(std::move(frame));
    }
}

s32 VdecDecoder::Decode(const ProsperoVideodec2InputData& input_data,
                        ProsperoVideodec2FrameBuffer& frame_buffer,
                        ProsperoVideodec2OutputInfo& output_info) {
    frame_buffer.is_accepted = false;
    output_info.is_valid = false;
    output_info.is_error_frame = false;
    output_info.picture_count = 0;

    if (input_data.au_data == nullptr) {
        LOG_ERROR(Lib_Vdec2, "Invalid access unit data pointer");
        return PROSPERO_VIDEODEC2_ERROR_ACCESS_UNIT_POINTER;
    }
    if (input_data.au_size == 0 || input_data.au_size > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE) {
        LOG_ERROR(Lib_Vdec2, "Invalid access unit size {:#x}", input_data.au_size);
        return PROSPERO_VIDEODEC2_ERROR_ACCESS_UNIT_SIZE;
    }

    // A copy: FFmpeg reads past the end, and a game's data may end where its memory does.
    AVPacket* packet = av_packet_alloc();
    if (packet == nullptr || av_new_packet(packet, static_cast<int>(input_data.au_size)) < 0) {
        av_packet_free(&packet);
        return PROSPERO_VIDEODEC2_ERROR_API_FAIL;
    }
    std::memcpy(packet->data, input_data.au_data, input_data.au_size);
    packet->pts = input_data.pts_data;
    packet->dts = input_data.dts_data;
    packet->opaque = reinterpret_cast<void*>(input_data.attached_data);

    int result = avcodec_send_packet(codec_context.get(), packet);
    if (result == AVERROR_EOF) {
        // It was flushed. This starts it again.
        avcodec_flush_buffers(codec_context.get());
        result = avcodec_send_packet(codec_context.get(), packet);
    }
    if (result == AVERROR(EAGAIN)) {
        DrainFrames();
        result = avcodec_send_packet(codec_context.get(), packet);
    }
    av_packet_free(&packet);
    if (result < 0) {
        LOG_ERROR(Lib_Vdec2, "Could not decode an access unit of {:#x} bytes: {}",
                  input_data.au_size, result);
        return result == AVERROR_INVALIDDATA ? PROSPERO_VIDEODEC2_ERROR_ACCESS_UNIT
                                             : PROSPERO_VIDEODEC2_ERROR_API_FAIL;
    }

    DrainFrames();
    return OutputFrame(frame_buffer, output_info);
}

s32 VdecDecoder::Flush(ProsperoVideodec2FrameBuffer& frame_buffer,
                       ProsperoVideodec2OutputInfo& output_info) {
    frame_buffer.is_accepted = false;
    output_info.is_valid = false;
    output_info.is_error_frame = false;
    output_info.picture_count = 0;

    if (frame_queue.empty()) {
        avcodec_send_packet(codec_context.get(), nullptr);
        DrainFrames();
    }
    return OutputFrame(frame_buffer, output_info);
}

s32 VdecDecoder::Reset() {
    frame_queue = {};
    avcodec_flush_buffers(codec_context.get());
    return PROSPERO_OK;
}

s32 VdecDecoder::OutputFrame(ProsperoVideodec2FrameBuffer& frame_buffer,
                             ProsperoVideodec2OutputInfo& output_info) {
    if (frame_queue.empty()) {
        return PROSPERO_OK;
    }
    if (frame_buffer.frame_buffer == nullptr) {
        LOG_ERROR(Lib_Vdec2, "Invalid frame buffer pointer");
        return PROSPERO_VIDEODEC2_ERROR_FRAME_BUFFER_POINTER;
    }
    const FramePtr frame = std::move(frame_queue.front());
    frame_queue.pop();

    // The picture's information goes after it, for GetPictureInfo, which has the output alone.
    const u64 size = FrameSize(frame->width, frame->height);
    if (size + PictureInfoSize(config_info.codec_type) > frame_buffer.frame_buffer_size) {
        LOG_ERROR(Lib_Vdec2, "A picture of {}x{} doesn't fit a buffer of {:#x} bytes", frame->width,
                  frame->height, frame_buffer.frame_buffer_size);
        return PROSPERO_VIDEODEC2_ERROR_FRAME_BUFFER_SIZE;
    }
    if ((frame->flags & AV_FRAME_FLAG_INTERLACED) != 0) {
        LOG_WARNING(Lib_Vdec2, "Interlaced video is output as progressive");
    }
    auto* const dst = static_cast<u8*>(frame_buffer.frame_buffer);
    if (!ConvertFrame(*frame, dst)) {
        return PROSPERO_VIDEODEC2_ERROR_API_FAIL;
    }
    frame_buffer.is_accepted = true;

    output_info.is_valid = true;
    output_info.picture_count = 1; // TODO: 2 pictures for interlaced video
    output_info.codec_type = config_info.codec_type;
    output_info.frame_width = Common::AlignUp<u32>(frame->width, SizeAlignment);
    output_info.frame_pitch = FramePitch(frame->width);
    output_info.frame_height = Common::AlignUp<u32>(frame->height, SizeAlignment);
    output_info.frame_buffer = dst;
    output_info.frame_buffer_size = size;
    // Only in the newer version of the structure.
    if (output_info.this_size == sizeof(ProsperoVideodec2OutputInfo)) {
        output_info.frame_format = 0;
        output_info.frame_pitch_in_bytes = output_info.frame_pitch;
    }

    switch (config_info.codec_type) {
    case ProsperoVideodec2CodecType::Hevc: {
        auto info = MakePictureInfo<ProsperoVideodec2HevcPictureInfo>(*frame);
        info.pic_width_in_luma_samples = output_info.frame_width;
        info.pic_height_in_luma_samples = output_info.frame_height;
        SetColors(info, *frame);
        info.matrix_coeffs = static_cast<u8>(frame->colorspace);
        SetCrop(info, *frame);
        std::memcpy(dst + size, &info, sizeof(info));
        break;
    }
    case ProsperoVideodec2CodecType::Vp9: {
        auto info = MakePictureInfo<ProsperoVideodec2Vp9PictureInfo>(*frame);
        info.bit_depth = 8;
        std::memcpy(dst + size, &info, sizeof(info));
        break;
    }
    default: {
        auto info = MakePictureInfo<ProsperoVideodec2AvcPictureInfo>(*frame);
        info.idr_pictureflag = (frame->flags & AV_FRAME_FLAG_KEY) != 0;
        info.pic_width_in_mbs_minus1 = output_info.frame_width / SizeAlignment - 1;
        info.pic_height_in_map_units_minus1 = output_info.frame_height / SizeAlignment - 1;
        info.frame_mbs_only_flag = 1;
        SetColors(info, *frame);
        info.matrix_coefficients = static_cast<u8>(frame->colorspace);
        SetCrop(info, *frame);
        std::memcpy(dst + size, &info, sizeof(info));
        break;
    }
    }
    return PROSPERO_OK;
}

bool VdecDecoder::ConvertFrame(const AVFrame& frame, u8* dst) {
    const u32 width = frame.width;
    const u32 height = frame.height;
    const u32 pitch = FramePitch(width);
    const u32 rows = Common::AlignUp(height, SizeAlignment);
    u8* const chroma = dst + u64{pitch} * rows;

    const AVPixelFormat format = PlainFormat(frame.format);
    sws_context.reset(sws_getCachedContext(sws_context.release(), width, height, format, width,
                                           height, AV_PIX_FMT_NV12, SWS_FAST_BILINEAR, nullptr,
                                           nullptr, nullptr));
    if (!sws_context) {
        LOG_ERROR(Lib_Vdec2, "Can't convert pixel format {} to NV12", frame.format);
        return false;
    }
    const std::array<u8*, 4> planes{dst, chroma};
    const std::array<int, 4> pitches{static_cast<int>(pitch), static_cast<int>(pitch)};
    if (const int result = sws_scale(sws_context.get(), frame.data, frame.linesize, 0, height,
                                     planes.data(), pitches.data());
        result < 0) {
        LOG_ERROR(Lib_Vdec2, "Could not convert a picture to NV12: {}", result);
        return false;
    }
    ExtendPlane(dst, width, height, pitch, rows, 1);
    // A pixel of the chroma is two bytes, for two of the luma's.
    ExtendPlane(chroma, Common::AlignUp(width, 2u), (height + 1) / 2, pitch, rows / 2, 2);
    return true;
}

} // namespace Libraries::Videodec2
