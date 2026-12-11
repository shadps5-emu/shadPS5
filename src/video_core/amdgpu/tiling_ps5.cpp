// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The PS5's (gfx10) block and mip tail tables and surface layouts: the
//               tiled textures', the linear ones', and the render and depth targets' sizes.
//   2026-12-11  The offsets inside a block and the XOR between blocks, for the tests' reference,
//               and the block family of a swizzle mode for the tile manager.

#include <algorithm>
#include <bit>
#include <iterator>

#include "common/alignment.h"
#include "video_core/amdgpu/tiling_ps5.h"

namespace AmdGpu {

static u32 ShiftCeil(u32 value, u32 shift) {
    return static_cast<u32>((static_cast<u64>(value) + (1ULL << shift) - 1ULL) >> shift);
}

static u32 CalcLinearBlockWidth(u32 bytes_per_element) {
    return 256u / bytes_per_element;
}

struct Log2BlockDimensions {
    u8 width;
    u8 height;
    u8 depth;
};

// Indexed by log2(bytes per element).
static constexpr Log2BlockDimensions LOG2_BLOCK_THIN_256B[] = {
    {4, 4, 0}, {4, 3, 0}, {3, 3, 0}, {3, 2, 0}, {2, 2, 0}};
static constexpr Log2BlockDimensions LOG2_BLOCK_THIN_4KB[] = {
    {6, 6, 0}, {6, 5, 0}, {5, 5, 0}, {5, 4, 0}, {4, 4, 0}};
static constexpr Log2BlockDimensions LOG2_BLOCK_THIN_64KB[] = {
    {8, 8, 0}, {8, 7, 0}, {7, 7, 0}, {7, 6, 0}, {6, 6, 0}};
static constexpr Log2BlockDimensions LOG2_BLOCK_THICK_4KB[] = {
    {4, 4, 4}, {3, 4, 4}, {3, 4, 3}, {3, 3, 3}, {2, 3, 3}};
static constexpr Log2BlockDimensions LOG2_BLOCK_THICK_64KB[] = {
    {6, 5, 5}, {5, 5, 5}, {5, 5, 4}, {5, 4, 4}, {4, 4, 4}};

struct BlockFamilyInfo {
    u32 block_size;
    const Log2BlockDimensions* dimensions;
    u32 max_bytes_per_element;
};

static constexpr BlockFamilyInfo BLOCK_FAMILIES[] = {
    {256, LOG2_BLOCK_THIN_256B, 16},    {4096, LOG2_BLOCK_THIN_4KB, 16},
    {4096, LOG2_BLOCK_THICK_4KB, 16},   {65536, LOG2_BLOCK_THIN_64KB, 16},
    {65536, LOG2_BLOCK_THICK_64KB, 16}, {65536, LOG2_BLOCK_THIN_64KB, 16},
    {65536, LOG2_BLOCK_THICK_64KB, 16}, {65536, LOG2_BLOCK_THIN_64KB, 16},
    {65536, LOG2_BLOCK_THIN_64KB, 8},
};
static_assert(std::size(BLOCK_FAMILIES) == static_cast<size_t>(TileBlockFamily::Count));

static constexpr Log2BlockDimensions LOG2_BLOCK_MSAA[4][5] = {
    {{8, 8, 0}, {8, 7, 0}, {7, 7, 0}, {7, 6, 0}, {6, 6, 0}},
    {{7, 8, 0}, {7, 7, 0}, {6, 7, 0}, {6, 6, 0}, {5, 6, 0}},
    {{7, 7, 0}, {7, 6, 0}, {6, 6, 0}, {6, 5, 0}, {5, 5, 0}},
    {{6, 7, 0}, {6, 6, 0}, {5, 6, 0}, {5, 5, 0}, {4, 5, 0}},
};

static void SetBlockDimensions(const Log2BlockDimensions& dimensions, u32* block_width,
                               u32* block_height, u32* block_depth = nullptr) {
    *block_width = 1u << dimensions.width;
    *block_height = 1u << dimensions.height;
    if (block_depth != nullptr) {
        *block_depth = 1u << dimensions.depth;
    }
}

static bool Gen5Msaa64KBBlockSizeFromElementBytes(u32 bytes_per_element, u32 num_fragments_log2,
                                                  u32* block_width, u32* block_height) {
    if (num_fragments_log2 > 3 || !std::has_single_bit(bytes_per_element) ||
        bytes_per_element > 16) {
        return false;
    }
    const auto bytes_log2 = std::countr_zero(bytes_per_element);
    SetBlockDimensions(LOG2_BLOCK_MSAA[num_fragments_log2][bytes_log2], block_width, block_height);
    return true;
}

struct Gen5MipTailLocation {
    u32 x;
    u32 y;
};

static constexpr Gen5MipTailLocation GEN5_MIP_TAIL_LOCATIONS_THIN_4KB[5][8] = {
    {{32, 0}, {16, 32}, {0, 48}, {0, 32}, {16, 16}, {16, 0}, {0, 16}, {0, 0}},
    {{32, 0}, {16, 16}, {0, 24}, {0, 16}, {16, 8}, {16, 0}, {0, 8}, {0, 0}},
    {{16, 0}, {8, 16}, {0, 24}, {0, 16}, {8, 8}, {8, 0}, {0, 8}, {0, 0}},
    {{16, 0}, {8, 8}, {0, 12}, {0, 8}, {8, 4}, {8, 0}, {0, 4}, {0, 0}},
    {{8, 0}, {4, 8}, {0, 12}, {0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}},
};

static constexpr Gen5MipTailLocation GEN5_MIP_TAIL_LOCATIONS_THIN_64KB[5][12] = {
    {{128, 0},
     {0, 128},
     {64, 0},
     {0, 64},
     {32, 0},
     {16, 32},
     {0, 48},
     {0, 32},
     {16, 16},
     {16, 0},
     {0, 16},
     {0, 0}},
    {{128, 0},
     {0, 64},
     {64, 0},
     {0, 32},
     {32, 0},
     {16, 16},
     {0, 24},
     {0, 16},
     {16, 8},
     {16, 0},
     {0, 8},
     {0, 0}},
    {{64, 0},
     {0, 64},
     {32, 0},
     {0, 32},
     {16, 0},
     {8, 16},
     {0, 24},
     {0, 16},
     {8, 8},
     {8, 0},
     {0, 8},
     {0, 0}},
    {{64, 0},
     {0, 32},
     {32, 0},
     {0, 16},
     {16, 0},
     {8, 8},
     {0, 12},
     {0, 8},
     {8, 4},
     {8, 0},
     {0, 4},
     {0, 0}},
    {{32, 0},
     {0, 32},
     {16, 0},
     {0, 16},
     {8, 0},
     {4, 8},
     {0, 12},
     {0, 8},
     {4, 4},
     {4, 0},
     {0, 4},
     {0, 0}},
};

static constexpr Gen5MipTailLocation GEN5_MIP_TAIL_LOCATIONS_THICK_64KB[5][10] = {
    {{32, 0}, {0, 16}, {16, 0}, {8, 8}, {0, 12}, {0, 8}, {8, 4}, {8, 0}, {0, 4}, {0, 0}},
    {{16, 0}, {0, 16}, {8, 0}, {4, 8}, {0, 12}, {0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}},
    {{16, 0}, {0, 16}, {8, 0}, {4, 8}, {0, 12}, {0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}},
    {{16, 0}, {0, 8}, {8, 0}, {4, 4}, {0, 6}, {0, 4}, {4, 2}, {4, 0}, {0, 2}, {0, 0}},
    {{8, 0}, {0, 8}, {4, 0}, {2, 4}, {0, 6}, {0, 4}, {2, 2}, {2, 0}, {0, 2}, {0, 0}},
};

static constexpr Gen5MipTailLocation GEN5_MIP_TAIL_LOCATIONS_THICK_4KB[5][5] = {
    {{0, 8}, {8, 4}, {8, 0}, {0, 4}, {0, 0}}, {{0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}},
    {{0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}}, {{0, 4}, {4, 2}, {4, 0}, {0, 2}, {0, 0}},
    {{0, 4}, {2, 2}, {2, 0}, {0, 2}, {0, 0}},
};

struct MipTailLayout {
    const Gen5MipTailLocation* locations;
    u32 max_levels;
    u32 width_limit;
    u32 height_limit;
};

template <size_t Levels>
static MipTailLayout MakeMipTailLayout(const Gen5MipTailLocation (&locations)[Levels],
                                       u32 width_limit, u32 height_limit) {
    return {locations, static_cast<u32>(Levels), width_limit, height_limit};
}

static bool GetMipTailLayout(const TileBlockLayout& block, MipTailLayout& out) {
    const auto index = std::countr_zero(block.bytes_per_element);
    switch (block.family) {
    case TileBlockFamily::Standard4KB:
        out = MakeMipTailLayout(GEN5_MIP_TAIL_LOCATIONS_THIN_4KB[index], block.block_width >> 1u,
                                block.block_height);
        return true;
    case TileBlockFamily::Standard4KB3D:
        out = MakeMipTailLayout(GEN5_MIP_TAIL_LOCATIONS_THICK_4KB[index], block.block_width,
                                block.block_height >> 1u);
        return true;
    case TileBlockFamily::Standard64KB3D:
    case TileBlockFamily::Prt64KB3D:
        out = MakeMipTailLayout(GEN5_MIP_TAIL_LOCATIONS_THICK_64KB[index], block.block_width >> 1u,
                                block.block_height);
        return true;
    case TileBlockFamily::Depth64KB:
        out = MakeMipTailLayout(GEN5_MIP_TAIL_LOCATIONS_THIN_64KB[index], block.block_width >> 1u,
                                block.block_height);
        if (block.bytes_per_element < 4) {
            out.width_limit = 64;
            out.height_limit = 128;
        }
        return true;
    case TileBlockFamily::Standard64KB:
    case TileBlockFamily::Prt64KB:
    case TileBlockFamily::RenderTarget64KB:
        out = MakeMipTailLayout(GEN5_MIP_TAIL_LOCATIONS_THIN_64KB[index], block.block_width >> 1u,
                                block.block_height);
        return true;
    case TileBlockFamily::Standard256B:
    case TileBlockFamily::Count:
        return false;
    }
    return false;
}

static u32 FirstTailLevel(const MipTailLayout& tail, u32 width, u32 height, u32 levels) {
    for (u32 level = 0; levels > 1 && level < levels; ++level) {
        if (ShiftCeil(width, level) <= tail.width_limit &&
            ShiftCeil(height, level) <= tail.height_limit && levels - level <= tail.max_levels) {
            return level;
        }
    }
    return levels;
}

bool GetBlockLayout(TileBlockFamily family, u32 bytes_per_element, TileBlockLayout& layout) {
    const auto family_index = static_cast<size_t>(family);
    if (family_index >= std::size(BLOCK_FAMILIES) || !std::has_single_bit(bytes_per_element)) {
        return false;
    }
    const auto& info = BLOCK_FAMILIES[family_index];
    if (bytes_per_element > info.max_bytes_per_element) {
        return false;
    }
    layout = {family, bytes_per_element, info.block_size, 0, 0, 1};
    SetBlockDimensions(info.dimensions[std::countr_zero(bytes_per_element)], &layout.block_width,
                       &layout.block_height, &layout.block_depth);
    return true;
}

TileBlockFamily GetBlockFamily(SwizzleMode mode, bool volume) {
    switch (mode) {
    case SwizzleMode::Standard256B:
        return volume ? TileBlockFamily::Count : TileBlockFamily::Standard256B;
    case SwizzleMode::Standard4KB:
        return volume ? TileBlockFamily::Standard4KB3D : TileBlockFamily::Standard4KB;
    case SwizzleMode::Standard64KB:
        return volume ? TileBlockFamily::Standard64KB3D : TileBlockFamily::Standard64KB;
    case SwizzleMode::Prt:
        return volume ? TileBlockFamily::Prt64KB3D : TileBlockFamily::Prt64KB;
    case SwizzleMode::Depth:
        return TileBlockFamily::Depth64KB;
    case SwizzleMode::RenderTarget:
        return TileBlockFamily::RenderTarget64KB;
    default:
        return TileBlockFamily::Count;
    }
}

// The byte offsets inside a block, as gfx10 swizzles them. Each is a XOR of the coordinates'
// bits, so an axis's share can be taken alone.

static constexpr u32 Standard4KBOffsetInBlock(u32 x, u32 y, u32 bytes_per_element) {
    switch (bytes_per_element) {
    case 1:
        return ((y << 4u) & 0x1f0u) ^ ((y << 5u) & 0x400u) ^ (x & 0x00fu) ^ ((x << 5u) & 0x200u) ^
               ((x << 6u) & 0x800u);
    case 2:
        return ((y << 4u) & 0x070u) ^ ((y << 5u) & 0x100u) ^ ((y << 6u) & 0x400u) ^
               ((x << 1u) & 0x00eu) ^ ((x << 4u) & 0x080u) ^ ((x << 5u) & 0x200u) ^
               ((x << 6u) & 0x800u);
    case 4:
        return ((y << 4u) & 0x070u) ^ ((y << 5u) & 0x100u) ^ ((y << 6u) & 0x400u) ^
               ((x << 2u) & 0x00cu) ^ ((x << 5u) & 0x080u) ^ ((x << 6u) & 0x200u) ^
               ((x << 7u) & 0x800u);
    case 8:
        return ((y << 4u) & 0x030u) ^ ((y << 6u) & 0x100u) ^ ((y << 7u) & 0x400u) ^
               ((x << 3u) & 0x008u) ^ ((x << 5u) & 0x0c0u) ^ ((x << 6u) & 0x200u) ^
               ((x << 7u) & 0x800u);
    default:
        return ((y << 4u) & 0x030u) ^ ((y << 6u) & 0x100u) ^ ((y << 7u) & 0x400u) ^
               ((x << 6u) & 0x0c0u) ^ ((x << 7u) & 0x200u) ^ ((x << 8u) & 0x800u);
    }
}

static constexpr u32 Standard4KBVolumeOffsetInBlock(u32 x, u32 y, u32 z, u32 bytes_per_element) {
    switch (bytes_per_element) {
    case 1:
        return (x & 0x3u) ^ ((x << 4u) & 0x40u) ^ ((x << 6u) & 0x200u) ^ ((y << 3u) & 0x8u) ^
               ((y << 4u) & 0x20u) ^ ((y << 6u) & 0x100u) ^ ((y << 8u) & 0x800u) ^
               ((z << 2u) & 0x4u) ^ ((z << 3u) & 0x10u) ^ ((z << 5u) & 0x80u) ^
               ((z << 7u) & 0x400u);
    case 2:
        return ((x << 1u) & 0x2u) ^ ((x << 5u) & 0x40u) ^ ((x << 7u) & 0x200u) ^
               ((y << 3u) & 0x8u) ^ ((y << 4u) & 0x20u) ^ ((y << 6u) & 0x100u) ^
               ((y << 8u) & 0x800u) ^ ((z << 2u) & 0x4u) ^ ((z << 3u) & 0x10u) ^
               ((z << 5u) & 0x80u) ^ ((z << 7u) & 0x400u);
    case 4:
        return ((x << 2u) & 0x4u) ^ ((x << 5u) & 0x40u) ^ ((x << 7u) & 0x200u) ^
               ((y << 3u) & 0x8u) ^ ((y << 4u) & 0x20u) ^ ((y << 6u) & 0x100u) ^
               ((y << 8u) & 0x800u) ^ ((z << 4u) & 0x10u) ^ ((z << 6u) & 0x80u) ^
               ((z << 8u) & 0x400u);
    case 8:
        return ((x << 3u) & 0x8u) ^ ((x << 5u) & 0x40u) ^ ((x << 7u) & 0x200u) ^
               ((y << 5u) & 0x20u) ^ ((y << 7u) & 0x100u) ^ ((y << 9u) & 0x800u) ^
               ((z << 4u) & 0x10u) ^ ((z << 6u) & 0x80u) ^ ((z << 8u) & 0x400u);
    default:
        return ((x << 6u) & 0x40u) ^ ((x << 8u) & 0x200u) ^ ((y << 5u) & 0x20u) ^
               ((y << 7u) & 0x100u) ^ ((y << 9u) & 0x800u) ^ ((z << 4u) & 0x10u) ^
               ((z << 6u) & 0x80u) ^ ((z << 8u) & 0x400u);
    }
}

static constexpr u32 Bit(u32 value, u32 source, u32 destination) {
    return ((value >> source) & 1u) << destination;
}

// The row of a table by element size, 1 to 16 bytes; the callers have checked the size.
static constexpr u32 SizeIndex(u32 bytes_per_element) {
    return std::min<u32>(std::countr_zero(bytes_per_element), 4);
}

static u32 Standard64KBVolumeOffsetInBlock(u32 x, u32 y, u32 z, u32 bytes_per_element) {
    static constexpr u8 SOURCES[5][4] = {
        {4, 4, 4, 5}, {3, 4, 4, 4}, {3, 3, 4, 4}, {3, 3, 3, 4}, {2, 3, 3, 3}};
    const auto* bits = SOURCES[SizeIndex(bytes_per_element)];
    return Standard4KBVolumeOffsetInBlock(x, y, z, bytes_per_element) ^ Bit(x, bits[0], 12) ^
           Bit(z, bits[1], 13) ^ Bit(y, bits[2], 14) ^ Bit(x, bits[3], 15);
}

// Standard64KB keeps the Standard4KB swizzle and takes block-address bits 12-15 from Y, X, Y
// and X.
static u32 Standard64KBOffsetInBlock(u32 x, u32 y, u32 bytes_per_element) {
    static constexpr u8 SOURCES[5][4] = {
        {6, 6, 7, 7}, {5, 6, 6, 7}, {5, 5, 6, 6}, {4, 5, 5, 6}, {4, 4, 5, 5}};
    const auto* bits = SOURCES[SizeIndex(bytes_per_element)];
    return Standard4KBOffsetInBlock(x, y, bytes_per_element) ^ Bit(y, bits[0], 12) ^
           Bit(x, bits[1], 13) ^ Bit(y, bits[2], 14) ^ Bit(x, bits[3], 15);
}

static constexpr u32 RenderTargetOffsetInBlock(u32 x, u32 y, u32 bytes_per_element) {
    switch (bytes_per_element) {
    case 1:
        return ((y << 2u) & 0x0008u) ^ ((y << 4u) & 0x0010u) ^ ((y << 3u) & 0x00a0u) ^
               ((y << 5u) & 0x0f00u) ^ ((y << 6u) & 0x1000u) ^ ((y << 7u) & 0x4000u) ^
               (x & 0x0007u) ^ ((x << 3u) & 0x0040u) ^ ((x << 5u) & 0x0300u) ^
               ((x << 4u) & 0x0400u) ^ ((x << 6u) & 0x0800u) ^ ((x << 7u) & 0x2000u) ^
               ((x << 8u) & 0x8000u);
    case 2:
        return ((y << 4u) & 0x0070u) ^ ((y << 5u) & 0x0f00u) ^ ((y << 8u) & 0x5000u) ^
               ((x << 1u) & 0x000eu) ^ ((x << 4u) & 0x0480u) ^ ((x << 5u) & 0x0300u) ^
               ((x << 6u) & 0x0800u) ^ ((x << 7u) & 0x2000u) ^ ((x << 8u) & 0x8000u);
    case 4:
        return ((y << 4u) & 0x0070u) ^ ((y << 5u) & 0x0f00u) ^ ((y << 9u) & 0x1000u) ^
               ((y << 8u) & 0x4000u) ^ ((x << 2u) & 0x000cu) ^ ((x << 5u) & 0x0380u) ^
               ((x << 4u) & 0x0400u) ^ ((x << 6u) & 0x0800u) ^ ((x << 9u) & 0xa000u);
    case 8:
        return ((y << 4u) & 0x0010u) ^ ((y << 6u) & 0x0080u) ^ ((y << 5u) & 0x0f00u) ^
               ((y << 10u) & 0x5000u) ^ ((x << 3u) & 0x0008u) ^ ((x << 4u) & 0x0460u) ^
               ((x << 5u) & 0x0300u) ^ ((x << 6u) & 0x0800u) ^ ((x << 10u) & 0x2000u) ^
               ((x << 9u) & 0x8000u);
    default:
        return ((x << 4u) & 0x0410u) ^ ((x << 5u) & 0x0340u) ^ ((x << 6u) & 0x0800u) ^
               ((x << 11u) & 0xa000u) ^ ((y << 5u) & 0x0f20u) ^ ((y << 6u) & 0x0080u) ^
               ((y << 10u) & 0x1000u) ^ ((y << 11u) & 0x4000u);
    }
}

static constexpr u32 DepthXOffset(u32 x, u32 bytes_per_element) {
    switch (bytes_per_element) {
    case 1:
        return (x & 0x0001u) ^ ((x << 1u) & 0x0004u) ^ ((x << 2u) & 0x0010u) ^
               ((x << 3u) & 0x0040u) ^ ((x << 5u) & 0x0300u) ^ ((x << 4u) & 0x0400u) ^
               ((x << 6u) & 0x0800u) ^ ((x << 7u) & 0x2000u) ^ ((x << 8u) & 0x8000u);
    case 2:
        return ((x << 1u) & 0x0002u) ^ ((x << 2u) & 0x0008u) ^ ((x << 3u) & 0x0020u) ^
               ((x << 4u) & 0x0480u) ^ ((x << 5u) & 0x0300u) ^ ((x << 6u) & 0x0800u) ^
               ((x << 7u) & 0x2000u) ^ ((x << 8u) & 0x8000u);
    case 4:
        return ((x << 2u) & 0x0004u) ^ ((x << 3u) & 0x0010u) ^ ((x << 4u) & 0x0440u) ^
               ((x << 5u) & 0x0300u) ^ ((x << 6u) & 0x0800u) ^ ((x << 9u) & 0xa000u);
    default:
        return ((x << 3u) & 0x0008u) ^ ((x << 4u) & 0x0420u) ^ ((x << 5u) & 0x0380u) ^
               ((x << 6u) & 0x0800u) ^ ((x << 10u) & 0x2000u) ^ ((x << 9u) & 0x8000u);
    }
}

static constexpr u32 DepthYOffset(u32 y, u32 bytes_per_element) {
    switch (bytes_per_element) {
    case 1:
        return ((y << 1u) & 0x0002u) ^ ((y << 2u) & 0x0008u) ^ ((y << 3u) & 0x00a0u) ^
               ((y << 5u) & 0x0f00u) ^ ((y << 6u) & 0x1000u) ^ ((y << 7u) & 0x4000u);
    case 2:
        return ((y << 2u) & 0x0004u) ^ ((y << 3u) & 0x0010u) ^ ((y << 4u) & 0x0040u) ^
               ((y << 5u) & 0x0f00u) ^ ((y << 8u) & 0x5000u);
    case 4:
        return ((y << 3u) & 0x0008u) ^ ((y << 4u) & 0x0020u) ^ ((y << 5u) & 0x0f80u) ^
               ((y << 9u) & 0x1000u) ^ ((y << 8u) & 0x4000u);
    default:
        return ((y << 4u) & 0x0010u) ^ ((y << 5u) & 0x0f40u) ^ ((y << 10u) & 0x5000u);
    }
}

static_assert(DepthXOffset(2, 1) == 0x0004u);
static_assert(DepthYOffset(1, 1) == 0x0002u);
static_assert((DepthXOffset(3, 1) ^ DepthYOffset(5, 1)) == 0x0027u);
static_assert(DepthXOffset(2, 2) == 0x0008u);
static_assert(DepthYOffset(1, 2) == 0x0004u);

static bool IsBlockLayout(const TileBlockLayout& layout) {
    TileBlockLayout expected{};
    return GetBlockLayout(layout.family, layout.bytes_per_element, expected) &&
           layout.block_size == expected.block_size && layout.block_width == expected.block_width &&
           layout.block_height == expected.block_height &&
           layout.block_depth == expected.block_depth;
}

bool GetBlockOffset(const TileBlockLayout& layout, u32 x, u32 y, u32 z, u32& byte_offset) {
    if (!IsBlockLayout(layout) || x >= layout.block_width || y >= layout.block_height ||
        z >= layout.block_depth) {
        return false;
    }
    const u32 bytes = layout.bytes_per_element;
    u32 offset = 0;
    switch (layout.family) {
    case TileBlockFamily::Standard256B:
        offset = Standard4KBOffsetInBlock(x, y, bytes) & 0xffu;
        break;
    case TileBlockFamily::Standard4KB:
        offset = Standard4KBOffsetInBlock(x, y, bytes);
        break;
    case TileBlockFamily::Standard4KB3D:
        offset = Standard4KBVolumeOffsetInBlock(x, y, z, bytes);
        break;
    case TileBlockFamily::Standard64KB3D:
    case TileBlockFamily::Prt64KB3D:
        offset = Standard64KBVolumeOffsetInBlock(x, y, z, bytes);
        if (layout.family == TileBlockFamily::Prt64KB3D) {
            static constexpr u8 SOURCES[5][4] = {
                {4, 5, 4, 4}, {4, 4, 3, 4}, {4, 4, 3, 3}, {3, 4, 3, 3}, {3, 3, 2, 3}};
            const auto* bits = SOURCES[SizeIndex(bytes)];
            offset ^= Bit(y, bits[0], 10) ^ Bit(x, bits[1], 10) ^ Bit(x, bits[2], 11) ^
                      Bit(z, bits[3], 11);
        }
        break;
    case TileBlockFamily::Standard64KB:
    case TileBlockFamily::Prt64KB:
        offset = Standard64KBOffsetInBlock(x, y, bytes);
        if (layout.family == TileBlockFamily::Prt64KB) {
            static constexpr u8 SOURCES[5][4] = {
                {7, 7, 6, 6}, {7, 6, 6, 5}, {6, 6, 5, 5}, {6, 5, 5, 4}, {5, 5, 4, 4}};
            const auto* bits = SOURCES[SizeIndex(bytes)];
            offset ^=
                Bit(x, bits[0], 8) ^ Bit(y, bits[1], 9) ^ Bit(x, bits[2], 10) ^ Bit(y, bits[3], 11);
        }
        break;
    case TileBlockFamily::RenderTarget64KB:
        offset = RenderTargetOffsetInBlock(x, y, bytes);
        break;
    case TileBlockFamily::Depth64KB:
        offset = DepthXOffset(x, bytes) ^ DepthYOffset(y, bytes);
        break;
    case TileBlockFamily::Count:
        return false;
    }
    if (offset >= layout.block_size || offset % bytes != 0) {
        return false;
    }
    byte_offset = offset;
    return true;
}

bool GetBlockXor(const TileBlockLayout& layout, u32 block_x, u32 block_y, u32 block_z,
                 u32& byte_offset) {
    if (!IsBlockLayout(layout) || block_x > UINT32_MAX / layout.block_width ||
        block_y > UINT32_MAX / layout.block_height) {
        return false;
    }
    const u32 x = block_x * layout.block_width;
    const u32 y = block_y * layout.block_height;
    u32 offset = 0;
    if (layout.family == TileBlockFamily::Depth64KB && layout.bytes_per_element == 8) {
        offset = DepthXOffset(x, 8) ^ DepthYOffset(y, 8);
    } else if (layout.family == TileBlockFamily::RenderTarget64KB) {
        offset = RenderTargetOffsetInBlock(x, y, layout.bytes_per_element);
    }
    if (layout.family == TileBlockFamily::RenderTarget64KB ||
        layout.family == TileBlockFamily::Depth64KB) {
        offset ^= ((block_z & 8u) << 5u) ^ ((block_z & 4u) << 7u) ^ ((block_z & 2u) << 9u) ^
                  ((block_z & 1u) << 11u);
    }
    if (offset >= layout.block_size || offset % layout.bytes_per_element != 0) {
        return false;
    }
    byte_offset = offset;
    return true;
}

// Linear mips are padded to 256 bytes a row; the smaller mips come first, mip 0 is last.
static bool GetLinearLayout(const SurfaceElement& element, u32 width, u32 height, u32 depth,
                            u32 levels, u32 layers, SurfaceLayout& layout) {
    const u32 elements_w0 = std::max((width + element.texel_width - 1u) / element.texel_width, 1u);
    const u32 elements_h0 =
        std::max((height + element.texel_height - 1u) / element.texel_height, 1u);
    u64 offset = 0;
    for (u32 level = levels; level-- > 0;) {
        const u32 pitch =
            Common::AlignUp(ShiftCeil(elements_w0, level), CalcLinearBlockWidth(element.bytes));
        const u32 rows = ShiftCeil(elements_h0, level);
        const u64 size = u64{pitch} * rows * element.bytes;
        layout.mips[level] = {offset, size, pitch, rows};
        offset += size;
    }
    layout.first_tail_level = levels;
    layout.align = 256;
    layout.slice_size = Common::AlignUp(offset, u64{256});
    layout.total_size = layout.slice_size * depth * layers;
    return true;
}

bool GetSurfaceLayout(SwizzleMode mode, const SurfaceElement& element, u32 width, u32 height,
                      u32 depth, u32 levels, u32 layers, bool volume, SurfaceLayout& layout) {
    layout = {};
    if (width == 0 || height == 0 || depth == 0 || levels == 0 || levels > 16 || layers == 0 ||
        element.bytes == 0 || !std::has_single_bit(element.bytes)) {
        return false;
    }
    if (mode == SwizzleMode::Linear) {
        return GetLinearLayout(element, width, height, depth, levels, layers, layout);
    }
    const TileBlockFamily family = GetBlockFamily(mode, volume);
    if (family == TileBlockFamily::Count ||
        (family == TileBlockFamily::Depth64KB &&
         (element.texel_width != 1 || element.texel_height != 1))) {
        return false;
    }
    TileBlockLayout block{};
    if (!GetBlockLayout(family, element.bytes, block)) {
        return false;
    }
    const u32 width0 = (width + element.texel_width - 1u) / element.texel_width;
    const u32 height0 = (height + element.texel_height - 1u) / element.texel_height;
    const u32 block_slices =
        volume ? ShiftCeil(depth, std::countr_zero(block.block_depth)) : layers;

    MipTailLayout tail{};
    const u32 first_tail_level =
        GetMipTailLayout(block, tail) ? FirstTailLevel(tail, width0, height0, levels) : levels;

    // The tail block starts a slice; the larger mips follow it from the smallest up.
    u64 offset = first_tail_level < levels ? block.block_size : 0;
    for (u32 level = levels; level-- > 0;) {
        if (level >= first_tail_level) {
            const auto [x, y] = tail.locations[level - first_tail_level];
            layout.mips[level] = {0, block.block_size, block.block_width, block.block_height, x, y};
            continue;
        }
        const u32 pitch =
            Common::AlignUp(std::max(ShiftCeil(width0, level), 1u), block.block_width);
        const u32 rows =
            Common::AlignUp(std::max(ShiftCeil(height0, level), 1u), block.block_height);
        const u64 size = u64{block.block_depth} * pitch * rows * block.bytes_per_element;
        layout.mips[level] = {offset, size, pitch, rows};
        offset += size;
    }
    layout.first_tail_level = first_tail_level;
    layout.align = block.block_size;
    layout.slice_size = offset;
    layout.total_size = offset * block_slices;
    return true;
}

u32 GetRenderTargetPitch(u32 width, u32 bytes_per_element, u32 num_fragments_log2) {
    u32 block_width = 0;
    u32 block_height = 0;
    if (width == 0 || !Gen5Msaa64KBBlockSizeFromElementBytes(bytes_per_element, num_fragments_log2,
                                                             &block_width, &block_height)) {
        return 0;
    }
    return Common::AlignUp(width, block_width);
}

u64 GetRenderTargetSize(u32 width, u32 height, u32 bytes_per_element, u32 num_fragments_log2) {
    u32 block_width = 0;
    u32 block_height = 0;
    if (width == 0 || height == 0 ||
        !Gen5Msaa64KBBlockSizeFromElementBytes(bytes_per_element, num_fragments_log2, &block_width,
                                               &block_height)) {
        return 0;
    }
    return u64{Common::AlignUp(width, block_width)} * Common::AlignUp(height, block_height) *
           bytes_per_element * (1u << num_fragments_log2);
}

u64 GetDepthPlaneSize(u32 width, u32 height, u32 bytes_per_element, u32 num_fragments_log2) {
    return GetRenderTargetSize(width, height, bytes_per_element, num_fragments_log2);
}

u64 GetHtileSize(u32 width, u32 height) {
    if (width == 0 || height == 0) {
        return 0;
    }
    return u64{Common::AlignUp(width, 1024u) / 1024u} * (Common::AlignUp(height, 512u) / 512u) *
           32768u;
}

} // namespace AmdGpu
