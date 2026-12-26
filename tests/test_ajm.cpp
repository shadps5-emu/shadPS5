// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>
#include <gtest/gtest.h>

#include "core/libraries/ajm/ajm.h"
#include "core/libraries/ajm/ajm_error.h"
#include "core/libraries/kernel/prospero_error.h"

namespace {

using namespace Libraries::Ajm;

// A tone of a quarter of the range on the left and nothing on the right, at 48000 Hz: AAC with ADTS
// headers, whose frames start at AacFrames.
constexpr std::array<u8, 248> Aac{{
    0xFF, 0xF1, 0x4C, 0x80, 0x08, 0x3F, 0xFC, 0xDE, 0x02, 0x00, 0x4C, 0x61, 0x76, 0x63, 0x36, 0x30,
    0x2E, 0x33, 0x31, 0x2E, 0x31, 0x30, 0x32, 0x00, 0x41, 0x48, 0x49, 0x12, 0x41, 0x55, 0x43, 0x3C,
    0x7E, 0x93, 0xF7, 0xEA, 0xF4, 0x02, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x52,
    0x84, 0xE1, 0x51, 0xE0, 0xAE, 0xF5, 0xDC, 0x1A, 0x82, 0x29, 0x41, 0x8D, 0x9B, 0x8C, 0x10, 0x03,
    0x80, 0xFF, 0xF1, 0x4C, 0x80, 0x09, 0x1F, 0xFC, 0x20, 0x9F, 0x43, 0x6C, 0x06, 0xD0, 0x1B, 0x40,
    0x6D, 0x01, 0xB4, 0xF8, 0xF6, 0x4A, 0xE3, 0x00, 0x7E, 0xC7, 0x0A, 0xF0, 0x0E, 0x39, 0x99, 0x0E,
    0x39, 0x99, 0x0E, 0x39, 0x99, 0xE1, 0x71, 0x81, 0xC2, 0xE3, 0x03, 0x85, 0xC6, 0x00, 0x71, 0xCD,
    0x28, 0x71, 0xCD, 0x28, 0x71, 0xCD, 0x2F, 0x0B, 0x8C, 0x0E, 0x17, 0x18, 0x1C, 0x2E, 0x30, 0x03,
    0x8E, 0x71, 0x5E, 0x17, 0x46, 0x11, 0x82, 0x00, 0x70, 0xFF, 0xF1, 0x4C, 0x80, 0x06, 0xDF, 0xFC,
    0x20, 0x8C, 0x75, 0x05, 0x45, 0x5F, 0xAC, 0xA9, 0xE3, 0x27, 0xAF, 0x1F, 0xF6, 0x9F, 0xF9, 0x71,
    0xF0, 0xE3, 0x41, 0xDF, 0x79, 0xB2, 0x7C, 0x66, 0x4E, 0x7F, 0x7D, 0x03, 0x23, 0xFF, 0x00, 0xE6,
    0x1F, 0x1F, 0x19, 0x83, 0xBE, 0xFE, 0xE0, 0x7C, 0x7C, 0x01, 0xEF, 0xA2, 0x30, 0x40, 0x0E, 0xFF,
    0xF1, 0x4C, 0x80, 0x07, 0x3F, 0xFC, 0x21, 0x15, 0x03, 0xCA, 0x50, 0xA2, 0x88, 0xDF, 0xF4, 0xFF,
    0xFC, 0xD3, 0xFF, 0xF8, 0x7F, 0x3F, 0x15, 0x20, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06,
    0x06, 0x06, 0x7B, 0x5E, 0x17, 0xB1, 0x6E, 0xCB, 0xB2, 0xF7, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42,
    0x42, 0x42, 0x42, 0x42, 0x63, 0x02, 0x83, 0x80,
}};
constexpr std::array<size_t, 5> AacFrames{0, 65, 137, 191, 248};
constexpr size_t AdtsHeaderSize = 7;

// The tone in one channel, in frames of 96 bytes of MP3.
constexpr std::array<u8, 480> Mp3{{
    0xFF, 0xFB, 0x14, 0xC4, 0x00, 0x00, 0x03, 0xDC, 0x01, 0x75, 0x54, 0x11, 0x80, 0x30, 0x96, 0x8A,
    0xEB, 0x03, 0x29, 0x40, 0x00, 0xEB, 0xE4, 0x0D, 0xCA, 0x2D, 0x00, 0x00, 0x7C, 0x1F, 0x0F, 0x83,
    0xE0, 0xE1, 0x42, 0x87, 0x0B, 0x82, 0x01, 0x89, 0x47, 0x41, 0xF0, 0xFE, 0x20, 0x0C, 0x70, 0x7F,
    0xFF, 0xBF, 0xA3, 0xDE, 0x4D, 0x10, 0x2F, 0x16, 0x70, 0xE9, 0xF1, 0x40, 0x82, 0x48, 0x61, 0x14,
    0x30, 0x8A, 0x10, 0x18, 0xE2, 0x1E, 0xA8, 0x31, 0xA4, 0x18, 0xD2, 0x32, 0xA6, 0x45, 0xEF, 0xCB,
    0xC8, 0xA3, 0xF9, 0x88, 0x88, 0x2B, 0xF0, 0x54, 0xB1, 0xE5, 0x04, 0x00, 0x07, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFB, 0x14, 0xC4, 0x03, 0x03, 0xC4, 0xF0, 0x37, 0x34, 0xBD, 0xDE, 0x80, 0x28, 0x30, 0x04,
    0xE1, 0x00, 0x10, 0x5C, 0x28, 0xEF, 0x9B, 0xB0, 0xFF, 0x38, 0x4E, 0xBA, 0x26, 0x98, 0x04, 0x10,
    0x98, 0x88, 0x2C, 0x98, 0x81, 0xB0, 0x9C, 0x6C, 0x5E, 0x99, 0x50, 0x30, 0x84, 0x06, 0x2D, 0x60,
    0xB6, 0xCF, 0x35, 0x78, 0x77, 0x10, 0xA7, 0xC2, 0x3F, 0x14, 0x83, 0x23, 0x5E, 0xFF, 0x67, 0xFF,
    0xFF, 0xFE, 0x85, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C,
    0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32,
    0xFF, 0xFB, 0x14, 0xC4, 0x0E, 0x83, 0xC1, 0x80, 0x27, 0x08, 0x00, 0x82, 0xE1, 0x40, 0x30, 0x04,
    0xE1, 0x00, 0x10, 0x5C, 0x28, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48,
    0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6,
    0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8,
    0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48,
    0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6,
    0xFF, 0xFB, 0x14, 0xC4, 0x28, 0x03, 0xC1, 0x80, 0x27, 0x08, 0x00, 0x82, 0xE1, 0x40, 0x30, 0x04,
    0xE1, 0x00, 0x10, 0x5C, 0x28, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF,
    0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF,
    0xE8, 0x7C, 0x23, 0xF1, 0x48, 0x32, 0x35, 0xEF, 0xF6, 0x7F, 0xFF, 0xFF, 0xE8, 0xFE, 0x83, 0x26,
    0x40, 0xCD, 0x87, 0x40, 0x37, 0xC1, 0x64, 0x80, 0x68, 0x23, 0x03, 0x0E, 0xE2, 0xDC, 0x0C, 0x42,
    0xC7, 0x53, 0x81, 0x89, 0xD1, 0xD1, 0x58, 0xC4, 0x40, 0x68, 0xC0, 0x80, 0x09, 0x4A, 0x52, 0xBD,
    0xFF, 0xFB, 0x14, 0xC4, 0x41, 0x83, 0xC1, 0x80, 0x27, 0x08, 0x00, 0x82, 0xE1, 0x40, 0x30, 0x04,
    0xE1, 0x00, 0x10, 0x5C, 0x28, 0xAF, 0xCA, 0xA7, 0x2A, 0x2B, 0xFE, 0xFE, 0x3B, 0x8F, 0xAB, 0x93,
    0xFF, 0x38, 0xED, 0xAE, 0x56, 0x95, 0xE5, 0x8F, 0x54, 0xCC, 0x47, 0xFA, 0x83, 0x3C, 0xC0, 0xCB,
    0x90, 0x36, 0xC3, 0x43, 0x7F, 0x06, 0xF3, 0x03, 0x63, 0xDC, 0x9F, 0x2E, 0x17, 0x04, 0x2C, 0x43,
    0x48, 0xAF, 0x64, 0xD3, 0x22, 0xA6, 0x45, 0xEF, 0xBF, 0x97, 0x91, 0x44, 0xC4, 0xF7, 0xCB, 0x05,
    0x41, 0x56, 0x7E, 0x58, 0xF0, 0x2A, 0xA4, 0x42, 0xA1, 0x51, 0x33, 0x4A, 0x85, 0x41, 0x16, 0x95,
}};

// Two superframes of 4 frames of noise in ATRAC9, of two channels at 48000 Hz, and the
// configuration.
constexpr std::array<u8, 4> At9Config{{
    0xFE,
    0x74,
    0x04,
    0xF0,
}};
constexpr std::array<u8, 320> At9{{
    0x90, 0x7D, 0xCE, 0xCC, 0x5E, 0x25, 0xB2, 0x27, 0x28, 0xC3, 0xA6, 0x2E, 0xA5, 0x45, 0x63, 0x79,
    0xFE, 0xE5, 0x7A, 0xEF, 0x5D, 0xE6, 0xD0, 0xBF, 0xB3, 0x0E, 0xC8, 0x28, 0xDB, 0xAF, 0xFE, 0xBB,
    0x68, 0x95, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xD6, 0x65, 0x5F, 0x11, 0x8E, 0xD8, 0x46,
    0x3C, 0x1C, 0xA5, 0x04, 0x57, 0x8B, 0xC4, 0x90, 0x55, 0x3E, 0xC0, 0x15, 0xFF, 0x89, 0xBB, 0xC8,
    0x31, 0xF1, 0x04, 0x78, 0xB7, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x95, 0x6A, 0xA3,
    0xC5, 0x68, 0xC4, 0x6F, 0x7A, 0x25, 0xB5, 0x59, 0x24, 0xBE, 0xB5, 0xEE, 0x7E, 0x5B, 0x81, 0x1A,
    0x46, 0x72, 0x43, 0xC4, 0x9B, 0x52, 0x05, 0x13, 0x4D, 0xA9, 0xEF, 0x9A, 0x49, 0x54, 0x43, 0x7F,
    0x8C, 0x8B, 0xF6, 0x41, 0x47, 0x5B, 0x19, 0x11, 0x0A, 0x32, 0x64, 0x60, 0x0F, 0xDF, 0x6B, 0x01,
    0x75, 0x68, 0x7E, 0x58, 0x3E, 0x7A, 0x96, 0x87, 0x02, 0xD4, 0x00, 0xB1, 0xDE, 0xAD, 0xB0, 0xAB,
    0xEC, 0x73, 0x7E, 0xFF, 0xCB, 0x65, 0x3E, 0x98, 0x8D, 0xBE, 0x11, 0x8F, 0x9B, 0xAF, 0x63, 0x14,
    0x2E, 0x70, 0xC6, 0xA8, 0x69, 0x00, 0xE8, 0xBB, 0xA0, 0xEB, 0xE5, 0x02, 0x31, 0xE8, 0xF2, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF1, 0x54, 0xBB, 0x88, 0x0B,
    0xBD, 0x17, 0xE3, 0x14, 0x6D, 0xF8, 0xA8, 0x61, 0xE3, 0xC4, 0x04, 0x85, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xDB, 0xC9, 0x5F, 0xCC, 0xA7, 0x23, 0x48,
    0x49, 0x33, 0x38, 0x95, 0x77, 0x62, 0xCA, 0xCE, 0x05, 0x4E, 0x93, 0x6F, 0x0E, 0xFD, 0x84, 0x7E,
    0xA8, 0x28, 0xF7, 0xFB, 0x9B, 0xB0, 0xD8, 0xD9, 0x2F, 0x53, 0x72, 0xF1, 0x1C, 0xF4, 0xB4, 0x0D,
    0x69, 0x73, 0xDF, 0x7E, 0x23, 0x7A, 0x75, 0x07, 0x59, 0x71, 0xAC, 0x26, 0x7B, 0xCD, 0x67, 0x03,
    0xA8, 0xBF, 0x45, 0x51, 0xFD, 0x63, 0x07, 0x8B, 0xB0, 0xD0, 0x61, 0xCC, 0x7D, 0xB2, 0x90, 0xDC,
    0xB8, 0x2D, 0x0A, 0xB6, 0x78, 0xE4, 0x87, 0x96, 0xAE, 0x95, 0x32, 0x4B, 0xA7, 0x8F, 0x16, 0x72,
}};

// In a job's flags.
constexpr u64 CodecInfo = 1ull << 11;
constexpr u64 MultipleFrames = 1ull << 12;
constexpr u64 Reset = 1ull << 13;
constexpr u64 Initialize = 1ull << 14;
constexpr u64 GaplessSideband = 1ull << 45;
constexpr u64 FormatSideband = 1ull << 46;
constexpr u64 StreamSideband = 1ull << 47;

// In an instance's flags, with the most channels in the lowest bits.
constexpr u64 FloatSamples = 2ull << 7;
constexpr u64 AacSbrAndNoDelay = 3ull << 32;

struct Sideband {
    AjmSidebandResult result;
    AjmSidebandStream stream;
    AjmSidebandFormat format;
    std::array<u32, 6> codec_info; // after the count of frames, when there are to be several
};

double Rms(std::span<const float> samples, u32 num_channels, u32 channel) {
    double sum = 0;
    u32 count = 0;
    for (size_t i = channel; i < samples.size(); i += num_channels, ++count) {
        sum += double{samples[i]} * samples[i];
    }
    return std::sqrt(sum / count);
}

class AjmTest : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_EQ(sceAjmInitialize(0, &context), PROSPERO_OK);
        for (const auto codec :
             {AjmCodecType::Mp3Dec, AjmCodecType::At9Dec, AjmCodecType::M4aacDec}) {
            ASSERT_EQ(sceAjmModuleRegister(context, static_cast<u32>(codec), 0), PROSPERO_OK);
        }
    }

    void TearDown() override {
        EXPECT_EQ(sceAjmFinalize(context), PROSPERO_OK);
    }

    u32 Create(AjmCodecType codec, u64 flags) {
        u32 instance = 0;
        EXPECT_EQ(sceAjmInstanceCreate(context, static_cast<u32>(codec), flags, &instance),
                  PROSPERO_OK);
        EXPECT_EQ(sceAjmInstanceCodecType(instance), static_cast<u32>(codec));
        return instance;
    }

    void Finish(AjmBatchInfo& info) {
        u32 batch = 0;
        AjmBatchError error{};
        ASSERT_EQ(sceAjmBatchStart(context, &info, 0, &error, &batch), PROSPERO_OK);
        ASSERT_EQ(sceAjmBatchWait(context, batch, 0xFFFFFFFF, &error), PROSPERO_OK);
    }

    s32 Control(u32 instance, u64 flags, const void* parameters, u64 size) {
        // The size that libSceAudiodec gives a batch of it.
        std::array<u8, 0x30> buffer;
        AjmBatchInfo info;
        AjmSidebandResult result{.result = -1, .internal_result = -1};
        EXPECT_EQ(sceAjmBatchInitialize(buffer.data(), buffer.size(), &info), PROSPERO_OK);
        EXPECT_EQ(sceAjmBatchJobControl(&info, instance, flags, parameters, size, &result,
                                        sizeof(result)),
                  PROSPERO_OK);
        Finish(info);
        return result.result;
    }

    template <typename T>
    Sideband Run(u32 instance, std::span<const u8> input, std::vector<T>& output, u64 flags = 0) {
        std::array<u8, 0x40> buffer;
        AjmBatchInfo info;
        Sideband sideband{};
        EXPECT_EQ(sceAjmBatchInitialize(buffer.data(), buffer.size(), &info), PROSPERO_OK);
        EXPECT_EQ(sceAjmBatchJobRun(&info, instance,
                                    StreamSideband | FormatSideband | CodecInfo | flags,
                                    input.data(), input.size(), output.data(),
                                    output.size() * sizeof(T), &sideband, sizeof(sideband)),
                  PROSPERO_OK);
        EXPECT_EQ(sceAjmBatchJobRun(&info, instance, 0, nullptr, 0, nullptr, 0, nullptr, 0),
                  PROSPERO_AJM_ERROR_JOB_CREATION)
            << "no room";
        Finish(info);
        return sideband;
    }

    u32 context{};
};

} // namespace

