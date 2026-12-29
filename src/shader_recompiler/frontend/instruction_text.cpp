// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Decoded instructions as text, for the shader list.
//   2026-12-24  What SMEM adds to an SGPR offset.
//   2026-12-29  MIMG's A16 and D16.

#include <vector>
#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/frontend/instruction_text.h"

namespace Shader::Gcn {

namespace {

bool Is64Bit(ScalarType type) {
    return type == ScalarType::Uint64 || type == ScalarType::Sint64 || type == ScalarType::Float64;
}

std::string OperandText(const InstOperand& operand) {
    const u32 code = operand.code;
    std::string text;
    switch (operand.field) {
    case OperandField::ScalarGPR:
        text = Is64Bit(operand.type) ? fmt::format("s[{}:{}]", code, code + 1)
                                     : fmt::format("s{}", code);
        break;
    case OperandField::VectorGPR:
        text = Is64Bit(operand.type) ? fmt::format("v[{}:{}]", code, code + 1)
                                     : fmt::format("v{}", code);
        break;
    case OperandField::VccLo:
        text = Is64Bit(operand.type) ? "vcc" : "vcc_lo";
        break;
    case OperandField::VccHi:
        text = "vcc_hi";
        break;
    case OperandField::M0:
        text = "m0";
        break;
    case OperandField::Null:
        text = "null";
        break;
    case OperandField::ExecLo:
        text = Is64Bit(operand.type) ? "exec" : "exec_lo";
        break;
    case OperandField::ExecHi:
        text = "exec_hi";
        break;
    case OperandField::ConstZero:
        text = "0";
        break;
    case OperandField::SignedConstIntPos:
        text = fmt::format("{}", code - 128);
        break;
    case OperandField::SignedConstIntNeg:
        text = fmt::format("{}", 192 - static_cast<s32>(code));
        break;
    case OperandField::ConstFloatPos_0_5:
        text = "0.5";
        break;
    case OperandField::ConstFloatNeg_0_5:
        text = "-0.5";
        break;
    case OperandField::ConstFloatPos_1_0:
        text = "1.0";
        break;
    case OperandField::ConstFloatNeg_1_0:
        text = "-1.0";
        break;
    case OperandField::ConstFloatPos_2_0:
        text = "2.0";
        break;
    case OperandField::ConstFloatNeg_2_0:
        text = "-2.0";
        break;
    case OperandField::ConstFloatPos_4_0:
        text = "4.0";
        break;
    case OperandField::ConstFloatNeg_4_0:
        text = "-4.0";
        break;
    case OperandField::Inv2Pi:
        text = "0.15915494";
        break;
    case OperandField::VccZ:
        text = "vccz";
        break;
    case OperandField::ExecZ:
        text = "execz";
        break;
    case OperandField::Scc:
        text = "scc";
        break;
    case OperandField::LdsDirect:
        text = "lds_direct";
        break;
    case OperandField::LiteralConst:
        text = fmt::format("{:#x}", code);
        break;
    case OperandField::Undefined:
        return "?";
    default:
        text = fmt::format("src{}", code);
        break;
    }
    if (operand.input_modifier.abs) {
        text = fmt::format("|{}|", text);
    }
    if (operand.input_modifier.neg) {
        text = "-" + text;
    }
    return text;
}

// The instruction's own fields that aren't operands.
std::string ControlText(const GcnInst& inst) {
    const auto& control = inst.control;
    switch (inst.encoding) {
    case InstEncoding::SOPP:
        return fmt::format(" {:#x}", static_cast<u16>(control.sopp.simm));
    case InstEncoding::SOPK:
        return fmt::format(", {:#x}", static_cast<u16>(control.sopk.simm));
    case InstEncoding::SMRD:
        if (control.smrd.imm) {
            return fmt::format(" offset:{:#x}", control.smrd.offset * 4);
        }
        if (control.smrd.offset == 0xFF) {
            return fmt::format(" offset:{:#x}", inst.src[1].code * 4);
        }
        if (inst.src[1].field != OperandField::Undefined) {
            std::string text = " soffset:" + OperandText(inst.src[1]);
            if (control.smrd.sgpr_addend != 0) {
                text += fmt::format(" offset:{:#x}", s32{control.smrd.sgpr_addend});
            }
            return text;
        }
        return {};
    case InstEncoding::MUBUF:
    case InstEncoding::MTBUF:
    case InstEncoding::FLAT: {
        std::string text = fmt::format(" offset:{:#x}", u32(control.mubuf.offset));
        if (inst.encoding != InstEncoding::FLAT) {
            text += control.mubuf.idxen ? " idxen" : "";
            text += control.mubuf.offen ? " offen" : "";
        }
        text += control.mubuf.glc ? " glc" : "";
        text += control.mubuf.slc ? " slc" : "";
        return text;
    }
    case InstEncoding::MIMG:
        return fmt::format(" dmask:{:#x}{}{}{}{}", u32(control.mimg.dmask),
                           control.mimg.da ? " da" : "", control.mimg.unrm ? " unorm" : "",
                           control.mimg.a16 ? " a16" : "", control.mimg.d16 ? " d16" : "");
    case InstEncoding::DS:
        return fmt::format(" offset0:{} offset1:{}", u32(control.ds.offset0),
                           u32(control.ds.offset1));
    case InstEncoding::EXP:
        return fmt::format(" target:{} en:{:#x}{}{}", u32(control.exp.target), u32(control.exp.en),
                           control.exp.compr ? " compr" : "", control.exp.done ? " done" : "");
    case InstEncoding::VINTRP:
        return fmt::format(" attr{}.{}", u32(control.vintrp.attr), "xyzw"[control.vintrp.chan]);
    default:
        return {};
    }
}

// Scalar registers that hold a descriptor or an address, which the encoding numbers in groups.
std::string ScalarGroup(const InstOperand& operand, u32 scale, u32 count) {
    if (operand.field != OperandField::ScalarGPR) {
        return OperandText(operand);
    }
    const u32 first = operand.code * scale;
    return fmt::format("s[{}:{}]", first, first + count - 1);
}

} // namespace

std::string InstructionText(const GcnInst& inst) {
    std::string text{magic_enum::enum_name(inst.opcode)};
    bool first = true;
    const auto add = [&](const std::string& operand) {
        text += first ? " " : ", ";
        text += operand;
        first = false;
    };
    // A compare's mask is in dst[1] without a count, and its dst[0] is nothing.
    const bool compare = magic_enum::enum_name(inst.opcode).starts_with("V_CMP");
    for (u32 i = 0; i < GcnMaxDstCount; ++i) {
        if (inst.dst[i].field == OperandField::Undefined || inst.opcode == Opcode::V_NOP ||
            (compare && i == 0)) {
            continue;
        }
        if (inst.encoding == InstEncoding::SMRD && inst.control.smrd.count > 1 &&
            inst.dst[i].field == OperandField::ScalarGPR) {
            add(fmt::format("s[{}:{}]", inst.dst[i].code,
                            inst.dst[i].code + inst.control.smrd.count - 1));
        } else {
            add(OperandText(inst.dst[i]));
        }
    }
    const bool buffer =
        inst.encoding == InstEncoding::MUBUF || inst.encoding == InstEncoding::MTBUF;
    for (u32 i = 0; i < inst.src_count && i < GcnMaxSrcCount; ++i) {
        // A buffer's data first, then its address.
        const InstOperand& src = inst.src[buffer && i < 2 ? 1 - i : i];
        if (inst.encoding == InstEncoding::SMRD && i == 1) {
            // Its offset, after the instruction.
            continue;
        }
        if (inst.encoding == InstEncoding::SMRD && i == 0) {
            // In SGPR pairs: an address, or a buffer descriptor.
            const bool buffer = inst.opcode >= Opcode::S_BUFFER_LOAD_DWORD &&
                                inst.opcode <= Opcode::S_BUFFER_LOAD_DWORDX16;
            add(ScalarGroup(src, 2, buffer ? 4 : 2));
        } else if ((inst.encoding == InstEncoding::MUBUF || inst.encoding == InstEncoding::MTBUF ||
                    inst.encoding == InstEncoding::MIMG) &&
                   (i == 2 || (i == 3 && inst.encoding == InstEncoding::MIMG))) {
            // In groups of four: a resource or sampler descriptor.
            add(ScalarGroup(src, 4, i == 2 && inst.encoding == InstEncoding::MIMG ? 8 : 4));
        } else if (inst.encoding == InstEncoding::MIMG && i == 0) {
            // Its addresses: in a row, or each its own.
            std::string addresses;
            for (u32 j = 0; j < inst.mimg_num_vaddr; ++j) {
                const auto half = inst.mimg_half[j];
                addresses += fmt::format("{}v{}{}", j == 0 ? "" : ", ", inst.mimg_vaddr[j],
                                         half == MimgHalf::None  ? ""
                                         : half == MimgHalf::Low ? ".l"
                                                                 : ".h");
            }
            add(fmt::format("[{}]", addresses));
        } else if (src.field != OperandField::Undefined) {
            add(OperandText(src));
        }
    }
    if (inst.opcode != Opcode::UNKNOWN) {
        text += ControlText(inst);
    }
    return text;
}

std::string DisassembleProgram(std::span<const u32> code) {
    // Room past the end, as an instruction there may read its next dwords.
    std::vector<u32> padded(code.begin(), code.end());
    padded.resize(code.size() + 4);
    GcnCodeSlice slice(padded.data(), padded.data() + code.size());
    // What no table has is shown as UNKNOWN: the text doesn't stop the emulator.
    GcnDecodeContext decoder{false};
    std::string text;
    u32 offset = 0;
    while (offset < code.size() * sizeof(u32)) {
        const GcnInst inst = decoder.decodeInstruction(slice);
        text += fmt::format("{:#06x}: {}\n", offset, InstructionText(inst));
        offset += inst.length;
    }
    return text;
}

} // namespace Shader::Gcn
