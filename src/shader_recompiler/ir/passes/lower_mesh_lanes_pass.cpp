// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-26  The lanes of a mesh shader's waves as its group's threads. Vulkan's subgroups can
//               be smaller than the PS5's waves, so what the lanes tell each other goes through the
//               memory the group shares.

#include <vector>

#include "common/assert.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Optimization {

namespace {

// The blocks all of the group's threads run, where they can wait for each other: the ones outside
// of any condition or loop.
std::vector<IR::Block*> FindCommonBlocks(const IR::Program& program) {
    using Type = IR::AbstractSyntaxNode::Type;
    std::vector<IR::Block*> blocks;
    u32 depth = 0;
    for (const IR::AbstractSyntaxNode& node : program.syntax_list) {
        switch (node.type) {
        case Type::If:
        case Type::Loop:
            depth++;
            break;
        case Type::EndIf:
        case Type::Repeat:
            depth--;
            break;
        case Type::Block:
            if (depth == 0) {
                blocks.push_back(node.data.block);
            }
            break;
        default:
            break;
        }
    }
    return blocks;
}

// Stands for an instruction with others put before it. Each thread has a dword of the shared memory
// after the game's.
class LaneLowering {
public:
    LaneLowering(IR::Inst& inst, const MeshRuntimeInfo& mesh, u32 wave_size_)
        : ir{*inst.GetParent(), IR::Block::InstructionList::s_iterator_to(inst)},
          base{mesh.shared_memory_size - mesh.LaneMemorySize()}, wave_size{wave_size_},
          thread{ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex)} {}

    IR::U32 Lane() {
        return ir.BitwiseAnd(thread, ir.Imm32(wave_size - 1));
    }

    // The value the wave's lane has.
    IR::U32 Read(const IR::U32& value, const IR::U32& lane) {
        ir.Barrier();
        Store(thread, value);
        ir.Barrier();
        const IR::U32 result =
            Load(ir.IAdd(FirstThread(), ir.BitwiseAnd(lane, ir.Imm32(wave_size - 1))));
        ir.Barrier();
        return result;
    }

    // A bit for each of the wave's lanes.
    IR::U64 Ballot(const IR::U1& bit) {
        ir.Barrier();
        Store(thread, ir.Imm32(0u));
        ir.Barrier();
        const IR::U32 lane = Lane();
        const IR::U32 half = ir.ShiftRightLogical(lane, ir.Imm32(5u));
        const IR::U32 mask =
            ir.ShiftLeftLogical(IR::U32{ir.Select(bit, ir.Imm32(1u), ir.Imm32(0u))},
                                ir.BitwiseAnd(lane, ir.Imm32(31u)));
        void(ir.SharedAtomicOr(Address(ir.IAdd(FirstThread(), half)), IR::U32U64{mask}, false));
        ir.Barrier();
        const IR::U32 low = Load(FirstThread());
        const IR::U32 high =
            wave_size == 64 ? Load(ir.IAdd(FirstThread(), ir.Imm32(1u))) : ir.Imm32(0u);
        ir.Barrier();
        return IR::U64{ir.PackUint2x32(ir.CompositeConstruct(low, high))};
    }

    IR::U1 InverseBallot(const IR::U64& mask) {
        const IR::Value halves = ir.UnpackUint2x32(mask);
        const IR::U32 low{ir.CompositeExtract(halves, 0)};
        const IR::U32 high{ir.CompositeExtract(halves, 1)};
        const IR::U32 half{ir.Select(IsLow(), low, high)};
        return ir.INotEqual(
            ir.BitFieldExtract(half, ir.BitwiseAnd(Lane(), ir.Imm32(31u)), ir.Imm32(1u)),
            ir.Imm32(0u));
    }

    // A half of the mask with the lanes before this one.
    IR::U32 LanesBefore(u32 half) {
        const IR::U32 before = ir.ISub(
            ir.ShiftLeftLogical(ir.Imm32(1u), ir.BitwiseAnd(Lane(), ir.Imm32(31u))), ir.Imm32(1u));
        return IR::U32{half == 0 ? ir.Select(IsLow(), before, ir.Imm32(~0u))
                                 : ir.Select(IsLow(), ir.Imm32(0u), before)};
    }

private:
    IR::U1 IsLow() {
        return ir.ILessThan(Lane(), ir.Imm32(32u), false);
    }

    // The thread that has the wave's first lane.
    IR::U32 FirstThread() {
        return ir.BitwiseAnd(thread, ir.Imm32(~(wave_size - 1)));
    }

    IR::U32 Address(const IR::U32& slot) {
        return ir.IAdd(ir.ShiftLeftLogical(slot, ir.Imm32(2u)), ir.Imm32(base));
    }

