// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's vk_pipeline_cache.h: its shader half. Programs are compiled to
//               shader modules for a draw's stages, with their permutations, as shadPS4 does. The
//               PS5's stages are its NGG vertex shader and its pixel shader. The graphics key holds
//               what the stages read; no pipelines, descriptor heap, serialization or shader
//               patches yet.
//   2026-12-18  shadPS4's graphics pipelines: the full graphics key, GetGraphicsPipeline, its
//               descriptor heap and Vulkan pipeline cache, and the vertex fetch the pipelines read.
//               No compute pipelines or serialization.
//   2026-12-18  Boost's containers, as in shadPS4.
//   2026-12-23  shadPS4's compute pipelines: GetComputePipeline.
//   2026-12-23  IsGeometryProgram, the PS5's geometry shaders, whose draws are skipped.
//   2026-12-24  Geometry shaders run as mesh shaders; SkipGeometryProgram, for those that can't.
//   2026-12-25  Whether the vertex shader culls its primitives.
//   2026-12-26  JoinHalves.
//   2026-12-30  The shader cache on disk.

#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <tsl/robin_map.h>
#include <tsl/robin_set.h>

#include <boost/container/small_vector.hpp>
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"
#include "video_core/shader_cache_file.h"

namespace AmdGpu {
struct Oberon;
}

namespace Serialization {
struct Archive;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;
class Scheduler;

struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = boost::container::small_vector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, std::move(spec));
    }
};

struct DrawIndirectParams {
    u16 vertex_sgpr_offset;
    u32 instance_sgpr_offset;
    bool is_indirect;
};

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, Scheduler& scheduler, AmdGpu::Oberon* oberon,
                           u32 sparse_page_shift);
    ~PipelineCache();

    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    /// The draw's pipeline, made the first time its key is seen; null if it can't be made.
    const GraphicsPipeline* GetGraphicsPipeline(const DrawIndirectParams params = {});

    /// The dispatch's pipeline, made the first time its key is seen; null if it can't be made.
    const ComputePipeline* GetComputePipeline();

    /// Compiles the draw's shader stages and fills the pipeline key, as shadPS4's
    /// RefreshGraphicsKey does. False when a stage can't be compiled.
    bool RefreshGraphicsKey();

    const GraphicsPipelineKey& GetGraphicsKey() const {
        return graphics_key;
    }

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

    /// The shader modules compiled so far, permutations included, but not those of the disk cache.
    u32 NumModules() const {
        return num_modules;
    }

private:
    bool RefreshGraphicsStages();

    /// Makes one program of the front half of a shader and the back one. Returns false if it can't.
    bool JoinHalves(Shader::ShaderParams& params);

    /// Whether the vertex stage's program is a geometry shader, which runs as a mesh shader.
    bool IsGeometryProgram(const Shader::ShaderParams& params);

    /// Logs once why a geometry shader's draws are skipped.
    void SkipGeometryProgram(const Shader::ShaderParams& params, std::string_view reason);
    void DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    std::string_view ext);
    vk::ShaderModule CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                   const std::span<const u32>& code, size_t perm_idx,
                                   Shader::Backend::Bindings& binding, std::vector<u32>& spv);
    void DestroyModules();

    /// Makes the shaders and pipelines the game had the last time, and saves new ones from then on.
    void OpenDiskCache();
    bool IsThisEnvironment(std::span<const u8> saved) const;
    /// By their stage hashes in the pipelines' keys.
    using CachedModules = std::unordered_map<u64, std::pair<Program*, vk::ShaderModule>>;
    void SaveModule(const Program& program, size_t perm_idx, std::span<const u32> spv);
    bool LoadModule(Serialization::Archive& ar, CachedModules& cached_modules);
    void SaveGraphicsPipeline(const GraphicsPipeline::SerializationSupport& sdata);
    bool LoadGraphicsPipeline(Serialization::Archive& ar, const CachedModules& cached_modules);
    void SaveComputePipeline(const ComputePipelineKey& key, const Shader::Info& info, bool wave32);
    bool LoadComputePipeline(Serialization::Archive& ar, const CachedModules& cached_modules);

    const Shader::RuntimeInfo& BuildRuntimeInfo(Shader::HwStage stage, Shader::SwStage l_stage);

private:
    const Instance& instance;
    Scheduler& scheduler;
    AmdGpu::Oberon* oberon;
    DescriptorHeap desc_heap;
    vk::UniquePipelineCache pipeline_cache;
    Shader::Profile profile{};
    Shader::Pools pools;
    DrawIndirectParams draw_indirect_params{};
    tsl::robin_map<size_t, std::unique_ptr<Program>> program_cache;
    tsl::robin_set<u64> geometry_programs;
    // The programs of shaders in two halves, by both halves' hashes.
    std::unordered_map<u64, std::vector<u32>> joined_programs;
    tsl::robin_set<u64> skipped_geometry_programs;
    // The compute programs seen, and whether their dispatches are skipped.
    tsl::robin_map<u64, bool> skipped_compute_programs;
    Shader::MeshRuntimeInfo mesh_info{};
    // Whether the vertex shader being looked up drops primitives itself.
    bool vertices_cull{};
    tsl::robin_map<GraphicsPipelineKey, std::unique_ptr<GraphicsPipeline>> graphics_pipelines;
    tsl::robin_map<ComputePipelineKey, std::unique_ptr<ComputePipeline>> compute_pipelines;
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    Shader::Gcn::FetchShaderData* fetch_shader{};
    GraphicsPipelineKey graphics_key{};
    u32 num_modules{};
    std::unique_ptr<VideoCore::ShaderCacheFile> disk_cache; // null when it isn't used
};

} // namespace Vulkan
