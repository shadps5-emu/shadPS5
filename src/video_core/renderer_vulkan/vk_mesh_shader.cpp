// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  The PS5's geometry shaders as Vulkan's mesh shaders: the size of their groups, and
//               whether the device can run them.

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
    if (regs.primitive_type != AmdGpu::PrimitiveType::PointList) {
        return "it takes other primitives than points";
    }
    if (regs.vgt_gs_out_prim_type != AmdGpu::GsOutputPrimitiveType::TriangleStrip) {
        return "it makes other primitives than triangles";
    }

    const u32 max_vertices = regs.ge_max_output_per_subgroup;
    const u32 vertices_per_point = regs.vgt_gs_max_vert_out;
    if (vertices_per_point == 0) {
        return "it makes no vertices";
    }
    const u32 points = std::min({static_cast<u32>(regs.ge_cntl.primitive_group_size),
                                 static_cast<u32>(regs.ge_cntl.vertex_group_size),
                                 max_vertices / vertices_per_point});
    const u32 max_primitives = points * regs.ge_ngg_subgrp_cntl.primitive_amplification;
    if (max_primitives == 0) {
        return "its groups are empty";
    }
    const u32 wave_size = regs.stage_enable.gs_w32_en ? 32 : 64;
    mesh = {
        // Each thread exports a vertex and a primitive at most.
        .threads = Common::AlignUp(std::max(max_vertices, max_primitives), wave_size),
        .points = points,
        .max_vertices = max_vertices,
        .max_primitives = max_primitives,
        .shared_memory_size =
            regs.gs_program.settings.gs_lds_size * 128u * static_cast<u32>(sizeof(u32)),
        .item_size = regs.vgt_esgs_ring_itemsize,
    };

    // The shader is told how many waves a group has in 4 bits.
    constexpr u32 MaxWaves = 15;
    // The counts the group's first wave asks for are in shared memory as well.
    constexpr u32 AllocationSize = sizeof(u32);
    const auto& limits = instance.GetMeshShaderProperties();
    if (mesh.threads > MaxWaves * wave_size || mesh.threads > limits.maxMeshWorkGroupSize[0] ||
        mesh.threads > limits.maxMeshWorkGroupInvocations ||
        mesh.max_vertices > limits.maxMeshOutputVertices ||
        mesh.max_primitives > limits.maxMeshOutputPrimitives ||
        mesh.shared_memory_size + AllocationSize > limits.maxMeshSharedMemorySize) {
        return "its groups are too large for the device";
    }
    return {};
}

std::string_view FindMeshProgramProblem(const Shader::Info& info, bool wave32,
                                        const Instance& instance) {
    if (info.stores.GetAny(Shader::IR::Attribute::RenderTargetIndex) ||
        info.stores.GetAny(Shader::IR::Attribute::ViewportIndex)) {
        return "it chooses its primitives' layers or viewports";
    }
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
