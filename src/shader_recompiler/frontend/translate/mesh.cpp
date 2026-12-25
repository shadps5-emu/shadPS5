// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  The start and vertex fetch of the PS5's geometry shader, run as a mesh shader.
//   2026-12-26  One that takes triangles.

#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/resource.h"

namespace Shader::Gcn {

// The registers the PS5 starts a geometry shader's waves with. Each group takes some of the draw's
// primitives, one for each of its first threads, and their vertices, one for each as well: a vertex
// of two primitives is there twice. A row of groups is an instance.
void Translator::EmitMeshPrologue() {
    const auto& mesh = runtime_info.hw.vs.mesh;
    const u32 wave_size = runtime_info.props.wave32 ? 32 : 64;
    const u32 num_waves = mesh.threads / wave_size;
    const auto saturating_sub = [this](const IR::U32& lhs, const IR::U32& rhs) {
        return IR::U32{ir.ISub(lhs, ir.UMin(lhs, rhs))};
    };

    const IR::U32 thread = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex);
    const u32 vertices_per_primitive = mesh.VerticesPerPrimitive();
    const IR::U32 first_primitive =
        ir.IMul(ir.GetAttributeU32(IR::Attribute::WorkgroupId, 0), ir.Imm32(mesh.input_primitives));
    const IR::U32 primitives = ir.UMin(
        saturating_sub(ir.GetMeshDrawParameter(MeshDrawParameter::PrimitiveCount), first_primitive),
        ir.Imm32(mesh.input_primitives));
    const IR::U32 vertices = ir.IMul(primitives, ir.Imm32(vertices_per_primitive));
    const IR::U32 wave = ir.ShiftRightLogical(thread, ir.Imm32(wave_size == 32 ? 5u : 6u));
    const auto of_wave = [&](const IR::U32& count) {
        return ir.UMin(saturating_sub(count, ir.IMul(wave, ir.Imm32(wave_size))),
                       ir.Imm32(wave_size));
    };

    // s2 has the group's vertex count in bits 12 to 20 and its primitive count in 22 to 30; s3 the
    // wave's in bits 0 to 7 and 8 to 15, the wave's number in 24 to 27 and how many there are in 28
    // to 31.
    ir.SetScalarReg(IR::ScalarReg::S2,
                    ir.BitwiseOr(ir.ShiftLeftLogical(vertices, ir.Imm32(12u)),
                                 ir.ShiftLeftLogical(primitives, ir.Imm32(22u))));
    ir.SetScalarReg(
        IR::ScalarReg::S3,
        ir.BitwiseOr(
            ir.BitwiseOr(of_wave(vertices), ir.ShiftLeftLogical(of_wave(primitives), ir.Imm32(8u))),
            ir.BitwiseOr(ir.ShiftLeftLogical(wave, ir.Imm32(24u)), ir.Imm32(num_waves << 28))));

    // The halves of v0 and v1 have where the primitive's vertices are in the ring, and v2 its
    // number.
    const auto ring_offset = [&](u32 corner) {
        const IR::U32 vertex =
            ir.IAdd(ir.IMul(thread, ir.Imm32(vertices_per_primitive)), ir.Imm32(corner));
        return IR::U32{ir.IMul(vertex, ir.Imm32(mesh.item_size))};
    };
    if (mesh.input == MeshInput::Points) {
        ir.SetVectorReg(IR::VectorReg::V0, ring_offset(0));
        ir.SetVectorReg(IR::VectorReg::V1, ir.Imm32(0u));
    } else {
        ir.SetVectorReg(
            IR::VectorReg::V0,
            ir.BitwiseOr(ring_offset(0), ir.ShiftLeftLogical(ring_offset(1), ir.Imm32(16u))));
        ir.SetVectorReg(IR::VectorReg::V1, ring_offset(2));
    }
    ir.SetVectorReg(IR::VectorReg::V2, ir.IAdd(first_primitive, thread));