TEST_F(AjmTest, InitializeFlags) {
    for (const s64 flags : {2ll, 32ll, 1ll << 32, 1ll << 33, (3ll << 32) | 16}) {
        u32 other = 0;
        EXPECT_EQ(sceAjmInitialize(flags, &other), PROSPERO_OK) << flags;
        EXPECT_NE(other, context);
        EXPECT_EQ(sceAjmFinalize(other), PROSPERO_OK);
    }
    for (const s64 flags : {1ll, 34ll, 1ll << 7, 1ll << 34, -1ll}) {
        u32 other = 0;
        EXPECT_EQ(sceAjmInitialize(flags, &other), PROSPERO_AJM_ERROR_INVALID_PARAMETER) << flags;
    }
    EXPECT_EQ(sceAjmInitialize(0, nullptr), PROSPERO_AJM_ERROR_INVALID_PARAMETER);
}

TEST_F(AjmTest, DecodesAac) {
    // Raw, whose channels are only in the sound, and with headers.
    for (const bool is_raw : {true, false}) {
        SCOPED_TRACE(is_raw);
        const u32 instance = Create(AjmCodecType::M4aacDec, 8 | FloatSamples | AacSbrAndNoDelay);
        const std::array<u32, 2> parameters{is_raw ? 2u : 1u, 3u};
        ASSERT_EQ(Control(instance, Initialize, parameters.data(), sizeof(parameters)), 0);
        std::vector<float> output(2048);
        for (size_t i = 0; i + 1 < AacFrames.size(); ++i) {
            const auto frame = std::span{Aac}.subspan(AacFrames[i] + (is_raw ? AdtsHeaderSize : 0),
                                                      AacFrames[i + 1] - AacFrames[i] -
                                                          (is_raw ? AdtsHeaderSize : 0));
            // With headers, what follows the frame isn't taken.
            const auto input = is_raw ? frame : std::span{Aac}.subspan(AacFrames[i]);
            const auto sideband = Run(instance, input, output);
            EXPECT_EQ(sideband.result.result, 0);
            EXPECT_EQ(sideband.stream.input_consumed, static_cast<s32>(frame.size()));
            EXPECT_EQ(sideband.stream.output_written, 2048 * 4);
            EXPECT_EQ(sideband.stream.total_decoded_samples, 1024 * (i + 1));
            EXPECT_EQ(sideband.format.num_channels, 2u);
            EXPECT_EQ(sideband.format.channel_mask, 3u);
            EXPECT_EQ(sideband.format.sampl_freq, 48000u);
            EXPECT_EQ(sideband.format.sample_encoding, AjmFormatEncoding::Float);
            EXPECT_EQ(sideband.codec_info[0], 0u) << "not HE-AAC";
        }
        EXPECT_NEAR(Rms(output, 2, 0), 0.25 / std::sqrt(2.0), 0.02);
        EXPECT_LT(Rms(output, 2, 1), 0.01);
        EXPECT_EQ(sceAjmInstanceDestroy(context, instance), PROSPERO_OK);
    }
}

