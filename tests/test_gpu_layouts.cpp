// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <utility>
#include <vector>

#include "video_core/amdgpu/regs.h"
#include "video_core/amdgpu/tiling_ps5.h"
#include "video_core/buffer_cache/range_set.h"

using namespace AmdGpu;

namespace {

constexpr u32 Cx(u32 offset) {
    return Regs::ContextRegWordOffset + offset;
}

std::vector<std::pair<VAddr, VAddr>> Ranges(const VideoCore::RangeSet& set) {
    std::vector<std::pair<VAddr, VAddr>> ranges;
    set.ForEach([&](VAddr start, VAddr end) { ranges.emplace_back(start, end); });
    return ranges;
}

using RangeList = std::vector<std::pair<VAddr, VAddr>>;

} // namespace

// The game's 4K display buffers, as it allocates them: 64KB_R_X, 0x1FE0000 bytes apart.
TEST(Ps5Tiling, RenderTargets) {
    EXPECT_EQ(GetRenderTargetPitch(3840, 4), 3840u);
    EXPECT_EQ(GetRenderTargetSize(3840, 2160, 4), 0x1FE0000u);
    // One 64 KB block of 128x128 at 4 bytes, of 128x64 at 8.
    EXPECT_EQ(GetRenderTargetSize(64, 64, 4), 64_KB);
    EXPECT_EQ(GetRenderTargetSize(129, 1, 4), 128_KB);
    EXPECT_EQ(GetRenderTargetPitch(1, 8), 128u);
    EXPECT_EQ(GetRenderTargetSize(1, 65, 8), 128_KB);
}

TEST(Ps5Tiling, RenderTargetLayout) {
    SurfaceLayout layout{};
    ASSERT_TRUE(GetSurfaceLayout(SwizzleMode::RenderTarget, {.bytes = 4}, 3840, 2160, 1, 1, 1,
                                 false, layout));
    EXPECT_EQ(layout.total_size, 0x1FE0000u);
    EXPECT_EQ(layout.mips[0].pitch, 3840u);
    EXPECT_EQ(layout.mips[0].height, 2176u);
    EXPECT_EQ(layout.align, 64_KB);
}

// Linear rows are 256 bytes apart at least, and every layer has its mips.
TEST(Ps5Tiling, LinearLayout) {
    SurfaceLayout layout{};
    ASSERT_TRUE(GetSurfaceLayout(SwizzleMode::Linear, {.bytes = 4}, 8, 8, 1, 1, 1, false, layout));
    EXPECT_EQ(layout.mips[0].pitch, 64u);
    EXPECT_EQ(layout.mips[0].size, 64u * 8 * 4);
    EXPECT_EQ(layout.total_size, layout.mips[0].size);
    SurfaceLayout wide{};
    ASSERT_TRUE(GetSurfaceLayout(SwizzleMode::Linear, {.bytes = 4}, 100, 2, 1, 1, 1, false, wide));
    EXPECT_EQ(wide.mips[0].pitch, 128u);
    SurfaceLayout layers{};
    ASSERT_TRUE(
        GetSurfaceLayout(SwizzleMode::Linear, {.bytes = 4}, 64, 64, 1, 1, 3, false, layers));
    EXPECT_EQ(layers.total_size, 3 * layers.slice_size);
    EXPECT_EQ(layers.slice_size, 64u * 64 * 4);
}

TEST(Ps5Tiling, DepthAndHtile) {
    EXPECT_EQ(GetDepthPlaneSize(64, 64, 4), 64_KB);
    EXPECT_GT(GetDepthPlaneSize(3840, 2160, 4), 3840ull * 2160 * 4);
    EXPECT_GT(GetHtileSize(3840, 2160), 0u);
    EXPECT_EQ(GetHtileSize(3840, 2160) % 4, 0u);
}

TEST(Ps5Tiling, BadModes) {
    SurfaceLayout layout{};
    EXPECT_FALSE(GetSurfaceLayout(SwizzleMode(0x1F), {.bytes = 4}, 8, 8, 1, 1, 1, false, layout));
    EXPECT_FALSE(
        GetSurfaceLayout(SwizzleMode::RenderTarget, {.bytes = 3}, 8, 8, 1, 1, 1, false, layout));
}

