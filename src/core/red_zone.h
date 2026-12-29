// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-28  Keeps the game's data below the stack pointer from Windows' exceptions. The idea,
//               to move the memory accesses to code that lowers the stack pointer around them, is
//               shadPS4's. This is a smaller one of our own.
//   2026-12-29  The result has where the code was moved from, for the memory patches.

#pragma once

#include <map>
#include <span>
#include <utility>
#include <vector>

#include "common/types.h"

namespace Xbyak {
class CodeGenerator;
}

namespace Core::RedZone {

struct Result {
    /// Functions with data in their red zone while they access other memory.
    u64 functions{};
    /// Their accesses that are safe now.
    u64 is_protected{};
    /// Those that couldn't be moved.
    u64 missed{};
    /// The code that was moved, by address, and its length.
    std::vector<std::pair<u8*, u32>> moved;
};

/// Where the functions start, by the binary search table of a loaded module's .eh_frame_hdr.
/// Sorted. Empty for a table that isn't of the usual form.
std::vector<VAddr> FindFunctions(VAddr eh_frame_hdr, u64 size);

/// The System V ABI lets a function that calls none keep data in the 128 bytes below its stack
/// pointer. Windows writes there when an exception is raised, as a write to memory that the GPU has
/// cached does. This moves such functions' memory accesses to trampolines that have the stack
/// pointer below the data meanwhile. The code has to be writable, and not run yet.
/// replaced has the code that's been patched already, by address, and its length. segments
/// has the module's data, for the tables of its switches. The trampolines are generated until they
/// take max_size.
Result Protect(std::span<u8> code, std::span<const VAddr> functions,
               const std::map<u8*, u32>& replaced, std::span<const std::span<const u8>> segments,
               Xbyak::CodeGenerator& trampolines, size_t max_size);

} // namespace Core::RedZone
