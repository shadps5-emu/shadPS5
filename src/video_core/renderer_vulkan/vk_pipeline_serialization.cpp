// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The shader cache on disk, after shadPS4's: the shaders and pipelines a game had
//               are made again as it starts. They're in one file, in the order they were made in,
//               so that permutations keep their numbers, and each pipeline has what it was made
//               from.

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/elf_info.h"
#include "common/hash.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/serdes.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/info.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan {

using Serialization::Archive;

namespace {

enum RecordType : u32 {
    Environment,
    ShaderModule,
    GraphicsPipelineRecord,
    ComputePipelineRecord,
};

// What the shaders and pipelines depend on, but for the game's own state.
void WriteEnvironment(Archive& ar, const Instance& instance) {
    ar.WriteList(VideoCore::GetBuildIdentity());
    ar.Write(instance.GetVendorID());
    ar.Write(instance.GetDeviceID());
    ar.Write(instance.GetDriverVersion());
    ar.Write(EmulatorSettings.IsDirectMemoryAccessEnabled());
    ar.Write(EmulatorSettings.IsRayTracingEnabled());
    ar.Write(EmulatorSettings.IsInlineFetchShader());
}

} // namespace

void GraphicsPipeline::SerializationSupport::Serialize(Archive& ar) const {
    ar.WriteList(vertex_attributes);
    ar.WriteList(vertex_bindings);
    ar.WriteList(divisors);
    ar.Write(multisampling);
    ar.WriteList(tcs);
    ar.WriteList(tes);
    ar.WriteList(fragment);
}

bool GraphicsPipeline::SerializationSupport::Deserialize(Archive& ar) {
    ar.ReadList(vertex_attributes);
    ar.ReadList(vertex_bindings);
    ar.ReadList(divisors);
    ar.Read(multisampling);
    // The pipeline sets the sample mask's.
    multisampling.pNext = nullptr;
    multisampling.pSampleMask = nullptr;
    ar.ReadList(tcs);
    ar.ReadList(tes);
    return ar.ReadList(fragment);
}

void PipelineCache::OpenDiskCache() {
    const auto& game = Common::ElfInfo::Instance();
    // The dumps are made as shaders are compiled.
    if (!EmulatorSettings.IsPipelineCacheEnabled() || EmulatorSettings.IsDumpShaders() ||
        !game.IsInitialized() || game.GameSerial().empty()) {
        return;
    }
    disk_cache = std::make_unique<VideoCore::ShaderCacheFile>(
        Common::FS::GetUserPath(Common::FS::PathType::CacheDir), std::string{game.GameSerial()});

    Archive environment;
    WriteEnvironment(environment, instance);
    environment.Write(profile);
    const auto restart = [&] {
        if (disk_cache->Restart()) {
            disk_cache->Append(Environment, environment.Data());
        } else {
            disk_cache.reset();
        }
    };

    if (disk_cache->IsMarked()) {
        LOG_WARNING(Render_Vulkan, "The last run ended while it loaded the shader cache: it's "
                                   "made anew");
        restart();
        if (disk_cache) {
            disk_cache->SetMark(false);
        }
        return;
    }
    const auto first = disk_cache->Next();
    if (!first || first->first != Environment || !IsThisEnvironment(first->second)) {
        LOG_INFO(Render_Vulkan, "{}, a new shader cache is made",
                 first ? "The shader cache is of another build, GPU, driver or setting"
                       : "No shader cache");
        restart();
        return;
    }

    disk_cache->SetMark(true);
    CachedModules cached_modules;
    bool is_good = true;
    while (is_good) {
        auto record = disk_cache->Next();
        if (!record) {
            break;
        }
        Archive ar{std::move(record->second)};
        switch (record->first) {
        case ShaderModule:
            is_good = LoadModule(ar, cached_modules);
            break;
        case GraphicsPipelineRecord:
            is_good = LoadGraphicsPipeline(ar, cached_modules);
            break;
        case ComputePipelineRecord:
            is_good = LoadComputePipeline(ar, cached_modules);
            break;
        default:
            is_good = false;
            break;
        }
    }
    infos.fill(nullptr);
    modules.fill(nullptr);
    runtime_infos = {};
    disk_cache->SetMark(false);

    if (!is_good) {
        LOG_ERROR(Render_Vulkan, "The shader cache is wrong, a new one is made");
        graphics_pipelines.clear();
        compute_pipelines.clear();
        DestroyModules();
        program_cache.clear();
        geometry_programs.clear();
        restart();
        return;
    }
    LOG_INFO(Render_Vulkan, "The shader cache has {} shaders, {} graphics and {} compute pipelines",
             cached_modules.size(), graphics_pipelines.size(), compute_pipelines.size());
    if (!disk_cache->StartWriting()) {
        disk_cache.reset();
    }
}

