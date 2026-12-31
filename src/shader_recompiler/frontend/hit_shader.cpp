// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  The shaders that run for what a ray hits: what each reads from its parameters.

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <utility>

#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/frontend/hit_shader.h"

namespace Shader::Gcn {

namespace {

// What an SGPR has: a half of the parameters' address, or a dword of the parameters or of a
// constant buffer that's one of them.
struct Origin {
    enum class Kind : u8 { Unknown, Address, Param, Constant };

    Kind kind = Kind::Unknown;
    bool is_changed = false; // worked out from the dword
    u32 offset = 0;          // the half, or where the dword is, in bytes
};

constexpr u32 NumSlots = 108; // the SGPRs and VCC

std::optional<u32> Slot(const InstOperand& operand) {
    switch (operand.field) {
    case OperandField::ScalarGPR:
        return operand.code < NumSlots ? std::optional{operand.code} : std::nullopt;
    case OperandField::VccLo:
        return 106;
    case OperandField::VccHi:
        return 107;
    default:
        return std::nullopt;
    }
}

u32 NumDwords(const InstOperand& operand) {
    switch (operand.type) {
    case ScalarType::Uint64:
    case ScalarType::Sint64:
    case ScalarType::Float64:
        return 2;
    default:
        return 1;
    }
}

bool IsFormattedLoad(Opcode opcode) {
    switch (opcode) {
    case Opcode::BUFFER_LOAD_FORMAT_X:
    case Opcode::BUFFER_LOAD_FORMAT_XY:
    case Opcode::BUFFER_LOAD_FORMAT_XYZ:
    case Opcode::BUFFER_LOAD_FORMAT_XYZW:
        return true;
    default:
        return false;
    }
}

class Scanner {
public:
    HitShaderInfo Run(std::span<const u32> code) {
        sgprs[HitParamsSgpr] = {Origin::Kind::Address, false, 0};
        sgprs[HitParamsSgpr + 1] = {Origin::Kind::Address, false, 1};

        GcnCodeSlice slice(code.data(), code.data() + code.size());
        GcnDecodeContext decoder{false};
        u32 pc = 0;
        u32 last_target = 0;
        while (!slice.atEnd()) {
            const auto inst = decoder.decodeInstruction(slice);
            const u32 this_pc = pc;
            pc += inst.length;
            info.num_instructions++;
            if (inst.opcode == Opcode::S_SETPC_B64) {
                // The way back, unless the code goes on for a branch.
                if (last_target <= this_pc) {
                    break;
                }
                continue;
            }
            if (inst.IsConditionalBranch() || inst.IsUnconditionalBranch()) {
                last_target = std::max(last_target, inst.BranchTarget(this_pc));
                continue;
            }
            Follow(inst);
        }

        auto& descriptors = info.descriptors;
        std::ranges::sort(descriptors);
        const auto repeated = std::ranges::unique(descriptors);
        descriptors.erase(repeated.begin(), repeated.end());
        return std::move(info);
    }

private:
    void Follow(const GcnInst& inst) {
        switch (inst.category) {
        case InstCategory::ScalarMemory:
            return FollowScalarLoad(inst);
        case InstCategory::ScalarALU:
            return FollowScalarAlu(inst);
        case InstCategory::VectorMemory:
            return FollowVectorMemory(inst);
        default:
            break;
        }
        if (inst.opcode == Opcode::V_WRITELANE_B32 || inst.opcode == Opcode::V_READLANE_B32) {
            // SGPRs that are put away in a VGPR's lanes.
            const bool is_write = inst.opcode == Opcode::V_WRITELANE_B32;
            const u32 vgpr = is_write ? inst.dst[0].code : inst.src[0].code;
            const std::pair lane{vgpr, std::pair{inst.src[1].field, inst.src[1].code}};
            if (is_write) {
                const auto slot = Slot(inst.src[0]);
                lanes[lane] = slot ? sgprs[*slot] : Origin{};
            } else {
                const auto it = lanes.find(lane);
                Set(inst.dst[0], 1, it != lanes.end() ? it->second : Origin{});
            }
            return;
        }
        // The VOP3 comparisons and carries write SGPRs.
        for (u32 i = 0; i < inst.dst_count; i++) {
            Set(inst.dst[i], 1, {});
        }
    }

    void FollowScalarLoad(const GcnInst& inst) {
        const auto& smrd = inst.control.smrd;
        const u32 base = inst.src[0].code * 2;
        const bool is_buffer = inst.opcode >= Opcode::S_BUFFER_LOAD_DWORD &&
                               inst.opcode <= Opcode::S_BUFFER_LOAD_DWORDX16;
        const bool is_constant = is_buffer && AddBuffer(base, false);
        // The offset in dwords: a literal when it's past what an immediate holds.
        const bool is_literal = !smrd.imm && inst.src[1].field == OperandField::LiteralConst;
        const u32 first = smrd.imm ? smrd.offset : inst.src[1].code;
        const bool is_param = !is_buffer && (smrd.imm || is_literal) && IsAddress(base);
        const auto dst = Slot(inst.dst[0]);
        for (u32 i = 0; dst && i < smrd.count && *dst + i < NumSlots; i++) {
            const u32 offset = (first + i) * sizeof(u32);
            sgprs[*dst + i] = is_param      ? Origin{Origin::Kind::Param, false, offset}
                              : is_constant ? Origin{Origin::Kind::Constant, false, offset}
                                            : Origin{};
        }
        if (is_param) {
            info.num_params_bytes =
                std::max<u32>(info.num_params_bytes, (first + smrd.count) * sizeof(u32));
        }
    }