TEST(RangeSet, AddMergesTouchingRanges) {
    VideoCore::RangeSet set;
    set.Add(0x1000, 0x1000);
    set.Add(0x3000, 0x1000);
    EXPECT_EQ(Ranges(set), (RangeList{{0x1000, 0x2000}, {0x3000, 0x4000}}));
    set.Add(0x2000, 0x1000);
    EXPECT_EQ(Ranges(set), (RangeList{{0x1000, 0x4000}})) << "touching ranges are one";
    set.Add(0x800, 0x5000);
    EXPECT_EQ(Ranges(set), (RangeList{{0x800, 0x5800}}));
    set.Add(0x9000, 0);
    EXPECT_EQ(Ranges(set), (RangeList{{0x800, 0x5800}})) << "nothing to add";
}

TEST(RangeSet, SubtractSplitsRanges) {
    VideoCore::RangeSet set;
    set.Add(0x1000, 0x4000);
    set.Subtract(0x2000, 0x1000);
    EXPECT_EQ(Ranges(set), (RangeList{{0x1000, 0x2000}, {0x3000, 0x5000}}));
    set.Subtract(0x0, 0x1800);
    EXPECT_EQ(Ranges(set), (RangeList{{0x1800, 0x2000}, {0x3000, 0x5000}}));
    set.Subtract(0x1900, 0x3000);
    EXPECT_EQ(Ranges(set), (RangeList{{0x1800, 0x1900}, {0x4900, 0x5000}}));
    set.Clear();
    EXPECT_TRUE(Ranges(set).empty());
}

TEST(RangeSet, Queries) {
    VideoCore::RangeSet set;
    set.Add(0x1000, 0x1000);
    set.Add(0x4000, 0x1000);
    EXPECT_TRUE(set.Contains(0x1000, 0x1000));
    EXPECT_TRUE(set.Contains(0x1800, 0x100));
    EXPECT_FALSE(set.Contains(0x1800, 0x1000)) << "past its end";
    EXPECT_FALSE(set.Contains(0x800, 0x1000)) << "before its start";
    EXPECT_FALSE(set.Contains(0x3000, 0x100));
    EXPECT_TRUE(set.Intersects(0x1F00, 0x200));
    EXPECT_TRUE(set.Intersects(0x3000, 0x1001));
    EXPECT_FALSE(set.Intersects(0x2000, 0x2000)) << "between them";
    EXPECT_FALSE(set.Intersects(0x1000, 0));

    RangeList in;
    set.ForEachInRange(0x1800, 0x3000,
                       [&](VAddr start, VAddr end) { in.emplace_back(start, end); });
    EXPECT_EQ(in, (RangeList{{0x1800, 0x2000}, {0x4000, 0x4800}}));
    RangeList gaps;
    set.ForEachNotInRange(0x800, 0x5000,
                          [&](VAddr start, u64 size) { gaps.emplace_back(start, start + size); });
    EXPECT_EQ(gaps, (RangeList{{0x800, 0x1000}, {0x2000, 0x4000}, {0x5000, 0x5800}}));
}