TEST_F(AjmTest, DecodesMp3) {
    const u32 instance = Create(AjmCodecType::Mp3Dec, 2);
    ASSERT_EQ(Control(instance, Initialize, nullptr, 0), 0);
    std::vector<s16> output(1152);
    auto input = std::span<const u8>{Mp3};
    for (u32 i = 0; i < 5; ++i) {
        const auto sideband = Run(instance, input, output);
        EXPECT_EQ(sideband.result.result, 0);
        EXPECT_EQ(sideband.stream.input_consumed, 96);
        EXPECT_EQ(sideband.stream.output_written, 1152 * 2);
        EXPECT_EQ(sideband.format.num_channels, 1u);
        EXPECT_EQ(sideband.format.sampl_freq, 48000u);
        EXPECT_EQ(sideband.format.bitrate, 32000u);
        input = input.subspan(96);
    }
    double sum = 0;
    for (const s16 sample : output) {
        sum += static_cast<double>(sample) * sample;
    }
    EXPECT_NEAR(std::sqrt(sum / 1152) / 32768, 0.25 / std::sqrt(2.0), 0.01);

    // A cut frame isn't taken, and one that there's no room for isn't decoded.
    auto sideband = Run(instance, std::span{Mp3}.first(95), output);
    EXPECT_EQ(sideband.result.result, PROSPERO_AJM_RESULT_PARTIAL_INPUT);
    EXPECT_EQ(sideband.stream.input_consumed, 0);
    output.resize(1151);
    sideband = Run(instance, Mp3, output);
    EXPECT_EQ(sideband.result.result, PROSPERO_AJM_RESULT_NOT_ENOUGH_ROOM);
    EXPECT_EQ(sideband.stream.input_consumed, 0);

    // As many as there's room for.
    output.resize(1152 * 3);
    sideband = Run(instance, Mp3, output, MultipleFrames);
    EXPECT_EQ(sideband.result.result, PROSPERO_AJM_RESULT_NOT_ENOUGH_ROOM);
    EXPECT_EQ(sideband.stream.input_consumed, 96 * 3);
    EXPECT_EQ(sideband.stream.output_written, 1152 * 3 * 2);

    AjmDecMp3ParseFrame frame{};
    EXPECT_EQ(sceAjmDecMp3ParseFrame(Mp3.data(), Mp3.size(), 1, &frame), PROSPERO_OK);
    EXPECT_EQ(frame.frame_size, 96u);
    EXPECT_EQ(frame.samples_per_channel, 1152u);
    EXPECT_EQ(sceAjmDecMp3ParseFrame(Mp3.data() + 1, 95, 1, &frame),
              PROSPERO_AJM_ERROR_INVALID_PARAMETER);
}