    void FollowScalarAlu(const GcnInst& inst) {
        const bool is_move = inst.opcode == Opcode::S_MOV_B32 || inst.opcode == Opcode::S_MOV_B64;
        std::array<Origin, 2> result{};
        for (u32 i = 0; i < inst.src_count; i++) {
            const auto slot = Slot(inst.src[i]);
            for (u32 half = 0; slot && half < NumDwords(inst.src[i]); half++) {
                if (*slot + half >= NumSlots || result[half].kind != Origin::Kind::Unknown) {
                    continue;
                }
                result[half] = sgprs[*slot + half];
                if (!is_move) {
                    result[half].is_changed = true;
                    // Nothing's known of an address that something was added to.
                    if (result[half].kind == Origin::Kind::Address) {
                        result[half] = {};
                    }
                }
            }
        }
        for (u32 i = 0; i < inst.dst_count; i++) {
            const auto slot = Slot(inst.dst[i]);
            for (u32 half = 0; slot && half < NumDwords(inst.dst[i]); half++) {
                if (*slot + half < NumSlots) {
                    sgprs[*slot + half] = result[half];
                }
            }
        }
    }

    void FollowVectorMemory(const GcnInst& inst) {
        if (inst.encoding == InstEncoding::MIMG) {
            info.num_samples++;
            Add(HitDescriptor::Kind::Image, inst.src[2].code * 4, 8);
            if (inst.opcode >= Opcode::IMAGE_SAMPLE &&
                inst.opcode <= Opcode::IMAGE_SAMPLE_C_CD_CL_O) {
                Add(HitDescriptor::Kind::Sampler, inst.src[3].code * 4, 4);
            }
        } else if (inst.encoding == InstEncoding::MUBUF || inst.encoding == InstEncoding::MTBUF) {
            AddBuffer(inst.src[2].code * 4, IsFormattedLoad(inst.opcode));
        }
    }

    void Set(const InstOperand& operand, u32 count, Origin origin) {
        const auto slot = Slot(operand);
        for (u32 i = 0; slot && i < count && *slot + i < NumSlots; i++) {
            sgprs[*slot + i] = origin;
        }
    }

    [[nodiscard]] bool IsAddress(u32 sgpr) const {
        return sgpr + 1 < NumSlots && sgprs[sgpr].kind == Origin::Kind::Address &&
               sgprs[sgpr].offset == 0 && sgprs[sgpr + 1].kind == Origin::Kind::Address &&
               sgprs[sgpr + 1].offset == 1;
    }

    // Whether the V# is one that's known.
    bool AddBuffer(u32 sgpr, bool is_formatted) {
        if (IsWhole(sgpr, 4, Origin::Kind::Constant)) {
            info.num_loaded++;
            return true;
        }
        const bool is_constant = sgpr + 4 <= NumSlots && sgprs[sgpr + 1].is_changed;
        return Add(is_constant ? HitDescriptor::Kind::ConstantBuffer : HitDescriptor::Kind::Buffer,
                   sgpr, 4, is_formatted);
    }

    bool Add(HitDescriptor::Kind kind, u32 sgpr, u32 num_dwords, bool is_formatted = false) {
        if (!IsWhole(sgpr, num_dwords, Origin::Kind::Param)) {
            info.num_unknown++;
            return false;
        }
        info.descriptors.push_back({kind, is_formatted, sgprs[sgpr].offset});
        return true;
    }

    // Whether the SGPRs have dwords that follow each other where they come from.
    [[nodiscard]] bool IsWhole(u32 sgpr, u32 num_dwords, Origin::Kind kind) const {
        for (u32 i = 0; i < num_dwords; i++) {
            if (sgpr + i >= NumSlots || sgprs[sgpr + i].kind != kind ||
                sgprs[sgpr + i].offset != sgprs[sgpr].offset + i * sizeof(u32)) {
                return false;
            }
        }
        return true;
    }

    HitShaderInfo info;
    std::array<Origin, NumSlots> sgprs{};
    std::map<std::pair<u32, std::pair<OperandField, u32>>, Origin> lanes;
};

} // namespace

u32 HitShaderInfo::Count(HitDescriptor::Kind kind) const {
    return static_cast<u32>(std::ranges::count(descriptors, kind, &HitDescriptor::kind));
}

std::vector<GcnInst> DecodeHitShader(std::span<const u32> code) {
    GcnCodeSlice slice(code.data(), code.data() + code.size());
    GcnDecodeContext decoder;
    std::vector<GcnInst> inst_list;
    u32 pc = 0;
    u32 last_target = 0;
    while (!slice.atEnd()) {
        auto& inst = inst_list.emplace_back(decoder.decodeInstruction(slice));
        const u32 this_pc = pc;
        pc += inst.length;
        if (inst.opcode == Opcode::S_SETPC_B64) {
            inst.opcode = Opcode::S_ENDPGM;
            // Unless the code goes on for a branch.
            if (last_target <= this_pc) {
                break;
            }
        } else if (inst.IsConditionalBranch() || inst.IsUnconditionalBranch()) {
            last_target = std::max(last_target, inst.BranchTarget(this_pc));
        }
    }
    return inst_list;
}

HitShaderInfo ScanHitShader(std::span<const u32> code) {
    return Scanner{}.Run(code);
}

} // namespace Shader::Gcn
