// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's vk_pipeline_cache.h: its shader half. Programs are compiled to
//               shader modules for a draw's stages, with their permutations, as shadPS4 does.
//               The PS5's stages are its NGG vertex shader and its pixel shader. The graphics
//               key holds what the stages read; no pipelines, descriptor heap, serialization or
//               shader patches yet.

#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tsl/robin_map.h>

#include "common/small_vector.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace AmdGpu {
struct Oberon;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;

static constexpr u32 MaxShaderStages = static_cast<u32>(Shader::SwStage::NumLogicalStages);

struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = SmallVector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, std::move(spec));
    }
};

// What shadPS4's GraphicsPipelineKey holds for the shader stages: their hashes, and the color
// buffers the pixel shader exports to. The rest comes with the graphics pipelines.
struct GraphicsPipelineKey {
    std::array<size_t, MaxShaderStages> stage_hashes;
    u32 num_color_attachments;
    std::array<Shader::PsColorBuffer, AmdGpu::NUM_COLOR_BUFFERS> color_buffers;
    u32 mrt_mask;
};

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, AmdGpu::Oberon* oberon);
    ~PipelineCache();

    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    /// Compiles the draw's shader stages, as shadPS4's RefreshGraphicsKey does before it makes
    /// a pipeline. False when a stage can't be compiled.
    bool RefreshGraphicsKey();

    using Result = std::tuple<const Shader::Info*, vk::ShaderModule, u64>;
    Result GetProgram(Shader::HwStage hw_stage, Shader::SwStage sw_stage,
                      const Shader::ShaderParams& params, Shader::Backend::Bindings& binding);

    static std::string GetShaderName(Shader::HwStage stage, u64 hash,
                                     std::optional<size_t> perm = {});

    auto& GetProfile() const {
        return profile;
    }

    /// The stages the last draw compiled, by SwStage: null where it had none.
    std::span<const Shader::Info* const, MaxShaderStages> GetStageInfos() const {
        return infos;
    }

    std::span<const vk::ShaderModule, MaxShaderStages> GetStageModules() const {
        return modules;
    }

    /// The shader modules compiled so far, permutations included.
    u32 NumModules() const {
        return num_modules;
    }

private:
    bool RefreshGraphicsStages();

    void DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    std::string_view ext);
    vk::ShaderModule CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                   const std::span<const u32>& code, size_t perm_idx,
                                   Shader::Backend::Bindings& binding);
    const Shader::RuntimeInfo& BuildRuntimeInfo(Shader::HwStage stage, Shader::SwStage l_stage);

private:
    const Instance& instance;
    AmdGpu::Oberon* oberon;
    Shader::Profile profile{};
    Shader::Pools pools;
    tsl::robin_map<size_t, std::unique_ptr<Program>> program_cache;
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    GraphicsPipelineKey graphics_key{};
    u32 num_modules{};
};

} // namespace Vulkan
