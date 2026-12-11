// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The sizes and mip layouts of the PS5's (gfx10) surfaces:
//               the swizzle modes' blocks, the mip tail, linear pitches, and the render and depth
//               targets' sizes. The addressing inside a block comes with detiling.
//   2026-12-11  The block family of a swizzle mode, and the offsets inside a block and the XOR
//               between blocks.

#pragma once

#include <array>

#include "common/types.h"

namespace AmdGpu {

// The swizzle modes the PS5 uses, ADDR_SW_*.
enum class SwizzleMode : u32 {
    Linear = 0x00,
    Standard256B = 0x01,
    Standard4KB = 0x05,
    Standard64KB = 0x09,
    Prt = 0x11,
    Depth = 0x18,
    RenderTarget = 0x1b,
};

enum class TileBlockFamily : u32 {
    Standard256B,
    Standard4KB,
    Standard4KB3D,
    Standard64KB,
    Standard64KB3D,
    Prt64KB,
    Prt64KB3D,
    RenderTarget64KB,
    Depth64KB,
    Count,
};

struct TileBlockLayout {
    TileBlockFamily family = TileBlockFamily::Count;
    u32 bytes_per_element = 0;
    u32 block_size = 0;
    u32 block_width = 0;
    u32 block_height = 0;
    u32 block_depth = 0;
};

// An element: a texel, or a block of texels for a block compressed format.
struct SurfaceElement {
    u32 bytes = 0;
    u32 texel_width = 1;
    u32 texel_height = 1;
};

// One mip of a slice. Mip chains run backwards in a slice; the tail's mips share one block at
// offset 0, at tail_x and tail_y inside it. Pitch, height and the tail coordinates count elements.
struct SurfaceMip {
    u64 offset = 0;
    u64 size = 0;
    u32 pitch = 0;
    u32 height = 0;
    u32 tail_x = 0;
    u32 tail_y = 0;
};

struct SurfaceLayout {
    std::array<SurfaceMip, 16> mips{};
    u32 first_tail_level = 0;
    u32 align = 0;
    u64 slice_size = 0;
    u64 total_size = 0;
};

// The layout of a texture: width and height in texels, depth for a volume, layers otherwise.
bool GetSurfaceLayout(SwizzleMode mode, const SurfaceElement& element, u32 width, u32 height,
                      u32 depth, u32 levels, u32 layers, bool volume, SurfaceLayout& layout);

bool GetBlockLayout(TileBlockFamily family, u32 bytes_per_element, TileBlockLayout& layout);

// The block family a swizzle mode uses, Count for none.
TileBlockFamily GetBlockFamily(SwizzleMode mode, bool volume);

// Where an element at x, y, z inside a block is, in bytes from the block's start.
bool GetBlockOffset(const TileBlockLayout& layout, u32 x, u32 y, u32 z, u32& byte_offset);

// What a block at block_x, block_y, block_z XORs into its elements' offsets: render and depth
// targets rotate their blocks, the rest don't.
bool GetBlockXor(const TileBlockLayout& layout, u32 block_x, u32 block_y, u32 block_z,
                 u32& byte_offset);

// A render target's pitch in elements, and its size, which counts its fragments.
u32 GetRenderTargetPitch(u32 width, u32 bytes_per_element, u32 num_fragments_log2 = 0);
u64 GetRenderTargetSize(u32 width, u32 height, u32 bytes_per_element, u32 num_fragments_log2 = 0);

// The size of a 64 KiB block depth or stencil plane.
u64 GetDepthPlaneSize(u32 width, u32 height, u32 bytes_per_element, u32 num_fragments_log2 = 0);

// The size of a depth target's HTILE, one dword per 8x8 tile in 32 KiB blocks.
u64 GetHtileSize(u32 width, u32 height);

} // namespace AmdGpu
