// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  The tables a ray tracing shader calls the shaders of what its rays hit from.

#pragma once

#include <array>
#include <functional>
#include <map>
#include <span>

#include "common/types.h"
#include "shader_recompiler/frontend/hit_shader.h"

namespace Vulkan {

// One entry of a table: a shader's code and the address of its parameters.
struct HitRecord {
    VAddr code;
    VAddr params;
};
static_assert(sizeof(HitRecord) == 16);

// What a ray tracing shader's tables have.
struct HitTables {
    enum Table : u32 { Materials, HitGroups, Misses, Count };

    struct Program {
        Shader::Gcn::HitShaderInfo info;
        std::array<u32, Count> num_records{}; // that call it, by table
    };

    std::array<u32, Count> num_records{};
    std::map<u64, Program> programs;       // by hash
    std::map<VAddr, u32> unknown_programs; // code that's no shader the game made, by address
    u32 num_empty{};                       // records without a shader
    u32 num_unreadable{};                  // tables and parameters the CPU doesn't have
    u32 num_images{};                      // the T#s in all the parameters
    u32 num_null_images{};
    std::map<std::array<u32, 8>, u32> images;         // each different T#
    std::map<std::array<u32, 4>, u32> samplers;       // each different S#
    std::map<std::array<u32, 3>, u32> buffer_formats; // of the formatted loads, with the swizzle
                                                      // and the stride
};

/// Whether the CPU can read the memory, and it's what the GPU would read.
using IsReadable = std::function<bool(VAddr, u64)>;

/// Reads the tables whose V#s are at the address, one after the other.
[[nodiscard]] HitTables ReadHitTables(VAddr address, const IsReadable& is_readable);

// Logs what's in the tables, the first times that it looks at them and they have changed.
class HitTableLog {
public:
    void Update(u64 pgm_hash, std::span<const u32> user_data, const IsReadable& is_readable);

private:
    u64 last_hash{};
    u64 last_contents{};
    u32 num_logs{};
    u32 num_dispatches{};
    std::map<u64, bool> seen_programs;
};

} // namespace Vulkan