TEST_F(AjmTest, DecodesAt9) {
    AjmDecAt9ConfigData config{};
    ASSERT_EQ(sceAjmDecAt9ParseConfigData(At9Config.data(), &config), PROSPERO_OK);
    EXPECT_EQ(config.channels, 2u);
    EXPECT_EQ(config.sample_rate, 48000u);
    EXPECT_EQ(config.frame_samples, 256u);
    EXPECT_EQ(config.superframe_samples, 1024u);
    EXPECT_EQ(config.superframe_bytes, 160u);

    const u32 instance = Create(AjmCodecType::At9Dec, 2 | FloatSamples);
    std::vector<float> output(512);
    EXPECT_EQ(Run(instance, At9, output).result.result, PROSPERO_AJM_RESULT_NOT_INITIALIZED);
    std::array<u8, 12> parameters{};
    EXPECT_EQ(Control(instance, Initialize, parameters.data(), parameters.size()),
              PROSPERO_AJM_RESULT_INVALID_PARAMETER);
    std::memcpy(parameters.data(), At9Config.data(), At9Config.size());
    ASSERT_EQ(Control(instance, Initialize, parameters.data(), parameters.size()), 0);

    // A frame at a time, each of its own size, and the last with what fills the superframe.
    std::vector<float> all;
    const auto decode = [&] {
        all.clear();
        auto input = std::span<const u8>{At9};
        for (const s32 size : {57, 36, 35, 32}) {
            const auto sideband = Run(instance, input, output);
            EXPECT_EQ(sideband.result.result, 0);
            EXPECT_EQ(sideband.stream.input_consumed, size);
            EXPECT_EQ(sideband.stream.output_written, 512 * 4);
            EXPECT_EQ(sideband.format.num_channels, 2u);
            EXPECT_EQ(sideband.codec_info[0], 160u);
            EXPECT_EQ(sideband.codec_info[1], 4u);
            EXPECT_EQ(sideband.codec_info[3], 256u);
            input = input.subspan(size);
            all.insert(all.end(), output.begin(), output.end());
        }
        EXPECT_EQ(input.size(), 160u);
    };
    decode();
    const auto first = all;
    EXPECT_GT(Rms(first, 2, 0), 0.0001);

    // The same again after a reset, and with the stream's ends left out.
    EXPECT_EQ(Control(instance, Reset, nullptr, 0), 0);
    decode();
    EXPECT_EQ(all, first);
    const AjmSidebandGaplessDecode gapless{
        .total_samples = 300, .skip_samples = 100, .skipped_samples = 0};
    EXPECT_EQ(Control(instance, Reset | GaplessSideband, &gapless, sizeof(gapless)), 0);
    output.assign(1024, 0.0f);
    const auto sideband = Run(instance, std::span{At9}.first(160), output, MultipleFrames);
    EXPECT_EQ(sideband.stream.input_consumed, 160);
    EXPECT_EQ(sideband.stream.output_written, 300 * 2 * 4);
    EXPECT_TRUE(std::equal(output.begin(), output.begin() + 600, first.begin() + 200));
}

