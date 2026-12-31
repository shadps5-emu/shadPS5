// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  Decodes the PS5's instruction set: opcodes come from the PS5's tables, VOP3
//               has its own layout and may take a literal, SMEM replaces SMRD, MUBUF, MTBUF and
//               MIMG have a fourth or eighth opcode bit, MIMG has a dimension and NSA addresses,
//               and FLAT is new. A PS5 instruction the PS4 doesn't have takes the format of one
//               like it. What no table has, or an illegal encoding, stops the emulator, as in
//               shadPS4; for the shader list's text it's decoded as UNKNOWN and logged instead.
//   2026-12-25  DPP isn't logged: the translator does all of it.
//   2026-12-26  DPP8.
//   2026-12-24  SMEM may have an immediate offset as well as an SGPR one.
//   2026-12-29  Every source that's the literal gets it, not only the first.
//   2026-12-29  MIMG's A16 and D16: addresses and data of 16 bits.
//   2026-12-29  MIMG's samples with the opcode's eighth bit: 16-bit gradients, and _A.
//   2026-12-31  MIMG's two ray tracing instructions.

#include <algorithm>
#include "common/assert.h"
#include "shader_recompiler/frontend/decode.h"

#include <magic_enum/magic_enum.hpp>

namespace Shader::Gcn {

namespace bit {
template <typename T>
T extract(T value, u32 lst, u32 fst) {
    return (value >> fst) & ~(~T(0) << (lst - fst + 1));
}
} // namespace bit

InstEncoding GetInstructionEncoding(u32 token) {
    auto encoding = static_cast<InstEncoding>(token & (u32)EncodingMask::MASK_9bit);
    switch (encoding) {
    case InstEncoding::SOP1:
    case InstEncoding::SOPP:
    case InstEncoding::SOPC:
        return encoding;
    default:
        break;
    }

    encoding = static_cast<InstEncoding>(token & (u32)EncodingMask::MASK_7bit);
    switch (encoding) {
    case InstEncoding::VOP1:
    case InstEncoding::VOPC:
        return encoding;
    default:
        break;
    }

    encoding = static_cast<InstEncoding>(token & (u32)EncodingMask::MASK_6bit);
    switch (encoding) {
    case InstEncoding::SMRD:
    case InstEncoding::FLAT:
    case InstEncoding::VOP3:
    case InstEncoding::VOP3P:
    case InstEncoding::EXP:
    case InstEncoding::VINTRP:
    case InstEncoding::DS:
    case InstEncoding::MUBUF:
    case InstEncoding::MTBUF:
    case InstEncoding::MIMG:
        return encoding;
    default:
        break;
    }

    encoding = static_cast<InstEncoding>(token & (u32)EncodingMask::MASK_4bit);
    switch (encoding) {
    case InstEncoding::SOPK:
        return encoding;
    default:
        break;
    }

    encoding = static_cast<InstEncoding>(token & (u32)EncodingMask::MASK_2bit);
    switch (encoding) {
    case InstEncoding::SOP2:
        return encoding;
    default:
        break;
    }

    encoding = static_cast<InstEncoding>(token & (u32)EncodingMask::MASK_1bit);
    switch (encoding) {
    case InstEncoding::VOP2:
        return encoding;
    default:
        break;
    }

    return InstEncoding::ILLEGAL;
}

bool HasAdditionalLiteral(InstEncoding encoding, Opcode opcode) {
    switch (encoding) {
    case InstEncoding::SOPK: {
        return opcode == Opcode::S_SETREG_IMM32_B32;
    }
    case InstEncoding::VOP2: {
        return opcode == Opcode::V_MADMK_F32 || opcode == Opcode::V_MADAK_F32 ||
               opcode == Opcode::V_FMAMK_F32 || opcode == Opcode::V_FMAAK_F32 ||
               opcode == Opcode::V_FMAMK_F16 || opcode == Opcode::V_FMAAK_F16;
    }
    default:
        return false;
    }
}

bool IsVop3BEncoding(Opcode opcode) {
    return opcode == Opcode::V_ADD_I32 || opcode == Opcode::V_ADDC_U32 ||
           opcode == Opcode::V_SUB_I32 || opcode == Opcode::V_SUBB_U32 ||
           opcode == Opcode::V_SUBREV_I32 || opcode == Opcode::V_SUBBREV_U32 ||
           opcode == Opcode::V_DIV_SCALE_F32 || opcode == Opcode::V_DIV_SCALE_F64 ||
           opcode == Opcode::V_MAD_U64_U32 || opcode == Opcode::V_MAD_I64_I32 ||
           opcode == Opcode::V_SUB_CO_CI_U32 || opcode == Opcode::V_SUBREV_CO_CI_U32;
}

// The PS4 encoding an opcode is numbered in, for its format.
InstEncoding OpcodeEncoding(Opcode opcode) {
    const auto value = static_cast<u32>(opcode);
    const auto in = [value](OpcodeMap map, auto range) {
        return value >= static_cast<u32>(map) &&
               value < static_cast<u32>(map) + static_cast<u32>(range);
    };
    if (in(OpcodeMap::OP_MAP_SOP2, OpcodeSOP2::OP_RANGE_SOP2)) {
        return InstEncoding::SOP2;
    }
    if (in(OpcodeMap::OP_MAP_SOPK, OpcodeSOPK::OP_RANGE_SOPK)) {
        return InstEncoding::SOPK;
    }
    if (in(OpcodeMap::OP_MAP_SOP1, OpcodeSOP1::OP_RANGE_SOP1)) {
        return InstEncoding::SOP1;
    }
    if (in(OpcodeMap::OP_MAP_SOPC, OpcodeSOPC::OP_RANGE_SOPC)) {
        return InstEncoding::SOPC;
    }
    if (in(OpcodeMap::OP_MAP_SOPP, OpcodeSOPP::OP_RANGE_SOPP)) {
        return InstEncoding::SOPP;
    }
    if (in(OpcodeMap::OP_MAP_VOPC, OpcodeVOPC::OP_RANGE_VOPC)) {
        return InstEncoding::VOPC;
    }
    if (in(OpcodeMap::OP_MAP_VOP2, OpcodeVOP2::OP_RANGE_VOP2)) {
        return InstEncoding::VOP2;
    }
    if (in(OpcodeMap::OP_MAP_VOP1, OpcodeVOP1::OP_RANGE_VOP1)) {
        return InstEncoding::VOP1;
    }
    if (in(OpcodeMap::OP_MAP_VOP3, OpcodeVOP3::OP_RANGE_VOP3)) {
        return InstEncoding::VOP3;
    }
    if (in(OpcodeMap::OP_MAP_VINTRP, OpcodeVINTRP::OP_RANGE_VINTRP)) {
        return InstEncoding::VINTRP;
    }
    if (in(OpcodeMap::OP_MAP_SMRD, OpcodeSMRD::OP_RANGE_SMRD)) {
        return InstEncoding::SMRD;
    }
    if (in(OpcodeMap::OP_MAP_DS, OpcodeDS::OP_RANGE_DS)) {
        return InstEncoding::DS;
    }
    if (in(OpcodeMap::OP_MAP_MUBUF, OpcodeMUBUF::OP_RANGE_MUBUF)) {
        return InstEncoding::MUBUF;
    }
    if (in(OpcodeMap::OP_MAP_MTBUF, OpcodeMTBUF::OP_RANGE_MTBUF)) {
        return InstEncoding::MTBUF;
    }
    if (in(OpcodeMap::OP_MAP_MIMG, OpcodeMIMG::OP_RANGE_MIMG)) {
        return InstEncoding::MIMG;
    }
    if (in(OpcodeMap::OP_MAP_EXP, OpcodeEXP::OP_RANGE_EXP)) {
        return InstEncoding::EXP;
    }
    if (in(OpcodeMap::OP_MAP_VOP3P, OpcodeVOP3P::OP_RANGE_VOP3P)) {
        return InstEncoding::VOP3P;
    }
    return InstEncoding::ILLEGAL;
}

// What an instruction no table has is, by its encoding, so the translator logs it.
InstCategory UnknownCategory(InstEncoding encoding) {
    switch (encoding) {
    case InstEncoding::SOP1:
    case InstEncoding::SOP2:
    case InstEncoding::SOPC:
    case InstEncoding::SOPK:
        return InstCategory::ScalarALU;
    case InstEncoding::SOPP:
        return InstCategory::FlowControl;
    case InstEncoding::SMRD:
        return InstCategory::ScalarMemory;
    case InstEncoding::MUBUF:
    case InstEncoding::MTBUF:
    case InstEncoding::MIMG:
    case InstEncoding::FLAT:
        return InstCategory::VectorMemory;
    case InstEncoding::DS:
        return InstCategory::DataShare;
    case InstEncoding::VINTRP:
        return InstCategory::VectorInterpolation;
    case InstEncoding::EXP:
        return InstCategory::Export;
    default:
        return InstCategory::VectorALU;
    }
}

GcnInst GcnDecodeContext::decodeInstruction(GcnCodeSlice& code) {
    const u32 token = code.at(0);
    const GcnInst inst = decodeAny(code);
    if (m_stop_on_unknown && inst.opcode == Opcode::UNKNOWN) {
        UNREACHABLE_MSG("Unknown instruction {:#010x} ({} encoding {})", token,
                        inst.encoding == InstEncoding::ILLEGAL ? "illegal" : "in",
                        static_cast<u32>(inst.encoding));
    }
    return inst;
}

GcnInst GcnDecodeContext::decodeAny(GcnCodeSlice& code) {
    const uint32_t token = code.at(0);

    InstEncoding encoding = GetInstructionEncoding(token);

    // Clear the instruction
    m_instruction = GcnInst();

    if (encoding == InstEncoding::ILLEGAL) {
        LOG_ERROR(Render_Recompiler, "illegal encoding: {:#x}", token);
        code.readu32();
        m_instruction.opcode = Opcode::UNKNOWN;
        m_instruction.encoding = encoding;
        m_instruction.category = InstCategory::VectorALU;
        m_instruction.length = sizeof(u32);
        return m_instruction;
    }
    uint32_t encodingLen = getEncodingLength(encoding);

    // Decode
    if (encodingLen == sizeof(uint32_t)) {
        decodeInstruction32(encoding, code);
    } else {
        decodeInstruction64(encoding, code);
    }

    // Update instruction meta info.
    updateInstructionMeta(encoding);

    // Detect literal constant. Only 32 bits instructions may have literal constant.
    // Note: Literal constant decode must be performed after meta info updated.
    if (encodingLen == sizeof(u32)) {
        decodeLiteralConstant(encoding, code);
        // Only vector ALU instructions have SDWA or DPP: elsewhere they're no operand.
        if (encoding == InstEncoding::VOP1 || encoding == InstEncoding::VOP2 ||
            encoding == InstEncoding::VOPC) {
            decodeSubDwordAddressing(encoding, code);
            decodeDataParallelPrimitive(encoding, code);
        }
    } else if (encoding == InstEncoding::VOP3 || encoding == InstEncoding::VOP3P) {
        // The PS5's VOP3 and VOP3P may take one too.
        decodeLiteralConstant(encoding, code);
    } else if (encoding == InstEncoding::MIMG) {
        // The PS5's NSA addresses, after the first, a byte each in up to three more dwords.
        const u32 nsa_dwords = (m_mimg_word0 >> 1) & 0x3;
        if (nsa_dwords != 0) {
            m_instruction.mimg_nsa = true;
            for (u32 i = 0; i < nsa_dwords; ++i) {
                const u32 word = code.readu32();
                for (u32 j = 0; j < m_instruction.mimg_num_vaddr; ++j) {
                    const u32 slot = m_mimg_slot[j];
                    if (slot > i * 4 && slot <= i * 4 + 4) {
                        m_instruction.mimg_vaddr[j] =
                            static_cast<u8>(word >> ((slot - 1 - i * 4) * 8));
                    }
                }
            }
            m_instruction.length += nsa_dwords * sizeof(u32);
        }
    }

    repairOperandType();
    return m_instruction;
}

uint32_t GcnDecodeContext::getEncodingLength(InstEncoding encoding) {
    uint32_t instLength = 0;

    switch (encoding) {
    case InstEncoding::SOP1:
    case InstEncoding::SOPP:
    case InstEncoding::SOPC:
    case InstEncoding::SOPK:
    case InstEncoding::SOP2:
    case InstEncoding::VOP1:
    case InstEncoding::VOPC:
    case InstEncoding::VOP2:
    case InstEncoding::VINTRP:
        instLength = sizeof(uint32_t);
        break;

    case InstEncoding::SMRD:
    case InstEncoding::FLAT:
    case InstEncoding::VOP3:
    case InstEncoding::VOP3P:
    case InstEncoding::MUBUF:
    case InstEncoding::MTBUF:
    case InstEncoding::MIMG:
    case InstEncoding::DS:
    case InstEncoding::EXP:
        instLength = sizeof(uint64_t);
        break;
    default:
        break;
    }
    return instLength;
}

uint32_t GcnDecodeContext::getOpMapOffset(InstEncoding encoding) {
    uint32_t offset = 0;
    switch (encoding) {
    case InstEncoding::SOP1:
        offset = (uint32_t)OpcodeMap::OP_MAP_SOP1;
        break;
    case InstEncoding::SOPP:
        offset = (uint32_t)OpcodeMap::OP_MAP_SOPP;
        break;
    case InstEncoding::SOPC:
        offset = (uint32_t)OpcodeMap::OP_MAP_SOPC;
        break;
    case InstEncoding::VOP1:
        offset = (uint32_t)OpcodeMap::OP_MAP_VOP1;
        break;
    case InstEncoding::VOPC:
        offset = (uint32_t)OpcodeMap::OP_MAP_VOPC;
        break;
    case InstEncoding::VOP3:
        offset = (uint32_t)OpcodeMap::OP_MAP_VOP3;
        break;
    case InstEncoding::VOP3P:
        offset = (uint32_t)OpcodeMap::OP_MAP_VOP3P;
        break;
    case InstEncoding::EXP:
        offset = (uint32_t)OpcodeMap::OP_MAP_EXP;
        break;
    case InstEncoding::VINTRP:
        offset = (uint32_t)OpcodeMap::OP_MAP_VINTRP;
        break;
    case InstEncoding::DS:
        offset = (uint32_t)OpcodeMap::OP_MAP_DS;
        break;
    case InstEncoding::MUBUF:
        offset = (uint32_t)OpcodeMap::OP_MAP_MUBUF;
        break;
    case InstEncoding::MTBUF:
        offset = (uint32_t)OpcodeMap::OP_MAP_MTBUF;
        break;
    case InstEncoding::MIMG:
        offset = (uint32_t)OpcodeMap::OP_MAP_MIMG;
        break;
    case InstEncoding::SMRD:
        offset = (uint32_t)OpcodeMap::OP_MAP_SMRD;
        break;
    case InstEncoding::SOPK:
        offset = (uint32_t)OpcodeMap::OP_MAP_SOPK;
        break;
    case InstEncoding::SOP2:
        offset = (uint32_t)OpcodeMap::OP_MAP_SOP2;
        break;
    case InstEncoding::VOP2:
        offset = (uint32_t)OpcodeMap::OP_MAP_VOP2;
        break;
    default:
        break;
    }
    return offset;
}

uint32_t GcnDecodeContext::mapEncodingOp(InstEncoding encoding, Opcode opcode) {
    // Map from uniform opcode to encoding specific opcode.
    uint32_t encodingOp = 0;
    if (encoding == InstEncoding::VOP3) {
        if (opcode >= Opcode::V_CMP_F_F32 && opcode <= Opcode::V_CMPX_T_U64) {
            uint32_t op =
                static_cast<uint32_t>(opcode) - static_cast<uint32_t>(OpcodeMap::OP_MAP_VOPC);
            encodingOp = op + static_cast<uint32_t>(OpMapVOP3VOPX::VOP3_TO_VOPC);
        } else if (opcode >= Opcode::V_CNDMASK_B32 && opcode <= Opcode::V_LDEXP_F16) {
            uint32_t op =
                static_cast<uint32_t>(opcode) - static_cast<uint32_t>(OpcodeMap::OP_MAP_VOP2);
            encodingOp = op + static_cast<uint32_t>(OpMapVOP3VOPX::VOP3_TO_VOP2);
        } else if (opcode >= Opcode::V_NOP && opcode <= Opcode::V_SQRT_F16) {
            uint32_t op =
                static_cast<uint32_t>(opcode) - static_cast<uint32_t>(OpcodeMap::OP_MAP_VOP1);
            encodingOp = op + static_cast<uint32_t>(OpMapVOP3VOPX::VOP3_TO_VOP1);
        } else {
            encodingOp =
                static_cast<uint32_t>(opcode) - static_cast<uint32_t>(OpcodeMap::OP_MAP_VOP3);
        }
    } else {
        uint32_t mapOffset = getOpMapOffset(encoding);
        encodingOp = static_cast<uint32_t>(opcode) - mapOffset;
    }

    return encodingOp;
}

InstFormat GcnDecodeContext::formatOf(InstEncoding encoding, Opcode opcode) {
    if (opcode == Opcode::UNKNOWN) {
        return {};
    }
    const auto defined = [](const InstFormat& format) {
        return format.src_type != ScalarType::Undefined &&
               format.dst_type != ScalarType::Undefined &&
               format.inst_category != InstCategory::Undefined;
    };
    // A PS4 opcode's format is in its encoding's table, or VOP3's for a promoted one.
    const InstEncoding native = OpcodeEncoding(opcode);
    const bool fits =
        native == encoding || (encoding == InstEncoding::VOP3 &&
                               (native == InstEncoding::VOPC || native == InstEncoding::VOP2 ||
                                native == InstEncoding::VOP1));
    if (!IsPs5Opcode(opcode) && native != InstEncoding::ILLEGAL && fits) {
        const InstFormat format = InstructionFormat(encoding, mapEncodingOp(encoding, opcode));
        if (defined(format) || !Ps5LikeOpcode(opcode)) {
            return format;
        }
    }
    {
        // The format of a PS4 instruction like it, in the PS4 encoding that has it, or in VOP3.
        const auto like = Ps5LikeOpcode(opcode);
        if (!like) {
            return {};
        }
        const InstEncoding like_encoding = OpcodeEncoding(like->first);
        const bool vector_alu =
            like_encoding == InstEncoding::VOPC || like_encoding == InstEncoding::VOP2 ||
            like_encoding == InstEncoding::VOP1 || like_encoding == InstEncoding::VOP3;
        InstFormat format = formatOf(
            encoding == InstEncoding::VOP3 && vector_alu ? encoding : like_encoding, like->first);
        if (like->second != ScalarType::Undefined) {
            format.src_type = like->second;
            format.dst_type = like->second;
        }
        return format;
    }
}

void GcnDecodeContext::updateInstructionMeta(InstEncoding encoding) {
    InstFormat instFormat = formatOf(encoding, m_instruction.opcode);

    if (instFormat.src_type == ScalarType::Undefined ||
        instFormat.dst_type == ScalarType::Undefined ||
        instFormat.inst_category == InstCategory::Undefined) {
        LOG_ERROR(Render_Recompiler,
                  "Instruction format table incomplete for opcode {} ({}, encoding = 0x{:x})",
                  magic_enum::enum_name(m_instruction.opcode), u32(m_instruction.opcode),
                  u32(encoding));
        m_instruction.opcode = Opcode::UNKNOWN;
        m_instruction.category = UnknownCategory(encoding);
        m_instruction.encoding = encoding;
        m_instruction.src_count = 0;
        m_instruction.length = getEncodingLength(encoding);
        return;
    }

    m_instruction.inst_class = instFormat.inst_class;
    m_instruction.category = instFormat.inst_category;
    m_instruction.encoding = encoding;
    m_instruction.src_count = instFormat.src_count;
    m_instruction.length = getEncodingLength(encoding);

    // Update src operand scalar type.
    auto setOperandType = [&instFormat](InstOperand& src) {
        // Only update uninitialized numeric type.
        if (src.type == ScalarType::Undefined) {
            src.type = instFormat.src_type;
        }
    };

    std::for_each_n(m_instruction.src.begin(), m_instruction.src_count, setOperandType);

    // Update dst operand scalar type.
    switch (m_instruction.dst_count) {
    case 2: {
        if (m_instruction.dst[1].type == ScalarType::Undefined) {
            // Only VOP3B has an additional sdst operand,
            // and it must be Uint64
            m_instruction.dst[1].type = ScalarType::Uint64;
        }
    }
        [[fallthrough]];
    case 1: {
        if (m_instruction.dst[0].type == ScalarType::Undefined) {
            m_instruction.dst[0].type = instFormat.dst_type;
        }
    }
    }
}

void GcnDecodeContext::repairOperandType() {
    // Some instructions' operand type is not uniform,
    // it's best to change the instruction table's format and fix them there,
    // but it's a hard work.
    // We fix them here.
    switch (m_instruction.opcode) {
    case Opcode::V_MAD_U64_U32:
        m_instruction.src[2].type = ScalarType::Uint64;
        break;
    case Opcode::V_MAD_I64_I32:
        m_instruction.src[2].type = ScalarType::Sint64;
        break;
    case Opcode::V_ADDC_U32:
        m_instruction.src[2].type = ScalarType::Uint64;
        break;
    case Opcode::IMAGE_GATHER4_C:
    case Opcode::IMAGE_GATHER4_C_O:
        m_instruction.src[0].type = ScalarType::Any;
        break;
    default:
        break;
    }
}

OperandField GcnDecodeContext::getOperandField(uint32_t code) {
    OperandField field = {};
    if (code >= ScalarGPRMin && code <= ScalarGPRMax) {
        field = OperandField::ScalarGPR;
    } else if (code >= SignedConstIntPosMin && code <= SignedConstIntPosMax) {
        field = OperandField::SignedConstIntPos;
    } else if (code >= SignedConstIntNegMin && code <= SignedConstIntNegMax) {
        field = OperandField::SignedConstIntNeg;
    } else if (code >= VectorGPRMin && code <= VectorGPRMax) {
        field = OperandField::VectorGPR;
    } else {
        field = static_cast<OperandField>(code);
    }
    return field;
}

void GcnDecodeContext::decodeInstruction32(InstEncoding encoding, GcnCodeSlice& code) {
    u32 hexInstruction = code.readu32();
    switch (encoding) {
    case InstEncoding::SOP1:
        decodeInstructionSOP1(hexInstruction);
        break;
    case InstEncoding::SOPP:
        decodeInstructionSOPP(hexInstruction);
        break;
    case InstEncoding::SOPC:
        decodeInstructionSOPC(hexInstruction);
        break;
    case InstEncoding::SOPK:
        decodeInstructionSOPK(hexInstruction);
        break;
    case InstEncoding::SOP2:
        decodeInstructionSOP2(hexInstruction);
        break;
    case InstEncoding::VOP1:
        decodeInstructionVOP1(hexInstruction);
        break;
    case InstEncoding::VOPC:
        decodeInstructionVOPC(hexInstruction);
        break;
    case InstEncoding::VOP2:
        decodeInstructionVOP2(hexInstruction);
        break;
    case InstEncoding::VINTRP:
        decodeInstructionVINTRP(hexInstruction);
        break;
    default:
        break;
    }
}

void GcnDecodeContext::decodeInstruction64(InstEncoding encoding, GcnCodeSlice& code) {
    uint64_t hexInstruction = code.readu64();
    switch (encoding) {
    case InstEncoding::SMRD:
        decodeInstructionSMEM(hexInstruction);
        break;
    case InstEncoding::FLAT:
        decodeInstructionFLAT(hexInstruction);
        break;
    case InstEncoding::VOP3:
        decodeInstructionVOP3(hexInstruction);
        break;
    case InstEncoding::VOP3P:
        decodeInstructionVOP3P(hexInstruction);
        break;
    case InstEncoding::MUBUF:
        decodeInstructionMUBUF(hexInstruction);
        break;
    case InstEncoding::MTBUF:
        decodeInstructionMTBUF(hexInstruction);
        break;
    case InstEncoding::MIMG:
        decodeInstructionMIMG(hexInstruction);
        break;
    case InstEncoding::DS:
        decodeInstructionDS(hexInstruction);
        break;
    case InstEncoding::EXP:
        decodeInstructionEXP(hexInstruction);
        break;
    default:
        break;
    }
}

void GcnDecodeContext::decodeLiteralConstant(InstEncoding encoding, GcnCodeSlice& code) {
    if (HasAdditionalLiteral(encoding, m_instruction.opcode)) {
        InstFormat instFormat = formatOf(encoding, m_instruction.opcode);
        m_instruction.src[m_instruction.src_count].field = OperandField::LiteralConst;
        m_instruction.src[m_instruction.src_count].type = instFormat.src_type;
        m_instruction.src[m_instruction.src_count].code = code.readu32();
        ++m_instruction.src_count;
        m_instruction.length += sizeof(u32);
        return;
    }

    // Find if the instruction contains a literal constant. More than one source may be it.
    const auto is_literal = [](const InstOperand& src) {
        return src.field == OperandField::LiteralConst;
    };
    if (std::ranges::any_of(m_instruction.src, is_literal)) {
        const u32 literal = code.readu32();
        for (auto& src : m_instruction.src) {
            if (is_literal(src)) {
                src.code = literal;
            }
        }
        m_instruction.length += sizeof(u32);
    }
}

void GcnDecodeContext::decodeSubDwordAddressing(InstEncoding encoding, GcnCodeSlice& code) {
    // Find if the instruction contains SDWA (it's legal only as src0)
    if (m_instruction.src[0].field == OperandField::Sdwa) {
        m_instruction.src[0].code = code.readu32();
        m_instruction.length += sizeof(u32);

        if (encoding == InstEncoding::VOPC) {
            SdwaVopc sdwa = *reinterpret_cast<SdwaVopc*>(&m_instruction.src[0].code);

            m_instruction.src[0].field =
                sdwa.s0 == 0 ? OperandField::VectorGPR : getOperandField(sdwa.src0);
            m_instruction.src[0].code = sdwa.src0;
            m_instruction.src[0].sdwa_sel = SdwaSelector(sdwa.src0_sel);

            m_instruction.src[0].input_modifier.neg = sdwa.src0_neg;
            m_instruction.src[0].input_modifier.abs = sdwa.src0_abs;
            m_instruction.src[0].input_modifier.sext = sdwa.src0_sext;

            m_instruction.src[1].field =
                sdwa.s1 == 0 ? OperandField::VectorGPR : getOperandField(m_instruction.src[1].code);
            m_instruction.src[1].sdwa_sel = SdwaSelector(sdwa.src1_sel);

            m_instruction.src[1].input_modifier.neg = sdwa.src1_neg;
            m_instruction.src[1].input_modifier.abs = sdwa.src1_abs;
            m_instruction.src[1].input_modifier.sext = sdwa.src1_sext;

            if (sdwa.sd) {
                m_instruction.dst[1].field = getOperandField(sdwa.sdst);
                m_instruction.dst[1].code = sdwa.sdst;
            }

        } else if (encoding == InstEncoding::VOP1 || encoding == InstEncoding::VOP2) {
            SdwaVop12 sdwa = *reinterpret_cast<SdwaVop12*>(&m_instruction.src[0].code);

            m_instruction.src[0].field =
                sdwa.s0 == 0 ? OperandField::VectorGPR : getOperandField(sdwa.src0);
            m_instruction.src[0].code = sdwa.src0;
            m_instruction.src[0].sdwa_sel = SdwaSelector(sdwa.src0_sel);

            m_instruction.src[0].input_modifier.neg = sdwa.src0_neg;
            m_instruction.src[0].input_modifier.abs = sdwa.src0_abs;
            m_instruction.src[0].input_modifier.sext = sdwa.src0_sext;

            m_instruction.src[1].field =
                sdwa.s1 == 0 ? OperandField::VectorGPR : getOperandField(m_instruction.src[1].code);
            m_instruction.src[1].sdwa_sel = SdwaSelector(sdwa.src1_sel);

            m_instruction.src[1].input_modifier.neg = sdwa.src1_neg;
            m_instruction.src[1].input_modifier.abs = sdwa.src1_abs;
            m_instruction.src[1].input_modifier.sext = sdwa.src1_sext;

            m_instruction.dst[0].sdwa_sel = SdwaSelector(sdwa.dst_sel);
            m_instruction.dst[0].sdwa_dst = SdwaDstUnused(sdwa.dst_u);
            m_instruction.dst[0].output_modifier.clamp = sdwa.clamp;

            switch (sdwa.omod) {
            case 0:
                m_instruction.dst[0].output_modifier.multiplier = 0.f;
                break;
            case 1:
                m_instruction.dst[0].output_modifier.multiplier = 2.0f;
                break;
            case 2:
                m_instruction.dst[0].output_modifier.multiplier = 4.0f;
                break;
            case 3:
                m_instruction.dst[0].output_modifier.multiplier = 0.5f;
                break;
            }
        } else {
            LOG_WARNING(Render_Recompiler, "illegal instruction: SDWA used outside VOP1/VOP2/VOPC");
        }
    }
}

void GcnDecodeContext::decodeDataParallelPrimitive(InstEncoding encoding, GcnCodeSlice& code) {
    auto& src0 = m_instruction.src[0];
    if (src0.field == OperandField::Dpp8 || src0.field == OperandField::Dpp8Fi) {
        // The register, then the lane that each of eight reads, 3 bits each. Every lane writes.
        const u32 word = code.readu32();
        m_instruction.length += sizeof(u32);
        src0.dpp = DppOperation{.op = DppCtrl::Dpp8,
                                .value = word >> 8,
                                .bc = true,
                                .fi = src0.field == OperandField::Dpp8Fi,
                                .row_mask = 0xF,
                                .bank_mask = 0xF};
        src0.field = OperandField::VectorGPR;
        src0.code = word & 0xFF;
        return;
    }
    // Find if the instruction contains DPP
    if (m_instruction.src[0].field == OperandField::Dpp) {
        m_instruction.src[0].code = code.readu32();
        m_instruction.length += sizeof(u32);

        Dpp dpp = *reinterpret_cast<Dpp*>(&m_instruction.src[0].code);

        const auto op = dpp.GetOperation();
        if (!op) {
            LOG_ERROR(Render_Recompiler, "unhandled DPP control {:#x} in {}", u32(dpp.dpp_ctrl),
                      magic_enum::enum_name(m_instruction.opcode));
            m_instruction.opcode = Opcode::UNKNOWN;
            return;
        }

        m_instruction.src[0].field = OperandField::VectorGPR;
        m_instruction.src[0].code = dpp.src0;

        if (dpp.src0_abs) {
            m_instruction.src[0].input_modifier.abs = true;
        }
        if (dpp.src0_neg) {
            m_instruction.src[0].input_modifier.neg = true;
        }
        if (dpp.src1_abs) {
            m_instruction.src[1].input_modifier.abs = true;
        }
        if (dpp.src1_neg) {
            m_instruction.src[1].input_modifier.neg = true;
        }

        m_instruction.src[0].dpp = op;
    }
}

void GcnDecodeContext::decodeInstructionSOP1(u32 hexInstruction) {
    u32 ssrc0 = bit::extract(hexInstruction, 7, 0);
    u32 op = bit::extract(hexInstruction, 15, 8);
    u32 sdst = bit::extract(hexInstruction, 22, 16);

    m_instruction.opcode = Ps5Opcode(InstEncoding::SOP1, op);

    m_instruction.src[0].field = getOperandField(ssrc0);
    m_instruction.src[0].code = ssrc0;
    m_instruction.dst[0].field = getOperandField(sdst);
    m_instruction.dst[0].code = sdst;
    m_instruction.dst_count = 1;
}

void GcnDecodeContext::decodeInstructionSOPP(u32 hexInstruction) {
    u32 op = bit::extract(hexInstruction, 22, 16);

    m_instruction.opcode = Ps5Opcode(InstEncoding::SOPP, op);

    m_instruction.control.sopp = *reinterpret_cast<InstControlSOPP*>(&hexInstruction);
}

void GcnDecodeContext::decodeInstructionSOPC(u32 hexInstruction) {
    u32 ssrc0 = bit::extract(hexInstruction, 7, 0);
    u32 ssrc1 = bit::extract(hexInstruction, 15, 8);
    u32 op = bit::extract(hexInstruction, 22, 16);

    m_instruction.opcode = Ps5Opcode(InstEncoding::SOPC, op);

    m_instruction.src[0].field = getOperandField(ssrc0);
    m_instruction.src[0].code = ssrc0;
    m_instruction.src[1].field = getOperandField(ssrc1);
    m_instruction.src[1].code = ssrc1;
}

void GcnDecodeContext::decodeInstructionSOPK(u32 hexInstruction) {
    u32 sdst = bit::extract(hexInstruction, 22, 16);
    u32 op = bit::extract(hexInstruction, 27, 23);

    m_instruction.opcode = Ps5Opcode(InstEncoding::SOPK, op);

    m_instruction.dst[0].field = getOperandField(sdst);
    m_instruction.dst[0].code = sdst;
    m_instruction.dst_count = 1;

    m_instruction.control.sopk = *reinterpret_cast<InstControlSOPK*>(&hexInstruction);
}

void GcnDecodeContext::decodeInstructionSOP2(u32 hexInstruction) {
    u32 ssrc0 = bit::extract(hexInstruction, 7, 0);
    u32 ssrc1 = bit::extract(hexInstruction, 15, 8);
    u32 sdst = bit::extract(hexInstruction, 22, 16);
    u32 op = bit::extract(hexInstruction, 29, 23);

    m_instruction.opcode = Ps5Opcode(InstEncoding::SOP2, op);

    m_instruction.src[0].field = getOperandField(ssrc0);
    m_instruction.src[0].code = ssrc0;
    m_instruction.src[1].field = getOperandField(ssrc1);
    m_instruction.src[1].code = ssrc1;
    m_instruction.dst[0].field = getOperandField(sdst);
    m_instruction.dst[0].code = sdst;
    m_instruction.dst_count = 1;
}

void GcnDecodeContext::decodeInstructionVOP1(u32 hexInstruction) {
    u32 src0 = bit::extract(hexInstruction, 8, 0);
    u32 op = bit::extract(hexInstruction, 16, 9);
    u32 vdst = bit::extract(hexInstruction, 24, 17);

    m_instruction.opcode = Ps5Opcode(InstEncoding::VOP1, op);

    m_instruction.src[0].field = getOperandField(src0);
    m_instruction.src[0].code =
        m_instruction.src[0].field == OperandField::VectorGPR ? src0 - VectorGPRMin : src0;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;
    m_instruction.dst_count = 1;

    if (m_instruction.opcode == Opcode::V_READFIRSTLANE_B32) {
        m_instruction.dst[0].field = getOperandField(vdst);
        m_instruction.dst[0].type = ScalarType::Uint32;
    }
}

void GcnDecodeContext::decodeInstructionVOPC(u32 hexInstruction) {
    u32 src0 = bit::extract(hexInstruction, 8, 0);
    u32 vsrc1 = bit::extract(hexInstruction, 16, 9);
    u32 op = bit::extract(hexInstruction, 24, 17);

    m_instruction.opcode = Ps5Opcode(InstEncoding::VOPC, op);

    m_instruction.src[0].field = getOperandField(src0);
    m_instruction.src[0].code =
        m_instruction.src[0].field == OperandField::VectorGPR ? src0 - VectorGPRMin : src0;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = vsrc1;
    // VOPC dst is forced to VCC.
    // In order to be unified with VOP3 encoding,
    // we store it to dst[1]
    m_instruction.dst[1].field = OperandField::VccLo;
    m_instruction.dst[1].type = ScalarType::Uint64;
    m_instruction.dst[1].code = static_cast<u32>(OperandField::VccLo);
}

void GcnDecodeContext::decodeInstructionVOP2(u32 hexInstruction) {
    u32 src0 = bit::extract(hexInstruction, 8, 0);
    u32 vsrc1 = bit::extract(hexInstruction, 16, 9);
    u32 vdst = bit::extract(hexInstruction, 24, 17);
    u32 op = bit::extract(hexInstruction, 30, 25);

    m_instruction.opcode = Ps5Opcode(InstEncoding::VOP2, op);

    m_instruction.src[0].field = getOperandField(src0);
    m_instruction.src[0].code =
        m_instruction.src[0].field == OperandField::VectorGPR ? src0 - VectorGPRMin : src0;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = vsrc1;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;
    m_instruction.dst_count = 1;

    if (m_instruction.opcode == Opcode::V_READLANE_B32) {
        // vsrc1 is scalar for lane instructions
        m_instruction.src[1].field = getOperandField(vsrc1);
        // dst is sgpr
        m_instruction.dst[0].field = getOperandField(vdst);
        m_instruction.dst[0].type = ScalarType::Uint32;
    } else if (m_instruction.opcode == Opcode::V_WRITELANE_B32) {
        m_instruction.src[1].field = getOperandField(vsrc1);
        // dst is vgpr, as normal
    } else if (IsVop3BEncoding(m_instruction.opcode)) {
        m_instruction.dst[1].field = OperandField::VccLo;
        m_instruction.dst[1].type = ScalarType::Uint64;
        m_instruction.dst[1].code = static_cast<u32>(OperandField::VccLo);
    }
}

void GcnDecodeContext::decodeInstructionSMEM(uint64_t hexInstruction) {
    // The PS5's SMEM: SBASE in SGPR pairs, a 21-bit signed byte offset and an SGPR one.
    u32 sbase = bit::extract(hexInstruction, 5, 0);
    u32 sdst = bit::extract(hexInstruction, 12, 6);
    u32 op = bit::extract(hexInstruction, 25, 18);
    const s32 offset = static_cast<s32>(bit::extract(hexInstruction, 52, 32) << 11) >> 11;
    u32 soffset = bit::extract(hexInstruction, 63, 57);

    m_instruction.opcode = Ps5Opcode(InstEncoding::SMRD, op);

    m_instruction.src[0].field = OperandField::ScalarGPR;
    m_instruction.src[0].code = sbase;
    m_instruction.dst[0].field = getOperandField(sdst);
    m_instruction.dst[0].code = sdst;
    m_instruction.dst_count = 1;

    auto& smrd = m_instruction.control.smrd;
    if (op <= static_cast<u32>(OpcodeSMRD::S_LOAD_DWORDX16)) {
        smrd.count = 1 << op;
    } else if (op >= static_cast<u32>(OpcodeSMRD::S_BUFFER_LOAD_DWORD) &&
               op <= static_cast<u32>(OpcodeSMRD::S_BUFFER_LOAD_DWORDX16)) {
        smrd.count = 1 << (op - 8);
    }

    // As the PS4's SMRD has them: an immediate in dwords, an SGPR or a literal. Only loads have
    // an address.
    if (smrd.count == 0) {
        return;
    }
    if (soffset == static_cast<u32>(OperandField::Null)) {
        if (offset >= 0 && offset % 4 == 0 && offset / 4 <= 0xFF) {
            smrd.imm = 1;
            smrd.offset = offset / 4;
        } else {
            smrd.imm = 0;
            smrd.offset = 0xFF;
            m_instruction.src[1].field = OperandField::LiteralConst;
            m_instruction.src[1].type = ScalarType::Uint32;
            m_instruction.src[1].code = static_cast<u32>(offset >> 2);
        }
    } else {
        smrd.imm = 0;
        smrd.sgpr_addend = offset;
        smrd.offset = soffset;
        m_instruction.src[1].field = getOperandField(soffset);
        m_instruction.src[1].type = ScalarType::Uint32;
        m_instruction.src[1].code = soffset;
    }
}

void GcnDecodeContext::decodeInstructionVINTRP(u32 hexInstruction) {
    u32 vsrc = bit::extract(hexInstruction, 7, 0);
    u32 op = bit::extract(hexInstruction, 17, 16);
    u32 vdst = bit::extract(hexInstruction, 25, 18);

    m_instruction.opcode =
        op < static_cast<u32>(OpcodeVINTRP::OP_RANGE_VINTRP)
            ? static_cast<Opcode>(op + static_cast<u32>(OpcodeMap::OP_MAP_VINTRP))
            : Opcode::UNKNOWN;

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = vsrc;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;
    m_instruction.dst_count = 1;

    m_instruction.control.vintrp = *reinterpret_cast<InstControlVINTRP*>(&hexInstruction);
}

void GcnDecodeContext::decodeInstructionVOP3(uint64_t hexInstruction) {
    // The PS5's VOP3: VOPC at 0x000, VOP2 at 0x100, VOP3's own at 0x140, VOP1 at 0x180, and more
    // of VOP3's own from 0x200. ABS, OP_SEL and CLAMP are in bits 8 to 15.
    u32 vdst = bit::extract(hexInstruction, 7, 0);
    u32 sdst = bit::extract(hexInstruction, 14, 8); // For VOP3B
    u32 abs = bit::extract(hexInstruction, 10, 8);
    u32 op_sel = bit::extract(hexInstruction, 14, 11);
    u32 clamp = bit::extract(hexInstruction, 15, 15);
    u32 op = bit::extract(hexInstruction, 25, 16);
    u32 src0 = bit::extract(hexInstruction, 40, 32);
    u32 src1 = bit::extract(hexInstruction, 49, 41);
    u32 src2 = bit::extract(hexInstruction, 58, 50);
    u32 omod = bit::extract(hexInstruction, 60, 59);
    u32 neg = bit::extract(hexInstruction, 63, 61);

    m_instruction.opcode = Ps5Opcode(InstEncoding::VOP3, op);
    const bool is_vopc = op < 0x100;
    if (m_instruction.opcode == Opcode::UNKNOWN) {
        if (is_vopc) {
            m_instruction.opcode = Ps5Opcode(InstEncoding::VOPC, op);
        } else if (op < 0x140) {
            m_instruction.opcode = Ps5Opcode(InstEncoding::VOP2, op - 0x100);
        } else if (op >= 0x180 && op < 0x200) {
            m_instruction.opcode = Ps5Opcode(InstEncoding::VOP1, op - 0x180);
        }
    }

    m_instruction.src[0].field = getOperandField(src0);
    m_instruction.src[0].code =
        m_instruction.src[0].field == OperandField::VectorGPR ? src0 - VectorGPRMin : src0;
    m_instruction.src[1].field = getOperandField(src1);
    m_instruction.src[1].code =
        m_instruction.src[1].field == OperandField::VectorGPR ? src1 - VectorGPRMin : src1;
    m_instruction.src[2].field = getOperandField(src2);
    m_instruction.src[2].code =
        m_instruction.src[2].field == OperandField::VectorGPR ? src2 - VectorGPRMin : src2;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;

    const bool is_vop3b = IsVop3BEncoding(m_instruction.opcode);
    if (is_vop3b) {
        m_instruction.dst[1].field = getOperandField(sdst);
        m_instruction.dst[1].type = ScalarType::Uint64;
        m_instruction.dst[1].code = sdst;
    } else if (is_vopc) {
        m_instruction.dst[1].field = getOperandField(vdst);
        m_instruction.dst[1].type = ScalarType::Uint64;
        m_instruction.dst[1].code = vdst;
    } else if (m_instruction.opcode == Opcode::V_READLANE_B32 ||
               m_instruction.opcode == Opcode::V_READFIRSTLANE_B32) {
        m_instruction.dst[0].field = getOperandField(vdst);
        m_instruction.dst[0].type = ScalarType::Uint32;
        // WRITELANE can be decoded like other VOP3's
    }

    // VOP3B has a sdst operand.
    m_instruction.dst_count = is_vop3b ? 2 : 1;

    auto& control = m_instruction.control.vop3;
    control.abs = is_vop3b ? 0 : abs;
    control.clmp = clamp;
    control.op_sel = is_vop3b ? 0 : op_sel;
    control.omod = omod;
    control.neg = neg;

    // update output modifier
    auto& outputMod = m_instruction.dst[0].output_modifier;

    if (!is_vop3b) {
        for (u32 i = 0; i != 3; ++i) {
            if (control.abs & (1u << i)) {
                m_instruction.src[i].input_modifier.abs = true;
            }
        }
    }
    outputMod.clamp = static_cast<bool>(control.clmp);
    for (u32 i = 0; i != 3; ++i) {
        if (control.neg & (1u << i)) {
            m_instruction.src[i].input_modifier.neg = true;
        }

        if (control.op_sel & (1u << i)) {
            m_instruction.src[i].op_sel.op_sel = true;
        }
    }

    m_instruction.dst[0].op_sel.op_sel = control.op_sel & (1u << 3);

    switch (control.omod) {
    case 0:
        outputMod.multiplier = 0.f;
        break;
    case 1:
        outputMod.multiplier = 2.0f;
        break;
    case 2:
        outputMod.multiplier = 4.0f;
        break;
    case 3:
        outputMod.multiplier = 0.5f;
        break;
    }
}

void GcnDecodeContext::decodeInstructionVOP3P(uint64_t hexInstruction) {
    u32 vdst = bit::extract(hexInstruction, 7, 0);
    u32 op = bit::extract(hexInstruction, 22, 16);
    u32 src0 = bit::extract(hexInstruction, 40, 32);
    u32 src1 = bit::extract(hexInstruction, 49, 41);
    u32 src2 = bit::extract(hexInstruction, 58, 50);

    m_instruction.opcode = Ps5Opcode(InstEncoding::VOP3P, op);

    m_instruction.src[0].field = getOperandField(src0);
    m_instruction.src[0].code =
        m_instruction.src[0].field == OperandField::VectorGPR ? src0 - VectorGPRMin : src0;
    m_instruction.src[1].field = getOperandField(src1);
    m_instruction.src[1].code =
        m_instruction.src[1].field == OperandField::VectorGPR ? src1 - VectorGPRMin : src1;
    m_instruction.src[2].field = getOperandField(src2);
    m_instruction.src[2].code =
        m_instruction.src[2].field == OperandField::VectorGPR ? src2 - VectorGPRMin : src2;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;

    m_instruction.control.vop3p = *reinterpret_cast<InstControlVOP3P*>(&hexInstruction);

    // update input modifier
    auto& control = m_instruction.control.vop3p;
    for (u32 i = 0; i != 3; ++i) {
        if (control.neg & (1u << i)) {
            m_instruction.src[i].input_modifier.neg = true;
        }

        if (control.neg_hi & (1u << i)) {
            m_instruction.src[i].input_modifier.neg_hi = true;
        }

        if (control.op_sel & (1u << i)) {
            m_instruction.src[i].op_sel.op_sel = true;
        }

        if (control.get_op_sel_hi(i)) {
            m_instruction.src[i].op_sel.op_sel_hi = true;
        }
    }

    // update output modifier
    auto& outputMod = m_instruction.dst[0].output_modifier;

    outputMod.clamp = static_cast<bool>(control.clamp);
}

void GcnDecodeContext::decodeInstructionMUBUF(uint64_t hexInstruction) {
    // The PS5's opcode has an eighth bit, at 25.
    u32 op = bit::extract(hexInstruction, 24, 18) | (bit::extract(hexInstruction, 25, 25) << 7);
    u32 vaddr = bit::extract(hexInstruction, 39, 32);
    u32 vdata = bit::extract(hexInstruction, 47, 40);
    u32 srsrc = bit::extract(hexInstruction, 52, 48);
    u32 soffset = bit::extract(hexInstruction, 63, 56);

    m_instruction.opcode = Ps5Opcode(InstEncoding::MUBUF, op);

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = vaddr;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = vdata;
    m_instruction.src[2].field = OperandField::ScalarGPR;
    m_instruction.src[2].code = srsrc;
    m_instruction.src[3].field = getOperandField(soffset);
    m_instruction.src[3].code = soffset;

    m_instruction.control.mubuf = *reinterpret_cast<InstControlMUBUF*>(&hexInstruction);
    // The PS5's DLC, where the PS4 has ADDR64.
    m_instruction.control.mubuf.addr64 = 0;

    if (op >= 0x80 && op <= 0x87) {
        // The PS5's D16 formats: X to XYZW, loads then stores, two bytes a component.
        m_instruction.control.mubuf.count = (op & 3) + 1;
        m_instruction.control.mubuf.size = ((op & 3) + 1) * 2;
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_FORMAT_X) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_FORMAT_XYZW)) {
        m_instruction.control.mubuf.count = op + 1;
        m_instruction.control.mubuf.size = (op + 1) * sizeof(u32);
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_FORMAT_X) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_FORMAT_XYZW)) {
        m_instruction.control.mubuf.count = op - 3;
        m_instruction.control.mubuf.size = (op - 3) * sizeof(u32);
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_DWORD) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_DWORDX3)) {
        m_instruction.control.mubuf.count =
            op == static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_DWORDX3) ? 3 : 1 << (op - 12);
        m_instruction.control.mubuf.size = m_instruction.control.mubuf.count * sizeof(u32);
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_DWORD) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_DWORDX3)) {
        m_instruction.control.mubuf.count =
            op == static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_DWORDX3) ? 3 : 1 << (op - 28);
        m_instruction.control.mubuf.size = m_instruction.control.mubuf.count * sizeof(u32);
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_UBYTE) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_SSHORT)) {
        m_instruction.control.mubuf.count = 1;
        if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_UBYTE) &&
            op <= static_cast<u32>(OpcodeMUBUF::BUFFER_LOAD_SBYTE)) {
            m_instruction.control.mubuf.size = 1;
        } else {
            m_instruction.control.mubuf.size = 2;
        }
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_BYTE) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_SHORT)) {
        m_instruction.control.mubuf.count = 1;
        if (op == static_cast<u32>(OpcodeMUBUF::BUFFER_STORE_BYTE)) {
            m_instruction.control.mubuf.size = 1;
        } else {
            m_instruction.control.mubuf.size = 2;
        }
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_ATOMIC_SWAP) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_ATOMIC_FMAX)) {
        m_instruction.control.mubuf.count = 1;
        m_instruction.control.mubuf.size = sizeof(u32);
    } else if (op >= static_cast<u32>(OpcodeMUBUF::BUFFER_ATOMIC_SWAP_X2) &&
               op <= static_cast<u32>(OpcodeMUBUF::BUFFER_ATOMIC_FMAX_X2)) {
        m_instruction.control.mubuf.count = 2;
        m_instruction.control.mubuf.size = sizeof(u32) * 2;
    }
}

