// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  What a shader that's called for a ray's hit reads by descriptors that are only
//   known
//               when it runs: the formats of buffers. Images aren't read yet. Each of its threads
//               is a wave of its own.

#include <array>

#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"
#include "video_core/amdgpu/pixel_format.h"

namespace Shader::Optimization {

namespace {

using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;

// The formats that vertices have, other than four times 8 bits unorm, which is what's taken for a
// format that isn't here.
constexpr std::array VertexFormats = {
    AmdGpu::Gfx10FormatInfo{DataFormat::Format8_8_8_8, NumberFormat::Snorm},
    AmdGpu::Gfx10FormatInfo{DataFormat::Format16_16, NumberFormat::Float},
    AmdGpu::Gfx10FormatInfo{DataFormat::Format16_16, NumberFormat::Unorm},
    AmdGpu::Gfx10FormatInfo{DataFormat::Format16_16, NumberFormat::Snorm},
    AmdGpu::Gfx10FormatInfo{DataFormat::Format16_16_16_16, NumberFormat::Snorm},
    AmdGpu::Gfx10FormatInfo{DataFormat::Format16_16_16_16, NumberFormat::Float},
    AmdGpu::Gfx10FormatInfo{DataFormat::Format32_32, NumberFormat::Float},
};

constexpr u32 FormatNumber(const AmdGpu::Gfx10FormatInfo& info) {
    for (u32 i = 1; i < 128; i++) {
        const auto format = AmdGpu::Gfx10Format(i);
        if (format.data_format == info.data_format && format.num_format == info.num_format) {
            return i;
        }
    }
    return 0;
}
static_assert(FormatNumber(VertexFormats[0]) != 0 && FormatNumber(VertexFormats[1]) != 0 &&
              FormatNumber(VertexFormats[2]) != 0 && FormatNumber(VertexFormats[3]) != 0 &&
              FormatNumber(VertexFormats[4]) != 0 && FormatNumber(VertexFormats[5]) != 0 &&
              FormatNumber(VertexFormats[6]) != 0);

// The format is in the V#'s last dword. All of these have what they lack as 0 0 0 1.
void LowerFormattedLoad(IR::Block& block, IR::Inst& inst) {
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    const IR::Inst* handle = inst.Arg(0).Inst();
    auto info = inst.Flags<IR::BufferInstInfo>();
    info.typed.Assign(false);
    const IR::Value raw = ir.LoadBufferU32(2, inst.Arg(0), inst.Arg(1), info);
    const IR::U32 low{ir.CompositeExtract(raw, 0)};
    const IR::U32 high{ir.CompositeExtract(raw, 1)};
    const IR::U32 format = ir.BitFieldExtract(IR::U32{handle->Arg(3)}, ir.Imm32(12u), ir.Imm32(7u));

    std::array<IR::F32, 4> result;
    const IR::Value unorm = ir.Unpack4x8(NumberFormat::Unorm, low);
    for (u32 i = 0; i < 4; i++) {
        result[i] = IR::F32{ir.CompositeExtract(unorm, i)};
    }
    for (const auto& entry : VertexFormats) {
        const IR::U1 is_format = ir.IEqual(format, ir.Imm32(FormatNumber(entry)));
        std::array<IR::F32, 4> values = {ir.Imm32(0.0f), ir.Imm32(0.0f), ir.Imm32(0.0f),
                                         ir.Imm32(1.0f)};
        const auto extract = [&](const IR::Value& unpacked, u32 count, u32 first) {
            for (u32 i = 0; i < count; i++) {
                values[first + i] = IR::F32{ir.CompositeExtract(unpacked, i)};
            }
        };
        switch (entry.data_format) {
        case DataFormat::Format8_8_8_8:
            extract(ir.Unpack4x8(entry.num_format, low), 4, 0);
            break;
        case DataFormat::Format16_16:
            extract(ir.Unpack2x16(entry.num_format, low), 2, 0);
            break;
        case DataFormat::Format16_16_16_16:
            extract(ir.Unpack2x16(entry.num_format, low), 2, 0);
            extract(ir.Unpack2x16(entry.num_format, high), 2, 2);
            break;
        case DataFormat::Format32_32:
            values[0] = ir.BitCast<IR::F32>(low);
            values[1] = ir.BitCast<IR::F32>(high);
            break;
        default:
            UNREACHABLE();
        }
        for (u32 i = 0; i < 4; i++) {
            result[i] = IR::F32{ir.Select(is_format, values[i], result[i])};
        }
    }
    inst.ReplaceUsesWithAndRemove(
        ir.CompositeConstruct(result[0], result[1], result[2], result[3]));
}

} // namespace

void LowerHitShaderPass(IR::Program& program) {
    for (IR::Block* const block : program.blocks) {
        for (auto it = block->begin(); it != block->end();) {
            IR::Inst& inst = *it++;
            IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};
            switch (inst.GetOpcode()) {
            case IR::Opcode::LoadBufferFormatF32:
                LowerFormattedLoad(*block, inst);
                break;
            case IR::Opcode::ImageSampleRaw:
            case IR::Opcode::ImageRead: {
                // TODO: The textures, whose descriptors come with a call's parameters.
                const IR::F32 half = ir.Imm32(0.5f);
                inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(half, half, half, half));
                break;
            }
            case IR::Opcode::ImageQueryDimensions: {
                const IR::U32 one = ir.Imm32(1u);
                inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(one, one, one, one));
                break;
            }
            default:
                break;
            }
        }
    }
}

void LowerHitShaderWavePass(IR::Program& program) {
    for (IR::Block* const block : program.blocks) {
        for (auto it = block->begin(); it != block->end();) {
            IR::Inst& inst = *it++;
            IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};
            switch (inst.GetOpcode()) {
            case IR::Opcode::Ballot: {
                const IR::U32 low{ir.Select(IR::U1{inst.Arg(0)}, ir.Imm32(1u), ir.Imm32(0u))};
                inst.ReplaceUsesWithAndRemove(
                    ir.PackUint2x32(ir.CompositeConstruct(low, ir.Imm32(0u))));
                break;
            }
            case IR::Opcode::InverseBallot: {
                const IR::U32 low{ir.CompositeExtract(ir.UnpackUint2x32(IR::U64{inst.Arg(0)}), 0)};
                inst.ReplaceUsesWithAndRemove(
                    ir.INotEqual(ir.BitwiseAnd(low, ir.Imm32(1u)), ir.Imm32(0u)));
                break;
            }
            case IR::Opcode::ReadFirstLane:
            case IR::Opcode::GroupAny:
                inst.ReplaceUsesWithAndRemove(inst.Arg(0));
                break;
            case IR::Opcode::LaneId:
                inst.ReplaceUsesWithAndRemove(ir.Imm32(0u));
                break;
            default:
                break;
            }
        }
    }
}

} // namespace Shader::Optimization
