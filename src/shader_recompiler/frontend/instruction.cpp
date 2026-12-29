// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  The S_CBRANCH_CDBG branches are never taken, as no debugger is attached, so they
//               don't split the program.

#include "common/assert.h"
#include "shader_recompiler/frontend/instruction.h"

namespace Shader::Gcn {

u32 GcnInst::BranchTarget(u32 pc) const {
    const s32 simm = static_cast<s32>(control.sopp.simm) * 4;
    const u32 target = pc + simm + 4;
    return target;
}

bool GcnInst::IsTerminateInstruction() const {
    return IsUnconditionalBranch() || IsConditionalBranch() || IsFork() ||
           opcode == Opcode::S_ENDPGM;
}

bool GcnInst::IsUnconditionalBranch() const {
    return opcode == Opcode::S_BRANCH || opcode == Opcode::S_SETPC_B64;
}

bool GcnInst::IsFork() const {
    return opcode == Opcode::S_CBRANCH_I_FORK || opcode == Opcode::S_CBRANCH_G_FORK ||
           opcode == Opcode::S_CBRANCH_JOIN;
}

bool GcnInst::IsConditionalBranch() const {
    switch (opcode) {
    case Opcode::S_CBRANCH_SCC0:
    case Opcode::S_CBRANCH_SCC1:
    case Opcode::S_CBRANCH_VCCZ:
    case Opcode::S_CBRANCH_VCCNZ:
    case Opcode::S_CBRANCH_EXECZ:
    case Opcode::S_CBRANCH_EXECNZ:
        return true;
    case Opcode::S_CBRANCH_CDBGSYS:
    case Opcode::S_CBRANCH_CDBGUSER:
    case Opcode::S_CBRANCH_CDBGSYS_OR_USER:
    case Opcode::S_CBRANCH_CDBGSYS_AND_USER:
        // They branch when a debugger is attached, which it never is: never taken.
        return false;
    default:
        break;
    }
    return false;
}

bool GcnInst::IsCmpx() const {
    if ((opcode >= Opcode::V_CMPX_F_F32 && opcode <= Opcode::V_CMPX_T_F32) ||
        (opcode >= Opcode::V_CMPX_F_F64 && opcode <= Opcode::V_CMPX_T_F64) ||
        (opcode >= Opcode::V_CMPSX_F_F32 && opcode <= Opcode::V_CMPSX_T_F32) ||
        (opcode >= Opcode::V_CMPSX_F_F64 && opcode <= Opcode::V_CMPSX_T_F64) ||
        (opcode >= Opcode::V_CMPX_F_I32 && opcode <= Opcode::V_CMPX_CLASS_F32) ||
        (opcode >= Opcode::V_CMPX_F_I64 && opcode <= Opcode::V_CMPX_CLASS_F64) ||
        (opcode >= Opcode::V_CMPX_F_U32 && opcode <= Opcode::V_CMPX_T_U32) ||
        (opcode >= Opcode::V_CMPX_F_U64 && opcode <= Opcode::V_CMPX_T_U64) ||
        // The PS5's, of 16 bits.
        (opcode >= Opcode::V_CMPX_LT_I16 && opcode <= Opcode::V_CMPX_NE_U16) ||
        (opcode >= Opcode::V_CMPX_LT_F16 && opcode <= Opcode::V_CMPX_NLT_F16) ||
        opcode == Opcode::V_CMPX_LE_U16 || opcode == Opcode::V_CMPX_GE_U16) {
        return true;
    }
    return false;
}

} // namespace Shader::Gcn
