// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <SDL3/SDL_hints.h>

#include "common/div_ceil.h"
#include "sdl_window.h"
#include "video_core/amdgpu/tiling_ps5.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/tile_manager.h"

#include "vulkan_window.h"

using AmdGpu::SwizzleMode;
using AmdGpu::TileBlockFamily;
using AmdGpu::TileBlockLayout;
using VideoCore::ImageInfo;
using VideoCore::TileManager;

namespace {

constexpr u32 ElementSizes[] = {1, 2, 4, 8, 16};

constexpr TileBlockFamily Families[] = {
    TileBlockFamily::Standard256B,   TileBlockFamily::Standard4KB,
    TileBlockFamily::Standard4KB3D,  TileBlockFamily::Standard64KB,
    TileBlockFamily::Standard64KB3D, TileBlockFamily::Prt64KB,
    TileBlockFamily::Prt64KB3D,      TileBlockFamily::RenderTarget64KB,
    TileBlockFamily::Depth64KB,
};

// One image to tile: its mode, element and size.
struct Case {
    SwizzleMode mode;
    u32 bytes;
    u32 width;
    u32 height;
    u32 depth = 1;
    u32 levels = 1;
    u32 layers = 1;
    bool volume = false;
    bool block = false;

    std::string Name() const {
        return fmt::format("mode {:#x}, {} bytes{}, {}x{}x{}, {} levels, {} layers", u32(mode),
                           bytes, block ? " a block" : "", width, height, depth, levels, layers);
    }
};

ImageInfo MakeInfo(const Case& c) {
    ImageInfo info{};
    info.props.is_tiled = c.mode != SwizzleMode::Linear;
    info.props.is_volume = c.volume;
    info.props.is_block = c.block;
    info.swizzle_mode = c.mode;
    info.num_bits = c.bytes * 8;
    info.num_samples = 1;
    info.pixel_format = vk::Format::eR8G8B8A8Unorm;
    info.type = c.volume ? AmdGpu::ImageType::Color3D : AmdGpu::ImageType::Color2D;
    info.size = {c.width, c.height, c.depth};
    info.resources.levels = c.levels;
    info.resources.layers = c.layers;
    info.UpdateSize();
    return info;
}

// The tiled layout and its block, as the tile manager works them out.
struct Tiled {
    AmdGpu::SurfaceLayout layout{};
    TileBlockLayout block{};
};

Tiled TiledOf(const Case& c) {
    Tiled tiled;
    const u32 texel = c.block ? 4 : 1;
    EXPECT_TRUE(AmdGpu::GetSurfaceLayout(c.mode, {c.bytes, texel, texel}, c.width, c.height,
                                         c.depth, c.levels, c.volume ? 1 : c.layers, c.volume,
                                         tiled.layout));
    EXPECT_TRUE(
        AmdGpu::GetBlockLayout(AmdGpu::GetBlockFamily(c.mode, c.volume), c.bytes, tiled.block));
    return tiled;
}

// Where an element of a mip is in the tiled data, from the CPU's block offsets: z is a layer,
// or a volume's slice.
u64 TiledOffset(const Tiled& tiled, u32 mip, u32 x, u32 y, u32 z) {
    const auto& block = tiled.block;
    const auto& m = tiled.layout.mips[mip];
    const bool tail = mip >= tiled.layout.first_tail_level;
    const u32 sx = x + (tail ? m.tail_x : 0);
    const u32 sy = y + (tail ? m.tail_y : 0);
    const u32 block_z = z / block.block_depth;
    u32 offset = 0;
    u32 rotation = 0;
    EXPECT_TRUE(AmdGpu::GetBlockOffset(block, sx % block.block_width, sy % block.block_height,
                                       z % block.block_depth, offset));
    EXPECT_TRUE(AmdGpu::GetBlockXor(block, sx / block.block_width, sy / block.block_height, block_z,
                                    rotation));
    const u32 blocks_per_row = Common::DivCeil(m.pitch, block.block_width);
    const u64 index = u64{sy / block.block_height} * blocks_per_row + sx / block.block_width;
    return u64{block_z} * tiled.layout.slice_size + m.offset + index * block.block_size +
           (offset ^ rotation);
}

// Every element of every mip: its place in the packed linear data and in the tiled data.
template <typename Func>
void ForEachElement(const ImageInfo& info, const Tiled& tiled, Func&& func) {
    const auto linear = TileManager::GetLinearLayout(info);
    const u32 bytes = info.num_bits / 8;
    for (u32 mip = 0; mip < info.resources.levels; mip++) {
        const auto& m = linear.mips[mip];
        for (u32 z = 0; z < m.depth; z++) {
            for (u32 y = 0; y < m.height; y++) {
                for (u32 x = 0; x < m.width; x++) {
                    const u64 linear_offset =
                        m.offset + ((u64{z} * m.height + y) * m.width + x) * bytes;
                    func(linear_offset, TiledOffset(tiled, mip, x, y, z));
                }
            }
        }
    }
}

// The tile manager on a Vulkan device with the validation layer, lavapipe, say. The tests
// are skipped without one.
class TileManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        // The device is made with SDL's video, as the emulator's is.
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        if (!CanMakeVulkanWindows()) {
            GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
        }
        window = Frontend::WindowSDL::Create(64, 64, "shadPS5 tiling test");
        ASSERT_NE(window, nullptr);
        instance = Vulkan::Instance::Create(-1, true);
        if (instance == nullptr) {
            GTEST_SKIP() << "no Vulkan device";
        }
        errors = Vulkan::ValidationErrorCount();
        scheduler = std::make_unique<Vulkan::Scheduler>(*instance);
        runtime = std::make_unique<Vulkan::Runtime>(*instance, *scheduler);
        stream = std::make_unique<VideoCore::StreamBuffer>(*instance, *scheduler,
                                                           VideoCore::MemoryType::Stream, 1_MB);
        tile_manager = std::make_unique<TileManager>(*instance, *scheduler, *runtime, *stream);
    }

    void TearDown() override {
        if (scheduler) {
            scheduler->Finish();
        }
        tile_manager.reset();
        stream.reset();
        runtime.reset();
        scheduler.reset();
        instance.reset();
        window.reset();
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    }

    std::unique_ptr<VideoCore::Buffer> HostBuffer(u64 size, u8 fill) {
        auto buffer = std::make_unique<VideoCore::Buffer>(*instance, 0, size,
                                                          VideoCore::MemoryType::HostCached);
        EXPECT_EQ(buffer->mapped_data.size(), size);
        std::fill(buffer->mapped_data.begin(), buffer->mapped_data.end(), fill);
        buffer->Flush(0, size);
        return buffer;
    }

    void Finish(VideoCore::Buffer& buffer) {
        scheduler->Finish();
        buffer.Invalidate(0, buffer.size_bytes);
    }

    // Detiles random data, checks every element against the CPU's offsets, then tiles it
    // back and checks it lands where it came from, and nowhere else. At offsets the
    // devices' alignment doesn't meet, as the guest's images are.
    void RoundTrip(const Case& c) {
        SCOPED_TRACE(c.Name());
        const ImageInfo info = MakeInfo(c);
        ASSERT_TRUE(TileManager::CanTile(info));
        const Tiled tiled = TiledOf(c);
        const u64 linear_size = TileManager::GetLinearLayout(info).size;
        constexpr u64 TiledOffsetInBuffer = 0x104;
        constexpr u64 LinearOffsetInBuffer = 0x44;

        auto source = HostBuffer(TiledOffsetInBuffer + info.guest_size, 0);
        std::mt19937 random{static_cast<u32>(info.guest_size + c.bytes)};
        std::generate(source->mapped_data.begin(), source->mapped_data.end(),
                      [&] { return static_cast<u8>(random()); });
        source->Flush(0, source->size_bytes);
        auto linear = HostBuffer(LinearOffsetInBuffer + linear_size, 0xCD);
        auto back = HostBuffer(TiledOffsetInBuffer + info.guest_size, 0);

        tile_manager->DetileBuffer(info, source.get(), TiledOffsetInBuffer, linear.get(),
                                   LinearOffsetInBuffer);
        Finish(*linear);
        u64 mismatches = 0;
        const u32 bytes = c.bytes;
        std::vector<bool> covered(info.guest_size);
        ForEachElement(info, tiled, [&](u64 linear_offset, u64 tiled_offset) {
            ASSERT_LE(tiled_offset + bytes, info.guest_size);
            for (u32 i = 0; i < bytes; i++) {
                ASSERT_FALSE(covered[tiled_offset + i]) << "two elements at " << tiled_offset;
                covered[tiled_offset + i] = true;
                mismatches += linear->mapped_data[LinearOffsetInBuffer + linear_offset + i] !=
                              source->mapped_data[TiledOffsetInBuffer + tiled_offset + i];
            }
        });
        EXPECT_EQ(mismatches, 0u) << "detiled";

        tile_manager->TileBuffer(info, linear.get(), LinearOffsetInBuffer, back.get(),
                                 TiledOffsetInBuffer);
        Finish(*back);
        u64 wrong = 0;
        u64 stray = 0;
        for (u64 i = 0; i < info.guest_size; i++) {
            const u8 value = back->mapped_data[TiledOffsetInBuffer + i];
            if (covered[i]) {
                wrong += value != source->mapped_data[TiledOffsetInBuffer + i];
            } else {
                stray += value != 0;
            }
        }
        EXPECT_EQ(wrong, 0u) << "tiled back";
        EXPECT_EQ(stray, 0u) << "written outside the elements";
        EXPECT_TRUE(std::all_of(back->mapped_data.begin(),
                                back->mapped_data.begin() + TiledOffsetInBuffer,
                                [](u8 value) { return value == 0; }))
            << "written before the image";
        EXPECT_EQ(Vulkan::ValidationErrorCount(), errors);
    }

    u64 errors{};
    std::unique_ptr<Frontend::WindowSDL> window;
    std::unique_ptr<Vulkan::Instance> instance;
    std::unique_ptr<Vulkan::Scheduler> scheduler;
    std::unique_ptr<Vulkan::Runtime> runtime;
    std::unique_ptr<VideoCore::StreamBuffer> stream;
    std::unique_ptr<TileManager> tile_manager;
};

