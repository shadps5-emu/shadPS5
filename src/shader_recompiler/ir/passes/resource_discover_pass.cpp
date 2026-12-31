// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-24  A buffer the translator already gave its binding has no sharp to look for.
//   2026-12-26  A load by address is one from a buffer at the address's base: the program itself or
//               a pointer in memory or user data.
//   2026-12-26  The dwords of a sharp may be worked out from user data and constants.
//   2026-12-26  A load by an address that's only known when the shader runs gives zeros.
//   2026-12-29  The quads a shader puts in a sampler, for the _A samples, are left out.
//   2026-12-29  Sharps that a loop doesn't change are found through its phis.
//   2026-12-29  A sharp that depends on a draw's instance, or on a lane, is that of the first
//               one, as a draw's instances mostly share their material. The material's index is
//               often read by one branch if all lanes have the same, and by another if not: either
//               will do.
//   2026-12-29  With direct memory access, a load from a buffer that's only known when the shader
//               runs, or by such an address, is a read of the memory at the address.

#include <algorithm>
#include <optional>
#include <ranges>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/assert.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/operand_helper.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/resource.h"

namespace Shader::Optimization {

static bool IsSharpSource(const IR::Inst* inst) {
    return inst->GetOpcode() == IR::Opcode::GetUserData ||
           inst->GetOpcode() == IR::Opcode::ReadConst ||
           inst->GetOpcode() == IR::Opcode::ReadConstBuffer;
}

struct StridePatchResult {
    IR::Value vsharp_dw1;
    u32 dw1_mask;
    bool found;
};
StridePatchResult CheckStridePatchPattern(IR::Value value) {
    // s_or_b32        s37, s101, 0x400000
    // s_mov_b32       s36, s100
    // s_mov_b32       s38, -1
    // s_mov_b32       s39, 0x2000c004
    // s_movk_i32      s0, 0x6d0
    // buffer_load_dwordx4 v[17:20], v59, s[36:39], s0 idxen

    auto* inst = value.TryInst();
    if (!inst) {
        return {value, 0, false};
    }
    if (inst->GetOpcode() != IR::Opcode::BitwiseOr32 || !inst->Arg(1).IsImmediate()) {
        return {value, 0, false};
    }
    return {inst->Arg(0), inst->Arg(1).U32(), true};
}

struct ClearStrideAndPatchRecordsResult {
    IR::Value vsharp_dw1;
    IR::Value vsharp_dw2;
    u32 records_shift;
    bool found;
};
ClearStrideAndPatchRecordsResult CheckClearStrideAndPatchRecordsPattern(IR::Value dword1,
                                                                        IR::Value dword2) {
    // s_and_b32       s21, s21, 0xffff
    // s_lshl_b32      s22, s22, <imm>
    // s_buffer_load_dwordx4 s[20:23], s[20:23], 0x0

    auto* dw1_inst = dword1.TryInst();
    if (!dw1_inst) {
        return {dword1, dword2, false};
    }
    if (dw1_inst->GetOpcode() != IR::Opcode::BitwiseAnd32 || !dw1_inst->Arg(1).IsImmediate() ||
        dw1_inst->Arg(1).U32() != 0xffffu) {
        return {dword1, dword2, false};
    }
    auto* dw2_inst = dword2.TryInst();
    if (!dw2_inst) {
        return {dword1, dword2, false};
    }
    if (dw2_inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 ||
        !dw2_inst->Arg(1).IsImmediate()) {
        return {dword1, dword2, false};
    }

    return {dw1_inst->Arg(0), dw2_inst->Arg(0), dw2_inst->Arg(1).U32(), true};
}

struct InlineCbufResult {
    IR::Value vsharp_dw0;
    bool found;
};
InlineCbufResult CheckInlineCbufPattern(IR::Value value) {
    // Assuming V# is in s[32:35]
    // The next pattern:
    //  s_getpc_b64 s[32:33]
    //  s_add_u32   s32, <const>, s32
    //  s_addc_u32  s33, 0, s33
    //  s_mov_b32   s35, <const>
    //  s_movk_i32  s34, <const>
    //  buffer_load_format_xyz v[8:10], v1, s[32:35], 0 ...
    // is used to define an inline constant buffer

    auto* inst = value.TryInst();
    if (!inst) {
        return {value, false};
    }
    // A load by address has the place already.
    if (inst->GetOpcode() == IR::Opcode::GetPcLo && inst->Arg(0).IsImmediate()) {
        return {inst->Arg(0), true};
    }
    if (inst->GetOpcode() != IR::Opcode::IAdd32 ||
        inst->Arg(0).IsImmediate() == inst->Arg(1).IsImmediate()) {
        return {value, false};
    }
    const u32 offset = inst->Arg(0).IsImmediate() ? inst->Arg(0).U32() : inst->Arg(1).U32();
    auto* prod = inst->Arg(0).IsImmediate() ? inst->Arg(1).Inst() : inst->Arg(0).Inst();
    if (prod->GetOpcode() != IR::Opcode::GetPcLo) {
        return {value, false};
    }
    return {IR::Value{prod->Arg(0).U32() + offset}, true};
}

struct CubeTo2DArrayResult {
    IR::Value tsharp_dw3;
    IR::Value tsharp_dw4;
    bool found;
};
CubeTo2DArrayResult CheckCubeTo2DArrayPattern(IR::Value dword3, IR::Value dword4) {
    // Assuming T# is in s[12:19]
    // The next pattern:
    //  s_bfe_u32       vcc_lo, s16, 0xd0000
    //  s_mul_i32       vcc_lo, vcc_lo, 6
    //  s_add_i32       vcc_lo, vcc_lo, 5
    //  s_and_b32       vcc_hi, 0x1fff, vcc_lo
    //  s_and_b32       vcc_lo, s16, 0xffffe000
    //  s_or_b32        s16, vcc_hi, vcc_lo
    //  s_and_b32       vcc_lo, s15, 0xfffffff
    //  s_or_b32        s15, 0xd0000000, vcc_lo
    //  image_load_mip  v[4:7], v[0:3], s[12:19] dmask:15 da
    // is used to convert the resource from cubemap to 2d-array

    // Check pattern that forces type to Color2DArray
    auto* dw3_inst = dword3.TryInst();
    if (!dw3_inst) {
        return {dword3, dword4, false};
    }

    if (dw3_inst->GetOpcode() != IR::Opcode::BitwiseOr32 || dw3_inst->Arg(1).IsImmediate() ||
        !dw3_inst->Arg(0).IsImmediate() || dw3_inst->Arg(0).U32() != 0xd0000000u) {
        return {dword3, dword4, false};
    }

    auto* dw3_and = dw3_inst->Arg(1).Inst();
    if (dw3_and->GetOpcode() != IR::Opcode::BitwiseAnd32 || !dw3_and->Arg(1).IsImmediate() ||
        dw3_and->Arg(1).U32() != 0xfffffffu) {
        return {dword3, dword4, false};
    }

    // Check pattern that translates cubemap depth to slices
    auto* dw4_inst = dword4.TryInst();
    if (!dw4_inst) {
        return {dword3, dword4, false};
    }

    if (dw4_inst->GetOpcode() != IR::Opcode::BitwiseOr32 || dw4_inst->Arg(0).IsImmediate() ||
        dw4_inst->Arg(1).IsImmediate()) {
        return {dword3, dword4, false};
    }

    auto* dw4_rhs = dw4_inst->Arg(1).Inst();
    if (dw4_rhs->GetOpcode() != IR::Opcode::BitwiseAnd32 || !dw4_rhs->Arg(1).IsImmediate() ||
        dw4_rhs->Arg(1).U32() != 0xffffe000u) {
        return {dword3, dword4, false};
    }

    return {dw3_and->Arg(0), dw4_rhs->Arg(0), true};
}

struct AnisoLod0Result {
    IR::Value ssharp_dw0;
    IR::Value tsharp_dw3;
    bool found;
};
AnisoLod0Result CheckDisableAnisoLod0Pattern(IR::Value value) {
    // Assuming S# is in s[12:15] and T# is in s[4:11]
    // The next pattern:
    //  s_bfe_u32     s0, s7,  $0x0008000c
    //  s_and_b32     s1, s12, $0xfffff1ff
    //  s_cmp_eq_u32  s0, 0
    //  s_cselect_b32 s0, s1, s12
    //  s_mov_b32     s12, s0
    // is used to disable anisotropy in the sampler if the sampled texture doesn't have mips

    auto* inst = value.TryInst();
    if (!inst) {
        return {value, {}, false};
    }

    if (inst->GetOpcode() != IR::Opcode::SelectU32) {
        return {value, {}, false};
    }

    // Select should be based on zero check
    const auto* prod0 = inst->Arg(0).Inst();
    if (prod0->GetOpcode() != IR::Opcode::IEqual32 ||
        !(prod0->Arg(1).IsImmediate() && prod0->Arg(1).U32() == 0u)) {
        return {value, {}, false};
    }

    auto* prod0_arg0 = prod0->Arg(0).Inst();
    ASSERT(prod0_arg0->GetOpcode() != IR::Opcode::Phi);

    // The bits range is for lods (note that constants are changed after constant propagation pass)
    if (prod0_arg0->GetOpcode() != IR::Opcode::BitFieldUExtract ||
        !(prod0_arg0->Arg(1).IsImmediate() && prod0_arg0->Arg(1).U32() == 12) ||
        !(prod0_arg0->Arg(2).IsImmediate() && prod0_arg0->Arg(2).U32() == 8)) {
        return {value, {}, false};
    }

    // Make sure mask is masking out anisotropy
    const auto* prod1 = inst->Arg(1).Inst();
    if (prod1->GetOpcode() != IR::Opcode::BitwiseAnd32 || prod1->Arg(1).U32() != 0xfffff1ff) {
        return {value, {}, false};
    }

    // We're working on the first dword of S#
    auto* prod2 = inst->Arg(2).Inst();
    ASSERT(prod2->GetOpcode() != IR::Opcode::Phi);
    return {inst->Arg(2), prod0_arg0->Arg(0), true};
}

struct SamplerPatchResult {
    IR::Value ssharp_dw0;
    bool found;
};
SamplerPatchResult CheckForceClampToWrapPattern(IR::Value value) {
    // s_and_b32 s12, 0xfffffe00, s12
    // is used to force clamp_x/y/z to wrap

    auto* inst = value.TryInst();
    if (!inst) {
        return {value, false};
    }

    if (inst->GetOpcode() != IR::Opcode::BitwiseAnd32 || !inst->Arg(0).IsImmediate() ||
        inst->Arg(0).U32() != 0xfffffe00u) {
        return {value, false};
    }

    return {inst->Arg(1), true};
}

// s_quadmask_b64 vcc, vcc
// s_lshl_b32     vcc_lo, vcc_lo, 12
// s_or_b32       s15, s15, vcc_lo
// has the quads whose filtering an _A sample adjusts in the last dword of S#, in bits that are
// nothing else's. They're of the wave, so they're no part of a sampler here, and nothing is
// adjusted.
IR::Value WithoutAdjustedQuads(IR::Value value) {
    const auto is_quads = [](const IR::Value& bits) {
        const auto* inst = bits.TryInst();
        return inst && inst->GetOpcode() == IR::Opcode::ShiftLeftLogical32 &&
               !inst->Arg(0).IsImmediate() && inst->Arg(1).IsImmediate() &&
               inst->Arg(1).U32() == 12;
    };
    if (is_quads(value)) {
        return IR::Value{0u};
    }
    const auto* inst = value.TryInst();
    if (inst && inst->GetOpcode() == IR::Opcode::BitwiseOr32) {
        for (u32 i = 0; i < 2; ++i) {
            if (is_quads(inst->Arg(i))) {
                return inst->Arg(1 - i);
            }
        }
    }
    return value;
}

SamplerPatchResult CheckForceClampToLastTexelPattern(IR::Value value) {
    // s_and_b32 s12, 0xfffffe00, s12
    // s_or_b32  0x12, s12
    // is used to force clamp_x/y to last texel

    auto* inst = value.TryInst();
    if (!inst) {
        return {value, false};
    }

    if (inst->GetOpcode() != IR::Opcode::BitwiseOr32 || inst->Arg(1).IsImmediate() ||
        !inst->Arg(0).IsImmediate() || inst->Arg(0).U32() != 0x12u) {
        return {value, false};
    }

    auto* prod = inst->Arg(1).Inst();
    if (prod->GetOpcode() != IR::Opcode::BitwiseAnd32 || !prod->Arg(0).IsImmediate() ||
        prod->Arg(0).U32() != 0xfffffe00u) {
        return {value, false};
    }

    return {prod->Arg(1), true};
}

SamplerPatchResult CheckClearAnisoRatioAndThresholdPattern(IR::Value value) {
    // s_and_b32 s12, s12, 0xfff8f1ff
    // is used to clear anisotropy ratio and threshold fields

    auto* inst = value.TryInst();
    if (!inst) {
        return {value, false};
    }

    if (inst->GetOpcode() != IR::Opcode::BitwiseAnd32 || !inst->Arg(1).IsImmediate() ||
        inst->Arg(1).U32() != 0xfff8f1ffu) {
        return {value, false};
    }

    return {inst->Arg(0), true};
}

IR::Inst* FindSharpSource(IR::Inst* handle) {
    ASSERT(IsSharpSource(handle));
    return handle;
}

// Marks the constants that a value is worked out from, for the flattening pass. False if it takes
// anything else.
bool MarkSharpSources(const IR::Value& any_value, u32 depth = 0) {
    constexpr u32 MAX_DEPTH = 32;
    const IR::Value value = SeeThroughPhis(any_value);
    if (value.IsImmediate()) {
        return true;
    }
    IR::Inst* inst = value.Inst();
    if (IsSharpSource(inst)) {
        if (inst->GetOpcode() == IR::Opcode::ReadConstBuffer) {
            auto flags = inst->Flags<IR::BufferInstInfo>();
            flags.sharp_source.Assign(1u);
            inst->SetFlags(flags);
        }
        return true;
    }
    if (depth == MAX_DEPTH || !SharpProgram::IsSupported(inst->GetOpcode())) {
        return false;
    }
    for (size_t i = 0; i < inst->NumArgs(); i++) {
        if (!MarkSharpSources(inst->Arg(i), depth + 1)) {
            return false;
        }
    }
    return true;
}

void MarkReadConstBufferSharpSources(const SharpReference& sharp) {
    // In cases of bindless sharp fetches mark all producer instructions
    // so the extended userdata flattening pass will include them.
    for (size_t i = 0; i < sharp.num_dwords; i++) {
        if (!MarkSharpSources(sharp.dwords[i])) {
            LOG_ERROR(Render_Recompiler, "Dword {} of a sharp takes {}: there's nothing bound", i,
                      IR::NameOf(sharp.dwords[i].Inst()->GetOpcode()));
        }
    }
}

// Makes what the CPU can work a sharp out from, of what it can't: instructions like the shader's,
// but of the draw's first instance, for all lanes.
class SharpGuesser {
public:
    explicit SharpGuesser(std::vector<IR::Inst*>& guesses_) : guesses{guesses_} {}