void GcnDecodeContext::decodeInstructionMTBUF(uint64_t hexInstruction) {
    // The PS5's opcode has a fourth bit, at 53.
    u32 op = bit::extract(hexInstruction, 18, 16) | (bit::extract(hexInstruction, 53, 53) << 3);
    u32 vaddr = bit::extract(hexInstruction, 39, 32);
    u32 vdata = bit::extract(hexInstruction, 47, 40);
    u32 srsrc = bit::extract(hexInstruction, 52, 48);
    u32 soffset = bit::extract(hexInstruction, 63, 56);

    m_instruction.opcode = Ps5Opcode(InstEncoding::MTBUF, op);

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = vaddr;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = vdata;
    m_instruction.src[2].field = OperandField::ScalarGPR;
    m_instruction.src[2].code = srsrc;
    m_instruction.src[3].field = getOperandField(soffset);
    m_instruction.src[3].code = soffset;

    m_instruction.control.mtbuf = *reinterpret_cast<InstControlMTBUF*>(&hexInstruction);
    // The PS5's DLC, where the PS4 has ADDR64.
    m_instruction.control.mtbuf.addr64 = 0;

    if (op >= static_cast<u32>(OpcodeMTBUF::TBUFFER_LOAD_FORMAT_X) &&
        op <= static_cast<u32>(OpcodeMTBUF::TBUFFER_LOAD_FORMAT_XYZW)) {
        m_instruction.control.mtbuf.count = op + 1;
    } else if (op >= static_cast<u32>(OpcodeMTBUF::TBUFFER_STORE_FORMAT_X) &&
               op <= static_cast<u32>(OpcodeMTBUF::TBUFFER_STORE_FORMAT_XYZW)) {
        m_instruction.control.mtbuf.count = op - 3;
    }
}

