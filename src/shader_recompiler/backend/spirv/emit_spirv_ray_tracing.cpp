// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  The tests of rays that the GPU's image unit has, in the shader itself, and the
//               memory that a thread has of its own.

#include <array>

#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"

namespace Shader::Backend::SPIRV {

Id EmitBvhIntersectRay(EmitContext& ctx, Id tsharp, Id node, Id extent, Id origin, Id direction,
                       Id inv_direction) {
    return ctx.OpFunctionCall(ctx.U32[4], ctx.intersect_ray, tsharp, node, extent, origin,
                              direction, inv_direction);
}

static Id PrivatePointer(EmitContext& ctx, Id index) {
    const Id last{ctx.ConstU32(ctx.info.num_private_dwords - 1)};
    const Id pointer_type{ctx.TypePointer(spv::StorageClass::Private, ctx.U32[1])};
    return ctx.OpAccessChain(pointer_type, ctx.private_memory, ctx.OpUMin(ctx.U32[1], index, last));
}

Id EmitLoadPrivateU32(EmitContext& ctx, Id index) {
    return ctx.OpLoad(ctx.U32[1], PrivatePointer(ctx, index));
}

void EmitWritePrivateU32(EmitContext& ctx, Id index, Id value) {
    ctx.OpStore(PrivatePointer(ctx, index), value);
}

static Id PayloadPointer(EmitContext& ctx, u32 index) {
    const Id type{ctx.TypePointer(spv::StorageClass::IncomingCallableDataKHR, ctx.U32[1])};
    return ctx.OpAccessChain(type, ctx.callable_payload, ctx.ConstU32(index));
}

Id EmitGetPayloadU32(EmitContext& ctx, u32 index) {
    return ctx.OpLoad(ctx.U32[1], PayloadPointer(ctx, index));
}

void EmitSetPayloadU32(EmitContext& ctx, u32 index, Id value) {
    ctx.OpStore(PayloadPointer(ctx, index), value);
}

// What IMAGE_BVH_INTERSECT_RAY gives for a node of the tree, 64 bytes or 128, of these types:
//   0 to 3  A triangle, of the up to four that five vertices make. It gives the distance and the
//           barycentric coordinates over a divisor they share, or an infinite distance.
//   4, 5    Boxes of up to four children, with coordinates of 16 bits or 32. It gives the children
//           whose boxes the ray goes through, from the nearest on, and -1 for the others.
// Other types, and nodes in memory that the GPU doesn't have, give -1.
Id EmitContext::DefineIntersectRay() {
    const Id func_type{TypeFunction(U32[4], U32[4], U32[2], F32[1], F32[3], F32[3], F32[3])};
    const Id func{OpFunction(U32[4], spv::FunctionControlMask::MaskNone, func_type)};
    const Id tsharp{OpFunctionParameter(U32[4])};
    const Id node{OpFunctionParameter(U32[2])};
    const Id extent{OpFunctionParameter(F32[1])};
    const Id origin{OpFunctionParameter(F32[3])};
    const Id direction{OpFunctionParameter(F32[3])};
    const Id inv_direction{OpFunctionParameter(F32[3])};
    Name(func, "intersect_ray");
    AddLabel();

    const Id none{ConstU32(0xFFFFFFFFu)};
    const Id nothing{ConstantComposite(U32[4], none, none, none, none)};
    const Id infinity{Constant(F32[1], std::numeric_limits<f32>::infinity())};
    const auto word = [&](Id vector, u32 index) {
        return OpCompositeExtract(U32[1], vector, index);
    };
    const auto combine = [&](Id low, Id high) {
        return OpBitwiseOr(U64, OpUConvert(U64, low),
                           OpShiftLeftLogical(U64, OpUConvert(U64, high), ConstU32(32U)));
    };

    // The base is in units of 256 bytes, and the node, past its type, of 64.
    const Id sharp1{word(tsharp, 1)};
    const Id base{OpShiftLeftLogical(
        U64, combine(word(tsharp, 0), OpBitwiseAnd(U32[1], sharp1, ConstU32(0xFFU))),
        ConstU32(8U))};
    const Id node_offset{OpShiftLeftLogical(
        U64, combine(OpBitwiseAnd(U32[1], word(node, 0), ConstU32(~7U)), word(node, 1)),
        ConstU32(3U))};
    const Id address{OpIAdd(U64, base, node_offset)};
    const Id node_type{OpBitwiseAnd(U32[1], word(node, 0), ConstU32(7U))};

    const auto return_if = [&](Id condition, auto&& value) {
        const Id then_label{OpLabel()};
        const Id merge_label{OpLabel()};
        OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
        OpBranchConditional(condition, then_label, merge_label);
        AddLabel(then_label);
        OpReturnValue(value());
        AddLabel(merge_label);
    };
    const auto return_nothing = [&] { return nothing; };
    return_if(OpUGreaterThan(U1[1], node_type, ConstU32(5U)), return_nothing);
    const Id pointer{OpFunctionCall(U64, get_bda_pointer, address)};
    return_if(OpIEqual(U1[1], pointer, u64_zero_value), return_nothing);

    const auto load_at = [&](Id source, Id dword) {
        const Id offset{OpUConvert(U64, OpShiftLeftLogical(U32[1], dword, ConstU32(2U)))};
        return OpLoad(U32[1],
                      OpConvertUToPtr(physical_pointer_type_u32, OpIAdd(U64, source, offset)),
                      spv::MemoryAccessMask::Aligned, 4u);
    };
    const auto load = [&](Id source, u32 dword) { return load_at(source, ConstU32(dword)); };

    struct Box {
        Id child;
        Id min;
        Id max;
    };
    const auto test_boxes = [&](const std::array<Box, 4>& boxes) {
        std::array<Id, 4> children;
        std::array<Id, 4> distances;
        const auto component = [&](Id vector, u32 index) {
            return OpCompositeExtract(F32[1], vector, index);
        };
        for (u32 i = 0; i < 4; i++) {
            const auto& box = boxes[i];
            const Id at_min{OpFMul(F32[3], OpFSub(F32[3], box.min, origin), inv_direction)};
            const Id at_max{OpFMul(F32[3], OpFSub(F32[3], box.max, origin), inv_direction)};
            const Id enters{OpNMin(F32[3], at_min, at_max)};
            const Id leaves{OpNMax(F32[3], at_min, at_max)};
            const Id enter{OpNMax(F32[1],
                                  OpNMax(F32[1], component(enters, 0), component(enters, 1)),
                                  OpNMax(F32[1], component(enters, 2), f32_zero_value))};
            // A little further, for what's lost to rounding.
            const Id leave{
                OpFMul(F32[1],
                       OpNMin(F32[1], OpNMin(F32[1], component(leaves, 0), component(leaves, 1)),
                              OpNMin(F32[1], component(leaves, 2), extent)),
                       Constant(F32[1], 1.0000005f))};
            const Id is_hit{OpLogicalAnd(U1[1], OpFOrdLessThanEqual(U1[1], enter, leave),
                                         OpINotEqual(U1[1], box.child, none))};
            children[i] = OpSelect(U32[1], is_hit, box.child, none);
            distances[i] = OpSelect(F32[1], is_hit, enter, infinity);
        }
        const Id is_sorted{OpSLessThan(U1[1], sharp1, u32_zero_value)};
        for (const auto& [a, b] :
             std::array<std::pair<u32, u32>, 5>{{{0, 1}, {2, 3}, {0, 2}, {1, 3}, {1, 2}}}) {
            const Id swaps{OpLogicalAnd(U1[1], is_sorted,
                                        OpFOrdGreaterThan(U1[1], distances[a], distances[b]))};
            const auto swap = [&](Id type, std::array<Id, 4>& values) {
                const Id first{OpSelect(type, swaps, values[b], values[a])};
                values[b] = OpSelect(type, swaps, values[a], values[b]);
                values[a] = first;
            };
            swap(U32[1], children);
            swap(F32[1], distances);
        }
        return OpCompositeConstruct(U32[4], children[0], children[1], children[2], children[3]);
    };
    const auto vec3 = [&](Id x, Id y, Id z) { return OpCompositeConstruct(F32[3], x, y, z); };
    const auto load_vec3 = [&](Id source, Id dword) {
        const auto value = [&](u32 index) {
            return OpBitcast(F32[1], load_at(source, OpIAdd(U32[1], dword, ConstU32(index))));
        };
        const Id x{value(0)};
        const Id y{value(1)};
        const Id z{value(2)};
        return vec3(x, y, z);
    };

    return_if(OpIEqual(U1[1], node_type, ConstU32(4U)), [&] {
        std::array<Box, 4> boxes;
        for (u32 i = 0; i < 4; i++) {
            std::array<Id, 6> values;
            for (u32 j = 0; j < 3; j++) {
                const Id halves{OpUnpackHalf2x16(F32[2], load(pointer, 4 + i * 3 + j))};
                values[j * 2] = OpCompositeExtract(F32[1], halves, 0u);
                values[j * 2 + 1] = OpCompositeExtract(F32[1], halves, 1u);
            }
            boxes[i] = {load(pointer, i), vec3(values[0], values[1], values[2]),
                        vec3(values[3], values[4], values[5])};
        }
        return test_boxes(boxes);
    });

    const Id has_boxes{OpIEqual(U1[1], node_type, ConstU32(5U))};
    const Id boxes_label{OpLabel()};
    const Id triangle_label{OpLabel()};
    OpSelectionMerge(triangle_label, spv::SelectionControlMask::MaskNone);
    OpBranchConditional(has_boxes, boxes_label, triangle_label);
    AddLabel(boxes_label);
    {
        // The other half can be in another page.
        const Id second{
            OpFunctionCall(U64, get_bda_pointer, OpIAdd(U64, address, Constant(U64, u64{64})))};
        return_if(OpIEqual(U1[1], second, u64_zero_value), return_nothing);
        const auto load_bound = [&](u32 dword) {
            std::array<Id, 3> values;
            for (u32 i = 0; i < 3; i++) {
                const u32 at = dword + i;
                values[i] = OpBitcast(F32[1], at < 16 ? load(pointer, at) : load(second, at - 16));
            }
            return vec3(values[0], values[1], values[2]);
        };
        std::array<Box, 4> boxes;
        for (u32 i = 0; i < 4; i++) {
            const Id child{load(pointer, i)};
            const Id min{load_bound(4 + i * 6)};
            const Id max{load_bound(7 + i * 6)};
            boxes[i] = {child, min, max};
        }
        OpReturnValue(test_boxes(boxes));
    }
    AddLabel(triangle_label);

    // The vertices of triangles 0 to 3: 0 1 2, 1 3 2, 2 3 4 and 2 4 0.
    const auto load_vertex = [&](u32 indices) {
        const Id shift{OpShiftLeftLogical(U32[1], node_type, ConstU32(2U))};
        const Id index{OpBitwiseAnd(U32[1], OpShiftRightLogical(U32[1], ConstU32(indices), shift),
                                    ConstU32(15U))};
        const Id dword{OpIMul(U32[1], index, ConstU32(3U))};
        return OpFSub(F32[3], load_vec3(pointer, dword), origin);
    };
    const Id a{load_vertex(0x2210)};
    const Id b{load_vertex(0x4331)};
    const Id c{load_vertex(0x0422)};
    // How much each vertex counts at the hit, over the sum. Two triangles with an edge in common
    // have the same value for it but for its sign, so a ray can't go through between them.
    const std::array<Id, 3> weights{
        OpDot(F32[1], direction, OpCross(F32[3], b, c)),
        OpDot(F32[1], direction, OpCross(F32[3], c, a)),
        OpDot(F32[1], direction, OpCross(F32[3], a, b)),
    };
    const Id divisor{OpFAdd(F32[1], OpFAdd(F32[1], weights[0], weights[1]), weights[2])};
    const Id distance{OpDot(F32[1], a, OpCross(F32[3], b, c))};
    const auto all_of = [&](auto&& compare) {
        const Id first{OpLogicalAnd(U1[1], compare(weights[0]), compare(weights[1]))};
        return OpLogicalAnd(U1[1], first,
                            OpLogicalAnd(U1[1], compare(weights[2]), compare(distance)));
    };
    const Id is_front{
        all_of([&](Id value) { return OpFOrdGreaterThanEqual(U1[1], value, f32_zero_value); })};
    const Id is_back{
        all_of([&](Id value) { return OpFOrdLessThanEqual(U1[1], value, f32_zero_value); })};
    const Id is_hit{OpLogicalAnd(U1[1], OpLogicalOr(U1[1], is_front, is_back),
                                 OpFOrdNotEqual(U1[1], divisor, f32_zero_value))};
    // The last dword has which vertices the two coordinates are of, in 8 bits for each triangle.
    const Id triangle_id{load(pointer, 15)};
    const Id id_shift{OpShiftLeftLogical(U32[1], node_type, ConstU32(3U))};
    const auto coordinate = [&](u32 bit) {
        const Id vertex{OpBitwiseAnd(
            U32[1],
            OpShiftRightLogical(U32[1], triangle_id, OpIAdd(U32[1], id_shift, ConstU32(bit))),
            ConstU32(3U))};
        const Id is_first{OpIEqual(U1[1], vertex, u32_zero_value)};
        const Id is_second{OpIEqual(U1[1], vertex, u32_one_value)};
        return OpBitcast(U32[1], OpSelect(F32[1], is_first, weights[0],
                                          OpSelect(F32[1], is_second, weights[1], weights[2])));
    };
    // The descriptor tells whether it gives the coordinates, or the triangle's number and whether
    // it's hit.
    const Id gives_coordinates{OpINotEqual(
        U1[1], OpBitwiseAnd(U32[1], word(tsharp, 3), ConstU32(1U << 24)), u32_zero_value)};
    const Id third{OpSelect(U32[1], gives_coordinates, coordinate(0), triangle_id)};
    const Id fourth{OpSelect(U32[1], gives_coordinates, coordinate(2),
                             OpSelect(U32[1], is_hit, u32_one_value, u32_zero_value))};
    OpReturnValue(OpCompositeConstruct(
        U32[4], OpBitcast(U32[1], OpSelect(F32[1], is_hit, distance, infinity)),
        OpBitcast(U32[1], OpSelect(F32[1], is_hit, divisor, ConstF32(1.0f))), third, fourth));
    OpFunctionEnd();
    return func;
}

} // namespace Shader::Backend::SPIRV
