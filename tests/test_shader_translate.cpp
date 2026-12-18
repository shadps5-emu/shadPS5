// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <cstring>

#include "test_programs.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/shader_map.h"

using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;

namespace {

using namespace TestPrograms;

// The descriptors' layouts, as the PS5's are.
TEST(Ps5Descriptors, Gfx10Formats) {
    EXPECT_EQ(AmdGpu::Gfx10Format(0).data_format, DataFormat::FormatInvalid);
    EXPECT_EQ(AmdGpu::Gfx10Format(1).data_format, DataFormat::Format8);
    EXPECT_EQ(AmdGpu::Gfx10Format(1).num_format, NumberFormat::Unorm);
    EXPECT_EQ(AmdGpu::Gfx10Format(13).data_format, DataFormat::Format16);
    EXPECT_EQ(AmdGpu::Gfx10Format(13).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format32Float).data_format, DataFormat::Format32);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format32Float).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(30).data_format, DataFormat::Format10_11_11);
    EXPECT_EQ(AmdGpu::Gfx10Format(43).data_format, DataFormat::Format11_11_10);
    EXPECT_EQ(AmdGpu::Gfx10Format(43).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(44).data_format, DataFormat::Format10_10_10_2);
    EXPECT_EQ(AmdGpu::Gfx10Format(50).data_format, DataFormat::Format2_10_10_10);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format8_8_8_8Unorm).data_format, DataFormat::Format8_8_8_8);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format8_8_8_8Unorm).num_format, NumberFormat::Unorm);
    EXPECT_EQ(AmdGpu::Gfx10Format(61).num_format, NumberFormat::Sint);
    EXPECT_EQ(AmdGpu::Gfx10Format(64).data_format, DataFormat::Format32_32);
    EXPECT_EQ(AmdGpu::Gfx10Format(71).data_format, DataFormat::Format16_16_16_16);
    EXPECT_EQ(AmdGpu::Gfx10Format(71).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format32_32_32Float).data_format, DataFormat::Format32_32_32);
    EXPECT_EQ(AmdGpu::Gfx10Format(77).data_format, DataFormat::Format32_32_32_32);
    EXPECT_EQ(AmdGpu::Gfx10Format(77).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(78).data_format, DataFormat::FormatInvalid);
    EXPECT_EQ(AmdGpu::Gfx10Format(130).data_format, DataFormat::Format8_8_8_8);
    EXPECT_EQ(AmdGpu::Gfx10Format(130).num_format, NumberFormat::Srgb);
    EXPECT_EQ(AmdGpu::Gfx10Format(133).data_format, DataFormat::Format5_6_5);
    EXPECT_EQ(AmdGpu::Gfx10Format(169).data_format, DataFormat::FormatBc1);
    EXPECT_EQ(AmdGpu::Gfx10Format(170).num_format, NumberFormat::Srgb);
    EXPECT_EQ(AmdGpu::Gfx10Format(176).data_format, DataFormat::FormatBc4);
    EXPECT_EQ(AmdGpu::Gfx10Format(176).num_format, NumberFormat::Snorm);
    EXPECT_EQ(AmdGpu::Gfx10Format(182).data_format, DataFormat::FormatBc7);
    EXPECT_EQ(AmdGpu::Gfx10Format(182).num_format, NumberFormat::Srgb);
    EXPECT_EQ(AmdGpu::Gfx10Format(183).data_format, DataFormat::FormatInvalid);
}

TEST(Ps5Descriptors, BufferLayout) {
    // A V# as a game writes it: a 48-bit address, a stride of 12, 7 records, XYZ1, the
    // format 32_32_32_FLOAT and the index stride 3.
    const std::array<u32, 4> words = {0x89ABCDEF, 0x000C4567, 7,
                                      0x3AC | (Format32_32_32Float << 12) | (3u << 21)};
    AmdGpu::Buffer buffer;
    std::memcpy(&buffer, words.data(), sizeof(buffer));
    EXPECT_EQ(buffer.base_address, 0x456789ABCDEFULL);
    EXPECT_EQ(buffer.GetStride(), 12u);
    EXPECT_EQ(buffer.num_records, 7u);
    EXPECT_EQ(buffer.GetSize(), 84u);
    EXPECT_EQ(buffer.format, Format32_32_32Float);
    EXPECT_EQ(buffer.GetDataFmt(), DataFormat::Format32_32_32);
    EXPECT_EQ(buffer.GetNumberFmt(), NumberFormat::Float);
    EXPECT_EQ(buffer.index_stride, 3u);
    EXPECT_EQ(buffer.GetIndexStride(), 64u);
    EXPECT_EQ(buffer.GetElementSize(), 4u);
    const auto dst = buffer.DstSelect();
    EXPECT_EQ(dst.r, AmdGpu::CompSwizzle::Red);
    EXPECT_EQ(dst.g, AmdGpu::CompSwizzle::Green);
    EXPECT_EQ(dst.b, AmdGpu::CompSwizzle::Blue);
    EXPECT_EQ(dst.a, AmdGpu::CompSwizzle::One);
    EXPECT_TRUE(buffer.Valid());
    EXPECT_FALSE(buffer.swizzle_enable);
}

