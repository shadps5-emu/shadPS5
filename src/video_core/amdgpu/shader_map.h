// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The shaders the game made, by their program's address, as the PS5
//               keeps them: a draw has only the address, and a PS5 program has no header the
//               PS4's SearchBinaryInfo could find its size and hash in.

#pragma once

#include <optional>
#include <span>

#include "common/types.h"

namespace AmdGpu {

// A shader's program, as sceAgcCreateShader made it: its code's size, before its literals, its
// hash, and, for a vertex shader that fetches its attributes itself, the user data its attribute
// and buffer tables are in and the semantics it reads.
struct ShaderMapEntry {
    u32 code_size_bytes{};
    u64 hash{};
    s8 attrib_table_ud = -1;
    s8 buffer_table_ud = -1;
    std::span<const u32> input_semantics{};
};

// Adds a program, or replaces the one at its address.
void ShaderMapAdd(VAddr code, const ShaderMapEntry& entry);

// The program at the address, if the game made one there.
std::optional<ShaderMapEntry> ShaderMapFind(VAddr code);

// Forgets the programs, when the game stops.
void ShaderMapReset();

} // namespace AmdGpu
