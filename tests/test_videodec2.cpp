// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstring>
#include <vector>
#include <gtest/gtest.h>

#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/videodec/videodec2.h"
#include "core/libraries/videodec/videodec_error.h"

namespace {

using namespace Libraries::Videodec2;

// Three frames of 66x50 in H.264, the left 32 columns of one color and the rest of another, with
// BT.709 colors. Its access units start at Units.
constexpr std::array<u8, 121> Video{{
    0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x0A, 0xAC, 0x76, 0x11, 0x14, 0x9E, 0x22, 0x23, 0x01,
    0x6A, 0x02, 0x02, 0x02, 0x80, 0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x1E, 0x07, 0x89, 0x12,
    0xC2, 0x30, 0x00, 0x00, 0x00, 0x01, 0x68, 0xE8, 0x43, 0xB2, 0xC8, 0xB0, 0x00, 0x00, 0x01, 0x65,
    0x88, 0x81, 0x00, 0x0E, 0xFF, 0xFE, 0xDB, 0x5B, 0xF3, 0x2C, 0x81, 0x64, 0x2A, 0xC5, 0x86, 0x07,
    0x01, 0xA2, 0x7A, 0xFD, 0x42, 0x9E, 0x12, 0xAB, 0x55, 0xFF, 0xBF, 0x99, 0x60, 0xF7, 0x70, 0xB1,
    0x5D, 0xAE, 0x99, 0x7D, 0x16, 0x0A, 0x6B, 0x6B, 0x03, 0xBD, 0x6F, 0xBC, 0xA8, 0x01, 0xC7, 0x00,
    0x00, 0x00, 0x01, 0x41, 0x9A, 0x08, 0x9B, 0x10, 0xCF, 0xFD, 0xF1, 0x28, 0x60, 0x00, 0x00, 0x00,
    0x01, 0x01, 0x9E, 0x10, 0x4E, 0x43, 0x3F, 0x09, 0x69,
}};
constexpr std::array<size_t, 4> Units{0, 95, 109, 121};
constexpr u32 Width = 66;
constexpr u32 Height = 50;
constexpr u32 Pitch = 256;
constexpr u32 Rows = 64;

ProsperoVideodec2DecoderConfigInfo Config() {
    ProsperoVideodec2DecoderConfigInfo config{};
    config.this_size = sizeof(config);
    config.codec_type = ProsperoVideodec2CodecType::Avc;
    config.max_frame_width = 128;
    config.max_frame_height = 64;
    config.decode_pipeline_depth = 1;
    config.cpu_thread_priority = 700;
    return config;
}

ProsperoVideodec2DecoderMemoryInfo MemoryInfo(const ProsperoVideodec2DecoderConfigInfo& config) {
    ProsperoVideodec2DecoderMemoryInfo memory{};
    memory.this_size = sizeof(memory);
    EXPECT_EQ(sceVideodec2QueryDecoderMemoryInfo(&config, &memory), PROSPERO_OK);
    return memory;
}

} // namespace