    // The value itself if it's known already, or if there's nothing to guess it by.
    IR::Value Guess(IR::Inst& user, const IR::Value& any_value) {
        const IR::Value value = SeeThroughPhis(any_value);
        loop_heads.clear();
        const auto guess = Visit(user, value, 0);
        return guess ? *guess : value;
    }

private:
    using Result = std::optional<IR::Value>;

    static bool IsPure(IR::Opcode opcode) {
        switch (opcode) {
        case IR::Opcode::UndefU32:
            return false;
        case IR::Opcode::ReadConst:
        case IR::Opcode::ReadConstBuffer:
        case IR::Opcode::CompositeConstructU32x4:
        case IR::Opcode::BitCastU32F32:
        case IR::Opcode::BitCastF32U32:
            return true;
        default:
            return SharpProgram::IsSupported(opcode);
        }
    }

    Result Visit(IR::Inst& user, const IR::Value& any_value, u32 depth) {
        constexpr u32 MAX_DEPTH = 64;
        const IR::Value value = SeeThroughPhis(any_value);
        if (value.IsImmediate()) {
            return value;
        }
        IR::Inst* inst = value.Inst();
        if (const auto it = known.find(inst); it != known.end()) {
            if (!it->second.is_done) {
                // A loop changes it.
                loop_heads.insert(inst);
                return std::nullopt;
            }
            return it->second.value;
        }
        if (depth == MAX_DEPTH) {
            return std::nullopt;
        }
        known[inst] = {};
        const Result result = Make(user, inst, depth);
        known[inst] = {.is_done = true, .value = result};
        return result;
    }

