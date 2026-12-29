// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-29  shadPS4's memory patcher, for what the launcher sends. Everything is checked before
//               anything is written, a bad patch is only left out, and a running game's code is
//               patched too. No XML files, which the launcher reads itself.

#pragma once

#include <span>
#include <string>
#include <string_view>

#include "common/types.h"

namespace Core {

/// A change to the memory of the game's eboot, as the launcher sends it.
struct MemoryPatch {
    enum class Mask : u8 {
        // At an address.
        None,
        // Where a pattern is found.
        Pattern,
        // The code where a pattern is found jumps to the patch, which is written where another one
        // is, and back.
        PatternJump,
    };

    std::string name{};
    // Hexadecimal. The pattern with a mask: bytes with spaces between, ?? for any.
    std::string address{};
    // The bytes, in hexadecimal.
    std::string value{};
    // PatternJump's: the pattern of the free space for the patch, and how many bytes of code the
    // jump to it replaces.
    std::string target{};
    std::string size{};
    // From the eboot's start, and not from where the PS4 loads it, 0x400000.
    bool is_offset{};
    // The value is a number, whose bytes are the other way around in memory.
    bool little_endian{};
    Mask mask{Mask::None};
    // From where the pattern is found.
    s32 mask_offset{};
};

namespace MemoryPatcher {

/// What's loaded of the eboot.
struct Segment {
    VAddr address{};
    u64 size{};
    // What of it has pages from the file, and is searched for patterns.
    u64 file_size{};
    bool is_executable{};
    bool is_writable{};
    // Writable until it's relocated.
    bool is_relro{};
};

/// Applies a patch, now if the eboot is loaded, or else once it is. Not while the game is paused.
void Add(MemoryPatch patch);

/// The eboot is loaded, with its code and RELRO still writable: applies the patches there are for
/// it. Before its instructions are patched for the host, so that the patterns find the game's own.
void SetMainImage(VAddr image_base, std::span<const Segment> segments);

/// The image goes away. Nothing if it isn't the eboot's.
void ForgetImage(VAddr image_base);

} // namespace MemoryPatcher
} // namespace Core
