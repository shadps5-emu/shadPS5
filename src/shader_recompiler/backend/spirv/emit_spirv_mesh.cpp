// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  A mesh shader's outputs, for the PS5's geometry shader.
//   2026-12-26  Its primitives' layers and viewports.

#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Backend::SPIRV {

Id EmitGetMeshDrawParameter(EmitContext& ctx, u32 parameter) {
    const Id pointer_type{ctx.TypePointer(spv::StorageClass::PushConstant, ctx.U32[1])};
    return ctx.OpLoad(ctx.U32[1],
                      ctx.OpAccessChain(pointer_type, ctx.push_data_block,
                                        ctx.ConstU32(PushData::MeshDrawIndex + parameter)));
}

template <typename Func>
static void EmitIf(EmitContext& ctx, Id condition, Func&& func) {
    const Id body{ctx.OpLabel()};
    const Id merge{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(condition, body, merge);
    ctx.AddLabel(body);
    func();
    ctx.OpBranch(merge);
    ctx.AddLabel(merge);
}

void EmitSetMeshAllocation(EmitContext& ctx, Id allocation) {
    // Only the group's first wave asks, and all of its threads have the same M0.
    const Id thread{ctx.OpLoad(ctx.U32[1], ctx.local_invocation_index)};
    EmitIf(ctx, ctx.OpIEqual(ctx.U1[1], thread, ctx.u32_zero_value),
           [&] { ctx.OpStore(ctx.mesh_allocation, allocation); });
}

void EmitSetMeshPrimitive(EmitContext& ctx, Id primitive) {
    ctx.OpStore(ctx.mesh_primitive, primitive);
}

// The entry point: it runs the guest's shader, and then gives Vulkan the vertex and the primitive
// its thread exported.
Id DefineMeshMain(EmitContext& ctx, Id guest_main) {
    const auto& mesh = ctx.runtime_info.hw.vs.mesh;
    const auto element = [&](Id type, Id array, Id index) {
        return ctx.OpAccessChain(ctx.TypePointer(spv::StorageClass::Output, type), array, index);
    };
    const auto shared_element = [&](Id array, Id index) {
        return ctx.OpAccessChain(ctx.TypePointer(spv::StorageClass::Workgroup, ctx.U32[1]), array,
                                 index);
    };
    const auto field = [&](Id value, u32 offset, u32 count) {
        return ctx.OpBitFieldUExtract(ctx.U32[1], value, ctx.ConstU32(offset), ctx.ConstU32(count));
    };

    const Id main{ctx.OpFunction(ctx.void_id, spv::FunctionControlMask::MaskNone,
                                 ctx.TypeFunction(ctx.void_id))};
    ctx.AddLabel();
    ctx.OpFunctionCall(ctx.void_id, guest_main);

    // The counts are the group's, so its first wave has to have asked for them.
    EmitBarrier(ctx);
    const Id allocation{ctx.OpLoad(ctx.U32[1], ctx.mesh_allocation)};
    const Id vertices{
        ctx.OpUMin(ctx.U32[1], field(allocation, 0, 11), ctx.ConstU32(mesh.max_vertices))};
    const Id primitives{
        ctx.OpUMin(ctx.U32[1], field(allocation, 12, 11), ctx.ConstU32(mesh.max_primitives))};
    ctx.OpSetMeshOutputsEXT(vertices, primitives);

    const Id thread{ctx.OpLoad(ctx.U32[1], ctx.local_invocation_index)};
    EmitIf(ctx, ctx.OpULessThan(ctx.U1[1], thread, vertices), [&] {
        for (const auto& output : ctx.mesh_outputs) {
            ctx.OpStore(element(output.type, output.group, thread),
                        ctx.OpLoad(output.type, output.thread));
        }
        for (const auto& output : ctx.mesh_primitive_outputs) {
            ctx.OpStore(shared_element(output.shared, thread),
                        ctx.OpLoad(ctx.U32[1], output.thread));
        }
    });
    if (!ctx.mesh_primitive_outputs.empty()) {
        EmitBarrier(ctx);
    }
    EmitIf(ctx, ctx.OpULessThan(ctx.U1[1], thread, primitives), [&] {
        // Three vertices of 9 bits, each with an edge flag above it, and the null primitive's bit.
        const Id exported{ctx.OpLoad(ctx.U32[1], ctx.mesh_primitive)};
        const Id is_null{ctx.OpINotEqual(ctx.U1[1], field(exported, 31, 1), ctx.u32_zero_value)};
        // A null primitive's vertices may not be the group's: it's a triangle with no area instead.
        const Id packed{ctx.OpSelect(ctx.U32[1], is_null, ctx.u32_zero_value, exported)};
        const Id indices{ctx.OpCompositeConstruct(ctx.U32[3], field(packed, 0, 9),
                                                  field(packed, 10, 9), field(packed, 20, 9))};
        ctx.OpStore(element(ctx.U32[3], ctx.mesh_indices, thread), indices);
        const Id first{
            ctx.OpUMin(ctx.U32[1], field(packed, 0, 9), ctx.ConstU32(mesh.max_vertices - 1))};
        for (const auto& output : ctx.mesh_primitive_outputs) {
            ctx.OpStore(element(ctx.U32[1], output.group, thread),
                        ctx.OpLoad(ctx.U32[1], shared_element(output.shared, first)));
        }
    });
    ctx.OpReturn();
    ctx.OpFunctionEnd();
    return main;
}

} // namespace Shader::Backend::SPIRV
