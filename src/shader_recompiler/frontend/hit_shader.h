// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  The shaders that run for what a ray hits: what each reads from its parameters.

#pragma once

#include <span>
#include <vector>

#include "common/types.h"
#include "shader_recompiler/frontend/instruction.h"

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

// The VGPRs that a call passes and gives back, and where what's passed has the rest: the address of
// the parameters. Of a shader that decides whether a hit counts, the first of these gives that
// back.
constexpr u32 HitPayloadVgprs = 32;
constexpr u32 HitPayloadParams = HitPayloadVgprs;
constexpr u32 HitPayloadDwords = HitPayloadParams + 2;

/// Decodes a hit shader as a program of its own, which ends where it would go back to the one that
/// called it. What's after that isn't code.
[[nodiscard]] std::vector<GcnInst> DecodeHitShader(std::span<const u32> code);

/// Goes through a hit shader's code, up to where it goes back to the shader that called it.
[[nodiscard]] HitShaderInfo ScanHitShader(std::span<const u32> code);

} // namespace Shader::Gcn
