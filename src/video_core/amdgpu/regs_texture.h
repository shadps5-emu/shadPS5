// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Copied from shadPS4 Emulator Project.

#pragma once

#include <bit>
#include "common/types.h"

namespace AmdGpu {

struct BorderColorBuffer {
    u64 base_addr : 40;

    template <typename T = VAddr>
    const T Address() const {
        return std::bit_cast<T>(base_addr << 8);
    }
};

} // namespace AmdGpu
