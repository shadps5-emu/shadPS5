// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-27  Bigger stacks for the fibers of libSceFiber.

#pragma once

#include <string_view>
#include "common/types.h"

namespace Core::FiberStacks {

/// The address to give an importer of the function with this NID in place of address. For the
/// functions of libSceFiber that make a fiber or let it go, it's code that gives the fiber a bigger
/// stack than the game's, then calls address. Any other NID gives address back.
///
/// A game sizes a fiber's stack for its own code, but the host's runs on it too. Windows even puts
/// an exception there, with a few thousand bytes, each time the game writes to memory the GPU's
/// caches watch. What the game keeps below a small stack is overwritten then.
VAddr Hook(std::string_view nid, VAddr address);

/// Lets the stacks go, with the game.
void Reset();

} // namespace Core::FiberStacks