    Result Make(IR::Inst& user, IR::Inst* inst, u32 depth) {
        switch (inst->GetOpcode()) {
        case IR::Opcode::GetUserData:
            return IR::Value{inst};
        case IR::Opcode::ReadLane:
        case IR::Opcode::ReadFirstLane:
            return Visit(user, inst->Arg(0), depth + 1);
        case IR::Opcode::BitCastU32F32:
        case IR::Opcode::BitCastF32U32: {
            // Whole numbers that the vertex shader passes on: the instance.
            const IR::Inst* source = inst->Arg(0).TryInst();
            if (source && source->GetOpcode() == IR::Opcode::GetAttribute) {
                return IR::IsParam(source->Arg(0).Attribute()) ? Result{IR::Value{0u}}
                                                               : std::nullopt;
            }
            return Visit(user, inst->Arg(0), depth + 1);
        }
        case IR::Opcode::GetAttributeU32:
            return inst->Arg(0).Attribute() == IR::Attribute::InstanceId ? Result{IR::Value{0u}}
                                                                         : std::nullopt;
        case IR::Opcode::Phi: {
            Result first;
            for (size_t i = 0; i < inst->NumArgs(); i++) {
                const Result way = Visit(user, inst->Arg(i), depth + 1);
                if (way && !first) {
                    first = way;
                }
            }
            if (loop_heads.erase(inst) != 0 || !loop_heads.empty()) {
                return std::nullopt;
            }
            return first;
        }
        case IR::Opcode::LoadBufferU32:
            return MakeLoad(user, inst, depth);
        default:
            break;
        }
        if (!IsPure(inst->GetOpcode())) {
            return std::nullopt;
        }
        std::array<IR::Value, 4> args{};
        ASSERT(inst->NumArgs() <= args.size());
        bool is_same = true;
        for (size_t i = 0; i < inst->NumArgs(); i++) {
            const Result arg = Visit(user, inst->Arg(i), depth + 1);
            if (!arg) {
                return std::nullopt;
            }
            args[i] = *arg;
            is_same &= args[i] == inst->Arg(i);
        }
        if (is_same) {
            return IR::Value{inst};
        }
        if (const auto constant = Fold(inst->GetOpcode(), args)) {
            return IR::Value{*constant};
        }
        const std::span<const IR::Value> new_args{args.data(), inst->NumArgs()};
        return Add(user, inst->GetOpcode(), new_args, inst->Flags<u32>());
    }