u32 GcnDecodeContext::getMimgModifier(Opcode opcode) {
    MimgModifierFlags flags = {};

    switch (opcode) {
    case Opcode::IMAGE_SAMPLE:
        break;
    case Opcode::IMAGE_SAMPLE_CL:
        flags.set(MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_D:
        flags.set(MimgModifier::Derivative);
        break;
    case Opcode::IMAGE_SAMPLE_D_CL:
        flags.set(MimgModifier::Derivative, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_L:
        flags.set(MimgModifier::Lod);
        break;
    case Opcode::IMAGE_SAMPLE_B:
        flags.set(MimgModifier::LodBias);
        break;
    case Opcode::IMAGE_SAMPLE_B_CL:
        flags.set(MimgModifier::LodBias, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_LZ:
        flags.set(MimgModifier::Level0);
        break;
    case Opcode::IMAGE_SAMPLE_C:
        flags.set(MimgModifier::Pcf);
        break;
    case Opcode::IMAGE_SAMPLE_C_CL:
        flags.set(MimgModifier::Pcf, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_C_D:
        flags.set(MimgModifier::Pcf, MimgModifier::Derivative);
        break;
    case Opcode::IMAGE_SAMPLE_C_D_CL:
        flags.set(MimgModifier::Pcf, MimgModifier::Derivative, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_C_L:
        flags.set(MimgModifier::Pcf, MimgModifier::Lod);
        break;
    case Opcode::IMAGE_SAMPLE_C_B:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias);
        break;
    case Opcode::IMAGE_SAMPLE_C_B_CL:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_C_LZ:
        flags.set(MimgModifier::Pcf, MimgModifier::Level0);
        break;
    case Opcode::IMAGE_SAMPLE_O:
        flags.set(MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_CL_O:
        flags.set(MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_D_O:
        flags.set(MimgModifier::Derivative, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_D_CL_O:
        flags.set(MimgModifier::Derivative, MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_L_O:
        flags.set(MimgModifier::Lod, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_B_O:
        flags.set(MimgModifier::LodBias, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_B_CL_O:
        flags.set(MimgModifier::LodBias, MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_LZ_O:
        flags.set(MimgModifier::Level0, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_CL_O:
        flags.set(MimgModifier::Pcf, MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_D_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Derivative, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_D_CL_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Derivative, MimgModifier::LodClamp,
                  MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_L_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Lod, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_B_O:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_B_CL_O:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias, MimgModifier::LodClamp,
                  MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_LZ_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Level0, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4:
        break;
    case Opcode::IMAGE_GATHER4_CL:
        flags.set(MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_GATHER4_L:
        flags.set(MimgModifier::Lod);
        break;
    case Opcode::IMAGE_GATHER4_B:
        flags.set(MimgModifier::LodBias);
        break;
    case Opcode::IMAGE_GATHER4_B_CL:
        flags.set(MimgModifier::LodBias, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_GATHER4_LZ:
        flags.set(MimgModifier::Level0);
        break;
    case Opcode::IMAGE_GATHER4_C:
        flags.set(MimgModifier::Pcf);
        break;
    case Opcode::IMAGE_GATHER4_C_CL:
        flags.set(MimgModifier::Pcf, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_GATHER4_C_L:
        flags.set(MimgModifier::Pcf, MimgModifier::Lod);
        break;
    case Opcode::IMAGE_GATHER4_C_B:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias);
        break;
    case Opcode::IMAGE_GATHER4_C_B_CL:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_GATHER4_C_LZ:
        flags.set(MimgModifier::Pcf, MimgModifier::Level0);
        break;
    case Opcode::IMAGE_GATHER4_O:
        flags.set(MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_CL_O:
        flags.set(MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_L_O:
        flags.set(MimgModifier::Lod, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_B_O:
        flags.set(MimgModifier::LodBias, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_B_CL_O:
        flags.set(MimgModifier::LodBias, MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_LZ_O:
        flags.set(MimgModifier::Level0, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_C_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_C_CL_O:
        flags.set(MimgModifier::Pcf, MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_C_L_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Lod, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_C_B_O:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_C_B_CL_O:
        flags.set(MimgModifier::Pcf, MimgModifier::LodBias, MimgModifier::LodClamp,
                  MimgModifier::Offset);
        break;
    case Opcode::IMAGE_GATHER4_C_LZ_O:
        flags.set(MimgModifier::Pcf, MimgModifier::Level0, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_CD:
        flags.set(MimgModifier::CoarseDerivative);
        break;
    case Opcode::IMAGE_SAMPLE_CD_CL:
        flags.set(MimgModifier::CoarseDerivative, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_C_CD:
        flags.set(MimgModifier::Pcf, MimgModifier::CoarseDerivative);
        break;
    case Opcode::IMAGE_SAMPLE_C_CD_CL:
        flags.set(MimgModifier::Pcf, MimgModifier::CoarseDerivative, MimgModifier::LodClamp);
        break;
    case Opcode::IMAGE_SAMPLE_CD_O:
        flags.set(MimgModifier::CoarseDerivative, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_CD_CL_O:
        flags.set(MimgModifier::CoarseDerivative, MimgModifier::LodClamp, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_CD_O:
        flags.set(MimgModifier::Pcf, MimgModifier::CoarseDerivative, MimgModifier::Offset);
        break;
    case Opcode::IMAGE_SAMPLE_C_CD_CL_O:
        flags.set(MimgModifier::Pcf, MimgModifier::CoarseDerivative, MimgModifier::LodClamp,
                  MimgModifier::Offset);
        break;
    default:
        break;
    }

    return flags.raw();
}

void GcnDecodeContext::decodeInstructionMIMG(uint64_t hexInstruction) {
    // The PS5's opcode has an eighth bit, at 0, and its DIM replaces the PS4's DA.
    u32 op = bit::extract(hexInstruction, 24, 18) | (bit::extract(hexInstruction, 0, 0) << 7);
    u32 dim = bit::extract(hexInstruction, 5, 3);
    m_mimg_word0 = static_cast<u32>(hexInstruction);
    u32 vaddr = bit::extract(hexInstruction, 39, 32);
    u32 vdata = bit::extract(hexInstruction, 47, 40);
    u32 srsrc = bit::extract(hexInstruction, 52, 48);
    u32 ssamp = bit::extract(hexInstruction, 57, 53);

    // With the eighth bit a sample has 16-bit gradients or, when it takes none, is its _A variant,
    // whose addresses and result are the same.
    const u32 low_op = op & 0x7F;
    const bool is_sample = (low_op >= static_cast<u32>(OpcodeMIMG::IMAGE_SAMPLE) &&
                            low_op <= static_cast<u32>(OpcodeMIMG::IMAGE_GATHER4_C_LZ_O)) ||
                           (low_op >= static_cast<u32>(OpcodeMIMG::IMAGE_SAMPLE_CD) &&
                            low_op <= static_cast<u32>(OpcodeMIMG::IMAGE_SAMPLE_C_CD_CL_O));
    const bool is_variant = op != low_op && is_sample;
    if (is_variant) {
        op = low_op;
    }
    m_instruction.opcode = op < static_cast<u32>(OpcodeMIMG::OP_RANGE_MIMG)
                               ? static_cast<Opcode>(op + static_cast<u32>(OpcodeMap::OP_MAP_MIMG))
                           : op == 0xE6 ? Opcode::IMAGE_BVH_INTERSECT_RAY
                           : op == 0xE7 ? Opcode::IMAGE_BVH64_INTERSECT_RAY
                                        : Opcode::UNKNOWN;

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = vaddr;
    m_instruction.src[2].field = OperandField::ScalarGPR;
    m_instruction.src[2].code = srsrc;
    m_instruction.src[3].field = OperandField::ScalarGPR;
    m_instruction.src[3].code = ssamp;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdata;

    m_instruction.control.mimg = *reinterpret_cast<InstControlMIMG*>(&hexInstruction);
    // Cube, 1D and 2D arrays, and 2D MSAA arrays have layers.
    m_instruction.control.mimg.da = dim == 3 || dim == 4 || dim == 5 || dim == 7;
    m_instruction.control.mimg.mod = getMimgModifier(m_instruction.opcode);

    // The addresses it takes: an offset, a bias, a reference and gradients, then the coordinates
    // for the dimension with a LOD, its clamp or a mip. With A16 the
    // bias, the coordinates and what comes with those are of 16 bits.
    constexpr std::array<u32, 8> coords{1, 2, 3, 3, 2, 3, 3, 4};
    constexpr std::array<u32, 8> gradients{1, 2, 3, 2, 1, 2, 2, 2};
    const auto flags = MimgModifierFlags{static_cast<u32>(m_instruction.control.mimg.mod)};
    const bool a16 = m_instruction.control.mimg.a16;
    u32 count = 0;
    u32 slot = 0;
    const auto add = [&](u32 num, bool is_short) {
        // 16-bit ones are in pairs, and what comes after them starts a VGPR.
        for (u32 i = 0; i < num && count < m_instruction.mimg_vaddr.size(); ++i, ++count) {
            const u32 offset = is_short ? i / 2 : i;
            m_mimg_slot[count] = static_cast<u8>(slot + offset);
            m_instruction.mimg_vaddr[count] = static_cast<u8>(vaddr + slot + offset);
            m_instruction.mimg_half[count] = !is_short    ? MimgHalf::None
                                             : i % 2 == 0 ? MimgHalf::Low
                                                          : MimgHalf::High;
        }
        slot += is_short ? (num + 1) / 2 : num;
    };
    if (m_instruction.opcode == Opcode::IMAGE_GET_RESINFO) {
        add(1, a16);
    } else if (m_instruction.opcode == Opcode::IMAGE_BVH_INTERSECT_RAY ||
               m_instruction.opcode == Opcode::IMAGE_BVH64_INTERSECT_RAY) {
        // The node, in one or two, the extent and the origin. With A16 the directions are short.
        add(m_instruction.opcode == Opcode::IMAGE_BVH64_INTERSECT_RAY ? 6 : 5, false);
        add(6, a16);
    } else {
        if (flags.any(MimgModifier::Offset)) {
            add(1, false);
        }
        if (flags.any(MimgModifier::LodBias)) {
            add(1, a16);
        }
        if (flags.any(MimgModifier::Pcf)) {
            add(1, false);
        }
        if (flags.any(MimgModifier::Derivative, MimgModifier::CoarseDerivative)) {
            // A pair of 16-bit ones starts a VGPR for each direction.
            add(gradients[dim], is_variant);
            add(gradients[dim], is_variant);
        }
        const bool has_level = flags.any(MimgModifier::Lod, MimgModifier::LodClamp) ||
                               m_instruction.opcode == Opcode::IMAGE_LOAD_MIP ||
                               m_instruction.opcode == Opcode::IMAGE_STORE_MIP;
        add(coords[dim] + (has_level ? 1 : 0), a16);
    }
    m_instruction.mimg_num_vaddr = count;
}

void GcnDecodeContext::decodeInstructionDS(uint64_t hexInstruction) {
    OpcodeDS op = (OpcodeDS)bit::extract(hexInstruction, 25, 18);
    u32 addr = bit::extract(hexInstruction, 39, 32);
    u32 data0 = bit::extract(hexInstruction, 47, 40);
    u32 data1 = bit::extract(hexInstruction, 55, 48);
    u32 vdst = bit::extract(hexInstruction, 63, 56);

    m_instruction.opcode = Ps5Opcode(InstEncoding::DS, u32(op));

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = addr;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = data0;
    m_instruction.src[2].field = OperandField::VectorGPR;
    m_instruction.src[2].code = data1;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;
    m_instruction.dst_count = 1;

    m_instruction.control.ds = *reinterpret_cast<InstControlDS*>(&hexInstruction);

    auto instFormat = formatOf(InstEncoding::DS, m_instruction.opcode);

    m_instruction.control.ds.dual =
        op == OpcodeDS::DS_WRITE2_B32 || op == OpcodeDS::DS_WRXCHG2_RTN_B32 ||
        op == OpcodeDS::DS_READ2_B32 || op == OpcodeDS::DS_WRITE2_B64 ||
        op == OpcodeDS::DS_WRXCHG2_RTN_B64 || op == OpcodeDS::DS_READ2_B64;

    m_instruction.control.ds.sign = instFormat.src_type == ScalarType::Sint32;

    m_instruction.control.ds.relative =
        op >= OpcodeDS::DS_ADD_SRC2_U32 && op <= OpcodeDS::DS_MAX_SRC2_F64;

    m_instruction.control.ds.stride =
        op == OpcodeDS::DS_WRITE2ST64_B32 || op == OpcodeDS::DS_WRXCHG2ST64_RTN_B32 ||
        op == OpcodeDS::DS_READ2ST64_B32 || op == OpcodeDS::DS_WRITE2ST64_B64 ||
        op == OpcodeDS::DS_WRXCHG2ST64_RTN_B64 || op == OpcodeDS::DS_READ2ST64_B64;

    if (op == OpcodeDS::DS_WRITE_B8 || op == OpcodeDS::DS_READ_I8 || op == OpcodeDS::DS_READ_U8) {
        m_instruction.control.ds.size = 1;
    } else if (op == OpcodeDS::DS_WRITE_B16 || op == OpcodeDS::DS_READ_I16 ||
               op == OpcodeDS::DS_READ_U16) {
        m_instruction.control.ds.size = 2;
    } else {
        if (instFormat.src_type == ScalarType::Sint32 ||
            instFormat.src_type == ScalarType::Uint32) {
            m_instruction.control.ds.size = 4;
        } else if (instFormat.src_type == ScalarType::Sint64 ||
                   instFormat.src_type == ScalarType::Uint64) {
            m_instruction.control.ds.size = 8;
        } else {
            m_instruction.control.ds.size = 0;
        }
    }
}

void GcnDecodeContext::decodeInstructionFLAT(uint64_t hexInstruction) {
    // The PS5's FLAT, GLOBAL and SCRATCH: the address in VADDR, or SADDR and
    // VADDR's offset, data in DATA and results in VDST.
    const s32 offset = static_cast<s32>(bit::extract(hexInstruction, 11, 0) << 20) >> 20;
    u32 op = bit::extract(hexInstruction, 24, 18);
    u32 addr = bit::extract(hexInstruction, 39, 32);
    u32 data = bit::extract(hexInstruction, 47, 40);
    u32 saddr = bit::extract(hexInstruction, 54, 48);
    u32 vdst = bit::extract(hexInstruction, 63, 56);

    m_instruction.opcode = Ps5Opcode(InstEncoding::FLAT, op);

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = addr;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = data;
    m_instruction.src[2].field = getOperandField(saddr);
    m_instruction.src[2].code = saddr;
    m_instruction.dst[0].field = OperandField::VectorGPR;
    m_instruction.dst[0].code = vdst;
    m_instruction.dst_count = 1;

    m_instruction.control.flat.offset = offset;
    m_instruction.control.flat.segment = bit::extract(hexInstruction, 15, 14);
    m_instruction.control.flat.glc = bit::extract(hexInstruction, 16, 16);
    m_instruction.control.flat.slc = bit::extract(hexInstruction, 17, 17);
}

void GcnDecodeContext::decodeInstructionEXP(uint64_t hexInstruction) {
    u32 vsrc0 = bit::extract(hexInstruction, 39, 32);
    u32 vsrc1 = bit::extract(hexInstruction, 47, 40);
    u32 vsrc2 = bit::extract(hexInstruction, 55, 48);
    u32 vsrc3 = bit::extract(hexInstruction, 63, 56);

    m_instruction.opcode = Opcode::EXP;

    m_instruction.src[0].field = OperandField::VectorGPR;
    m_instruction.src[0].code = vsrc0;
    m_instruction.src[1].field = OperandField::VectorGPR;
    m_instruction.src[1].code = vsrc1;
    m_instruction.src[2].field = OperandField::VectorGPR;
    m_instruction.src[2].code = vsrc2;
    m_instruction.src[3].field = OperandField::VectorGPR;
    m_instruction.src[3].code = vsrc3;

    m_instruction.control.exp = *reinterpret_cast<InstControlEXP*>(&hexInstruction);
}

} // namespace Shader::Gcn