// The functions with a job each, as FMOD calls them: the configuration and what to leave out of the
// sound, then the sound.
TEST_F(AjmTest, DecodesWithAJobEach) {
    // Two channels of floats, which end as told instead of going round.
    const u32 instance = Create(AjmCodecType::At9Dec, FloatSamples | 2);
    alignas(8) std::array<u8, 0x400> buffer;
    AjmBatchInfo info;
    const auto run = [&] {
        AjmBatchError error{};
        u32 batch = 0;
        ASSERT_EQ(sceAjmBatchStart(context, &info, 0, &error, &batch), PROSPERO_OK);
        ASSERT_EQ(sceAjmBatchWait(context, batch, 0xFFFFFFFF, &error), PROSPERO_OK);
        sceAjmBatchInitialize(buffer.data(), buffer.size(), &info);
    };
    sceAjmBatchInitialize(buffer.data(), buffer.size(), &info);

    std::array<u8, 8> parameters{};
    std::ranges::copy(At9Config, parameters.begin());
    AjmSidebandResult initialized{-1, -1}, set{-1, -1}, cleared{-1, -1};
    const AjmSidebandGaplessDecode gapless{
        .total_samples = 1500, .skip_samples = 100, .skipped_samples = 0};
    ASSERT_EQ(sceAjmBatchJobInitialize(&info, instance, parameters.data(), parameters.size(),
                                       &initialized),
              PROSPERO_OK);
    ASSERT_EQ(sceAjmBatchJobSetGaplessDecode(&info, instance, &gapless, 1, &set), PROSPERO_OK);
    std::vector<float> output(2 * 4096), single(2 * 4096), split(2 * 4096);
    AjmDecodeResult decoded{};
    ASSERT_EQ(sceAjmBatchJobDecode(&info, instance, At9.data(), At9.size(), output.data(),
                                   output.size() * sizeof(float), &decoded),
              PROSPERO_OK);
    AjmGetGaplessDecodeResult left{};
    ASSERT_EQ(sceAjmBatchJobGetGaplessDecode(&info, instance, &left), PROSPERO_OK);
    AjmGetInfoResult format{};
    ASSERT_EQ(sceAjmBatchJobGetInfo(&info, instance, &format), PROSPERO_OK);
    struct {
        AjmSidebandResult result;
        u32 superframe_size;
        u32 frames_in_superframe;
        u32 next_frame_size;
        u32 frame_samples;
    } codec{};
    ASSERT_EQ(sceAjmBatchJobGetCodecInfo(&info, instance, &codec, sizeof(codec)), PROSPERO_OK);
    run();
    EXPECT_EQ(initialized.result, 0);
    EXPECT_EQ(set.result, 0);
    // It went on until there was no more, and the sound ended in the 7th frame.
    EXPECT_EQ(decoded.result.result, PROSPERO_AJM_RESULT_PARTIAL_INPUT);
    EXPECT_EQ(decoded.stream.input_consumed, 320);
    EXPECT_EQ(decoded.stream.output_written, 1500 * 2 * 4);
    EXPECT_EQ(decoded.stream.total_decoded_samples, 1500u);
    EXPECT_EQ(decoded.frames.num_frames, 7u);
    EXPECT_GT(Rms(std::span{output}.first(3000), 2, 0), 0.0);
    EXPECT_EQ(left.gapless.total_samples, 0u);
    EXPECT_EQ(format.format.num_channels, 2u);
    EXPECT_EQ(format.format.sampl_freq, 48000u);
    EXPECT_EQ(codec.superframe_size, 160u);
    EXPECT_EQ(codec.frames_in_superframe, 4u);
    EXPECT_EQ(codec.frame_samples, 256u);

    // One frame, from the start, and the rest of it in parts.
    ASSERT_EQ(sceAjmBatchJobClearContext(&info, instance, &cleared), PROSPERO_OK);
    AjmDecodeSingleResult one{};
    ASSERT_EQ(sceAjmBatchJobDecodeSingle(&info, instance, At9.data(), At9.size(), single.data(),
                                         single.size() * sizeof(float), &one),
              PROSPERO_OK);
    run();
    EXPECT_EQ(cleared.result, 0);
    EXPECT_EQ(one.result.result, 0);
    EXPECT_EQ(one.stream.output_written, (256 - 100) * 2 * 4);
    EXPECT_TRUE(std::equal(single.begin(), single.begin() + 312, output.begin()));

    ASSERT_EQ(sceAjmBatchJobClearContext(&info, instance, nullptr), PROSPERO_OK);
    auto* const data = const_cast<u8*>(At9.data());
    auto* const out = reinterpret_cast<u8*>(split.data());
    const std::array inputs{AjmBuffer{data, 90}, AjmBuffer{data + 90, 230}};
    const std::array outputs{AjmBuffer{out, 1000}, AjmBuffer{out + 1000, 20000}};
    decoded = {};
    ASSERT_EQ(sceAjmBatchJobDecodeSplit(&info, instance, inputs.data(), inputs.size(),
                                        outputs.data(), outputs.size(), &decoded),
              PROSPERO_OK);
    run();
    EXPECT_EQ(decoded.stream.output_written, 1500 * 2 * 4);
    EXPECT_EQ(split, output);

    // No room for a job.
    sceAjmBatchInitialize(buffer.data(), 40, &info);
    EXPECT_EQ(sceAjmBatchJobInitialize(&info, instance, nullptr, 0, nullptr),
              PROSPERO_AJM_ERROR_JOB_CREATION);
    EXPECT_EQ(sceAjmBatchJobDecodeSplit(&info, instance, inputs.data(), ~u64{0}, outputs.data(), 1,
                                        nullptr),
              PROSPERO_AJM_ERROR_JOB_CREATION);
    EXPECT_EQ(sceAjmBatchJobDecode(nullptr, instance, nullptr, 0, nullptr, 0, nullptr),
              PROSPERO_AJM_ERROR_INVALID_PARAMETER);
    EXPECT_EQ(info.offset, 0u);
}