    // The thread's vertex is one of the draw's.
    IR::U32 point;
    if (mesh.input == MeshInput::Points) {
        point = ir.IAdd(first_primitive, thread);
    } else {
        const IR::U32 local_primitive{ir.IDiv(thread, ir.Imm32(3u))};
        const IR::U32 corner{ir.ISub(thread, ir.IMul(local_primitive, ir.Imm32(3u)))};
        const IR::U32 primitive = ir.IAdd(first_primitive, local_primitive);
        if (mesh.input == MeshInput::TriangleList) {
            point = ir.IAdd(ir.IMul(primitive, ir.Imm32(3u)), corner);
        } else {
            // Every other triangle of a strip has its last two vertices the other way around.
            const IR::U1 is_odd =
                ir.INotEqual(ir.BitwiseAnd(primitive, ir.Imm32(1u)), ir.Imm32(0u));
            const IR::U1 is_first = ir.IEqual(corner, ir.Imm32(0u));
            const IR::U32 swapped{ir.Select(is_first, corner, ir.ISub(ir.Imm32(3u), corner))};
            point = ir.IAdd(primitive, IR::U32{ir.Select(is_odd, swapped, corner)});
        }
    }

    // v5 has the vertex's index and v8 the instance's. A draw's indices are 2 or 4 bytes.
    const u32 index_buffer = static_cast<u32>(info.buffers.size());
    info.buffers.push_back(BufferResource{
        .used_types = IR::Type::U32,
        .buffer_type = BufferType::IndexBuffer,
    });
    const IR::U32 index_size = ir.GetMeshDrawParameter(MeshDrawParameter::IndexSize);
    const IR::U32 index_address = ir.IAdd(ir.GetMeshDrawParameter(MeshDrawParameter::IndexOffset),
                                          ir.IMul(point, index_size));
    const IR::U32 index_dword{ir.LoadBufferU32(
        1, ir.Imm32(index_buffer), ir.ShiftRightLogical(index_address, ir.Imm32(2u)), {})};
    const IR::U32 index = ir.BitFieldExtract(
        index_dword, ir.ShiftLeftLogical(ir.BitwiseAnd(index_address, ir.Imm32(3u)), ir.Imm32(3u)),
        ir.ShiftLeftLogical(index_size, ir.Imm32(3u)));
    const IR::U32 vertex{ir.Select(ir.IEqual(index_size, ir.Imm32(0u)), point, index)};
    ir.SetVectorReg(IR::VectorReg::V5,
                    ir.IAdd(vertex, ir.GetMeshDrawParameter(MeshDrawParameter::VertexOffset)));
    ir.SetVectorReg(IR::VectorReg::V8,
                    ir.IAdd(ir.GetAttributeU32(IR::Attribute::WorkgroupId, 1),
                            ir.GetMeshDrawParameter(MeshDrawParameter::InstanceOffset)));
}

// The four components of one of the vertex fetch's attributes, out of the game's buffer.
IR::Value Translator::LoadMeshAttribute(const IR::U32& index, u32 attribute) {
    const auto it = std::ranges::find_if(info.buffers, [&](const BufferResource& buffer) {
        return buffer.buffer_type == BufferType::VertexAttribute &&
               buffer.vertex_attribute == attribute;
    });
    const u32 binding = static_cast<u32>(std::distance(info.buffers.begin(), it));
    if (it == info.buffers.end()) {
        info.buffers.push_back(BufferResource{
            .used_types = IR::Type::U32 | IR::Type::F32 | IR::Type::U16 | IR::Type::U8,
            .buffer_type = BufferType::VertexAttribute,
            .vertex_attribute = static_cast<u8>(attribute),
            .is_formatted = true,
        });
    }
    const auto buffer = info.buffers[binding].GetSharp(info);
    const u32 shift = Optimization::BufferFormatAddressShift(buffer.GetDataFmt());
    const IR::U32 address =
        ir.ShiftRightLogical(ir.IMul(index, ir.Imm32(buffer.GetStride())), ir.Imm32(shift));
    IR::BufferInstInfo buffer_info{};
    buffer_info.index_enable.Assign(1);
    buffer_info.typed.Assign(1);
    buffer_info.inst_data_fmt.Assign(AmdGpu::DataFormat::FormatInvalid);
    buffer_info.pc.Assign(pc);
    return ir.LoadBufferFormat(ir.Imm32(binding), address, buffer_info);
}

} // namespace Shader::Gcn