    // What a dword's worked out to be if all it takes are constants.
    static std::optional<u32> Fold(IR::Opcode opcode, const std::array<IR::Value, 4>& args) {
        std::array<u32, 3> values{};
        for (size_t i = 0; i < values.size() && !args[i].IsEmpty(); i++) {
            if (!args[i].IsImmediate() || args[i].Type() != IR::Type::U32) {
                return std::nullopt;
            }
            values[i] = args[i].U32();
        }
        const auto [a, b, c] = values;
        switch (opcode) {
        case IR::Opcode::IAdd32:
            return a + b;
        case IR::Opcode::ISub32:
            return a - b;
        case IR::Opcode::IMul32:
            return a * b;
        case IR::Opcode::ShiftLeftLogical32:
            return a << (b & 31);
        case IR::Opcode::ShiftRightLogical32:
            return a >> (b & 31);
        case IR::Opcode::BitwiseAnd32:
            return a & b;
        case IR::Opcode::BitwiseOr32:
            return a | b;
        case IR::Opcode::BitwiseXor32:
            return a ^ b;
        case IR::Opcode::BitwiseNot32:
            return ~a;
        case IR::Opcode::UMin32:
            return std::min(a, b);
        case IR::Opcode::UMax32:
            return std::max(a, b);
        case IR::Opcode::BitFieldUExtract:
            return static_cast<u32>((u64{a} >> (b & 31)) & ((1ull << (c & 63)) - 1));
        default:
            return std::nullopt;
        }
    }

    // A load from a buffer as a constant's.
    Result MakeLoad(IR::Inst& user, IR::Inst* load, u32 depth) {
        const auto info = load->Flags<IR::BufferInstInfo>();
        if (info.by_address) {
            return std::nullopt;
        }
        const Result handle = Visit(user, load->Arg(0), depth + 1);
        if (!handle || handle->IsImmediate() || handle->Inst()->NumArgs() != 4) {
            return std::nullopt;
        }
        const auto binary = [&](IR::Opcode opcode, const IR::Value& a, const IR::Value& b) {
            const auto constant = Fold(opcode, {a, b});
            return constant ? IR::Value{*constant} : Add(user, opcode, std::array{a, b});
        };
        IR::Value offset{static_cast<u32>(info.inst_offset)};
        if (info.index_enable) {
            const Result index = Visit(user, IR::GetBufferIndexArg(load), depth + 1);
            if (!index) {
                return std::nullopt;
            }
            const IR::Value dword1 = handle->Inst()->Arg(1);
            const IR::Value stride = dword1.IsImmediate()
                                         ? IR::Value{(dword1.U32() >> 16) & 0x3FFF}
                                         : Add(user, IR::Opcode::BitFieldUExtract,
                                               std::array{dword1, IR::Value{16u}, IR::Value{14u}});
            offset = binary(IR::Opcode::IAdd32, binary(IR::Opcode::IMul32, *index, stride), offset);
        }
        for (const IR::U32& part :
             {info.voffset_enable ? IR::GetBufferVOffsetArg(load) : IR::U32{IR::Value{0u}},
              IR::GetBufferSOffsetArg(load)}) {
            const Result value = Visit(user, part, depth + 1);
            if (!value) {
                return std::nullopt;
            }
            offset = binary(IR::Opcode::IAdd32, *value, offset);
        }
        offset = binary(IR::Opcode::ShiftRightLogical32, offset, IR::Value{2u});
        return Add(user, IR::Opcode::ReadConstBuffer, std::array{*handle, offset});
    }

    IR::Value Add(IR::Inst& user, IR::Opcode opcode, std::span<const IR::Value> args,
                  u32 flags = 0) {
        IR::Block* block = user.GetParent();
        const auto place = IR::Block::InstructionList::s_iterator_to(user);
        IR::Inst* const inst = [&] {
            switch (args.size()) {
            case 1:
                return &*block->PrependNewInst(place, opcode, {args[0]}, flags);
            case 2:
                return &*block->PrependNewInst(place, opcode, {args[0], args[1]}, flags);
            case 3:
                return &*block->PrependNewInst(place, opcode, {args[0], args[1], args[2]}, flags);
            case 4:
                return &*block->PrependNewInst(place, opcode, {args[0], args[1], args[2], args[3]},
                                               flags);
            default:
                UNREACHABLE();
            }
        }();
        guesses.push_back(inst);
        return IR::Value{inst};
    }

