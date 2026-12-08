// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Reading video out's buffers on the CPU, for the presenter's frames until there's
//               a texture cache: the 32-bit formats, linear or in the GPU's 64 KiB render target
//               tiles.No 64-bit formats, compression or HDR yet.

#pragma once

#include <span>

#include "common/types.h"

namespace VideoCore {

/// A video out buffer, as its set describes it.
struct DisplayBuffer {
    const void* data;
    u64 pixel_format;
    u32 tiling_mode;
    u32 width;
    u32 height;
    /// In pixels.
    u32 pitch;
};

/// How a display buffer's pixels are stored, four bytes each.
enum class DisplayFormat {
    R8G8B8A8,
    B8G8R8A8,
    A2B10G10R10,
    A2R10G10B10,
    Unsupported,
};

/// The format of video out's pixel format, read as-is: sRGB values aren't converted.
DisplayFormat GetDisplayFormat(u64 pixel_format);

/// The element a pixel of a 4-byte format is at in its 64 KiB render target block, which is
/// 128 by 128 pixels.
u32 RenderTargetElement(u32 x, u32 y);

/// Copies the buffer into out, row after row, width by height. False if its format or tiling
/// isn't supported, or out is too small.
bool ReadDisplayBuffer(const DisplayBuffer& buffer, std::span<u32> out);

} // namespace VideoCore
