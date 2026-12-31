// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  GS_ALLOC_REQ does nothing: Vulkan assembles the primitives of the PS5's NGG vertex
//               shader.
//   2026-12-18  S_INST_PREFETCH and S_CODE_END, the PS5's, do nothing, as S_NOP.
//   2026-12-18  S_CLAUSE and S_WAITCNT_DEPCTR, the PS5's scheduling hints, and the S_CBRANCH_CDBG
//               branches, which wait for a debugger that is never attached, do nothing.
//   2026-12-24  A geometry shader's GS_ALLOC_REQ gives the mesh shader's counts.
//   2026-12-24  S_GETPC_B64 into VCC.
//   2026-12-25  The PS5's waits for one counter do nothing, as S_WAITCNT.
//   2026-12-31  S_SETREG_B32 of the scratch memory's address does nothing.

#include "shader_recompiler/frontend/hit_shader.h"
#include "shader_recompiler/frontend/opcodes.h"
#include "shader_recompiler/frontend/translate/translate.h"

namespace Shader::Gcn {

void Translator::EmitFlowControl(const GcnInst& inst) {
    switch (inst.opcode) {
    case Opcode::S_BARRIER:
        return S_BARRIER();
    case Opcode::S_TTRACEDATA:
        LOG_WARNING(Render_Vulkan, "S_TTRACEDATA instruction!");
        return;
    case Opcode::S_SETPRIO:
        LOG_WARNING(Render_Vulkan, "S_SETPRIO instruction!");
        return;
    case Opcode::S_TRAP:
        LOG_WARNING(Render_Vulkan, "S_TRAP instruction!");
        return;
    case Opcode::S_SLEEP:
        LOG_WARNING(Render_Vulkan,
                    "S_SLEEP instruction ignored (wave scheduling delay is not emulated).");
        return;
    case Opcode::S_GETREG_B32:
        return S_GETREG_B32(inst);
    case Opcode::S_GETPC_B64:
        return S_GETPC_B64(inst);
    case Opcode::S_SETREG_B32: {
        // The address of the wave's scratch memory, which only addresses that are left out are in.
        constexpr u32 HWREG_FLAT_SCRATCH_LO = 20;
        constexpr u32 HWREG_FLAT_SCRATCH_HI = 21;
        const u32 reg = static_cast<u32>(inst.control.sopk.simm) & 0x3F;
        if (reg != HWREG_FLAT_SCRATCH_LO && reg != HWREG_FLAT_SCRATCH_HI) {
            LogMissingOpcode(inst);
        }
        return;
    }
    case Opcode::S_SETPC_B64:
    case Opcode::S_WAITCNT:
    case Opcode::S_WAITCNT_VSCNT:
    case Opcode::S_WAITCNT_VMCNT:
    case Opcode::S_WAITCNT_EXPCNT:
    case Opcode::S_WAITCNT_LGKMCNT:
    case Opcode::S_NOP:
    case Opcode::S_INST_PREFETCH:
    case Opcode::S_CODE_END:
    case Opcode::S_CLAUSE:
    case Opcode::S_WAITCNT_DEPCTR:
    case Opcode::S_CBRANCH_CDBGSYS:
    case Opcode::S_CBRANCH_CDBGUSER:
    case Opcode::S_CBRANCH_CDBGSYS_OR_USER:
    case Opcode::S_CBRANCH_CDBGSYS_AND_USER:
    case Opcode::S_CBRANCH_EXECZ:
    case Opcode::S_CBRANCH_SCC0:
    case Opcode::S_CBRANCH_SCC1:
    case Opcode::S_CBRANCH_VCCNZ:
    case Opcode::S_CBRANCH_VCCZ:
    case Opcode::S_CBRANCH_EXECNZ:
    case Opcode::S_BRANCH:
        return;
    case Opcode::S_ENDPGM:
        if (runtime_info.props.callable) {
            // Back to the shader that called this one.
            for (u32 i = 0; i < HitPayloadVgprs; i++) {
                ir.SetPayloadU32(i, ir.GetVectorReg(IR::VectorReg(i)));
            }
            const IR::U32 mask{ir.GetScalarReg(IR::ScalarReg(HitParamsSgpr))};
            const IR::U1 accepts =
                ir.InverseBallot(ir.PackUint2x32(ir.CompositeConstruct(mask, mask)));
            ir.SetPayloadU32(HitPayloadParams,
                             IR::U32{ir.Select(accepts, ir.Imm32(1u), ir.Imm32(0u))});
            return;
        }
        if (info.hw_stage == HwStage::Fragment && valid_mask_exported) {
            ir.Discard(ir.LogicalNot(ir.GetExec()));
        }
        return;
    case Opcode::S_SENDMSG:
        S_SENDMSG(inst);
        return;
    default:
        UNREACHABLE();
    }
}

void Translator::S_BARRIER() {
    ir.Barrier();
}

void Translator::S_GETREG_B32(const GcnInst& inst) {
    const u32 selector = static_cast<u16>(inst.control.sopk.simm);
    const u32 register_id = selector & 0x3f;
    const u32 offset = (selector >> 6) & 0x1f;
    const u32 width = ((selector >> 11) & 0x1f) + 1;
    if (register_id != 4 || offset < 13 || offset + width > 15) {
        UNREACHABLE_MSG("Unsupported S_GETREG_B32 register={} offset={} width={}", register_id,
                        offset, width);
    }
    // Vulkan exposes no shader-engine placement; use one virtual shader engine.
    SetDst(inst.dst[0], ir.Imm32(0));
}

void Translator::S_GETPC_B64(const GcnInst& inst) {
    // Into SGPRs or VCC.
    if (inst.dst[0].field == OperandField::VccLo) {
        ir.SetVccLo(ir.GetPcLo(ir.Imm32(pc)));
        ir.SetVccHi(ir.Imm32(0));
        return;
    }
    const IR::ScalarReg dst{inst.dst[0].code};
    ir.SetScalarReg(dst, ir.GetPcLo(ir.Imm32(pc)));
    ir.SetScalarReg(dst + 1, ir.Imm32(0));
}

void Translator::S_SENDMSG(const GcnInst& inst) {
    const auto& simm = reinterpret_cast<const SendMsgSimm&>(inst.control.sopp.simm);
    switch (simm.msg) {
    case SendMsgSimm::Message::Gs: {
        switch (simm.op) {
        case SendMsgSimm::GsOp::Nop:
            break;
        case SendMsgSimm::GsOp::Cut:
            ir.EmitPrimitive();
            break;
        case SendMsgSimm::GsOp::Emit:
            ir.EmitVertex();
            break;
        case SendMsgSimm::GsOp::EmitCut:
            ir.EmitVertex();
            ir.EmitPrimitive();
            break;
        default:
            UNREACHABLE();
        }
        break;
    }
    case SendMsgSimm::Message::GsDone: {
        break;
    }
    case SendMsgSimm::Message::GsAllocReq:
        // An NGG shader asking for space for its vertices and primitives: Vulkan assembles a
        // vertex shader's primitives, so there's nothing to ask for.
        if (runtime_info.IsMesh()) {
            ir.SetMeshAllocation(ir.GetM0());
        }
        break;
    default:
        UNREACHABLE();
    }
}

} // namespace Shader::Gcn