// A color target's registers, its block's and the arrays' after the blocks.
TEST(Ps5Registers, ColorBuffers) {
    Regs regs{};
    regs.reg_array[Cx(0x318 + 15 * 2)] = 0x01234567;                      // CB_COLOR2_BASE
    regs.reg_array[Cx(0x318 + 15 * 2 + 4)] = 0x2 | (1u << 8) | (6u << 2); // CB_COLOR2_INFO
    regs.reg_array[Cx(0x318 + 15 * 2 + 5)] = 2u << 12;     // CB_COLOR2_ATTRIB: 4 samples
    regs.reg_array[Cx(0x390 + 2)] = 0x89;                  // CB_COLOR2_BASE_EXT
    regs.reg_array[Cx(0x3B0 + 2)] = (1919u << 14) | 1079u; // CB_COLOR2_ATTRIB2: width, height
    regs.reg_array[Cx(0x3B8 + 2)] = 27u << 14;             // CB_COLOR2_ATTRIB3
    const auto buffer = regs.GetColorBuffer(2);
    EXPECT_EQ(buffer.Address(), 0x89'0123456700ull);
    EXPECT_EQ(buffer.Width(), 1920u);
    EXPECT_EQ(buffer.Height(), 1080u);
    EXPECT_EQ(buffer.SwizzleMode(), 27u);
    EXPECT_TRUE(buffer.IsTiled());
    EXPECT_EQ(buffer.info.format, 6u);
    EXPECT_EQ(buffer.info.number_type, 1u);
    EXPECT_EQ(buffer.attrib.num_samples_log2, 2u);
    EXPECT_TRUE(buffer);
    EXPECT_FALSE(regs.GetColorBuffer(1)) << "no address";
}

TEST(Ps5Registers, DepthBuffer) {
    Regs regs{};
    regs.reg_array[Cx(0x007)] = (719u << 16) | 1279u; // DB_DEPTH_SIZE_XY
    regs.reg_array[Cx(0x010)] = 3 | (24u << 4);       // DB_Z_INFO: 32 float, 64KB_Z_X
    regs.reg_array[Cx(0x011)] = 1;                    // DB_STENCIL_INFO: 8
    regs.reg_array[Cx(0x012)] = 0x100;                // DB_Z_READ_BASE
    regs.reg_array[Cx(0x013)] = 0x200;                // DB_STENCIL_READ_BASE
    regs.reg_array[Cx(0x014)] = 0x300;                // DB_Z_WRITE_BASE
    regs.reg_array[Cx(0x015)] = 0x400;                // DB_STENCIL_WRITE_BASE
    regs.reg_array[Cx(0x01A)] = 0x12;                 // DB_Z_READ_BASE_HI
    regs.reg_array[Cx(0x01C)] = 0x34;                 // DB_Z_WRITE_BASE_HI
    const auto depth = regs.GetDepthBuffer();
    EXPECT_EQ(depth.Width(), 1280u);
    EXPECT_EQ(depth.Height(), 720u);
    EXPECT_EQ(depth.DepthAddress(), 0x12'0000010000ull);
    EXPECT_EQ(depth.StencilAddress(), 0x20000u);
    EXPECT_EQ(depth.DepthWriteAddress(), 0x34'0000030000ull);
    EXPECT_EQ(depth.StencilWriteAddress(), 0x40000u);
    EXPECT_EQ(depth.NumBits(), 32u);
    EXPECT_EQ(depth.SwizzleMode(), 24u);
    EXPECT_TRUE(depth.DepthValid());
    EXPECT_TRUE(depth.StencilValid());
}

// The draw state's registers, at the PS5's offsets.
TEST(Ps5Registers, DrawState) {
    Regs regs{};
    regs.reg_array[Regs::UconfigRegWordOffset + 0x242] = 4;
    regs.reg_array[Regs::UconfigRegWordOffset + 0x24C] = 36;
    regs.reg_array[Regs::UconfigRegWordOffset + 0x24D] = 2;
    regs.reg_array[Cx(0x1F9)] = 0x56;   // INDEX_BASE's high bits
    regs.reg_array[Cx(0x1FA)] = 0x1234; // and its low
    EXPECT_EQ(regs.primitive_type, PrimitiveType::TriangleList);
    EXPECT_EQ(regs.num_indices, 36u);
    EXPECT_EQ(regs.num_instances.NumInstances(), 2u);
    EXPECT_EQ(regs.index_base_address.Address(), 0x56'00001234ull);
}

TEST(Ps5Registers, Defaults) {
    Regs regs{};
    regs.SetDefaults();
    EXPECT_EQ(regs.color_control.mode, ColorControl::OperationMode::Normal);
    EXPECT_EQ(regs.depth_bounds_max, 1.0f);
    EXPECT_EQ(regs.viewports[0].xscale, 1.0f);
    EXPECT_EQ(regs.viewports[15].zscale, 1.0f);
    EXPECT_EQ(regs.viewport_depths[15].zmax, 1.0f);
    EXPECT_EQ(regs.screen_scissor.bottom_right_x, 0x4000);
    EXPECT_EQ(regs.window_scissor.bottom_right_y, 0x4000);
    EXPECT_EQ(regs.reg_array[Cx(0x1E7)], 0x20010001u) << "the last target's blend";
    EXPECT_EQ(regs.reg_array[Cx(0x282)], 8u);
    EXPECT_EQ(regs.reg_array[Cx(0x292)], 2u);
    EXPECT_EQ(regs.reg_array[Cx(0x2FD)], 0x3F800000u);
    EXPECT_EQ(regs.reg_array[Cx(0x30F)], 0xFFFFFFFFu);
    EXPECT_EQ(regs.reg_array[Cx(0x0B3)], 0x40004000u) << "the last viewport scissor's bottom right";
    EXPECT_EQ(regs.reg_array[Cx(0x0B4)], 0u) << "the first viewport's minimum depth";
    EXPECT_EQ(regs.reg_array[Regs::UconfigRegWordOffset + 0x242], 0u) << "not a context register";
}
