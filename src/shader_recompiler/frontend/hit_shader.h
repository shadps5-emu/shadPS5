// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  The shaders that run for what a ray hits: what each reads from its parameters.

#pragma once

#include <span>
#include <vector>

#include "common/types.h"

namespace Shader::Gcn {

// Where the shader that calls them leaves the address of a hit shader's parameters.
constexpr u32 HitParamsSgpr = 16;

// A descriptor that a hit shader loads from its parameters.
struct HitDescriptor {
    enum class Kind : u8 {
        Buffer,         // a V#
        ConstantBuffer, // an address and a size in 16 bytes, which the shader makes a V# from
        Image,
        Sampler,
    };

    Kind kind;
    bool is_formatted; // a buffer whose loads convert what they read from the V#'s format
    u32 offset;        // in the parameters, in bytes

    auto operator<=>(const HitDescriptor&) const = default;
};

struct HitShaderInfo {
    std::vector<HitDescriptor> descriptors; // by kind and offset, each once
    u32 num_instructions{};
    u32 num_params_bytes{}; // up to the end of the last thing it loads from its parameters
    u32 num_samples{};      // the instructions that read images
    u32 num_loaded{};       // the buffer loads whose V# comes from a constant buffer
    u32 num_unknown{};      // the instructions whose descriptor comes from anywhere else

    [[nodiscard]] u32 Count(HitDescriptor::Kind kind) const;
};

/// Goes through a hit shader's code, up to where it goes back to the shader that called it.
[[nodiscard]] HitShaderInfo ScanHitShader(std::span<const u32> code);

} // namespace Shader::Gcn
