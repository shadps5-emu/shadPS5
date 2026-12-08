// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Reading video out's buffers on the CPU, for the presenter's frames until there's
//               a texture cache: the 32-bit formats, linear or in the GPU's 64 KiB render target
//               tiles.No 64-bit formats, compression or HDR yet.

#include <array>
#include <cstring>

#include "core/libraries/videoout/video_out.h"
#include "video_core/display_buffer.h"

namespace VideoCore {

namespace {

constexpr u32 BlockSize = 128;
constexpr u32 BlockElements = BlockSize * BlockSize;

// A block's swizzle is the XOR of an x part and a y part
constexpr u32 XPart(u32 x) {
    u32 element = 0;
    element |= (x & 0x3u);            // x0, x1
    element |= ((x >> 2) & 1u) << 5;  // x2
    element |= ((x >> 3) & 1u) << 6;  // x3
    element |= ((x >> 4) & 1u) << 7;  // x4
    element |= ((x >> 6) & 1u) << 8;  // x6
    element |= ((x >> 5) & 1u) << 9;  // x5
    element |= ((x >> 4) & 1u) << 11; // x4
    element |= ((x >> 6) & 1u) << 13; // x6
    return element;
}

constexpr u32 YPart(u32 y) {
    u32 element = 0;
    element |= (y & 0x7u) << 2;       // y0 to y2
    element |= ((y >> 3) & 1u) << 6;  // y3
    element |= ((y >> 4) & 1u) << 7;  // y4
    element |= ((y >> 5) & 1u) << 8;  // y5
    element |= ((y >> 6) & 1u) << 9;  // y6
    element |= ((y >> 3) & 1u) << 10; // y3
    element |= ((y >> 6) & 1u) << 12; // y6
    return element;
}

constexpr std::array<u32, BlockSize> MakeTable(u32 (*part)(u32)) {
    std::array<u32, BlockSize> table{};
    for (u32 i = 0; i < BlockSize; i++) {
        table[i] = part(i);
    }
    return table;
}

constexpr auto XParts = MakeTable(XPart);
constexpr auto YParts = MakeTable(YPart);

void ReadLinear(const DisplayBuffer& buffer, std::span<u32> out) {
    const auto* source = static_cast<const u32*>(buffer.data);
    for (u32 y = 0; y < buffer.height; y++) {
        std::memcpy(out.data() + static_cast<size_t>(y) * buffer.width,
                    source + static_cast<size_t>(y) * buffer.pitch, buffer.width * sizeof(u32));
    }
}

void ReadTiled(const DisplayBuffer& buffer, std::span<u32> out) {
    const auto* source = static_cast<const u32*>(buffer.data);
    // Blocks are row after row, the pitch rounded up to whole blocks.
    const u32 blocks_per_row = (buffer.pitch + BlockSize - 1) / BlockSize;
    for (u32 y = 0; y < buffer.height; y++) {
        const size_t row_base = static_cast<size_t>(y / BlockSize) * blocks_per_row * BlockElements;
        const u32 y_part = YParts[y % BlockSize];
        u32* row = out.data() + static_cast<size_t>(y) * buffer.width;
        for (u32 x = 0; x < buffer.width; x++) {
            const size_t block = row_base + static_cast<size_t>(x / BlockSize) * BlockElements;
            row[x] = source[block + (XParts[x % BlockSize] ^ y_part)];
        }
    }
}

} // namespace

DisplayFormat GetDisplayFormat(u64 pixel_format) {
    switch (pixel_format) {
    case 0x8000000022000000ULL:
        return DisplayFormat::R8G8B8A8;
    case 0x8000000000000000ULL:
        return DisplayFormat::B8G8R8A8;
    case 0x8100000022000000ULL:
    case 0x8100000622000000ULL:
        return DisplayFormat::A2B10G10R10;
    case 0x8100000000000000ULL:
    case 0x8100000600000000ULL:
        return DisplayFormat::A2R10G10B10;
    default:
        return DisplayFormat::Unsupported;
    }
}

u32 RenderTargetElement(u32 x, u32 y) {
    return XParts[x % BlockSize] ^ YParts[y % BlockSize];
}

bool ReadDisplayBuffer(const DisplayBuffer& buffer, std::span<u32> out) {
    using namespace Libraries::VideoOut;
    if (buffer.data == nullptr ||
        GetDisplayFormat(buffer.pixel_format) == DisplayFormat::Unsupported ||
        buffer.pitch < buffer.width ||
        out.size() < static_cast<size_t>(buffer.width) * buffer.height) {
        return false;
    }
    switch (buffer.tiling_mode) {
    case TilingModeLinear:
        ReadLinear(buffer, out);
        return true;
    case TilingModeTile:
        ReadTiled(buffer, out);
        return true;
    default:
        return false;
    }
}

} // namespace VideoCore
