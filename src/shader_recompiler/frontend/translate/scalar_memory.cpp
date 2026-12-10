// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Copied from shadPS4 Emulator Project.
//   2026-12-10  An SGPR offset is read as the operand the PS5's decoder gives, which may be VCC or
//               M0.
//   2026-12-10  A load's dwords go to their registers through SetDst, as the PS5's may load VCC.

#include "shader_recompiler/frontend/translate/translate.h"

namespace Shader::Gcn {

static constexpr u32 SQ_SRC_LITERAL = 0xFF;

void Translator::EmitScalarMemory(const GcnInst& inst) {
    switch (inst.opcode) {
        // SMRD
    case Opcode::S_LOAD_DWORD:
        return S_LOAD_DWORD(1, inst);
    case Opcode::S_LOAD_DWORDX2:
        return S_LOAD_DWORD(2, inst);
    case Opcode::S_LOAD_DWORDX4:
        return S_LOAD_DWORD(4, inst);
    case Opcode::S_LOAD_DWORDX8:
        return S_LOAD_DWORD(8, inst);
    case Opcode::S_LOAD_DWORDX16:
        return S_LOAD_DWORD(16, inst);
    case Opcode::S_BUFFER_LOAD_DWORD:
        return S_BUFFER_LOAD_DWORD(1, inst);
    case Opcode::S_BUFFER_LOAD_DWORDX2:
        return S_BUFFER_LOAD_DWORD(2, inst);
    case Opcode::S_BUFFER_LOAD_DWORDX4:
        return S_BUFFER_LOAD_DWORD(4, inst);
    case Opcode::S_BUFFER_LOAD_DWORDX8:
        return S_BUFFER_LOAD_DWORD(8, inst);
    case Opcode::S_BUFFER_LOAD_DWORDX16:
        return S_BUFFER_LOAD_DWORD(16, inst);
    case Opcode::S_MEMTIME:
        return S_MEMTIME(inst);
    default:
        LogMissingOpcode(inst);
    }
}

// SMRD

// The register a load's dword i goes to: the PS5's loads may load VCC as well as SGPRs.
static InstOperand LoadDword(InstOperand dst, u32 i) {
    if (dst.field == OperandField::VccLo && i == 1) {
        dst.field = OperandField::VccHi;
    } else if (dst.field == OperandField::ScalarGPR) {
        dst.code += i;
    }
    return dst;
}

void Translator::S_LOAD_DWORD(int num_dwords, const GcnInst& inst) {
    const auto& smrd = inst.control.smrd;
    const IR::ScalarReg sbase{inst.src[0].code * 2};
    const IR::U32 dword_offset = [&] -> IR::U32 {
        if (smrd.imm) {
            return ir.Imm32(smrd.offset);
        }
        if (smrd.offset == SQ_SRC_LITERAL) {
            return ir.Imm32(inst.src[1].code);
        }
        return ir.ShiftRightLogical(GetSrc(inst.src[1]), ir.Imm32(2));
    }();
    const IR::Value base =
        ir.CompositeConstruct(ir.GetScalarReg(sbase), ir.GetScalarReg(sbase + 1));
    for (u32 i = 0; i < num_dwords; i++) {
        IR::U32 index = ir.IAdd(dword_offset, ir.Imm32(i));
        SetDst(LoadDword(inst.dst[0], i), ir.ReadConst(base, index));
    }
}

void Translator::S_BUFFER_LOAD_DWORD(int num_dwords, const GcnInst& inst) {
    const auto& smrd = inst.control.smrd;
    const IR::ScalarReg sbase{inst.src[0].code * 2};
    const IR::U32 dword_offset = [&] -> IR::U32 {
        if (smrd.imm) {
            return ir.Imm32(smrd.offset);
        }
        if (smrd.offset == SQ_SRC_LITERAL) {
            return ir.Imm32(inst.src[1].code);
        }
        return ir.ShiftRightLogical(GetSrc(inst.src[1]), ir.Imm32(2));
    }();

    IR::BufferInstInfo buffer_info{};
    buffer_info.pc.Assign(pc);

    const IR::Value vsharp =
        ir.CompositeConstruct(ir.GetScalarReg(sbase), ir.GetScalarReg(sbase + 1),
                              ir.GetScalarReg(sbase + 2), ir.GetScalarReg(sbase + 3));
    for (u32 i = 0; i < num_dwords; i++) {
        const IR::U32 index = ir.IAdd(dword_offset, ir.Imm32(i));
        SetDst(LoadDword(inst.dst[0], i), ir.ReadConstBuffer(vsharp, index, buffer_info));
    }
}

void Translator::S_MEMTIME(const GcnInst& inst) {
    SetDst64(inst.dst[0], ir.Memtime());
}

} // namespace Shader::Gcn