// The demo's display buffers, as its own code tiles them: 128-row bands of 512x128 tiles,
// four 64 KB render target blocks each. An element's index inside a tile.
u32 DemoTileOffset(u32 x, u32 y) {
    const auto bit = [](u32 v, u32 n) { return (v >> n) & 1u; };
    return bit(x, 0) | bit(x, 1) << 1 | bit(y, 0) << 2 | bit(y, 1) << 3 | bit(y, 2) << 4 |
           bit(x, 2) << 5 | (bit(x, 3) ^ bit(y, 3)) << 6 | (bit(x, 4) ^ bit(y, 4)) << 7 |
           (bit(x, 6) ^ bit(y, 5)) << 8 | (bit(x, 5) ^ bit(y, 6)) << 9 | bit(y, 3) << 10 |
           bit(x, 4) << 11 | bit(y, 6) << 12 | bit(x, 6) << 13 | bit(x, 7) << 14 | bit(x, 8) << 15;
}

// An element's index in the demo's 1920x1080 display buffer.
u32 DemoOffset(u32 x, u32 y) {
    return (y / 128) * (128 * 1920) + (x / 512) * (512 * 128) + DemoTileOffset(x % 512, y % 128);
}

u32 Pixel(u32 x, u32 y) {
    return x | (y << 16);
}

} // namespace