    IR::U32 Load(const IR::U32& slot) {
        return IR::U32{ir.LoadShared(32, false, Address(slot), false)};
    }

    void Store(const IR::U32& slot, const IR::U32& value) {
        ir.WriteShared(32, value, Address(slot), false);
    }

    IR::IREmitter ir;
    u32 base;
    u32 wave_size;
    IR::U32 thread;
};

// Two dwords for the 64 bits an instruction reads or writes: Vulkan's mesh shaders don't share
// their memory's dwords with other types.
void SplitSharedMemoryAccess(IR::Inst& inst) {
    IR::IREmitter ir{*inst.GetParent(), IR::Block::InstructionList::s_iterator_to(inst)};
    const IR::U32 low_address{inst.Arg(0)};
    const IR::U32 high_address = ir.IAdd(low_address, ir.Imm32(4u));
    if (inst.GetOpcode() == IR::Opcode::LoadSharedU64) {
        const IR::Value low = ir.LoadShared(32, false, low_address);
        const IR::Value high = ir.LoadShared(32, false, high_address);
        inst.ReplaceUsesWithAndRemove(ir.PackUint2x32(ir.CompositeConstruct(low, high)));
    } else {
        const IR::Value halves = ir.UnpackUint2x32(IR::U64{inst.Arg(1)});
        ir.WriteShared(32, ir.CompositeExtract(halves, 0), low_address);
        ir.WriteShared(32, ir.CompositeExtract(halves, 1), high_address);
        inst.Invalidate();
    }
}

} // namespace

void LowerMeshLanesPass(IR::Program& program, const RuntimeInfo& runtime_info) {
    if (!runtime_info.IsMesh()) {
        return;
    }
    for (IR::Block* const block : program.blocks) {
        std::vector<IR::Inst*> accesses;
        for (IR::Inst& inst : block->Instructions()) {
            if ((inst.GetOpcode() == IR::Opcode::LoadSharedU64 ||
                 inst.GetOpcode() == IR::Opcode::WriteSharedU64) &&
                !inst.Flags<SharedMemory::Flags>().is_gds) {
                accesses.push_back(&inst);
            }
        }
        for (IR::Inst* const inst : accesses) {
            SplitSharedMemoryAccess(*inst);
        }
    }
    if (!runtime_info.hw.vs.mesh.threads_are_lanes) {
        return;
    }
    const auto& mesh = runtime_info.hw.vs.mesh;
    const u32 wave_size = runtime_info.props.wave32 ? 32 : 64;
    const auto common_blocks = FindCommonBlocks(program);
    for (IR::Block* const block : program.blocks) {
        const bool is_common = std::ranges::contains(common_blocks, block);
        std::vector<IR::Inst*> worklist;
        for (IR::Inst& inst : block->Instructions()) {
            worklist.push_back(&inst);
        }
        for (IR::Inst* const inst : worklist) {
            switch (inst->GetOpcode()) {
            case IR::Opcode::LaneId:
                inst->ReplaceUsesWithAndRemove(LaneLowering{*inst, mesh, wave_size}.Lane());
                break;
            case IR::Opcode::InverseBallot:
                inst->ReplaceUsesWithAndRemove(
                    LaneLowering{*inst, mesh, wave_size}.InverseBallot(IR::U64{inst->Arg(0)}));
                break;
            case IR::Opcode::GetAttributeU32:
                if (inst->Arg(0).Attribute() == IR::Attribute::SubgroupLtMask) {
                    inst->ReplaceUsesWithAndRemove(
                        LaneLowering{*inst, mesh, wave_size}.LanesBefore(inst->Arg(1).U32()));
                }
                break;
            // The others need all of the threads. Without them they're left as they are, and the
            // shader doesn't run.
            case IR::Opcode::Ballot:
                if (is_common) {
                    inst->ReplaceUsesWithAndRemove(
                        LaneLowering{*inst, mesh, wave_size}.Ballot(IR::U1{inst->Arg(0)}));
                }
                break;
            case IR::Opcode::ReadLane:
            case IR::Opcode::Shuffle:
                if (is_common) {
                    inst->ReplaceUsesWithAndRemove(LaneLowering{*inst, mesh, wave_size}.Read(
                        IR::U32{inst->Arg(0)}, IR::U32{inst->Arg(1)}));
                }
                break;
            case IR::Opcode::SubgroupBarrier: {
                // The wave's lanes run together.
                IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(*inst)};
                if (is_common) {
                    ir.Barrier();
                } else {
                    ir.WorkgroupMemoryBarrier();
                }
                inst->Invalidate();
                break;
            }
            default:
                break;
            }
        }
    }
}

} // namespace Shader::Optimization
