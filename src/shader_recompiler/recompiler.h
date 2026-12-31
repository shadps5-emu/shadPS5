// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-23  UsesSharedMemory.
//   2026-12-26  JoinShaderHalves.
//   2026-12-26  FindUnsupported.

#pragma once

#include <span>
#include <string_view>
#include <vector>
#include "common/object_pool.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/program.h"

namespace Shader {

struct Profile;
struct RuntimeInfo;

struct Pools {
    static constexpr u32 InstPoolSize = 8192;
    static constexpr u32 BlockPoolSize = 32;

    Common::ObjectPool<IR::Inst> inst_pool;
    Common::ObjectPool<IR::Block> block_pool;

    explicit Pools() : inst_pool{InstPoolSize}, block_pool{BlockPoolSize} {}

    void ReleaseContents() {
        block_pool.ReleaseContents();
        inst_pool.ReleaseContents();
    }
};

[[nodiscard]] IR::Program TranslateProgram(const std::span<const u32>& code, Pools& pools,
                                           Info& info, RuntimeInfo& runtime_info,
                                           const Profile& profile);

/// Whether the program reads or writes the memory its workgroup shares. A vertex shader that does
/// is the PS5's geometry shader, which makes primitives of its own from its vertices.
[[nodiscard]] bool UsesSharedMemory(std::span<const u32> code);

/// What a program does that can't be translated at all, or nothing: it calls other programs. One
/// that traces rays can when it's known where it calls the one for a ray that hits nothing.
[[nodiscard]] std::string_view FindUnsupported(std::span<const u32> code, u64 pgm_hash = 0);

/// The program of a shader's two halves: the front one, which jumps to the back one at its end,
/// goes on in it instead. Empty if the front half doesn't end so, or the back half needs its
/// address.
[[nodiscard]] std::vector<u32> JoinShaderHalves(std::span<const u32> front,
                                                std::span<const u32> back);

} // namespace Shader
