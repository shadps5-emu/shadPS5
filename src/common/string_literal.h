// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
//  SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
//  SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08 : copied from shadPS4 Emulator Project.

#pragma once

#include <algorithm>

template <size_t N, typename C = char>
struct StringLiteral {
    static constexpr size_t len = N;

    constexpr StringLiteral(const C (&str)[N]) {
        std::copy_n(str, N, value);
    }

    C value[N]{};
};
