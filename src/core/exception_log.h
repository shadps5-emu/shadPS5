// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Logs the game's C++ exceptions, for finding what a game throws.

#pragma once

#include <string_view>
#include "common/types.h"

namespace Core::ExceptionLog {

// With the log_exceptions debug setting on, the address to give an importer of the function with
// this NID in place of address: code that logs the call, then jumps to address. The C++ throw
// functions are wrapped; any other NID, or the setting off, gives address back.
VAddr Hook(std::string_view nid, VAddr address);

// Lets the wrappers go, with the game.
void Reset();

} // namespace Core::ExceptionLog