TEST(Ps5Descriptors, ImageLayout) {
    // A T# of a 1280x720 2D image with 11 levels, 8_8_8_8_UNORM and the RGBA swizzle,
    // tiled, at 0x12'3456'7800.
    std::array<u32, 8> words{};
    words[0] = 0x34567800 >> 8 | (0x12u << 24);
    words[1] = (Format8_8_8_8Unorm << 20) | (1279u & 3) << 30;
    words[2] = (1279u >> 2) | (719u << 14) | (1u << 31);
    words[3] = 0xFAC | (10u << 16) | (9u << 20) | (9u << 28);
    AmdGpu::Image image;
    std::memcpy(&image, words.data(), sizeof(image));
    EXPECT_EQ(image.Address(), 0x1234567800ULL);
    EXPECT_EQ(image.Width(), 1279u);
    EXPECT_EQ(image.Pitch(), 1280u);
    EXPECT_EQ(image.height, 719u);
    EXPECT_EQ(image.GetType(), AmdGpu::ImageType::Color2D);
    EXPECT_EQ(image.GetDataFmt(), DataFormat::Format8_8_8_8);
    EXPECT_EQ(image.GetNumberFmt(), NumberFormat::Unorm);
    EXPECT_EQ(image.NumLevels(), 11u);
    EXPECT_EQ(image.NumLayers(), 1u);
    EXPECT_TRUE(image.IsTiled());
    EXPECT_TRUE(image.Valid());
    const auto dst = image.DstSelect();
    EXPECT_EQ(dst.r, AmdGpu::CompSwizzle::Red);
    EXPECT_EQ(dst.a, AmdGpu::CompSwizzle::Alpha);

    // A 2D array's last layer is its depth field, and its first is base_array.
    words[3] = 0xFAC | (13u << 28);
    words[4] = 5u | (2u << 16);
    std::memcpy(&image, words.data(), sizeof(image));
    EXPECT_EQ(image.GetType(), AmdGpu::ImageType::Color2DArray);
    EXPECT_EQ(image.NumLayers(), 6u);
    EXPECT_EQ(image.base_array, 2u);
    EXPECT_EQ(image.NumViewLayers(true), 4u);
    EXPECT_FALSE(image.IsTiled());

    // A null T# is a linear 2D image.
    const auto null_color = AmdGpu::Image::Null(false);
    EXPECT_EQ(null_color.GetDataFmt(), DataFormat::Format8_8_8_8);
    EXPECT_FALSE(null_color.IsTiled());
    EXPECT_EQ(AmdGpu::Image::Null(true).GetDataFmt(), DataFormat::Format32);
    EXPECT_EQ(AmdGpu::Image::Null(true).GetNumberFmt(), NumberFormat::Float);
}

TEST(Ps5Descriptors, ShaderProgramUserData) {
    // The PS5's 32 user data: the count's top bit is RSRC2's bit 27.
    AmdGpu::ShaderProgram program{};
    program.settings.num_user_regs = 8;
    EXPECT_EQ(program.NumUserRegs(), 8u);
    std::array<u32, 4> words{};
    std::memcpy(words.data(), &program, sizeof(words));
    EXPECT_EQ(words[3], 8u << 1);
    words[3] |= 1u << 27;
    std::memcpy(&program, words.data(), sizeof(words));
    EXPECT_EQ(program.NumUserRegs(), 40u);
    words[2] = 1u << 29;
    std::memcpy(&program, words.data(), sizeof(words));
    EXPECT_EQ(program.settings.gs_vgpr_comp_cnt, 1u);
}

TEST(ShaderMap, AddFindReset) {
    AmdGpu::ShaderMapReset();
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
    AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 64, .hash = 0x1234, .attrib_table_ud = 6});
    AmdGpu::ShaderMapAdd(0x2000, {.code_size_bytes = 32, .hash = 0x5678});
    const auto found = AmdGpu::ShaderMapFind(0x1000);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->code_size_bytes, 64u);
    EXPECT_EQ(found->hash, 0x1234u);
    EXPECT_EQ(found->attrib_table_ud, 6);
    EXPECT_EQ(found->buffer_table_ud, -1);
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1004).has_value());
    AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 16, .hash = 0x9999});
    EXPECT_EQ(AmdGpu::ShaderMapFind(0x1000)->hash, 0x9999u);
    AmdGpu::ShaderMapReset();
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x2000).has_value());
}

} // namespace
