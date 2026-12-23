// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-23  The PS5's lane masks of 32 lanes too, which the translator reads twice into 64
//               bits.

#include <unordered_map>
#include <vector>

#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/expression_elimination.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {

static void FoldCompositeConstruct(IR::Inst& inst, IR::Opcode extract) {
    IR::Value result{};
    for (size_t i = 0; i < inst.NumArgs(); ++i) {
        const IR::Value value{inst.Arg(i)};
        if (value.IsImmediate()) {
            return;
        }
        IR::Inst* const inst = value.Inst();
        if (inst->GetOpcode() != extract || inst->Arg(1).U32() != i) {
            return;
        }

        if (result.IsEmpty()) {
            result = inst->Arg(0);
        } else if (result != inst->Arg(0)) {
            return;
        }
    }
    inst.ReplaceUsesWithAndRemove(result);
}

static void FoldInverseFunc(IR::Inst& inst, IR::Opcode reverse) {
    const IR::Value value{inst.Arg(0)};
    if (value.IsImmediate()) {
        return;
    }
    IR::Inst* const arg_inst{value.Inst()};
    if (arg_inst->GetOpcode() == reverse) {
        inst.ReplaceUsesWithAndRemove(arg_inst->Arg(0));
        return;
    }
}

static void TrySimplifyInst(IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::PackUint2x32:
        return FoldInverseFunc(inst, IR::Opcode::UnpackUint2x32);
    case IR::Opcode::CompositeConstructU32x2:
        return FoldCompositeConstruct(inst, IR::Opcode::CompositeExtractU32x2);
    case IR::Opcode::CompositeConstructU32x3:
        return FoldCompositeConstruct(inst, IR::Opcode::CompositeExtractU32x3);
    case IR::Opcode::CompositeConstructU32x4:
        return FoldCompositeConstruct(inst, IR::Opcode::CompositeExtractU32x4);
    default:
        break;
    }
}

// The 32 bits a mask of a wave of 32 lanes has twice, or empty.
static IR::Value FindMask32(const IR::Inst& pack) {
    if (pack.GetOpcode() != IR::Opcode::PackUint2x32 || pack.Arg(0).IsImmediate()) {
        return {};
    }
    const IR::Inst& pair = *pack.Arg(0).Inst();
    if (pair.GetOpcode() != IR::Opcode::CompositeConstructU32x2 || pair.Arg(0) != pair.Arg(1)) {
        return {};
    }
    return pair.Arg(0);
}

// The ballot whose low half the value is, or null.
static IR::Inst* FindBallot32(const IR::Inst& extract) {
    if (extract.GetOpcode() != IR::Opcode::CompositeExtractU32x2 || extract.Arg(1).U32() != 0 ||
        extract.Arg(0).IsImmediate()) {
        return nullptr;
    }
    const IR::Inst& unpack = *extract.Arg(0).Inst();
    if (unpack.GetOpcode() != IR::Opcode::UnpackUint2x32 || unpack.Arg(0).IsImmediate()) {
        return nullptr;
    }
    IR::Inst* const ballot = unpack.Arg(0).Inst();
    return ballot->GetOpcode() == IR::Opcode::Ballot ? ballot : nullptr;
}