    struct Known {
        bool is_done{};
        Result value{};
    };

    std::vector<IR::Inst*>& guesses;
    std::unordered_map<const IR::Inst*, Known> known;
    std::unordered_set<const IR::Inst*> loop_heads;
};

using Addends = boost::container::small_vector<IR::Value, 8>;

void CollectAddends(IR::IREmitter& ir, IR::Value value, bool high, Addends& addends);

// What the low or the high dword of a 64-bit value sums. Carries into the high one are left out.
void CollectAddends64(IR::IREmitter& ir, IR::Value value, bool high, Addends& addends) {
    IR::Inst* inst = value.TryInst();
    if (inst == nullptr) {
        addends.push_back(ir.Imm32(static_cast<u32>(high ? value.U64() >> 32 : value.U64())));
        return;
    }
    if (inst->GetOpcode() == IR::Opcode::IAdd64) {
        CollectAddends64(ir, inst->Arg(0), high, addends);
        CollectAddends64(ir, inst->Arg(1), high, addends);
        return;
    }
    if (inst->GetOpcode() == IR::Opcode::PackUint2x32) {
        IR::Inst* halves = inst->Arg(0).TryInst();
        if (halves && halves->GetOpcode() == IR::Opcode::CompositeConstructU32x2) {
            CollectAddends(ir, halves->Arg(high ? 1 : 0), high, addends);
            return;
        }
    }
    addends.push_back(
        ir.CompositeExtract(ir.UnpackUint2x32(IR::U64{value}), static_cast<size_t>(high)));
}

// What a dword of an address sums.
void CollectAddends(IR::IREmitter& ir, IR::Value value, bool high, Addends& addends) {
    IR::Inst* inst = value.TryInst();
    if (inst && inst->GetOpcode() == IR::Opcode::IAdd32) {
        CollectAddends(ir, inst->Arg(0), high, addends);
        CollectAddends(ir, inst->Arg(1), high, addends);
        return;
    }
    if (inst && inst->GetOpcode() == IR::Opcode::ReadFirstLane) {
        CollectAddends(ir, inst->Arg(0), high, addends);
        return;
    }
    if (inst && inst->GetOpcode() == IR::Opcode::CompositeExtractU32x2 &&
        inst->Arg(1).U32() == u32(high)) {
        IR::Inst* halves = inst->Arg(0).TryInst();
        if (halves && halves->GetOpcode() == IR::Opcode::UnpackUint2x32) {
            CollectAddends64(ir, halves->Arg(0), high, addends);
            return;
        }
    }
    addends.push_back(value);
}

// Whether two values are the low and the high dword of one pointer.
bool IsPointer(const IR::Value& low, const IR::Value& high) {
    const IR::Inst* lo = low.TryInst();
    const IR::Inst* hi = high.TryInst();
    if (!lo || !hi || !IsSharpSource(lo) || lo->GetOpcode() != hi->GetOpcode()) {
        return false;
    }
    if (lo->GetOpcode() == IR::Opcode::GetUserData) {
        return static_cast<u32>(lo->Arg(0).ScalarReg()) + 1 ==
               static_cast<u32>(hi->Arg(0).ScalarReg());
    }
    // Neighbours in the same memory.
    const auto same_base = [&] {
        if (lo->Arg(0) == hi->Arg(0)) {
            return true;
        }
        const IR::Inst* lo_base = lo->Arg(0).TryInst();
        const IR::Inst* hi_base = hi->Arg(0).TryInst();
        if (!lo_base || !hi_base || lo_base->GetOpcode() != hi_base->GetOpcode() ||
            lo_base->NumArgs() != hi_base->NumArgs()) {
            return false;
        }
        for (size_t i = 0; i < lo_base->NumArgs(); i++) {
            if (lo_base->Arg(i) != hi_base->Arg(i)) {
                return false;
            }
        }
        return true;
    };
    return lo->Arg(1).IsImmediate() && hi->Arg(1).IsImmediate() &&
           lo->Arg(1).U32() + 1 == hi->Arg(1).U32() && same_base();
}

// Gives zeros in place of a load.
void ReplaceLoadWithZeros(IR::Block& block, IR::Inst& inst) {
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    const IR::U32 zero = ir.Imm32(0u);
    switch (inst.GetOpcode()) {
    case IR::Opcode::LoadBufferU8:
        inst.ReplaceUsesWithAndRemove(IR::Value{u8{0}});
        break;
    case IR::Opcode::LoadBufferU16:
        inst.ReplaceUsesWithAndRemove(IR::Value{u16{0}});
        break;
    case IR::Opcode::LoadBufferU32:
        inst.ReplaceUsesWithAndRemove(zero);
        break;
    case IR::Opcode::LoadBufferU32x2:
        inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(zero, zero));
        break;
    case IR::Opcode::LoadBufferU32x3:
        inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(zero, zero, zero));
        break;
    case IR::Opcode::LoadBufferU32x4:
        inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(zero, zero, zero, zero));
        break;
    default:
        UNREACHABLE_MSG("{} by address", inst.GetOpcode());
    }
}

