// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-29  SeeThroughPhis.
//   2026-12-31  A write of a lane that's only known when the shader runs isn't looked through.

#include <unordered_map>
#include <queue>
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {

// Whether it's a write of the lane.
static bool WritesLane(const IR::Inst* inst, u32 lane) {
    return inst->GetOpcode() == IR::Opcode::WriteLane && inst->Arg(2).IsImmediate() &&
           inst->Arg(2).U32() == lane;
}

static IR::Inst* SearchChain(IR::Inst* inst, u32 lane) {
    // It ends at a write of a lane that's only known when the shader runs, which may be this one,
    // and at one to a constant.
    while (inst->GetOpcode() == IR::Opcode::WriteLane && !WritesLane(inst, lane) &&
           inst->Arg(2).IsImmediate() && !inst->Arg(0).IsImmediate()) {
        inst = inst->Arg(0).Inst();
    }
    return inst;
}

static bool IsPossibleToEliminate(IR::Inst* inst, u32 lane) {
    // Breadth-first search visiting the right most arguments first
    boost::container::small_vector<IR::Inst*, 16> visited;
    std::queue<IR::Inst*> queue;
    queue.push(inst);

    while (!queue.empty()) {
        // Pop one instruction from the queue
        IR::Inst* inst{queue.front()};
        queue.pop();

        // If it's a WriteLane search for possible candidates
        if (inst = SearchChain(inst, lane); WritesLane(inst, lane)) {
            // We found a possible write lane source, stop looking here.
            continue;
        }
        // If there are other instructions in-between that use the value we can't eliminate.
        if (inst->GetOpcode() != IR::Opcode::ReadLane && inst->GetOpcode() != IR::Opcode::Phi &&
            inst->GetOpcode() != IR::Opcode::UndefU32) {
            return false;
        }
        for (size_t arg = inst->NumArgs(); arg--;) {
            auto arg_value{inst->Arg(arg)};
            if (arg_value.IsImmediate()) {
                continue;
            }
            // Queue instruction if it hasn't been visited
            IR::Inst* arg_inst{arg_value.Inst()};
            if (std::ranges::find(visited, arg_inst) == visited.end()) {
                visited.push_back(arg_inst);
                queue.push(arg_inst);
            }
        }
    }
    return true;
}

using PhiMap = std::unordered_map<IR::Inst*, IR::Value>;

static IR::Value GetRealValue(PhiMap& phi_map, IR::Inst* inst, u32 lane) {
    // If this is a WriteLane op search the chain for a possible candidate.
    if (inst = SearchChain(inst, lane); WritesLane(inst, lane)) {
        return inst->Arg(1);
    }

    // If this is a phi, duplicate it and populate its arguments with real values.
    if (inst->GetOpcode() == IR::Opcode::Phi) {
        // We are in a phi cycle, use the already duplicated phi.
        const auto [it, is_new_phi] = phi_map.try_emplace(inst);
        if (!is_new_phi) {
            return it->second;
        }

        // Create new phi and insert it right before the old one.
        const auto insert_point = IR::Block::InstructionList::s_iterator_to(*inst);
        IR::Block* block = inst->GetParent();
        IR::Inst* const new_phi{&*block->PrependNewInst(insert_point, IR::Opcode::Phi)};
        new_phi->SetFlags(IR::Type::U32);
        it->second = IR::Value{new_phi};

        // Gather all arguments.
        boost::container::small_vector<IR::Value, 5> phi_args;
        for (size_t arg_index = 0; arg_index < inst->NumArgs(); arg_index++) {
            IR::Value arg = inst->Arg(arg_index);
            if (!arg.IsImmediate()) {
                arg = GetRealValue(phi_map, arg.Inst(), lane);
            }
            phi_args.push_back(arg);
        }
        for (size_t arg_index = 0; arg_index < inst->NumArgs(); arg_index++) {
            new_phi->AddPhiOperand(inst->PhiBlock(arg_index), phi_args[arg_index]);
        }
        return IR::Value{new_phi};
    }
    if (inst->GetOpcode() == IR::Opcode::UndefU32) {
        return IR::Value{inst};
    }
    UNREACHABLE();
}

void ReadLaneEliminationPass(IR::Program& program) {
    PhiMap phi_map;
    std::vector<IR::Inst*> worklist;
    for (IR::Block* const block : program.blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            if (inst.GetOpcode() != IR::Opcode::ReadLane) {
                continue;
            }
            if (!inst.Arg(1).IsImmediate()) {
                continue;
            }

            const u32 lane = inst.Arg(1).U32();
            IR::Inst* prod = inst.Arg(0).Inst();
            IR::Value replacement{};

            // Check simple case of no control flow and phis
            if (prod = SearchChain(prod, lane); WritesLane(prod, lane)) {
                replacement = prod->Arg(1);
            } else if (prod->GetOpcode() == IR::Opcode::Phi && IsPossibleToEliminate(prod, lane)) {
                replacement = GetRealValue(phi_map, prod, lane);
                for (const auto& [_, phi_value] : phi_map) {
                    worklist.push_back(phi_value.Inst());
                }
                phi_map.clear();
            }
            if (replacement.IsEmpty()) {
                continue;
            }

            for (auto& [user, operand] : inst.Uses()) {
                if (user->GetOpcode() == IR::Opcode::Phi) {
                    worklist.push_back(user);
                }
            }
            inst.ReplaceUsesWith(replacement);
        }
    }
    // Attempt to resolve phis that have become trivial
    while (!worklist.empty()) {
        IR::Inst* phi = worklist.back();
        worklist.pop_back();

        if (phi->GetOpcode() == IR::Opcode::Void) {
            continue;
        }

        IR::Value same;
        bool non_trivial = false;
        for (size_t i = 0; i < phi->NumArgs(); ++i) {
            const IR::Value op{phi->Arg(i)};
            if (op == same || op == IR::Value{phi}) {
                // Unique value or self-reference
                continue;
            }
            if (!same.IsEmpty()) {
                // The phi merges at least two values: not trivial
                non_trivial = true;
                break;
            }
            same = op;
        }
        if (non_trivial) {
            continue;
        }

        IR::Block* block = phi->GetParent();
        ASSERT(!same.IsEmpty());

        // Add phi users to worklist since they may have become trivial
        for (const auto& [user, operand] : phi->Uses()) {
            if (user->GetOpcode() == IR::Opcode::Phi && user != phi) {
                worklist.push_back(user);
            }
        }
        phi->ReplaceUsesWithAndRemove(same);
        auto it = IR::Block::InstructionList::s_iterator_to(*phi);
        block->Instructions().erase(it);
    }
}

IR::Value SeeThroughPhis(const IR::Value& value) {
    if (value.IsImmediate() || value.Inst()->GetOpcode() != IR::Opcode::Phi) {
        return value;
    }
    // The phis are few, and most differ at once.
    constexpr size_t MAX_PHIS = 32;
    boost::container::small_vector<const IR::Inst*, 8> phis{value.Inst()};
    IR::Value same{};
    for (size_t i = 0; i < phis.size(); i++) {
        for (size_t arg = 0; arg < phis[i]->NumArgs(); arg++) {
            const IR::Value way = phis[i]->Arg(arg);
            const IR::Inst* inst = way.TryInst();
            if (inst && inst->GetOpcode() == IR::Opcode::UndefU32) {
                continue;
            }
            if (inst && inst->GetOpcode() == IR::Opcode::Phi) {
                if (std::ranges::find(phis, inst) == phis.end()) {
                    if (phis.size() == MAX_PHIS) {
                        return value;
                    }
                    phis.push_back(inst);
                }
                continue;
            }
            if (same.IsEmpty()) {
                same = way;
            } else if (way != same) {
                return value;
            }
        }
    }
    return same.IsEmpty() ? value : same;
}

} // namespace Shader::Optimization
