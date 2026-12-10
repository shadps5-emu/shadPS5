// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Copied from shadPS4 Emulator Project.
//   2026-12-10  The PS5's 32 user data, and its vertex fetch: the tables and semantics a vertex
//               shader that fetches its attributes itself reads.

#pragma once

#include <span>
#include "common/types.h"

namespace Shader {

/**
 * Compilation parameters used to identify and locate a guest shader program.
 */
/**
 * The PS5's vertex fetch, which the vertex shader does itself, from the attribute and buffer
 * tables the user data point at. The input semantics say which attributes it reads.
 */
struct VertexFetchParams {
    s8 attrib_table_ud = -1;
    s8 buffer_table_ud = -1;
    std::span<const u32> input_semantics;

    bool Valid() const noexcept {
        return attrib_table_ud >= 0 && buffer_table_ud >= 0 && !input_semantics.empty();
    }
};

struct ShaderParams {
    static constexpr u32 NumShaderUserData = 32;

    std::span<const u32, NumShaderUserData> user_data;
    std::span<const u32> code;
    u64 hash;
    VertexFetchParams vertex_fetch{};

    VAddr Base() const noexcept {
        return reinterpret_cast<VAddr>(code.data());
    }
};

} // namespace Shader