// Splits the address of a load by address into the base of a buffer, a sharp's, and an offset.
// False if there's no telling the base before the shader runs.
bool SplitAddress(IR::Block& block, IR::Inst& inst) {
    // The sizes of the buffers are guesses: an address has none. The data a program carries is
    // small. Reads past the end are 0.
    constexpr u32 PROGRAM_DATA_SIZE = 16 * 1024;
    constexpr u32 POINTER_SIZE = 64 * 1024;

    IR::Inst* handle = inst.Arg(0).Inst();
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    Addends low, high;
    CollectAddends(ir, handle->Arg(0), false, low);
    CollectAddends(ir, handle->Arg(1), true, high);

    IR::Value base_lo, base_hi;
    size_t base_index = low.size();
    for (size_t i = 0; i < low.size() && base_index == low.size(); i++) {
        const IR::Inst* source = low[i].TryInst();
        if (source && source->GetOpcode() == IR::Opcode::GetPcLo) {
            base_index = i;
            base_lo = low[i];
            base_hi = ir.Imm32(0);
            break;
        }
        for (const auto& candidate : high) {
            if (IsPointer(low[i], candidate)) {
                base_index = i;
                base_lo = low[i];
                base_hi = candidate;
                break;
            }
        }
    }
    if (base_index == low.size()) {
        return false;
    }

    const bool in_program = base_lo.Inst()->GetOpcode() == IR::Opcode::GetPcLo;
    u32 constant = 0;
    IR::U32 offset = IR::GetBufferVOffsetArg(&inst);
    for (size_t i = 0; i < low.size(); i++) {
        if (i == base_index) {
            continue;
        }
        if (low[i].IsImmediate()) {
            constant += low[i].U32();
        } else {
            offset = ir.IAdd(offset, IR::U32{low[i]});
        }
    }
    if (in_program) {
        // The data's place in the program.
        base_lo = IR::Value{IR::U32{ir.GetPcLo(ir.Imm32(base_lo.Inst()->Arg(0).U32() + constant))}};
    } else if (constant != 0) {
        offset = ir.IAdd(offset, ir.Imm32(constant));
    }
    inst.SetArg(0, ir.CompositeConstruct(IR::U32{base_lo}, IR::U32{base_hi},
                                         ir.Imm32(in_program ? PROGRAM_DATA_SIZE : POINTER_SIZE),
                                         handle->Arg(3)));
    inst.SetArg(1, ir.CompositeConstruct(ir.Imm32(0), offset, ir.Imm32(0)));
    return true;
}

// Whether the CPU can work a sharp's dword out before the shader runs, without a guess.
class KnownValues {
public:
    bool IsKnown(const IR::Value& any_value, u32 depth = 0) {
        constexpr u32 MAX_DEPTH = 64;
        const IR::Value value = SeeThroughPhis(any_value);
        if (value.IsImmediate()) {
            return true;
        }
        const IR::Inst* inst = value.Inst();
        if (const auto it = known.find(inst); it != known.end()) {
            return it->second;
        }
        if (depth == MAX_DEPTH) {
            return false;
        }
        // Unless it's found to be known below, as in a loop.
        known[inst] = false;
        return known[inst] = IsKnownInst(inst, depth);
    }

private:
    bool IsKnownInst(const IR::Inst* inst, u32 depth) {
        switch (inst->GetOpcode()) {
        case IR::Opcode::GetUserData:
        case IR::Opcode::GetPcLo:
            return true;
        case IR::Opcode::UndefU32:
            return false;
        case IR::Opcode::ReadConst:
        case IR::Opcode::ReadConstBuffer:
        case IR::Opcode::ReadFirstLane:
        case IR::Opcode::CompositeConstructU32x4:
            break;
        default:
            if (!SharpProgram::IsSupported(inst->GetOpcode())) {
                return false;
            }
        }
        for (size_t i = 0; i < inst->NumArgs(); i++) {
            if (!IsKnown(inst->Arg(i), depth + 1)) {
                return false;
            }
        }
        return true;
    }

    std::unordered_map<const IR::Inst*, bool> known;
};

// The dwords or the bits that a load gives, or 0 if it isn't a load that can read by address.
u32 LoadBits(const IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::LoadBufferU8:
        return 8;
    case IR::Opcode::LoadBufferU16:
        return 16;
    case IR::Opcode::ReadConstBuffer:
    case IR::Opcode::LoadBufferU32:
        return 32;
    case IR::Opcode::LoadBufferU32x2:
        return 64;
    case IR::Opcode::LoadBufferU32x3:
        return 96;
    case IR::Opcode::LoadBufferU32x4:
        return 128;
    default:
        return 0;
    }
}