// Each block family's offsets put every element of a block in a place of its own, on its
// element's alignment, inside the block.
TEST(Ps5Tiling, BlockOffsetsArePermutations) {
    for (const auto family : Families) {
        for (const u32 bytes : ElementSizes) {
            TileBlockLayout block{};
            if (!AmdGpu::GetBlockLayout(family, bytes, block)) {
                EXPECT_EQ(family, TileBlockFamily::Depth64KB) << "only depth stops at 8 bytes";
                continue;
            }
            SCOPED_TRACE(testing::Message()
                         << "family " << u32(family) << ", " << bytes << " bytes");
            ASSERT_EQ(u64{block.block_width} * block.block_height * block.block_depth * bytes,
                      block.block_size);
            std::vector<bool> used(block.block_size / bytes);
            for (u32 z = 0; z < block.block_depth; z++) {
                for (u32 y = 0; y < block.block_height; y++) {
                    for (u32 x = 0; x < block.block_width; x++) {
                        u32 offset = 0;
                        ASSERT_TRUE(AmdGpu::GetBlockOffset(block, x, y, z, offset));
                        ASSERT_EQ(offset % bytes, 0u);
                        ASSERT_FALSE(used[offset / bytes]) << x << ", " << y << ", " << z;
                        used[offset / bytes] = true;
                    }
                }
            }
            u32 offset = 0;
            EXPECT_FALSE(AmdGpu::GetBlockOffset(block, block.block_width, 0, 0, offset))
                << "outside";
        }
    }
}