// A lane's bit of a mask of 32 bits, where the ways to make one are looked through: from a ballot,
// a constant, or others with logic, a select or a phi. Each is done once, before the instruction it
// stands for, and what it takes goes to the worklist.
static bool SimplifyMask32(IR::Inst* inst, const IR::Value& mask, std::vector<IR::Inst*>& worklist,
                           std::unordered_map<IR::Inst*, IR::Value>& inst_map) {
    if (mask.IsImmediate()) {
        if (mask.U32() != 0 && mask.U32() != std::numeric_limits<u32>::max()) {
            return false;
        }
        inst->ReplaceUsesWithAndRemove(IR::Value{mask.U32() != 0});
        return true;
    }
    IR::Inst* const prod = mask.Inst();
    if (IR::Inst* const ballot = FindBallot32(*prod)) {
        inst->ReplaceUsesWithAndRemove(ballot->Arg(0));
        return true;
    }

    const auto lane_bit = [&](IR::IREmitter& ir, const IR::Value& value) {
        const IR::U32 bits{value};
        const IR::U1 bit = ir.InverseBallot(ir.PackUint2x32(ir.CompositeConstruct(bits, bits)));
        worklist.push_back(bit.Inst());
        return bit;
    };
    const auto insert_point = IR::Block::InstructionList::s_iterator_to(*prod);
    IR::Block* const block = prod->GetParent();
    IR::IREmitter ir{*block, insert_point};
    const auto it = inst_map.find(prod);
    IR::Value result = it != inst_map.end() ? it->second : IR::Value{};
    if (result.IsEmpty()) {
        switch (prod->GetOpcode()) {
        case IR::Opcode::UndefU32:
            result = IR::Value{&*block->PrependNewInst(insert_point, IR::Opcode::UndefU1)};
            break;
        case IR::Opcode::BitwiseNot32:
            result = ir.LogicalNot(lane_bit(ir, prod->Arg(0)));
            break;
        case IR::Opcode::BitwiseAnd32:
            result = ir.LogicalAnd(lane_bit(ir, prod->Arg(0)), lane_bit(ir, prod->Arg(1)));
            break;
        case IR::Opcode::BitwiseOr32:
            result = ir.LogicalOr(lane_bit(ir, prod->Arg(0)), lane_bit(ir, prod->Arg(1)));
            break;
        case IR::Opcode::BitwiseXor32:
            result = ir.LogicalXor(lane_bit(ir, prod->Arg(0)), lane_bit(ir, prod->Arg(1)));
            break;
        case IR::Opcode::SelectU32:
            result = ir.Select(IR::U1{prod->Arg(0)}, lane_bit(ir, prod->Arg(1)),
                               lane_bit(ir, prod->Arg(2)));
            break;
        case IR::Opcode::Phi: {
            IR::Inst* const phi{&*block->PrependNewInst(insert_point, IR::Opcode::Phi)};
            phi->SetFlags(IR::Type::U1);
            for (size_t i = 0; i < prod->NumArgs(); ++i) {
                IR::Block* const phi_block = prod->PhiBlock(i);
                IR::IREmitter phi_ir{*phi_block};
                phi->AddPhiOperand(phi_block, lane_bit(phi_ir, prod->Arg(i)));
            }
            result = IR::Value{phi};
            break;
        }
        default:
            return false;
        }
        inst_map.emplace(prod, result);
    }
    inst->ReplaceUsesWithAndRemove(result);
    return true;
}