// Makes a load from a buffer a read of the memory that its handle has the address of.
void ReadByAddress(IR::Block& block, IR::Inst& inst) {
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    const u32 num_bits = LoadBits(inst);
    const IR::Inst* handle = inst.Arg(0).Inst();
    const auto info = inst.Flags<IR::BufferInstInfo>();
    const IR::U32 zero = ir.Imm32(0u);
    IR::U32 low{handle->Arg(0)};
    IR::U32 high{handle->Arg(1)};
    IR::U32 offset;
    IR::U1 is_inside;
    if (inst.GetOpcode() != IR::Opcode::ReadConstBuffer && info.by_address) {
        offset = IR::GetBufferVOffsetArg(&inst);
        is_inside = ir.Imm1(true);
        if (offset.IsImmediate() && static_cast<s32>(offset.U32()) < 0) {
            const IR::U64 address =
                IR::U64{ir.IAdd(ir.PackUint2x32(ir.CompositeConstruct(low, high)),
                                ir.Imm64(static_cast<u64>(s64{static_cast<s32>(offset.U32())})))};
            const IR::Value halves = ir.UnpackUint2x32(address);
            low = IR::U32{ir.CompositeExtract(halves, 0)};
            high = IR::U32{ir.CompositeExtract(halves, 1)};
            offset = zero;
        }
    } else {
        const IR::U32 stride = ir.BitFieldExtract(high, ir.Imm32(16), ir.Imm32(14));
        const IR::U1 is_raw = ir.IEqual(stride, zero);
        const IR::U32 num_records{handle->Arg(2)};
        high = ir.BitwiseAnd(high, ir.Imm32(0xFFFFu));
        const IR::U32 size{ir.Select(is_raw, num_records, ir.IMul(num_records, stride))};
        if (inst.GetOpcode() == IR::Opcode::ReadConstBuffer) {
            offset = ir.ShiftLeftLogical(IR::U32{inst.Arg(1)}, ir.Imm32(2));
            is_inside = ir.ILessThan(offset, size, false);
        } else {
            offset = ir.Imm32(static_cast<u32>(info.inst_offset));
            if (info.voffset_enable) {
                offset = ir.IAdd(offset, IR::GetBufferVOffsetArg(&inst));
            }
            if (info.index_enable) {
                const IR::U32 index = IR::GetBufferIndexArg(&inst);
                is_inside = IR::U1{ir.LogicalOr(
                    ir.LogicalAnd(is_raw, ir.ILessThan(offset, num_records, false)),
                    ir.LogicalAnd(ir.LogicalNot(is_raw), ir.ILessThan(index, num_records, false)))};
                offset = ir.IAdd(offset, ir.IMul(index, stride));
            } else {
                is_inside = ir.ILessThan(offset, size, false);
            }
            offset = ir.IAdd(offset, IR::GetBufferSOffsetArg(&inst));
        }
    }
    // Reads outside are of page 0, which is always missing.
    low = IR::U32{ir.Select(is_inside, low, zero)};
    high = IR::U32{ir.Select(is_inside, high, zero)};
    offset = IR::U32{ir.Select(is_inside, offset, zero)};

    const IR::U32 dword_offset = ir.ShiftRightLogical(offset, ir.Imm32(2));
    const IR::Value base = ir.CompositeConstruct(low, high);
    std::array<IR::U32, 4> dwords;
    const u32 num_dwords = std::max(num_bits / 32, 1u);
    for (u32 i = 0; i < num_dwords; i++) {
        // That page may not give zeros to a shader that has to do with rays.
        const IR::U32 dword = ir.ReadConst(base, ir.IAdd(dword_offset, ir.Imm32(i)));
        dwords[i] = IR::U32{ir.Select(is_inside, dword, zero)};
    }
    const auto part = [&](u32 count) {
        const IR::U32 byte = ir.BitwiseAnd(offset, ir.Imm32(3u));
        return ir.BitFieldExtract(dwords[0], ir.ShiftLeftLogical(byte, ir.Imm32(3)),
                                  ir.Imm32(count));
    };
    switch (num_bits) {
    case 8:
        inst.ReplaceUsesWithAndRemove(ir.UConvert(8, part(8)));
        break;
    case 16:
        inst.ReplaceUsesWithAndRemove(ir.UConvert(16, part(16)));
        break;
    case 32:
        inst.ReplaceUsesWithAndRemove(dwords[0]);
        break;
    case 64:
        inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(dwords[0], dwords[1]));
        break;
    case 96:
        inst.ReplaceUsesWithAndRemove(ir.CompositeConstruct(dwords[0], dwords[1], dwords[2]));
        break;
    case 128:
        inst.ReplaceUsesWithAndRemove(
            ir.CompositeConstruct(dwords[0], dwords[1], dwords[2], dwords[3]));
        break;
    default:
        UNREACHABLE();
    }
}

void DiscoverBufferSharp(IR::Block& block, IR::Inst& inst, ResourceDiscoveryList& resources,
                         SharpGuesser& guesser, KnownValues& known, bool can_read_memory) {
    const bool by_address = inst.GetOpcode() != IR::Opcode::ReadConstBuffer &&
                            inst.Flags<IR::BufferInstInfo>().by_address;
    if (can_read_memory && !by_address && LoadBits(inst) != 0) {
        const IR::Inst* sharp = inst.Arg(0).Inst();
        for (size_t i = 0; i < sharp->NumArgs(); i++) {
            if (!known.IsKnown(sharp->Arg(i))) {
                ReadByAddress(block, inst);
                return;
            }
        }
    }
    if (by_address && !SplitAddress(block, inst)) {
        if (can_read_memory) {
            ReadByAddress(block, inst);
            return;
        }
        LOG_ERROR(Render_Recompiler,
                  "(STUBBED) A load by an address the shader works out itself gives zeros");
        ReplaceLoadWithZeros(block, inst);
        return;
    }
    IR::Inst* handle = inst.Arg(0).Inst();
    auto& resource = resources.emplace_back(&inst);
    auto& vsharp = resource.sharps[0];

    // Gather V# dwords
    const bool is_written = IsBufferStore(inst);
    vsharp.num_dwords = handle->NumArgs();
    for (size_t i = 0; i < handle->NumArgs(); ++i) {
        vsharp.dwords[i] = SeeThroughPhis(handle->Arg(i));
        if (auto* inst = vsharp.dwords[i].TryInst();
            inst && inst->GetOpcode() == IR::Opcode::ReadFirstLane) {
            vsharp.dwords[i] = inst->Arg(0);
        }
        // What's written has to be the right one.
        if (!is_written) {
            vsharp.dwords[i] = guesser.Guess(inst, vsharp.dwords[i]);
        }
    }

    // Attempt to "see through" various V# access patterns and have binding reproduce them
    if (auto [dword0, found] = CheckInlineCbufPattern(vsharp.dwords[0]); found) {
        vsharp.post_op = SharpFetchPostOp::OffsetByProgramBase;
        vsharp.dwords[0] = dword0;
        vsharp.dwords[1] = IR::Value{0U};
    } else if (auto [dword1, mask, found] = CheckStridePatchPattern(handle->Arg(1)); found) {
        vsharp.post_op = SharpFetchPostOp::BitwiseOrDw1WithImm;
        vsharp.post_op_data.dw1_mask = mask;
        vsharp.dwords[1] = dword1;
    } else if (auto [dword1, dword2, shift, found] =
                   CheckClearStrideAndPatchRecordsPattern(handle->Arg(1), handle->Arg(2));
               found) {
        vsharp.post_op = SharpFetchPostOp::ClearStrideAndBitshiftDw2WithImm;
        vsharp.post_op_data.dw2_shift = shift;
        vsharp.dwords[1] = dword1;
        vsharp.dwords[2] = dword2;
    }

    MarkReadConstBufferSharpSources(vsharp);
}