// Addresses inside a block whose places are known.
TEST(Ps5Tiling, KnownAddresses) {
    TileBlockLayout standard{}, prt{}, standard_3d{}, prt_3d{}, color{}, depth{}, depth8{};
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::Standard64KB, 4, standard));
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::Prt64KB, 4, prt));
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::Standard64KB3D, 4, standard_3d));
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::Prt64KB3D, 4, prt_3d));
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::RenderTarget64KB, 4, color));
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::Depth64KB, 4, depth));
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::Depth64KB, 1, depth8));
    const auto offset = [](const TileBlockLayout& block, u32 x, u32 y, u32 z) {
        u32 result = 0;
        EXPECT_TRUE(AmdGpu::GetBlockOffset(block, x, y, z, result));
        return result;
    };
    const auto rotation = [](const TileBlockLayout& block, u32 x, u32 y, u32 z) {
        u32 result = 0;
        EXPECT_TRUE(AmdGpu::GetBlockXor(block, x, y, z, result));
        return result;
    };
    EXPECT_EQ(offset(standard, 64, 0, 0), 0x8000u);
    EXPECT_EQ(offset(prt, 64, 0, 0), 0x8100u);
    EXPECT_EQ(offset(standard_3d, 16, 0, 0), 0x8000u);
    EXPECT_EQ(offset(prt_3d, 16, 0, 0), 0x8400u);
    EXPECT_EQ(standard_3d.block_width, 32u);
    EXPECT_EQ(standard_3d.block_height, 32u);
    EXPECT_EQ(standard_3d.block_depth, 16u);
    EXPECT_EQ(rotation(color, 0, 0, 1), 0x800u);
    EXPECT_EQ(rotation(depth, 0, 0, 15), 0xf00u);
    EXPECT_EQ(offset(depth8, 3, 5, 0), 0x27u);
    EXPECT_EQ(rotation(standard, 3, 2, 1), 0u) << "only render and depth targets rotate";
}

// The packed linear layout: a mip's layers one after the other, mips 16-byte aligned, in
// elements for a block format.
TEST(Ps5Tiling, PackedLinearLayout) {
    const ImageInfo info = MakeInfo({SwizzleMode::Standard64KB, 8, 100, 30, 1, 3, 2, false, true});
    const auto layout = TileManager::GetLinearLayout(info);
    EXPECT_EQ(layout.mips[0].offset, 0u);
    EXPECT_EQ(layout.mips[0].width, 25u);
    EXPECT_EQ(layout.mips[0].height, 8u);
    EXPECT_EQ(layout.mips[0].depth, 2u);
    EXPECT_EQ(layout.mips[1].offset, 25u * 8 * 2 * 8);
    EXPECT_EQ(layout.mips[1].width, 13u);
    EXPECT_EQ(layout.mips[2].offset % 16, 0u);
    EXPECT_EQ(layout.size % 16, 0u);
    // A mip of odd bytes is padded, so the next starts on 16 bytes.
    const auto odd =
        TileManager::GetLinearLayout(MakeInfo({SwizzleMode::Standard4KB, 1, 3, 3, 1, 2}));
    EXPECT_EQ(odd.mips[1].offset, 16u);
    std::vector<vk::BufferImageCopy> copies;
    TileManager::LinearCopies(info, vk::ImageAspectFlagBits::eColor, copies);
    ASSERT_EQ(copies.size(), 3u);
    EXPECT_EQ(copies[1].bufferOffset, layout.mips[1].offset);
    EXPECT_EQ(copies[1].bufferRowLength, 52u) << "texels";
    EXPECT_EQ(copies[1].imageSubresource.layerCount, 2u);
    EXPECT_EQ(copies[1].imageExtent.width, 50u);
    EXPECT_EQ(copies[1].imageExtent.depth, 1u);
}

// What the tile manager takes: one sample, an element of a power of two bytes, a family with a
// shader, and a layout as big as the guest's.
TEST(Ps5Tiling, WhatCanBeTiled) {
    EXPECT_TRUE(TileManager::CanTile(MakeInfo({SwizzleMode::RenderTarget, 4, 64, 64})));
    EXPECT_FALSE(TileManager::CanTile(MakeInfo({SwizzleMode::Linear, 4, 64, 64}))) << "linear";
    ImageInfo msaa = MakeInfo({SwizzleMode::RenderTarget, 4, 64, 64});
    msaa.num_samples = 4;
    EXPECT_FALSE(TileManager::CanTile(msaa));
    ImageInfo rgb = MakeInfo({SwizzleMode::Standard64KB, 4, 64, 64});
    rgb.num_bits = 96;
    EXPECT_FALSE(TileManager::CanTile(rgb));
    ImageInfo short_guest = MakeInfo({SwizzleMode::Standard64KB, 4, 64, 64});
    short_guest.guest_size -= 256;
    EXPECT_FALSE(TileManager::CanTile(short_guest));
}

