// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  The PS5's geometry shaders as Vulkan's mesh shaders: the size of their groups, and
//               whether the device can run them.
//   2026-12-26  Those that take triangles, a wave of them to a group. The lanes of a wave can be a
//               group's threads.

#include <algorithm>
#include "common/alignment.h"
#include "shader_recompiler/info.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_mesh_shader.h"

namespace Vulkan {

std::string_view GetMeshRuntimeInfo(const AmdGpu::Regs& regs, const Instance& instance,
                                    Shader::MeshRuntimeInfo& mesh) {
    if (!instance.IsMeshShaderSupported()) {
        return "the device has no mesh shaders";
    }
    if (!regs.stage_enable.gs_en || regs.stage_enable.gs_fast_launch != 0) {
        return "its groups aren't made of points";
    }
    Shader::MeshInput input;
    switch (regs.primitive_type) {
    case AmdGpu::PrimitiveType::PointList:
        input = Shader::MeshInput::Points;
        break;
    case AmdGpu::PrimitiveType::TriangleList:
        input = Shader::MeshInput::TriangleList;
        break;
    case AmdGpu::PrimitiveType::TriangleStrip:
        input = Shader::MeshInput::TriangleStrip;
        break;
    default:
        return "it takes other primitives than points and triangles";
    }
    if (input == Shader::MeshInput::TriangleStrip && (regs.enable_primitive_restart & 1) != 0) {
        return "its strips may restart";
    }
    if (regs.vgt_gs_out_prim_type != AmdGpu::GsOutputPrimitiveType::TriangleStrip) {
        return "it makes other primitives than triangles";
    }

    const u32 wave_size = regs.stage_enable.gs_w32_en ? 32 : 64;
    const u32 primitives_per_input = regs.ge_ngg_subgrp_cntl.primitive_amplification;
    const u32 vertices_per_input = regs.vgt_gs_max_vert_out;
    if (vertices_per_input == 0) {
        return "it makes no vertices";
    }
    if (primitives_per_input == 0) {
        return "its groups are empty";
    }
    mesh = {
        .input = input,
        .threads_are_lanes = !instance.IsMeshSubgroupSizeSupported(wave_size),
        .shared_memory_size =
            regs.gs_program.settings.gs_lds_size * 128u * static_cast<u32>(sizeof(u32)),
        .item_size = regs.vgt_esgs_ring_itemsize,
    };
    const u32 input_vertices = mesh.VerticesPerPrimitive();
    u32 max_vertices = regs.ge_max_output_per_subgroup;
    u32 primitives = std::min({static_cast<u32>(regs.ge_cntl.primitive_group_size),
                               static_cast<u32>(regs.ge_cntl.vertex_group_size) / input_vertices,
                               max_vertices / vertices_per_input});
    if (input != Shader::MeshInput::Points) {
        // The PS5's groups can be too large for Vulkan, but they work with fewer primitives: one
        // wave's.
        primitives = std::min({primitives, wave_size / input_vertices,
                               wave_size / vertices_per_input, wave_size / primitives_per_input});
        max_vertices = primitives * vertices_per_input;
    }
    if (primitives == 0) {
        return "its groups are empty";
    }
    // Each thread exports a vertex and a primitive at most.
    mesh.input_primitives = primitives;
    mesh.max_vertices = max_vertices;
    mesh.max_primitives = primitives * primitives_per_input;
    mesh.threads = Common::AlignUp(
        std::max({max_vertices, mesh.max_primitives, primitives * input_vertices}), wave_size);
    mesh.shared_memory_size += mesh.LaneMemorySize();

    // The shader is told how many waves a group has in 4 bits.
    constexpr u32 MaxWaves = 15;
    // The counts the group's first wave asks for are in shared memory as well, and its vertices'
    // layers and viewports can be.
    const u32 output_size = (1 + 2 * mesh.max_vertices) * static_cast<u32>(sizeof(u32));
    const auto& limits = instance.GetMeshShaderProperties();
    if (mesh.threads > MaxWaves * wave_size || mesh.threads > limits.maxMeshWorkGroupSize[0] ||
        mesh.threads > limits.maxMeshWorkGroupInvocations ||
        mesh.max_vertices > limits.maxMeshOutputVertices ||
        mesh.max_primitives > limits.maxMeshOutputPrimitives ||
        mesh.shared_memory_size + output_size > limits.maxMeshSharedMemorySize) {
        return "its groups are too large for the device";
    }
    return {};
}

std::string_view FindMeshProgramProblem(const Shader::Info& info, bool wave32,
                                        const Instance& instance) {
    if (info.uses_aliased_shared_memory) {
        return "it uses its shared memory with several types";
    }
    const bool uses_lanes = info.uses_lane_id || info.uses_subgroup_id || info.uses_group_quad ||
                            info.uses_group_shuffle || info.uses_group_ballot ||
                            info.uses_group_vote ||
                            info.loads.GetAny(Shader::IR::Attribute::SubgroupLtMask);
    if (uses_lanes && !instance.IsMeshSubgroupSizeSupported(wave32 ? 32 : 64)) {
        return "the device's mesh shaders can't have as many lanes to a wave";
    }
    return {};
}

} // namespace Vulkan