bool PipelineCache::IsThisEnvironment(std::span<const u8> saved) const {
    Archive now;
    WriteEnvironment(now, instance);
    const auto start = now.Data();
    if (saved.size() != start.size() + sizeof(profile) ||
        !std::ranges::equal(start, saved.first(start.size()))) {
        return false;
    }
    // Not by its bytes, as it has padding.
    Shader::Profile saved_profile;
    std::memcpy(&saved_profile, saved.data() + start.size(), sizeof(saved_profile));
    return saved_profile == profile;
}

void PipelineCache::SaveModule(const Program& program, size_t perm_idx, std::span<const u32> spv) {
    if (!disk_cache) {
        return;
    }
    Archive ar;
    ar.Write(program.info.pgm_hash);
    ar.Write(static_cast<u32>(perm_idx));
    // The permutations share the first one's.
    if (perm_idx == 0) {
        program.info.Serialize(ar);
    }
    program.modules[perm_idx].spec.Serialize(ar);
    ar.WriteList(spv);
    disk_cache->Append(ShaderModule, ar.Data());
}

bool PipelineCache::LoadModule(Archive& ar, CachedModules& cached_modules) {
    u64 hash = 0;
    u32 perm_idx = 0;
    ar.Read(hash);
    ar.Read(perm_idx);
    const auto [it, is_new] = program_cache.try_emplace(hash);
    if (is_new) {
        it.value() = std::make_unique<Program>();
        it.value()->info.Deserialize(ar);
    }
    Program& program = *it.value();
    if (is_new != (perm_idx == 0) || perm_idx != program.modules.size() ||
        program.info.pgm_hash != hash) {
        return false;
    }
    Shader::StageSpecialization spec;
    std::vector<u32> spv;
    spec.Deserialize(ar);
    ar.ReadList(spv);
    if (!ar.IsDone()) {
        return false;
    }
    spec.info = &program.info;
    // As IsGeometryProgram, which doesn't look at programs that are there already.
    if (const auto& runtime = spec.runtime_info;
        runtime.IsMesh() || (runtime.hw_stage == Shader::HwStage::Vertex && runtime.hw.vs.culls)) {
        geometry_programs.insert(hash);
    }
    const auto module = CompileSPV(spv, instance.GetDevice());
    SetObjectName(instance.GetDevice(), module,
                  GetShaderName(program.info.hw_stage, hash, perm_idx));
    program.AddPermut(module, std::move(spec));
    cached_modules.emplace(HashCombine(hash, u64{perm_idx}), std::pair{&program, module});
    return true;
}

void PipelineCache::SaveGraphicsPipeline(const GraphicsPipeline::SerializationSupport& sdata) {
    if (!disk_cache) {
        return;
    }
    Archive ar;
    ar.Write(graphics_key);
    ar.Write(runtime_infos);
    for (const auto* info : infos) {
        // The number of bindings an image has is in its descriptor.
        ar.WriteList(info ? std::span<const u32>{info->flattened_ud_buf} : std::span<const u32>{});
    }
    ar.Write(fetch_shader != nullptr);
    if (fetch_shader) {
        fetch_shader->Serialize(ar);
    }
    sdata.Serialize(ar);
    disk_cache->Append(GraphicsPipelineRecord, ar.Data());
}

bool PipelineCache::LoadGraphicsPipeline(Archive& ar, const CachedModules& cached_modules) {
    GraphicsPipelineKey key;
    ar.Read(key);
    ar.Read(runtime_infos);
    infos.fill(nullptr);
    modules.fill(nullptr);
    for (u32 stage = 0; stage < MaxShaderStages; stage++) {
        std::vector<u32> flat_buffer;
        if (!ar.ReadList(flat_buffer)) {
            return false;
        }
        if (key.stage_hashes[stage] == 0) {
            continue;
        }
        const auto it = cached_modules.find(key.stage_hashes[stage]);
        if (it == cached_modules.end()) {
            return false;
        }
        auto& [program, module] = it->second;
        program->info.flattened_ud_buf = std::move(flat_buffer);
        infos[stage] = &program->info;
        modules[stage] = module;
    }
    bool has_fetch_shader = false;
    Shader::Gcn::FetchShaderData fetch;
    ar.Read(has_fetch_shader);
    if (has_fetch_shader) {
        fetch.Deserialize(ar);
    }
    GraphicsPipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);
    if (!ar.IsDone()) {
        return false;
    }
    const auto [it, is_new] = graphics_pipelines.try_emplace(key);
    if (is_new) {
        it.value() = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, key, *pipeline_cache, infos, runtime_infos,
            has_fetch_shader ? &fetch : nullptr, modules, sdata, true);
    }
    return is_new;
}