// Every family and element size, through the GPU and back.
TEST_F(TileManagerTest, ThinFamilies) {
    for (const u32 bytes : ElementSizes) {
        RoundTrip({SwizzleMode::Standard256B, bytes, 40, 24, 1, 3, 2});
        RoundTrip({SwizzleMode::Standard4KB, bytes, 100, 70, 1, 7, 2});
        RoundTrip({SwizzleMode::Standard64KB, bytes, 300, 150, 1, 4});
        RoundTrip({SwizzleMode::Prt, bytes, 300, 150, 1, 4});
        RoundTrip({SwizzleMode::RenderTarget, bytes, 200, 90, 1, 5, 3});
        if (bytes <= 8) {
            RoundTrip({SwizzleMode::Depth, bytes, 200, 90, 1, 2, 2});
        }
    }
}

// More texels than one row of 65535 groups of 64 holds: the dispatch takes a second row.
TEST_F(TileManagerTest, ImagesPastOneRowOfGroups) {
    RoundTrip({SwizzleMode::RenderTarget, 1, 4096, 1040});
}

TEST_F(TileManagerTest, VolumeFamilies) {
    for (const u32 bytes : ElementSizes) {
        RoundTrip({SwizzleMode::Standard4KB, bytes, 20, 20, 20, 3, 1, true});
        RoundTrip({SwizzleMode::Standard64KB, bytes, 40, 40, 40, 2, 1, true});
        RoundTrip({SwizzleMode::Prt, bytes, 40, 40, 40, 2, 1, true});
    }
}

// Mip tails, where the small mips share a block, and block formats, whose elements are 4x4
// texels.
TEST_F(TileManagerTest, TailsAndBlockFormats) {
    const Case tails{SwizzleMode::Standard64KB, 4, 512, 512, 1, 10};
    ASSERT_LT(TiledOf(tails).layout.first_tail_level, tails.levels) << "has a tail";
    RoundTrip(tails);
    const Case render_tail{SwizzleMode::RenderTarget, 4, 256, 256, 1, 9, 2};
    ASSERT_LT(TiledOf(render_tail).layout.first_tail_level, render_tail.levels) << "has a tail";
    RoundTrip(render_tail);
    RoundTrip({SwizzleMode::Standard64KB, 8, 256, 128, 1, 6, 1, false, true});
    RoundTrip({SwizzleMode::Standard4KB, 16, 100, 60, 1, 5, 2, false, true});
}

// A render target block's elements, 4 bytes each, are where the demo puts them.
TEST(Ps5Tiling, RenderTargetBlocksAsTheDemoLaysThem) {
    TileBlockLayout block{};
    ASSERT_TRUE(AmdGpu::GetBlockLayout(TileBlockFamily::RenderTarget64KB, 4, block));
    ASSERT_EQ(block.block_width, 128u);
    ASSERT_EQ(block.block_height, 128u);
    u32 wrong = 0;
    for (u32 y = 0; y < 128; y++) {
        for (u32 x = 0; x < 128; x++) {
            u32 offset = 0;
            ASSERT_TRUE(AmdGpu::GetBlockOffset(block, x, y, 0, offset));
            wrong += offset != DemoTileOffset(x, y) * 4 ? 1 : 0;
        }
    }
    EXPECT_EQ(wrong, 0u);
}

// The demo's tiled 1080p display buffer, as the presenter gets it: detiled on the GPU, every
// pixel in its place.
TEST_F(TileManagerTest, DetilesTheDemosDisplayBuffer) {
    const ImageInfo info = MakeInfo({SwizzleMode::RenderTarget, 4, 1920, 1080});
    ASSERT_TRUE(TileManager::CanTile(info));
    ASSERT_EQ(info.guest_size, 15u * 9 * 64_KB) << "15 blocks a row, 9 rows of them";
    auto tiled = HostBuffer(info.guest_size, 0);
    auto* elements = reinterpret_cast<u32*>(tiled->mapped_data.data());
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            elements[DemoOffset(x, y)] = Pixel(x, y);
        }
    }
    tiled->Flush(0, tiled->size_bytes);
    const u64 linear_size = TileManager::GetLinearLayout(info).size;
    ASSERT_EQ(linear_size, 1920u * 1080 * 4);
    auto linear = HostBuffer(linear_size, 0xCD);
    tile_manager->DetileBuffer(info, tiled.get(), 0, linear.get(), 0);
    Finish(*linear);
    const auto* pixels = reinterpret_cast<const u32*>(linear->mapped_data.data());
    u32 wrong = 0;
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            wrong += pixels[y * 1920 + x] != Pixel(x, y) ? 1 : 0;
        }
    }
    EXPECT_EQ(wrong, 0u);
    EXPECT_EQ(Vulkan::ValidationErrorCount(), errors);
}
