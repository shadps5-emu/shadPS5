// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Cut down from shadPS4's regs.h to the register array and its offsets, which the
//               PS5 shares. The named registers are the PS4's, and many moved on the PS5, so they
//               come when the renderer reads them. The sizes of the context, SH and uconfig
//               spaces are the PS5's, the uconfig one cut to what the array holds.

#pragma once

#include <array>

#include "common/types.h"

namespace AmdGpu {

union Regs {
    static constexpr u32 NumRegs = 0xD000;
    static constexpr u32 UconfigRegWordOffset = 0xC000;
    static constexpr u32 ContextRegWordOffset = 0xA000;
    static constexpr u32 ConfigRegWordOffset = 0x2000;
    static constexpr u32 ShRegWordOffset = 0x2C00;

    static constexpr u32 NumContextRegs = 0x400;
    static constexpr u32 NumShRegs = 0x300;
    static constexpr u32 NumUconfigRegs = NumRegs - UconfigRegWordOffset;

    std::array<u32, NumRegs> reg_array;
};

} // namespace AmdGpu