void InverseBallotEliminationPass(IR::Program& program) {
    std::vector<IR::Inst*> worklist;
    for (IR::Block* const block : program.blocks) {
        RunLocalCSE(block);
        for (IR::Inst& inst : block->Instructions()) {
            TrySimplifyInst(inst);
            if (inst.GetOpcode() != IR::Opcode::InverseBallot) {
                continue;
            }
            worklist.push_back(&inst);
        }
    }
    std::unordered_map<IR::Inst*, IR::Value> inst_map;
    while (!worklist.empty()) {
        IR::Inst* const inst = worklist.back();
        worklist.pop_back();

        if (inst->GetOpcode() == IR::Opcode::Void) {
            continue;
        }

        IR::Value value{inst->Arg(0)};
        if (value.IsImmediate()) {
            if (value.U64() == 0ull) {
                inst->ReplaceUsesWithAndRemove(IR::Value{false});
            } else if (value.U64() == std::numeric_limits<u64>::max()) {
                inst->ReplaceUsesWithAndRemove(IR::Value{true});
            } else {
                LOG_WARNING(Render_Recompiler,
                            "Unhandled immediate argument {:#x} for InverseBallot", value.U64());
            }
            continue;
        }

        IR::Inst* const prod = value.Inst();
        if (prod->GetOpcode() == IR::Opcode::Ballot) {
            inst->ReplaceUsesWithAndRemove(prod->Arg(0));
            continue;
        }

        if (const IR::Value mask = FindMask32(*prod); !mask.IsEmpty()) {
            SimplifyMask32(inst, mask, worklist, inst_map);
            continue;
        }

        IR::Block* const block = prod->GetParent();
        if (prod->GetOpcode() == IR::Opcode::UndefU64) {
            auto insert_point = IR::Block::InstructionList::s_iterator_to(*prod);
            IR::Value const undef{&*block->PrependNewInst(insert_point, IR::Opcode::UndefU1)};
            inst->ReplaceUsesWithAndRemove(undef);
            continue;
        }

        if (prod->GetOpcode() != IR::Opcode::BitwiseAnd64 &&
            prod->GetOpcode() != IR::Opcode::BitwiseNot64 &&
            prod->GetOpcode() != IR::Opcode::BitwiseOr64 &&
            prod->GetOpcode() != IR::Opcode::BitwiseXor64 &&
            prod->GetOpcode() != IR::Opcode::SelectU64 && prod->GetOpcode() != IR::Opcode::Phi) {
            continue;
        }

        auto [it, is_new] = inst_map.try_emplace(prod);
        if (is_new) {
            auto insert_point = IR::Block::InstructionList::s_iterator_to(*prod);
            IR::IREmitter ir{*block, insert_point};

            if (prod->GetOpcode() == IR::Opcode::Phi) {
                IR::Inst* const new_phi{&*block->PrependNewInst(insert_point, IR::Opcode::Phi)};
                new_phi->SetFlags(IR::Type::U1);
                for (size_t arg_index = 0; arg_index < prod->NumArgs(); ++arg_index) {
                    IR::Block* const phi_block = prod->PhiBlock(arg_index);
                    IR::IREmitter ir{*phi_block};
                    const IR::U1 new_arg = ir.InverseBallot(IR::U64{prod->Arg(arg_index)});
                    worklist.push_back(new_arg.Inst());
                    new_phi->AddPhiOperand(phi_block, new_arg);
                }
                it->second = IR::Value{new_phi};
            } else if (prod->GetOpcode() == IR::Opcode::SelectU64) {
                const IR::U1 a = ir.InverseBallot(IR::U64{prod->Arg(1)});
                worklist.push_back(a.Inst());
                const IR::U1 b = ir.InverseBallot(IR::U64{prod->Arg(2)});
                worklist.push_back(b.Inst());
                it->second = ir.Select(IR::U1{prod->Arg(0)}, a, b);
            } else {
                const IR::U1 a = ir.InverseBallot(IR::U64{prod->Arg(0)});
                worklist.push_back(a.Inst());

                if (prod->GetOpcode() == IR::Opcode::BitwiseNot64) {
                    it->second = ir.LogicalNot(a);
                } else {
                    const IR::U1 b = ir.InverseBallot(IR::U64{prod->Arg(1)});
                    worklist.push_back(b.Inst());
                    switch (prod->GetOpcode()) {
                    case IR::Opcode::BitwiseAnd64:
                        it->second = ir.LogicalAnd(a, b);
                        break;
                    case IR::Opcode::BitwiseOr64:
                        it->second = ir.LogicalOr(a, b);
                        break;
                    case IR::Opcode::BitwiseXor64:
                        it->second = ir.LogicalXor(a, b);
                        break;
                    default:
                        break;
                    }
                }
            }
        }

        auto uses = prod->Uses();
        for (auto [user, operand] : uses) {
            if (user->GetOpcode() == IR::Opcode::InverseBallot) {
                user->ReplaceUsesWithAndRemove(it->second);
            }
        }
    }
}

} // namespace Shader::Optimization