// The game may use its inputs' memory for something else as soon as the batch has started.
TEST_F(AjmTest, CopiesTheInputs) {
    constexpr u32 NumJobs = 64;
    const u32 instance = Create(AjmCodecType::At9Dec, FloatSamples | 2);
    std::vector<u8> buffer(0x4000);
    std::vector<float> output(2 * 2048), expected;
    for (const bool is_overwritten : {false, true}) {
        SCOPED_TRACE(is_overwritten);
        AjmBatchInfo info;
        sceAjmBatchInitialize(buffer.data(), buffer.size(), &info);
        std::array<u8, 8> parameters{};
        std::ranges::copy(At9Config, parameters.begin());
        std::vector<u8> input{At9.begin(), At9.end()};
        std::array<AjmDecodeResult, NumJobs> decoded{};
        AjmSidebandResult initialized{-1, -1};
        // Enough of them that the last ones aren't run yet when it's overwritten.
        for (auto& result : decoded) {
            ASSERT_EQ(sceAjmBatchJobInitialize(&info, instance, parameters.data(),
                                               parameters.size(), &initialized),
                      PROSPERO_OK);
            ASSERT_EQ(sceAjmBatchJobDecode(&info, instance, input.data(), input.size(),
                                           output.data(), output.size() * sizeof(float), &result),
                      PROSPERO_OK);
        }
        AjmBatchError error{};
        u32 batch = 0;
        ASSERT_EQ(sceAjmBatchStart(context, &info, 0, &error, &batch), PROSPERO_OK);
        if (is_overwritten) {
            std::ranges::fill(input, u8{0x55});
            std::ranges::fill(parameters, u8{0x55});
        }
        ASSERT_EQ(sceAjmBatchWait(context, batch, 0xFFFFFFFF, &error), PROSPERO_OK);
        EXPECT_EQ(initialized.result, 0);
        for (const auto& result : decoded) {
            EXPECT_EQ(result.stream.input_consumed, 320);
            EXPECT_EQ(result.result.internal_result, 0);
        }
        if (is_overwritten) {
            EXPECT_EQ(output, expected);
        }
        expected = output;
    }
}