TEST(Videodec2Test, DecodesToTheGamesBuffer) {
    const auto config = Config();
    const auto memory = MemoryInfo(config);
    EXPECT_NE(memory.cpu_gpu_memory_size, 0u);
    ProsperoVideodec2Decoder decoder = nullptr;
    ASSERT_EQ(sceVideodec2CreateDecoder(&config, &memory, &decoder), PROSPERO_OK);

    std::vector<u8> buffer(memory.max_frame_buffer_size);
    int frames = 0;
    const auto check = [&](const ProsperoVideodec2FrameBuffer& frame_buffer,
                           const ProsperoVideodec2OutputInfo& output) {
        ASSERT_EQ(frame_buffer.is_accepted, output.is_valid);
        if (!output.is_valid) {
            return;
        }
        EXPECT_EQ(output.frame_width, 80u);
        EXPECT_EQ(output.frame_height, Rows);
        EXPECT_EQ(output.frame_pitch, Pitch);
        EXPECT_EQ(output.frame_pitch_in_bytes, Pitch);
        EXPECT_EQ(output.frame_buffer, buffer.data());
        EXPECT_EQ(output.frame_buffer_size, Pitch * Rows * 3 / 2);
        const auto expect_near = [&](size_t offset, int value) {
            EXPECT_NEAR(buffer[offset], value, 2) << offset;
        };
        const size_t chroma = Pitch * Rows;
        for (const size_t y : {0u, Height - 1, Rows - 1}) {
            expect_near(y * Pitch, 94);
            expect_near(y * Pitch + Width - 1, 95);
            expect_near(y * Pitch + Pitch - 1, 95); // past the picture, its edge
        }
        for (const size_t y : {0u, Rows / 2 - 1}) {
            expect_near(chroma + y * Pitch, 83);
            expect_near(chroma + y * Pitch + 1, 199);
            expect_near(chroma + y * Pitch + Width - 2, 158);
            expect_near(chroma + y * Pitch + Width - 1, 102);
            expect_near(chroma + y * Pitch + Pitch - 2, 158);
            expect_near(chroma + y * Pitch + Pitch - 1, 102);
        }

        ProsperoVideodec2AvcPictureInfo info{};
        info.this_size = sizeof(info);
        ASSERT_EQ(sceVideodec2GetPictureInfo(&output, &info, nullptr), PROSPERO_OK);
        EXPECT_TRUE(info.is_valid);
        EXPECT_EQ(info.attached_data, 0xA0u + frames) << "in the order they are shown";
        EXPECT_EQ(info.pts_data, 1000u + frames);
        EXPECT_EQ(info.frame_crop_right_offset, 80 - Width);
        EXPECT_EQ(info.frame_crop_bottom_offset, Rows - Height);
        EXPECT_EQ(info.colour_primaries, 1u);
        EXPECT_EQ(info.matrix_coefficients, 1u);
        EXPECT_EQ(info.video_full_range_flag, 0u);
        ++frames;
    };

    // The second unit is the last frame, and the third the one before it.
    constexpr std::array<u32, 3> Order{0, 2, 1};
    for (size_t i = 0; i < Order.size(); ++i) {
        // At the very end of its memory.
        std::vector<u8> unit(Video.begin() + Units[i], Video.begin() + Units[i + 1]);
        const ProsperoVideodec2InputData input{sizeof(input),   unit.data(), unit.size(),
                                               1000 + Order[i], 1000 + i,    0xA0 + Order[i]};
        ProsperoVideodec2FrameBuffer frame_buffer{sizeof(frame_buffer), buffer.data(),
                                                  buffer.size(), false};
        ProsperoVideodec2OutputInfo output{};
        output.this_size = sizeof(output);
        ASSERT_EQ(sceVideodec2Decode(decoder, &input, &frame_buffer, &output), PROSPERO_OK);
        check(frame_buffer, output);
    }
    for (int i = 0; i < 4; ++i) {
        ProsperoVideodec2FrameBuffer frame_buffer{sizeof(frame_buffer), buffer.data(),
                                                  buffer.size(), false};
        ProsperoVideodec2OutputInfo output{};
        output.this_size = sizeof(output);
        ASSERT_EQ(sceVideodec2Flush(decoder, &frame_buffer, &output), PROSPERO_OK);
        check(frame_buffer, output);
    }
    EXPECT_EQ(frames, 3);

    // It decodes again after a reset, but not into a buffer that is too small.
    ASSERT_EQ(sceVideodec2Reset(decoder), PROSPERO_OK);
    const ProsperoVideodec2InputData input{
        sizeof(input), const_cast<u8*>(Video.data()), Units[1], 0, 0, 0};
    ProsperoVideodec2FrameBuffer small{sizeof(small), buffer.data(), 0x1000, false};
    ProsperoVideodec2OutputInfo output{};
    output.this_size = sizeof(output);
    s32 result = sceVideodec2Decode(decoder, &input, &small, &output);
    if (result == PROSPERO_OK) {
        result = sceVideodec2Flush(decoder, &small, &output);
    }
    EXPECT_EQ(result, PROSPERO_VIDEODEC2_ERROR_FRAME_BUFFER_SIZE);
    EXPECT_FALSE(output.is_valid);
    EXPECT_EQ(sceVideodec2DeleteDecoder(decoder), PROSPERO_OK);
}

TEST(Videodec2Test, OpensTheCodecs) {
    // VP9 depends on the FFmpeg, which the externals build without it.
    for (const auto codec : {ProsperoVideodec2CodecType::Avc, ProsperoVideodec2CodecType::Hevc}) {
        auto config = Config();
        config.codec_type = codec;
        const auto memory = MemoryInfo(config);
        ProsperoVideodec2Decoder decoder = nullptr;
        EXPECT_EQ(sceVideodec2CreateDecoder(&config, &memory, &decoder), PROSPERO_OK)
            << static_cast<u32>(codec);
        EXPECT_EQ(sceVideodec2DeleteDecoder(decoder), PROSPERO_OK);
    }
    auto config = Config();
    config.codec_type = static_cast<ProsperoVideodec2CodecType>(2);
    ProsperoVideodec2DecoderMemoryInfo memory{};
    memory.this_size = sizeof(memory);
    EXPECT_EQ(sceVideodec2QueryDecoderMemoryInfo(&config, &memory),
              PROSPERO_VIDEODEC2_ERROR_CODEC_TYPE);
    memory.this_size = 8;
    EXPECT_EQ(sceVideodec2QueryDecoderMemoryInfo(&config, &memory),
              PROSPERO_VIDEODEC2_ERROR_STRUCT_SIZE);
}