void PipelineCache::SaveComputePipeline(const ComputePipelineKey& key, const Shader::Info& info,
                                        bool wave32) {
    if (!disk_cache) {
        return;
    }
    Archive ar;
    ar.Write(key);
    ar.Write(wave32);
    ar.WriteList(info.flattened_ud_buf);
    disk_cache->Append(ComputePipelineRecord, ar.Data());
}

bool PipelineCache::LoadComputePipeline(Archive& ar, const CachedModules& cached_modules) {
    ComputePipelineKey key{};
    bool wave32 = false;
    std::vector<u32> flat_buffer;
    ar.Read(key);
    ar.Read(wave32);
    ar.ReadList(flat_buffer);
    const auto cached = cached_modules.find(key.value);
    if (!ar.IsDone() || cached == cached_modules.end()) {
        return false;
    }
    auto& [program, module] = cached->second;
    program->info.flattened_ud_buf = std::move(flat_buffer);
    const auto [it, is_new] = compute_pipelines.try_emplace(key);
    if (is_new) {
        it.value() =
            std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile,
                                              *pipeline_cache, key, program->info, module, wave32);
    }
    return is_new;
}

} // namespace Vulkan

namespace Shader {

// What the renderer reads once a shader is compiled, but for InfoPersistent.
static constexpr std::array RuntimeFlags = {
    &Info::uses_aliased_shared_memory,
    &Info::uses_lane_id,
    &Info::uses_subgroup_id,
    &Info::uses_group_quad,
    &Info::uses_group_shuffle,
    &Info::uses_group_ballot,
    &Info::uses_group_vote,
};

void Info::Serialize(Serialization::Archive& ar) const {
    // Its lists have their elements in them.
    ar.WriteBytes(static_cast<const InfoPersistent*>(this), sizeof(InfoPersistent));
    ar.Write(loads);
    for (const auto flag : RuntimeFlags) {
        ar.Write(this->*flag);
    }
    srt_info.Serialize(ar);
}

bool Info::Deserialize(Serialization::Archive& ar) {
    ar.ReadBytes(static_cast<InfoPersistent*>(this), sizeof(InfoPersistent));
    // It's in the game's memory, and set when the program is used.
    vertex_fetch = {};
    ar.Read(loads);
    for (const auto flag : RuntimeFlags) {
        ar.Read(this->*flag);
    }
    return srt_info.Deserialize(ar);
}

void PersistentSrtInfo::Serialize(Serialization::Archive& ar) const {
    ar.WriteList(std::span{reinterpret_cast<const u8*>(walker_func), walker_func_size});
    ar.Write(flattened_bufsize_dw);
    ar.WriteList(sharp_program.values);
    ar.WriteList(sharp_program.results);
}

bool PersistentSrtInfo::Deserialize(Serialization::Archive& ar) {
    std::vector<u8> walker;
    if (ar.ReadList(walker) && !walker.empty()) {
        walker_func = RegisterWalkerCode(walker.data(), walker.size());
        walker_func_size = walker.size();
    }
    ar.Read(flattened_bufsize_dw);
    ar.ReadList(sharp_program.values);
    return ar.ReadList(sharp_program.results);
}

void Gcn::FetchShaderData::Serialize(Serialization::Archive& ar) const {
    ar.Write(size);
    ar.WriteList(attributes);
    ar.Write(vertex_offset_sgpr);
    ar.Write(instance_offset_sgpr);
}

bool Gcn::FetchShaderData::Deserialize(Serialization::Archive& ar) {
    ar.Read(size);
    ar.ReadList(attributes);
    ar.Read(vertex_offset_sgpr);
    return ar.Read(instance_offset_sgpr);
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    ar.Write(runtime_info);
    ar.Write(bitset);
    fetch_shader_data.Serialize(ar);
    ar.WriteList(vs_attribs);
    ar.WriteList(buffers);
    ar.WriteList(images);
    ar.WriteList(fmasks);
    ar.WriteList(samplers);
    ar.Write(start);
}

bool StageSpecialization::Deserialize(Serialization::Archive& ar) {
    ar.Read(runtime_info);
    ar.Read(bitset);
    fetch_shader_data.Deserialize(ar);
    ar.ReadList(vs_attribs);
    ar.ReadList(buffers);
    ar.ReadList(images);
    ar.ReadList(fmasks);
    ar.ReadList(samplers);
    return ar.Read(start);
}

} // namespace Shader