TEST_F(AjmTest, ChecksWhatItGets) {
    EXPECT_EQ(sceAjmModuleRegister(context, 2, 0), PROSPERO_AJM_ERROR_CODEC_ALREADY_REGISTERED);
    EXPECT_EQ(sceAjmModuleRegister(context, 24, 0), PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED);
    EXPECT_EQ(sceAjmModuleRegister(context + 1, 2, 0), PROSPERO_AJM_ERROR_INVALID_CONTEXT);
    u32 instance = 0;
    EXPECT_EQ(sceAjmInstanceCreate(context, 24, 2, &instance),
              PROSPERO_AJM_ERROR_CODEC_NOT_REGISTERED);
    EXPECT_EQ(sceAjmInstanceDestroy(context, 0x8001), PROSPERO_AJM_ERROR_INVALID_INSTANCE);

    // A job of an instance that isn't there.
    alignas(8) std::array<u8, 0x100> buffer;
    AjmBatchInfo info;
    AjmBatchError error{};
    u32 batch = 0;
    sceAjmBatchInitialize(buffer.data(), buffer.size(), &info);
    ASSERT_EQ(sceAjmBatchJobRun(&info, 0x8001, 0, nullptr, 0, nullptr, 0, nullptr, 0), PROSPERO_OK);
    EXPECT_EQ(sceAjmBatchStart(context, &info, 0, &error, &batch),
              PROSPERO_AJM_ERROR_MALFORMED_BATCH);
    EXPECT_EQ(error.error_code, PROSPERO_AJM_ERROR_INVALID_INSTANCE);
    EXPECT_EQ(sceAjmBatchWait(context, 1234, 0, &error), PROSPERO_AJM_ERROR_INVALID_BATCH);

    // The PS4's way to fill a batch, with the input and the output in parts.
    instance = Create(AjmCodecType::Mp3Dec, 2);
    std::array<s16, 1152> output{};
    Sideband sideband{};
    auto* const data = const_cast<u8*>(Mp3.data());
    const std::array inputs{AjmBuffer{data, 50}, AjmBuffer{data + 50, 46}};
    auto* const out = reinterpret_cast<u8*>(output.data());
    const std::array outputs{AjmBuffer{out, 1000}, AjmBuffer{out + 1000, 1304}};
    const void* parameters = nullptr;
    void* next = sceAjmBatchJobInlineBuffer(buffer.data(), "12345", 5, &parameters);
    EXPECT_EQ(next, buffer.data() + 16);
    EXPECT_EQ(std::memcmp(parameters, "12345", 5), 0);
    next = sceAjmBatchJobControlBufferRa(next, instance, Reset, nullptr, 0, nullptr, 0, nullptr);
    next = sceAjmBatchJobRunSplitBufferRa(next, instance, StreamSideband, inputs.data(), 2,
                                          outputs.data(), 2, &sideband, sizeof(sideband), &batch);
    const auto size = static_cast<u32>(static_cast<u8*>(next) - buffer.data());
    ASSERT_LE(size, buffer.size());
    ASSERT_EQ(sceAjmBatchStartBuffer(context, buffer.data(), size, 0, &error, &batch), PROSPERO_OK);
    ASSERT_EQ(sceAjmBatchWait(context, batch, 0xFFFFFFFF, &error), PROSPERO_OK);
    EXPECT_EQ(sideband.result.result, 0);
    EXPECT_EQ(sideband.stream.input_consumed, 96);
    EXPECT_EQ(sideband.stream.output_written, 2304);
}