void DiscoverImageSharp(IR::Block& block, IR::Inst& inst, ResourceDiscoveryList& resources,
                        SharpGuesser& guesser) {
    // What's written has to be the right one.
    const bool is_written =
        inst.GetOpcode() == IR::Opcode::ImageWrite || IsImageAtomicInstruction(inst);
    const auto guess = [&](const IR::Value& dword) {
        return is_written ? SeeThroughPhis(dword) : guesser.Guess(inst, dword);
    };
    IR::Inst* image_handle = inst.Arg(0).Inst();
    ASSERT(image_handle->GetOpcode() == IR::Opcode::ImageHandle);
    auto& resource = resources.emplace_back(&inst);
    auto& tsharp = resource.sharps[0];

    // Gather T# dwords
    IR::Inst* tsharp_low = image_handle->Arg(0).Inst();
    for (size_t i = 0; i < tsharp_low->NumArgs(); ++i) {
        tsharp.dwords[tsharp.num_dwords++] = guess(tsharp_low->Arg(i));
    }
    if (auto tsharp_high = image_handle->Arg(1).TryInst()) {
        for (size_t i = 0; i < tsharp_high->NumArgs(); ++i) {
            tsharp.dwords[tsharp.num_dwords++] = guess(tsharp_high->Arg(i));
        }
    }

    if (auto [tsharp_dw3, tsharp_dw4, found] =
            CheckCubeTo2DArrayPattern(tsharp.dwords[3], tsharp.dwords[4]);
        found) {
        tsharp.post_op = SharpFetchPostOp::ConvertCubeTo2DArray;
        tsharp.dwords[3] = tsharp_dw3;
        tsharp.dwords[4] = tsharp_dw4;
    } else if (IR::Inst* dw1 = tsharp.dwords[1].TryInst();
               dw1 && dw1->GetOpcode() == IR::Opcode::BitwiseAnd32 && dw1->Arg(1).IsImmediate()) {
        // s_and_b32 on T# dword 1, e.g. 0xc3ffffff clears NUM_FORMAT to read the image as unorm
        tsharp.post_op = SharpFetchPostOp::BitwiseAndDw1WithImm;
        tsharp.post_op_data.dw1_mask = dw1->Arg(1).U32();
        tsharp.dwords[1] = dw1->Arg(0);
    }

    MarkReadConstBufferSharpSources(tsharp);

    if (inst.GetOpcode() != IR::Opcode::ImageSampleRaw) {
        return;
    }

    // Gather S# dwords
    const IR::Inst* sampler = inst.Arg(1).Inst();
    auto& ssharp = resource.sharps[1];
    for (size_t i = 0; i < sampler->NumArgs(); ++i) {
        ssharp.dwords[ssharp.num_dwords++] = guess(sampler->Arg(i));
    }
    ssharp.dwords[3] = WithoutAdjustedQuads(ssharp.dwords[3]);
    if (auto [ssharp_dw0, tsharp_dw3, found] = CheckDisableAnisoLod0Pattern(ssharp.dwords[0]);
        found) {
        ssharp.post_op = SharpFetchPostOp::DisableAnisoIfSingleLod;
        ssharp.post_op_data.lod_prod = tsharp_dw3;
        ssharp.dwords[0] = ssharp_dw0;
    } else if (auto [ssharp_dw0, found] = CheckForceClampToWrapPattern(ssharp.dwords[0]); found) {
        ssharp.post_op = SharpFetchPostOp::ForceRepeatXyzClamp;
        ssharp.dwords[0] = ssharp_dw0;
    } else if (auto [ssharp_dw0, found] = CheckForceClampToLastTexelPattern(ssharp.dwords[0]);
               found) {
        ssharp.post_op = SharpFetchPostOp::ForceLastTexelXyClamp;
        ssharp.dwords[0] = ssharp_dw0;
    } else if (auto [ssharp_dw0, found] = CheckClearAnisoRatioAndThresholdPattern(ssharp.dwords[0]);
               found) {
        ssharp.post_op = SharpFetchPostOp::ClearAnisoRatioAndThreshold;
        ssharp.dwords[0] = ssharp_dw0;
    }

    MarkReadConstBufferSharpSources(ssharp);
}

ResourceDiscoveryList ResourceDiscoverPass(IR::Program& program, const Profile& profile,
                                           std::vector<IR::Inst*>& guesses) {
    ResourceDiscoveryList sharp_usages;
    SharpGuesser guesser{guesses};
    KnownValues known;
    const bool can_read_memory =
        EmulatorSettings.IsDirectMemoryAccessEnabled() && profile.support_bda;

    for (IR::Block* const block : program.blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            if (IsBufferInstruction(inst) && !inst.Arg(0).IsImmediate()) {
                DiscoverBufferSharp(*block, inst, sharp_usages, guesser, known, can_read_memory);
            } else if (IsImageInstruction(inst)) {
                DiscoverImageSharp(*block, inst, sharp_usages, guesser);
            } else if (IsDataRingInstruction(inst)) {
                sharp_usages.emplace_back(&inst);
            }
        }
    }
    return sharp_usages;
}

void RemoveGuessesPass(std::vector<IR::Inst*>& guesses) {
    // Each only takes those before it.
    for (IR::Inst* const inst : guesses | std::views::reverse) {
        IR::Block* block = inst->GetParent();
        inst->Invalidate();
        block->Instructions().erase(IR::Block::InstructionList::s_iterator_to(*inst));
    }
    guesses.clear();
}

} // namespace Shader::Optimization
