// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  V_CMPX writes EXEC alone, as gfx10 does.
//   2026-12-18  The PS5's V_XAD_U32, V_XOR3_B32, V_ADD_NC_U32, V_SUB_NC_U32, V_SUBREV_NC_U32 and
//               V_DOT2C_F32_F16.
//   2026-12-23  Lane masks are one SGPR in the PS5's waves of 32 lanes.
//   2026-12-25  The PS5's V_FMAC, V_FMAMK and V_FMAAK, of 32 and 16 bits, and V_FMA_F16.
//   2026-12-25  The PS5's V_PERMLANE16_B32 and V_PERMLANEX16_B32.
//   2026-12-25  V_CMP_CLASS_F32 with any mask, V_CMPX_CLASS_F32, the 16-bit integer compares and
//               add, the 64-bit shifts with their operands reversed, and a few more.
//   2026-12-26  Every V_CMPX of 64-bit integers.
//   2026-12-26  The compares of 16-bit floats, V_RCP_F16, V_FLOOR_F16, V_CEIL_F16 and V_ADD_NC_I16.
//   2026-12-29  Every V_CMPX of 16-bit integers.
//   2026-12-29  V_PK_FMAC_F16, and the rest of the one operation 16-bit instructions.
//   2026-12-29  V_CMP_CLASS_F16, V_CMPX_CLASS_F16, V_PACK_B32_F16, V_PERM_B32, V_XNOR_B32,
//               V_CEIL_F64 and the compares that are always false or true.

#include <limits>
#include "shader_recompiler/frontend/opcodes.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/profile.h"

namespace Shader::Gcn {

void Translator::EmitVectorAlu(const GcnInst& inst) {
    switch (inst.opcode) {
        // The PS5's
    case Opcode::V_XAD_U32:
        return V_XAD_U32(inst);
    case Opcode::V_XOR3_B32:
        return V_XOR3_B32(inst);
    case Opcode::V_ADD_NC_U32:
        return V_ADD_NC_U32(inst);
    case Opcode::V_SUB_NC_U32:
        return V_SUB_NC_U32(inst, false);
    case Opcode::V_SUBREV_NC_U32:
        return V_SUB_NC_U32(inst, true);
    case Opcode::V_DOT2C_F32_F16:
        return V_DOT2C_F32_F16(inst);
    case Opcode::V_FMAC_F32:
        return V_FMAC_F32(inst);
    case Opcode::V_FMAMK_F32:
        return V_FMAMK_F32(inst);
    case Opcode::V_FMAAK_F32:
        return V_FMA_F32(inst);
    case Opcode::V_FMAC_F16:
        return V_FMAC_F16(inst);
    case Opcode::V_FMAMK_F16:
        return V_FMAMK_F16(inst);
    case Opcode::V_FMAAK_F16:
    case Opcode::V_FMA_F16:
        return V_FMA_F16(inst);
    case Opcode::V_PERMLANE16_B32:
        return V_PERMLANE16_B32(inst, false);
    case Opcode::V_PERMLANEX16_B32:
        return V_PERMLANE16_B32(inst, true);

        // VOP2
    case Opcode::V_CNDMASK_B32:
        return V_CNDMASK_B32(inst);
    case Opcode::V_READLANE_B32:
        return V_READLANE_B32(inst);
    case Opcode::V_WRITELANE_B32:
        return V_WRITELANE_B32(inst);
    case Opcode::V_ADD_F32:
        return V_ADD_F32(inst);
    case Opcode::V_SUB_F32:
        return V_SUB_F32(inst);
    case Opcode::V_SUBREV_F32:
        return V_SUBREV_F32(inst);
    case Opcode::V_MAC_LEGACY_F32:
        return V_MAC_LEGACY_F32(inst);
    case Opcode::V_MUL_LEGACY_F32:
        return V_MUL_LEGACY_F32(inst);
    case Opcode::V_MUL_F32:
        return V_MUL_F32(inst);
    case Opcode::V_MUL_I32_I24:
        return V_MUL_I32_I24(inst, true);
    case Opcode::V_MUL_U32_U24:
        return V_MUL_I32_I24(inst, false);
    case Opcode::V_MIN_LEGACY_F32:
        return V_MIN_F32(inst, true);
    case Opcode::V_MAX_LEGACY_F32:
        return V_MAX_F32(inst, true);
    case Opcode::V_MIN_F32:
        return V_MIN_F32(inst, false);
    case Opcode::V_MAX_F32:
        return V_MAX_F32(inst);
    case Opcode::V_MIN_I32:
        return V_MIN_I32(inst);
    case Opcode::V_MAX_I32:
        return V_MAX_U32(true, inst);
    case Opcode::V_MIN_U32:
        return V_MIN_U32(inst);
    case Opcode::V_MAX_U32:
        return V_MAX_U32(false, inst);
    case Opcode::V_LSHR_B32:
        return V_LSHR_B32(inst);
    case Opcode::V_LSHRREV_B32:
        return V_LSHRREV_B32(inst);
    case Opcode::V_ASHR_I32:
        return V_ASHR_I32(inst);
    case Opcode::V_ASHRREV_I32:
        return V_ASHRREV_I32(inst);
    case Opcode::V_LSHL_B32:
        return V_LSHL_B32(inst);
    case Opcode::V_LSHLREV_B32:
        return V_LSHLREV_B32(inst);
    case Opcode::V_AND_B32:
        return V_AND_B32(inst);
    case Opcode::V_OR_B32:
        return V_OR_B32(false, inst);
    case Opcode::V_XOR_B32:
        return V_OR_B32(true, inst);
    case Opcode::V_BFM_B32:
        return V_BFM_B32(inst);
    case Opcode::V_MAC_F32:
        return V_MAC_F32(inst);
    case Opcode::V_MADMK_F32:
        return V_MADMK_F32(inst);
    case Opcode::V_MADAK_F32:
        return V_FMA_F32(inst);
    case Opcode::V_BCNT_U32_B32:
        return V_BCNT_U32_B32(inst);
    case Opcode::V_MBCNT_LO_U32_B32:
        return V_MBCNT_U32_B32(false, inst);
    case Opcode::V_MBCNT_HI_U32_B32:
        return V_MBCNT_U32_B32(true, inst);
    case Opcode::V_ADD_I32:
        return V_ADD_I32(inst);
    case Opcode::V_SUB_I32:
        return V_SUB_I32(inst);
    case Opcode::V_SUBREV_I32:
        return V_SUBREV_I32(inst);
    case Opcode::V_ADDC_U32:
        return V_ADDC_U32(inst);
    case Opcode::V_SUBB_U32:
    case Opcode::V_SUB_CO_CI_U32:
        return V_SUBB_U32(inst);
    case Opcode::V_SUBBREV_U32:
    case Opcode::V_SUBREV_CO_CI_U32:
        return V_SUBBREV_U32(inst);
    case Opcode::V_LDEXP_F32:
        return V_LDEXP_F32(inst);
    case Opcode::V_CVT_PKNORM_U16_F32:
        return V_CVT_PKNORM_U16_F32(inst);
    case Opcode::V_CVT_PKNORM_I16_F32:
        return V_CVT_PKNORM_I16_F32(inst);
    case Opcode::V_CVT_PKRTZ_F16_F32:
        return V_CVT_PKRTZ_F16_F32(inst);
    case Opcode::V_RCP_F16:
        return V_RCP_F16(inst);
    case Opcode::V_FLOOR_F16:
        return V_FLOOR_F16(inst);
    case Opcode::V_CEIL_F16:
        return V_CEIL_F16(inst);
    case Opcode::V_ADD_F16:
        return V_ADD_F16(inst);
    case Opcode::V_SUB_F16:
        return V_SUB_F16(inst);
    case Opcode::V_MUL_F16:
        return V_MUL_F16(inst);
    case Opcode::V_MAX_F16:
        return V_MAX_F16(inst);
    case Opcode::V_MIN_F16:
        return V_MIN_F16(inst);

        // VOP1
    case Opcode::V_MOV_B32:
        return V_MOV(inst);
    case Opcode::V_READFIRSTLANE_B32:
        return V_READFIRSTLANE_B32(inst);
    case Opcode::V_CVT_I32_F64:
        return V_CVT_I32_F64(inst);
    case Opcode::V_CVT_F64_I32:
        return V_CVT_F64_I32(inst);
    case Opcode::V_CVT_F64_U32:
        return V_CVT_F64_U32(inst);
    case Opcode::V_CVT_F32_I32:
        return V_CVT_F32_I32(inst);
    case Opcode::V_CVT_F32_U32:
        return V_CVT_F32_U32(inst);
    case Opcode::V_CVT_U32_F32:
        return V_CVT_U32_F32(inst);
    case Opcode::V_CVT_I32_F32:
        return V_CVT_I32_F32(inst);
    case Opcode::V_CVT_F16_F32:
        return V_CVT_F16_F32(inst);
    case Opcode::V_CVT_F32_F16:
        return V_CVT_F32_F16(inst);
    case Opcode::V_CVT_FLR_I32_F32:
        return V_CVT_FLR_I32_F32(inst);
    case Opcode::V_CVT_F32_F64:
        return V_CVT_F32_F64(inst);
    case Opcode::V_CVT_F64_F32:
        return V_CVT_F64_F32(inst);
    case Opcode::V_CVT_RPI_I32_F32:
        return V_CVT_RPI_I32_F32(inst);
    case Opcode::V_CVT_OFF_F32_I4:
        return V_CVT_OFF_F32_I4(inst);
    case Opcode::V_CVT_F32_UBYTE0:
        return V_CVT_F32_UBYTE(0, inst);
    case Opcode::V_CVT_F32_UBYTE1:
        return V_CVT_F32_UBYTE(1, inst);
    case Opcode::V_CVT_F32_UBYTE2:
        return V_CVT_F32_UBYTE(2, inst);
    case Opcode::V_CVT_F32_UBYTE3:
        return V_CVT_F32_UBYTE(3, inst);
    case Opcode::V_TRUNC_F64:
        return V_TRUNC_F64(inst);
    case Opcode::V_FLOOR_F64:
        return V_FLOOR_F64(inst);
    case Opcode::V_FRACT_F32:
        return V_FRACT_F32(inst);
    case Opcode::V_TRUNC_F32:
        return V_TRUNC_F32(inst);
    case Opcode::V_CEIL_F32:
        return V_CEIL_F32(inst);
    case Opcode::V_RNDNE_F32:
        return V_RNDNE_F32(inst);
    case Opcode::V_FLOOR_F32:
        return V_FLOOR_F32(inst);
    case Opcode::V_EXP_F32:
        return V_EXP_F32(inst);
    case Opcode::V_LOG_CLAMP_F32:
        return V_LOG_CLAMP_F32(inst);
    case Opcode::V_LOG_F32:
        return V_LOG_F32(inst);
    case Opcode::V_RCP_F32:
        return V_RCP_F32(inst);
    case Opcode::V_RCP_LEGACY_F32:
        return V_RCP_LEGACY_F32(inst);
    case Opcode::V_RCP_F64:
        return V_RCP_F64(inst);
    case Opcode::V_RCP_IFLAG_F32:
        return V_RCP_F32(inst);
    case Opcode::V_RCP_CLAMP_F32:
        return V_RCP_CLAMP_F32(inst);
    case Opcode::V_RSQ_CLAMP_F32:
        return V_RSQ_CLAMP_F32(inst);
    case Opcode::V_RSQ_LEGACY_F32:
        return V_RSQ_LEGACY_F32(inst);
    case Opcode::V_RSQ_F32:
        return V_RSQ_F32(inst);
    case Opcode::V_SQRT_F32:
        return V_SQRT_F32(inst);
    case Opcode::V_SIN_F32:
        return V_SIN_F32(inst);
    case Opcode::V_COS_F32:
        return V_COS_F32(inst);
    case Opcode::V_NOT_B32:
        return V_NOT_B32(inst);
    case Opcode::V_BFREV_B32:
        return V_BFREV_B32(inst);
    case Opcode::V_FFBH_U32:
        return V_FFBH_U32(inst);
    case Opcode::V_FFBL_B32:
        return V_FFBL_B32(inst);
    case Opcode::V_FFBH_I32:
        return V_FFBH_I32(inst);
    case Opcode::V_FREXP_EXP_I32_F64:
        return V_FREXP_EXP_I32_F64(inst);
    case Opcode::V_FREXP_MANT_F64:
        return V_FREXP_MANT_F64(inst);
    case Opcode::V_FRACT_F64:
        return V_FRACT_F64(inst);
    case Opcode::V_FREXP_EXP_I32_F32:
        return V_FREXP_EXP_I32_F32(inst);
    case Opcode::V_FREXP_MANT_F32:
        return V_FREXP_MANT_F32(inst);
    case Opcode::V_MOVRELD_B32:
        return V_MOVRELD_B32(inst);
    case Opcode::V_MOVRELS_B32:
        return V_MOVRELS_B32(inst);
    case Opcode::V_MOVRELSD_B32:
        return V_MOVRELSD_B32(inst);

        // VOPC
        //     V_CMP_{OP16}_F32
    case Opcode::V_CMP_F_F32:
        return V_CMP_F32(ConditionOp::F, true, false, inst);
    case Opcode::V_CMP_LT_F32:
        return V_CMP_F32(ConditionOp::LT, true, false, inst);
    case Opcode::V_CMP_EQ_F32:
        return V_CMP_F32(ConditionOp::EQ, true, false, inst);
    case Opcode::V_CMP_LE_F32:
        return V_CMP_F32(ConditionOp::LE, true, false, inst);
    case Opcode::V_CMP_GT_F32:
        return V_CMP_F32(ConditionOp::GT, true, false, inst);
    case Opcode::V_CMP_LG_F32:
        return V_CMP_F32(ConditionOp::LG, true, false, inst);
    case Opcode::V_CMP_GE_F32:
        return V_CMP_F32(ConditionOp::GE, true, false, inst);
    case Opcode::V_CMP_U_F32:
        return V_CMP_F32(ConditionOp::U, true, false, inst);
    case Opcode::V_CMP_NGE_F32:
        return V_CMP_F32(ConditionOp::LT, false, false, inst);
    case Opcode::V_CMP_NGT_F32:
        return V_CMP_F32(ConditionOp::LE, false, false, inst);
    case Opcode::V_CMP_NLE_F32:
        return V_CMP_F32(ConditionOp::GT, false, false, inst);
    case Opcode::V_CMP_NEQ_F32:
        return V_CMP_F32(ConditionOp::LG, false, false, inst);
    case Opcode::V_CMP_NLT_F32:
        return V_CMP_F32(ConditionOp::GE, false, false, inst);

        //     V_CMPX_{OP16}_F32
    case Opcode::V_CMPX_F_F32:
        return V_CMP_F32(ConditionOp::F, true, true, inst);
    case Opcode::V_CMPX_LT_F32:
        return V_CMP_F32(ConditionOp::LT, true, true, inst);
    case Opcode::V_CMPX_EQ_F32:
        return V_CMP_F32(ConditionOp::EQ, true, true, inst);
    case Opcode::V_CMPX_LE_F32:
        return V_CMP_F32(ConditionOp::LE, true, true, inst);
    case Opcode::V_CMPX_GT_F32:
        return V_CMP_F32(ConditionOp::GT, true, true, inst);
    case Opcode::V_CMPX_LG_F32:
        return V_CMP_F32(ConditionOp::LG, true, true, inst);
    case Opcode::V_CMPX_GE_F32:
        return V_CMP_F32(ConditionOp::GE, true, true, inst);
    case Opcode::V_CMPX_NGE_F32:
        return V_CMP_F32(ConditionOp::LT, false, true, inst);
    case Opcode::V_CMPX_NLG_F32:
        return V_CMP_F32(ConditionOp::EQ, false, true, inst);
    case Opcode::V_CMPX_NGT_F32:
        return V_CMP_F32(ConditionOp::LE, false, true, inst);
    case Opcode::V_CMPX_NLE_F32:
        return V_CMP_F32(ConditionOp::GT, false, true, inst);
    case Opcode::V_CMPX_NEQ_F32:
        return V_CMP_F32(ConditionOp::LG, false, true, inst);
    case Opcode::V_CMPX_NLT_F32:
        return V_CMP_F32(ConditionOp::GE, false, true, inst);

        //     V_CMP_{OP16}_F64
    case Opcode::V_CMP_F_F64:
        return V_CMP_F64(ConditionOp::F, true, false, inst);
    case Opcode::V_CMP_LT_F64:
        return V_CMP_F64(ConditionOp::LT, true, false, inst);
    case Opcode::V_CMP_EQ_F64:
        return V_CMP_F64(ConditionOp::EQ, true, false, inst);
    case Opcode::V_CMP_LE_F64:
        return V_CMP_F64(ConditionOp::LE, true, false, inst);
    case Opcode::V_CMP_GT_F64:
        return V_CMP_F64(ConditionOp::GT, true, false, inst);
    case Opcode::V_CMP_LG_F64:
        return V_CMP_F64(ConditionOp::LG, true, false, inst);
    case Opcode::V_CMP_GE_F64:
        return V_CMP_F64(ConditionOp::GE, true, false, inst);
    case Opcode::V_CMP_U_F64:
        return V_CMP_F64(ConditionOp::U, true, false, inst);
    case Opcode::V_CMP_NGE_F64:
        return V_CMP_F64(ConditionOp::LT, false, false, inst);
    case Opcode::V_CMP_NGT_F64:
        return V_CMP_F64(ConditionOp::LE, false, false, inst);
    case Opcode::V_CMP_NLE_F64:
        return V_CMP_F64(ConditionOp::GT, false, false, inst);
    case Opcode::V_CMP_NEQ_F64:
        return V_CMP_F64(ConditionOp::LG, false, false, inst);
    case Opcode::V_CMP_NLT_F64:
        return V_CMP_F64(ConditionOp::GE, false, false, inst);

        //     V_CMP_{OP8}_I32
    case Opcode::V_CMP_LT_I32:
        return V_CMP_U32(ConditionOp::LT, true, false, inst);
    case Opcode::V_CMP_EQ_I32:
        return V_CMP_U32(ConditionOp::EQ, true, false, inst);
    case Opcode::V_CMP_LE_I32:
        return V_CMP_U32(ConditionOp::LE, true, false, inst);
    case Opcode::V_CMP_GT_I32:
        return V_CMP_U32(ConditionOp::GT, true, false, inst);
    case Opcode::V_CMP_NE_I32:
        return V_CMP_U32(ConditionOp::LG, true, false, inst);
    case Opcode::V_CMP_GE_I32:
        return V_CMP_U32(ConditionOp::GE, true, false, inst);
    case Opcode::V_CMPX_LE_I32:
        return V_CMP_U32(ConditionOp::LE, true, true, inst);

        //     V_CMPX_{OP8}_I32
    case Opcode::V_CMPX_LT_I32:
        return V_CMP_U32(ConditionOp::LT, true, true, inst);
    case Opcode::V_CMPX_EQ_I32:
        return V_CMP_U32(ConditionOp::EQ, true, true, inst);
    case Opcode::V_CMPX_GT_I32:
        return V_CMP_U32(ConditionOp::GT, true, true, inst);
    case Opcode::V_CMPX_LG_I32:
        return V_CMP_U32(ConditionOp::LG, true, true, inst);
    case Opcode::V_CMPX_GE_I32:
        return V_CMP_U32(ConditionOp::GE, true, true, inst);

        //     V_CMP_{OP8}_U32
    case Opcode::V_CMP_F_U32:
        return V_CMP_U32(ConditionOp::F, false, false, inst);
    case Opcode::V_CMP_LT_U32:
        return V_CMP_U32(ConditionOp::LT, false, false, inst);
    case Opcode::V_CMP_EQ_U32:
        return V_CMP_U32(ConditionOp::EQ, false, false, inst);
    case Opcode::V_CMP_LE_U32:
        return V_CMP_U32(ConditionOp::LE, false, false, inst);
    case Opcode::V_CMP_GT_U32:
        return V_CMP_U32(ConditionOp::GT, false, false, inst);
    case Opcode::V_CMP_NE_U32:
        return V_CMP_U32(ConditionOp::LG, false, false, inst);
    case Opcode::V_CMP_GE_U32:
        return V_CMP_U32(ConditionOp::GE, false, false, inst);
    case Opcode::V_CMP_TRU_U32:
        return V_CMP_U32(ConditionOp::TRU, false, false, inst);

        //     V_CMPX_{OP8}_U32
    case Opcode::V_CMPX_F_U32:
        return V_CMP_U32(ConditionOp::F, false, true, inst);
    case Opcode::V_CMPX_LT_U32:
        return V_CMP_U32(ConditionOp::LT, false, true, inst);
    case Opcode::V_CMPX_EQ_U32:
        return V_CMP_U32(ConditionOp::EQ, false, true, inst);
    case Opcode::V_CMPX_LE_U32:
        return V_CMP_U32(ConditionOp::LE, false, true, inst);
    case Opcode::V_CMPX_GT_U32:
        return V_CMP_U32(ConditionOp::GT, false, true, inst);
    case Opcode::V_CMPX_NE_U32:
        return V_CMP_U32(ConditionOp::LG, false, true, inst);
    case Opcode::V_CMPX_GE_U32:
        return V_CMP_U32(ConditionOp::GE, false, true, inst);
    case Opcode::V_CMPX_TRU_U32:
        return V_CMP_U32(ConditionOp::TRU, false, true, inst);

        //     V_CMP_{OP8}_I64
    case Opcode::V_CMP_F_I64:
        return V_CMP_U64(ConditionOp::F, true, false, inst);
    case Opcode::V_CMP_LT_I64:
        return V_CMP_U64(ConditionOp::LT, true, false, inst);
    case Opcode::V_CMP_EQ_I64:
        return V_CMP_U64(ConditionOp::EQ, true, false, inst);
    case Opcode::V_CMP_LE_I64:
        return V_CMP_U64(ConditionOp::LE, true, false, inst);
    case Opcode::V_CMP_GT_I64:
        return V_CMP_U64(ConditionOp::GT, true, false, inst);
    case Opcode::V_CMP_NE_I64:
        return V_CMP_U64(ConditionOp::LG, true, false, inst);
    case Opcode::V_CMP_GE_I64:
        return V_CMP_U64(ConditionOp::GE, true, false, inst);
    case Opcode::V_CMP_TRU_I64:
        return V_CMP_U64(ConditionOp::TRU, true, false, inst);

        //     V_CMPX_{OP8}_I64
    case Opcode::V_CMPX_LT_I64:
        return V_CMP_U64(ConditionOp::LT, true, true, inst);
    case Opcode::V_CMPX_EQ_I64:
        return V_CMP_U64(ConditionOp::EQ, true, true, inst);
    case Opcode::V_CMPX_LE_I64:
        return V_CMP_U64(ConditionOp::LE, true, true, inst);
    case Opcode::V_CMPX_GT_I64:
        return V_CMP_U64(ConditionOp::GT, true, true, inst);
    case Opcode::V_CMPX_LG_I64:
        return V_CMP_U64(ConditionOp::LG, true, true, inst);
    case Opcode::V_CMPX_GE_I64:
        return V_CMP_U64(ConditionOp::GE, true, true, inst);

        //     V_CMP_{OP8}_U64
    case Opcode::V_CMP_EQ_U64:
        return V_CMP_U64(ConditionOp::EQ, false, false, inst);
    case Opcode::V_CMP_NE_U64:
        return V_CMP_U64(ConditionOp::LG, false, false, inst);
    case Opcode::V_CMP_GT_U64:
        return V_CMP_U64(ConditionOp::GT, false, false, inst);
    case Opcode::V_CMP_LE_U64:
        return V_CMP_U64(ConditionOp::LE, false, false, inst);
    case Opcode::V_CMP_GE_U64:
        return V_CMP_U64(ConditionOp::GE, false, false, inst);
    case Opcode::V_CMP_LT_U64:
        return V_CMP_U64(ConditionOp::LT, false, false, inst);

        //     V_CMPX_{OP8}_U64
    case Opcode::V_CMPX_LT_U64:
        return V_CMP_U64(ConditionOp::LT, false, true, inst);
    case Opcode::V_CMPX_LE_U64:
        return V_CMP_U64(ConditionOp::LE, false, true, inst);
    case Opcode::V_CMPX_GT_U64:
        return V_CMP_U64(ConditionOp::GT, false, true, inst);
    case Opcode::V_CMPX_GE_U64:
        return V_CMP_U64(ConditionOp::GE, false, true, inst);
    case Opcode::V_CMPX_EQ_U64:
        return V_CMP_U64(ConditionOp::EQ, false, true, inst);
    case Opcode::V_CMPX_LG_U64:
        return V_CMP_U64(ConditionOp::LG, false, true, inst);

        //     The compares that are always false or true.
    case Opcode::V_CMP_F_I32:
        return V_CMP_U32(ConditionOp::F, true, false, inst);
    case Opcode::V_CMP_T_I32:
        return V_CMP_U32(ConditionOp::TRU, true, false, inst);
    case Opcode::V_CMP_F_U64:
        return V_CMP_U64(ConditionOp::F, false, false, inst);
    case Opcode::V_CMP_T_U64:
        return V_CMP_U64(ConditionOp::TRU, false, false, inst);
    case Opcode::V_CMPX_F_I64:
        return V_CMP_U64(ConditionOp::F, true, true, inst);
    case Opcode::V_CMPX_T_I64:
        return V_CMP_U64(ConditionOp::TRU, true, true, inst);
    case Opcode::V_CMPX_F_U64:
        return V_CMP_U64(ConditionOp::F, false, true, inst);
    case Opcode::V_CMPX_T_U64:
        return V_CMP_U64(ConditionOp::TRU, false, true, inst);

        //     V_CMP_{OP16}_F16 and V_CMPX_{OP16}_F16
    case Opcode::V_CMP_LT_F16:
        return V_CMP_F32(ConditionOp::LT, true, false, inst, true);
    case Opcode::V_CMP_EQ_F16:
        return V_CMP_F32(ConditionOp::EQ, true, false, inst, true);
    case Opcode::V_CMP_LE_F16:
        return V_CMP_F32(ConditionOp::LE, true, false, inst, true);
    case Opcode::V_CMP_GT_F16:
        return V_CMP_F32(ConditionOp::GT, true, false, inst, true);
    case Opcode::V_CMP_LG_F16:
        return V_CMP_F32(ConditionOp::LG, true, false, inst, true);
    case Opcode::V_CMP_GE_F16:
        return V_CMP_F32(ConditionOp::GE, true, false, inst, true);
    case Opcode::V_CMP_U_F16:
        return V_CMP_F32(ConditionOp::U, false, false, inst, true);
    case Opcode::V_CMP_NGE_F16:
        return V_CMP_F32(ConditionOp::LT, false, false, inst, true);
    case Opcode::V_CMP_NGT_F16:
        return V_CMP_F32(ConditionOp::LE, false, false, inst, true);
    case Opcode::V_CMP_NEQ_F16:
        return V_CMP_F32(ConditionOp::LG, false, false, inst, true);
    case Opcode::V_CMP_NLT_F16:
        return V_CMP_F32(ConditionOp::GE, false, false, inst, true);
    case Opcode::V_CMPX_LT_F16:
        return V_CMP_F32(ConditionOp::LT, true, true, inst, true);
    case Opcode::V_CMPX_EQ_F16:
        return V_CMP_F32(ConditionOp::EQ, true, true, inst, true);
    case Opcode::V_CMPX_LE_F16:
        return V_CMP_F32(ConditionOp::LE, true, true, inst, true);
    case Opcode::V_CMPX_GT_F16:
        return V_CMP_F32(ConditionOp::GT, true, true, inst, true);
    case Opcode::V_CMPX_GE_F16:
        return V_CMP_F32(ConditionOp::GE, true, true, inst, true);
    case Opcode::V_CMPX_NGT_F16:
        return V_CMP_F32(ConditionOp::LE, false, true, inst, true);
    case Opcode::V_CMPX_NLE_F16:
        return V_CMP_F32(ConditionOp::GT, false, true, inst, true);
    case Opcode::V_CMPX_NEQ_F16:
        return V_CMP_F32(ConditionOp::LG, false, true, inst, true);
    case Opcode::V_CMPX_NLT_F16:
        return V_CMP_F32(ConditionOp::GE, false, true, inst, true);

    case Opcode::V_CMP_LT_I16:
        return V_CMP_U16(ConditionOp::LT, true, false, inst);
    case Opcode::V_CMP_EQ_I16:
        return V_CMP_U16(ConditionOp::EQ, true, false, inst);
    case Opcode::V_CMP_LE_I16:
        return V_CMP_U16(ConditionOp::LE, true, false, inst);
    case Opcode::V_CMP_GT_I16:
        return V_CMP_U16(ConditionOp::GT, true, false, inst);
    case Opcode::V_CMP_NE_I16:
        return V_CMP_U16(ConditionOp::LG, true, false, inst);
    case Opcode::V_CMP_GE_I16:
        return V_CMP_U16(ConditionOp::GE, true, false, inst);
    case Opcode::V_CMP_LT_U16:
        return V_CMP_U16(ConditionOp::LT, false, false, inst);
    case Opcode::V_CMP_EQ_U16:
        return V_CMP_U16(ConditionOp::EQ, false, false, inst);
    case Opcode::V_CMP_LE_U16:
        return V_CMP_U16(ConditionOp::LE, false, false, inst);
    case Opcode::V_CMP_GT_U16:
        return V_CMP_U16(ConditionOp::GT, false, false, inst);
    case Opcode::V_CMP_NE_U16:
        return V_CMP_U16(ConditionOp::LG, false, false, inst);
    case Opcode::V_CMP_GE_U16:
        return V_CMP_U16(ConditionOp::GE, false, false, inst);
    case Opcode::V_CMPX_LT_I16:
        return V_CMP_U16(ConditionOp::LT, true, true, inst);
    case Opcode::V_CMPX_EQ_I16:
        return V_CMP_U16(ConditionOp::EQ, true, true, inst);
    case Opcode::V_CMPX_LE_I16:
        return V_CMP_U16(ConditionOp::LE, true, true, inst);
    case Opcode::V_CMPX_GT_I16:
        return V_CMP_U16(ConditionOp::GT, true, true, inst);
    case Opcode::V_CMPX_NE_I16:
        return V_CMP_U16(ConditionOp::LG, true, true, inst);
    case Opcode::V_CMPX_GE_I16:
        return V_CMP_U16(ConditionOp::GE, true, true, inst);
    case Opcode::V_CMPX_LT_U16:
        return V_CMP_U16(ConditionOp::LT, false, true, inst);
    case Opcode::V_CMPX_EQ_U16:
        return V_CMP_U16(ConditionOp::EQ, false, true, inst);
    case Opcode::V_CMPX_LE_U16:
        return V_CMP_U16(ConditionOp::LE, false, true, inst);
    case Opcode::V_CMPX_GT_U16:
        return V_CMP_U16(ConditionOp::GT, false, true, inst);
    case Opcode::V_CMPX_NE_U16:
        return V_CMP_U16(ConditionOp::LG, false, true, inst);
    case Opcode::V_CMPX_GE_U16:
        return V_CMP_U16(ConditionOp::GE, false, true, inst);

    case Opcode::V_CMP_CLASS_F32:
        return V_CMP_CLASS_F32(false, inst);
    case Opcode::V_CMPX_CLASS_F32:
        return V_CMP_CLASS_F32(true, inst);

        // VOP3a
    case Opcode::V_MAD_LEGACY_F32:
        return V_MAD_LEGACY_F32(inst);
    case Opcode::V_MAD_F32:
        return V_MAD_F32(inst);
    case Opcode::V_MAD_I32_I24:
        return V_MAD_I32_I24(inst);
    case Opcode::V_MAD_U32_U24:
        return V_MAD_U32_U24(inst);
    case Opcode::V_CUBEID_F32:
        return V_CUBEID_F32(inst);
    case Opcode::V_CUBESC_F32:
        return V_CUBESC_F32(inst);
    case Opcode::V_CUBETC_F32:
        return V_CUBETC_F32(inst);
    case Opcode::V_CUBEMA_F32:
        return V_CUBEMA_F32(inst);
    case Opcode::V_BFE_U32:
        return V_BFE_U32(false, inst);
    case Opcode::V_BFE_I32:
        return V_BFE_U32(true, inst);
    case Opcode::V_BFI_B32:
        return V_BFI_B32(inst);
    case Opcode::V_FMA_F32:
        return V_FMA_F32(inst);
    case Opcode::V_FMA_F64:
        return V_FMA_F64(inst);
    case Opcode::V_MIN3_F32:
        return V_MIN3_F32(inst);
    case Opcode::V_MIN3_I32:
        return V_MIN3_U32(true, inst);
    case Opcode::V_MIN3_U32:
        return V_MIN3_U32(false, inst);
    case Opcode::V_MAX3_F32:
        return V_MAX3_F32(inst);
    case Opcode::V_MAX3_I32:
        return V_MAX3_U32(true, inst);
    case Opcode::V_MAX3_U32:
        return V_MAX3_U32(false, inst);
    case Opcode::V_MED3_F32:
        return V_MED3_F32(inst);
    case Opcode::V_MED3_I32:
        return V_MED3_U32(true, inst);
    case Opcode::V_MED3_U32:
        return V_MED3_U32(false, inst);
    case Opcode::V_SAD_U32:
        return V_SAD_U32(inst);
    case Opcode::V_CVT_PK_U16_U32:
        return V_CVT_PK_U16_U32(inst);
    case Opcode::V_CVT_PK_I16_I32:
        return V_CVT_PK_I16_I32(inst);
    case Opcode::V_CVT_PK_U8_F32:
        return V_CVT_PK_U8_F32(inst);
    case Opcode::V_LSHL_B64:
        return V_LSHL_B64(inst);
    case Opcode::V_LSHR_B64:
        return V_LSHR_B64(inst);
    case Opcode::V_ASHR_I64:
        return V_ASHR_I64(inst);
    case Opcode::V_LSHLREV_B64:
        return V_LSHLREV_B64(inst);
    case Opcode::V_LSHRREV_B64:
        return V_LSHRREV_B64(inst);
    case Opcode::V_ASHRREV_I64:
        return V_ASHRREV_I64(inst);
    case Opcode::V_ADD_NC_I16:
    case Opcode::V_ADD_NC_U16:
        return V_ADD_NC_U16(inst);
    case Opcode::V_ADD_F64:
        return V_ADD_F64(inst);
    case Opcode::V_ALIGNBIT_B32:
        return V_ALIGNBIT_B32(inst);
    case Opcode::V_ALIGNBYTE_B32:
        return V_ALIGNBYTE_B32(inst);
    case Opcode::V_MUL_F64:
        return V_MUL_F64(inst);
    case Opcode::V_MIN_F64:
        return V_MIN_F64(inst);
    case Opcode::V_MAX_F64:
        return V_MAX_F64(inst);
    case Opcode::V_MUL_LO_U32:
        return V_MUL_LO_U32(inst);
    case Opcode::V_MUL_HI_U32:
        return V_MUL_HI_U32(false, inst);
    case Opcode::V_MUL_LO_I32:
        return V_MUL_LO_U32(inst);
    case Opcode::V_MUL_HI_I32:
        return V_MUL_HI_U32(true, inst);
    case Opcode::V_MAD_U64_U32:
        return V_MAD_U64_U32(inst);
    case Opcode::V_LSHRREV_B16:
        return V_LSHRREV_B16(inst);
    case Opcode::V_ASHRREV_I16:
        return V_ASHRREV_I16(inst);
    case Opcode::V_LSHLREV_B16:
        return V_LSHLREV_B16(inst);
    case Opcode::V_ADD_LSHL_U32:
        return V_ADD_LSHL_U32(inst);
    case Opcode::V_LSHL_ADD_U32:
        return V_LSHL_ADD_U32(inst);
    case Opcode::V_MIN3_F16:
        return V_MIN3_F16(inst);
    case Opcode::V_MAX3_F16:
        return V_MAX3_F16(inst);
    case Opcode::V_MED3_F16:
        return V_MED3_F16(inst);
    case Opcode::V_ADD3_U32:
        return V_ADD3_U32(inst);
    case Opcode::V_LSHL_OR_B32:
        return V_LSHL_OR_B32(inst);
    case Opcode::V_AND_OR_B32:
        return V_AND_OR_B32(inst);
    case Opcode::V_OR3_B32:
        return V_OR3_B32(inst);
    case Opcode::V_NOP:
        return;

    // VOP3P
    case Opcode::V_PK_MUL_LO_U16:
        return V_PK_MUL_LO_U16(inst);
    case Opcode::V_PK_ADD_I16:
        return V_PK_ADD_I16(inst);
    case Opcode::V_PK_SUB_I16:
        return V_PK_SUB_I16(inst);
    case Opcode::V_PK_LSHRREV_B16:
        return V_PK_LSHRREV_B16(inst);
    case Opcode::V_PK_LSHLREV_B16:
        return V_PK_LSHLREV_B16(inst);
    case Opcode::V_PK_MAD_U16:
        return V_PK_MAD_U16(inst);
    case Opcode::V_PK_ADD_U16:
        return V_PK_ADD_U16(inst);
    case Opcode::V_PK_SUB_U16:
        return V_PK_SUB_U16(inst);
    case Opcode::V_PK_MAX_U16:
        return V_PK_MAX_U16(inst);
    case Opcode::V_PK_MIN_U16:
        return V_PK_MIN_U16(inst);
    case Opcode::V_PK_FMA_F16:
        return V_PK_FMA_F16(inst);
    case Opcode::V_PK_ADD_F16:
        return V_PK_ADD_F16(inst);
    case Opcode::V_PK_MUL_F16:
        return V_PK_MUL_F16(inst);
    case Opcode::V_PK_MIN_F16:
        return V_PK_MIN_F16(inst);
    case Opcode::V_PK_MAX_F16:
        return V_PK_MAX_F16(inst);
    case Opcode::V_MAD_MIX_F32:
        return V_MAD_MIX_F32(inst);
    case Opcode::V_MAD_MIXLO_F16:
        return V_MAD_MIXLO_F16(inst);
    case Opcode::V_MAD_MIXHI_F16:
        return V_MAD_MIXHI_F16(inst);

    default:
        EmitShortVectorAlu(inst);
    }
}

// The PS5's instructions of 16 bits that are one operation.
void Translator::EmitShortVectorAlu(const GcnInst& inst) {
    const auto f16 = [&](u32 i) -> IR::F32 { return GetSrc16<IR::F32>(inst.src[i]); };
    const auto u16 = [&](u32 i) -> IR::U32 { return GetSrc16<IR::U32, false>(inst.src[i]); };
    const auto i16 = [&](u32 i) -> IR::U32 { return GetSrc16<IR::U32, true>(inst.src[i]); };
    const auto set_f16 = [&](const IR::F32& value) { SetDst16(inst.dst[0], value); };
    const auto set_u16 = [&](const IR::U32& value) { SetDst16<false>(inst.dst[0], value); };
    const auto set_i16 = [&](const IR::U32& value) { SetDst16<true>(inst.dst[0], value); };

    switch (inst.opcode) {
    case Opcode::V_SUBREV_F16:
        return set_f16(IR::F32{ir.FPSub(f16(1), f16(0))});
    case Opcode::V_SQRT_F16:
        return set_f16(ir.FPSqrt(f16(0)));
    case Opcode::V_RSQ_F16:
        return set_f16(IR::F32{ir.FPRecipSqrt(f16(0))});
    case Opcode::V_LOG_F16:
        return set_f16(ir.FPLog2(f16(0)));
    case Opcode::V_EXP_F16:
        return set_f16(ir.FPExp2(f16(0)));
    case Opcode::V_SIN_F16:
        return set_f16(ir.FPSin(f16(0)));
    case Opcode::V_COS_F16:
        return set_f16(ir.FPCos(f16(0)));
    case Opcode::V_FRACT_F16:
        return set_f16(IR::F32{ir.FPFract(f16(0))});
    case Opcode::V_TRUNC_F16:
        return set_f16(IR::F32{ir.FPTrunc(f16(0))});
    case Opcode::V_RNDNE_F16:
        return set_f16(IR::F32{ir.FPRoundEven(f16(0))});
    case Opcode::V_CVT_F16_U16:
        return set_f16(IR::F32{ir.ConvertUToF(32, 32, u16(0))});
    case Opcode::V_CVT_F16_I16:
        return set_f16(IR::F32{ir.ConvertSToF(32, 32, i16(0))});
    case Opcode::V_CVT_U16_F16:
        return set_u16(
            IR::U32{ir.ConvertFToU(32, ir.FPClamp(f16(0), ir.Imm32(0.0f), ir.Imm32(65535.0f)))});
    case Opcode::V_CVT_I16_F16:
        return set_i16(IR::U32{
            ir.ConvertFToS(32, ir.FPClamp(f16(0), ir.Imm32(-32768.0f), ir.Imm32(32767.0f)))});

    case Opcode::V_SUB_NC_U16:
        return set_u16(ir.ISub(u16(0), u16(1)));
    case Opcode::V_SUB_NC_I16:
        return set_i16(ir.ISub(i16(0), i16(1)));
    case Opcode::V_MUL_LO_U16:
        return set_u16(ir.IMul(u16(0), u16(1)));
    case Opcode::V_MAD_U16:
        return set_u16(ir.IAdd(ir.IMul(u16(0), u16(1)), u16(2)));
    case Opcode::V_MAD_I16:
        return set_i16(ir.IAdd(ir.IMul(i16(0), i16(1)), i16(2)));
    case Opcode::V_MIN_U16:
        return set_u16(ir.IMin(u16(0), u16(1), false));
    case Opcode::V_MIN_I16:
        return set_i16(ir.IMin(i16(0), i16(1), true));
    case Opcode::V_MAX_U16:
        return set_u16(ir.IMax(u16(0), u16(1), false));
    case Opcode::V_MAX_I16:
        return set_i16(ir.IMax(i16(0), i16(1), true));
    case Opcode::V_MIN3_U16:
        return set_u16(ir.IMinTri(u16(0), u16(1), u16(2), false));
    case Opcode::V_MIN3_I16:
        return set_i16(ir.IMinTri(i16(0), i16(1), i16(2), true));
    case Opcode::V_MAX3_U16:
        return set_u16(ir.IMaxTri(u16(0), u16(1), u16(2), false));
    case Opcode::V_MAX3_I16:
        return set_i16(ir.IMaxTri(i16(0), i16(1), i16(2), true));
    case Opcode::V_MED3_U16:
        return set_u16(ir.IMedTri(u16(0), u16(1), u16(2), false));
    case Opcode::V_MED3_I16:
        return set_i16(ir.IMedTri(i16(0), i16(1), i16(2), true));

    case Opcode::V_PK_FMAC_F16:
        return V_PK_FMAC_F16(inst);
    case Opcode::V_CMP_CLASS_F16:
        return V_CMP_CLASS_F16(false, inst);
    case Opcode::V_CMPX_CLASS_F16:
        return V_CMP_CLASS_F16(true, inst);
    case Opcode::V_PACK_B32_F16:
        return SetDst(inst.dst[0],
                      ir.BitwiseOr(GetSrc16Bits(inst.src[0]),
                                   ir.ShiftLeftLogical(GetSrc16Bits(inst.src[1]), ir.Imm32(16u))));

        // And the rest of the PS5's one operation instructions of 32 and 64 bits.
    case Opcode::V_PERM_B32:
        return V_PERM_B32(inst);
    case Opcode::V_XNOR_B32:
        return SetDst(inst.dst[0],
                      ir.BitwiseNot(ir.BitwiseXor(GetSrc(inst.src[0]), GetSrc(inst.src[1]))));
    case Opcode::V_CEIL_F64:
        return SetDst64(inst.dst[0], ir.FPCeil(GetSrc64<IR::F64>(inst.src[0])));
    default:
        LogMissingOpcode(inst);
    }
}

// VOP2

// VCC, as the instructions that don't name their lane mask have it.
constexpr InstOperand VccOperand{.field = OperandField::VccLo,
                                 .type = ScalarType::Uint64,
                                 .code = static_cast<u32>(OperandField::VccLo)};

void Translator::V_CNDMASK_B32(const GcnInst& inst) {
    const bool uses_vcc = inst.src[2].field == OperandField::Undefined;
    const IR::U64 mask{GetMask(uses_vcc ? VccOperand : inst.src[2])};
    const IR::Value result = ir.Select(ir.InverseBallot(mask), GetSrc<IR::F32>(inst.src[1]),
                                       GetSrc<IR::F32>(inst.src[0]));
    SetDst(inst.dst[0], IR::U32F32{result});
}

void Translator::V_ADD_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    SetDst(inst.dst[0], ir.FPAdd(src0, src1));
}

void Translator::V_ADD_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    const IR::F64 src1{GetSrc64<IR::F64>(inst.src[1])};
    SetDst64(inst.dst[0], ir.FPAdd(src0, src1));
}

void Translator::V_SUB_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    SetDst(inst.dst[0], ir.FPSub(src0, src1));
}

void Translator::V_SUBREV_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    SetDst(inst.dst[0], ir.FPSub(src1, src0));
}

void Translator::V_MUL_F32(const GcnInst& inst) {
    SetDst(inst.dst[0], ir.FPMul(GetSrc<IR::F32>(inst.src[0]), GetSrc<IR::F32>(inst.src[1])));
}

void Translator::V_MUL_LEGACY_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    SetDst(inst.dst[0], LegacyMul(src0, src1));
}

void Translator::V_MAC_LEGACY_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 dst0{GetSrc<IR::F32>(inst.dst[0])};
    SetDst(inst.dst[0], ir.FPAdd(LegacyMul(src0, src1), dst0));
}

void Translator::V_MAD_LEGACY_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 src2{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPAdd(LegacyMul(src0, src1), src2));
}

void Translator::V_MUL_I32_I24(const GcnInst& inst, bool is_signed) {
    const IR::U32 src0{
        ir.BitFieldExtract(GetSrc(inst.src[0]), ir.Imm32(0), ir.Imm32(24), is_signed)};
    const IR::U32 src1{
        ir.BitFieldExtract(GetSrc(inst.src[1]), ir.Imm32(0), ir.Imm32(24), is_signed)};
    SetDst(inst.dst[0], ir.IMul(src0, src1));
}

void Translator::V_MIN_F32(const GcnInst& inst, bool is_legacy) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};

    const IR::F32 fpmin = ir.FPMin(src0, src1);
    const IR::F32 result =
        is_legacy
            ? IR::F32{ir.Select(ir.LogicalOr(ir.FPIsNan(src0), ir.FPIsNan(src1)), src1, fpmin)}
            : fpmin;
    SetDst(inst.dst[0], result);
}

void Translator::V_MAX_F32(const GcnInst& inst, bool is_legacy) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};

    const IR::F32 fpmax = ir.FPMax(src0, src1);
    const IR::F32 result =
        is_legacy
            ? IR::F32{ir.Select(ir.LogicalOr(ir.FPIsNan(src0), ir.FPIsNan(src1)), src1, fpmax)}
            : fpmax;
    SetDst(inst.dst[0], result);
}

void Translator::V_MIN_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.SMin(src0, src1));
}

void Translator::V_MIN_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.IMin(src0, src1, false));
}

void Translator::V_MAX_U32(bool is_signed, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.IMax(src0, src1, is_signed));
}

void Translator::V_LSHR_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.ShiftRightLogical(src0, ir.BitwiseAnd(src1, ir.Imm32(0x1F))));
}

void Translator::V_LSHRREV_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.ShiftRightLogical(src1, ir.BitwiseAnd(src0, ir.Imm32(0x1F))));
}

void Translator::V_ASHR_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.ShiftRightArithmetic(src0, ir.BitwiseAnd(src1, ir.Imm32(0x1F))));
}

void Translator::V_ASHRREV_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.ShiftRightArithmetic(src1, ir.BitwiseAnd(src0, ir.Imm32(0x1F))));
}

void Translator::V_LSHL_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.ShiftLeftLogical(src0, ir.BitwiseAnd(src1, ir.Imm32(0x1F))));
}

void Translator::V_LSHLREV_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.ShiftLeftLogical(src1, ir.BitwiseAnd(src0, ir.Imm32(0x1F))));
}

void Translator::V_AND_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.BitwiseAnd(src0, src1));
}

void Translator::V_OR_B32(bool is_xor, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0],
           is_xor ? IR::U32{ir.BitwiseXor(src0, src1)} : IR::U32{ir.BitwiseOr(src0, src1)});
}

void Translator::V_BFM_B32(const GcnInst& inst) {
    // bitmask width, S0[4:0]
    const IR::U32 src0{ir.BitFieldExtract(GetSrc(inst.src[0]), ir.Imm32(0), ir.Imm32(5))};
    // bitmask offset, S1[4:0]
    const IR::U32 src1{ir.BitFieldExtract(GetSrc(inst.src[1]), ir.Imm32(0), ir.Imm32(5))};
    const IR::U32 ones = ir.ISub(ir.ShiftLeftLogical(ir.Imm32(1), src0), ir.Imm32(1));
    SetDst(inst.dst[0], ir.ShiftLeftLogical(ones, src1));
}

void Translator::V_MAC_F32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc<IR::F32>(inst.src[1]);
    const auto dst0 = GetSrc<IR::F32>(inst.dst[0]);
    SetDst(inst.dst[0], ir.FPAdd(ir.FPMul(src0, src1), dst0));
}

void Translator::V_MADMK_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 k{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPAdd(ir.FPMul(src0, k), src1));
}

void Translator::V_FMAC_F32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc<IR::F32>(inst.src[1]);
    const auto dst0 = GetSrc<IR::F32>(inst.dst[0]);
    SetDst(inst.dst[0], ir.FPFma(src0, src1, dst0));
}

void Translator::V_FMAMK_F32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc<IR::F32>(inst.src[1]);
    const auto k = GetSrc<IR::F32>(inst.src[2]);
    SetDst(inst.dst[0], ir.FPFma(src0, k, src1));
}

void Translator::V_FMAC_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);
    const auto dst0 = GetSrc16<IR::F32>(inst.dst[0]);
    SetDst16(inst.dst[0], ir.FPFma(src0, src1, dst0));
}

void Translator::V_FMAMK_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);
    const auto k = GetSrc16<IR::F32>(inst.src[2]);
    SetDst16(inst.dst[0], ir.FPFma(src0, k, src1));
}

void Translator::V_FMA_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);
    const auto src2 = GetSrc16<IR::F32>(inst.src[2]);
    SetDst16(inst.dst[0], ir.FPFma(src0, src1, src2));
}

// Each lane of a row of 16 reads any lane of the row, or of the other row of its 32: 4 bits for
// each say which.
void Translator::V_PERMLANE16_B32(const GcnInst& inst, bool is_other_row) {
    const IR::U32 value{GetSrc(inst.src[0])};
    if (CullsPrimitives()) {
        return SetDst(inst.dst[0], value);
    }
    const IR::U32 low_lanes{GetSrc(inst.src[1])};
    const IR::U32 high_lanes{GetSrc(inst.src[2])};
    const bool reads_lanes_off = inst.src[0].op_sel.op_sel;
    const bool reads_zero = inst.src[1].op_sel.op_sel;

    const IR::U32 lane{ir.LaneId()};
    const IR::U1 is_high{ir.INotEqual(ir.BitwiseAnd(lane, ir.Imm32(8u)), ir.Imm32(0u))};
    const IR::U32 shift{ir.ShiftLeftLogical(ir.BitwiseAnd(lane, ir.Imm32(7u)), ir.Imm32(2u))};
    const IR::U32 index{ir.BitFieldExtract(IR::U32{ir.Select(is_high, high_lanes, low_lanes)},
                                           shift, ir.Imm32(4u))};
    IR::U32 row{ir.BitwiseAnd(lane, ir.Imm32(~15u))};
    if (is_other_row) {
        row = ir.BitwiseXor(row, ir.Imm32(16u));
    }
    const IR::U32 source{ir.BitwiseOr(row, index)};
    if (reads_lanes_off) {
        return SetDst(inst.dst[0], ir.Shuffle(value, source));
    }
    const IR::U1 is_on{IsLaneOn(source)};
    // The device may have no lane that's off.
    const IR::U32 result{ir.Shuffle(value, IR::U32{ir.Select(is_on, source, lane)})};
    const IR::U32 other{reads_zero ? ir.Imm32(0u) : GetSrc(inst.dst[0])};
    SetDst(inst.dst[0], IR::U32{ir.Select(is_on, result, other)});
}

void Translator::V_BCNT_U32_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.IAdd(ir.BitCount(src0), src1));
}

void Translator::V_MBCNT_U32_B32(bool hi, const GcnInst& inst) {
    if (CullsPrimitives()) {
        // There are no lanes before it.
        return SetDst(inst.dst[0], GetSrc(inst.src[1]));
    }
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.MaskedBitCount(src0, src1, hi));
}

void Translator::V_ADD_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 result{ir.IAdd(src0, src1)};
    SetDst(inst.dst[0], result);

    SetCarryOut(inst, ir.ILessThan(result, src0, false));
}

void Translator::V_SUB_I32(const GcnInst& inst) {
    // Unsigned components
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 result{ir.ISub(src0, src1)};
    SetDst(inst.dst[0], result);

    const IR::U1 did_underflow{ir.IGreaterThan(src1, src0, false)};
    SetCarryOut(inst, did_underflow);
}

void Translator::V_SUBREV_I32(const GcnInst& inst) {
    // Unsigned components
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 result{ir.ISub(src1, src0)};
    SetDst(inst.dst[0], result);

    const IR::U1 did_underflow{ir.IGreaterThan(src0, src1, false)};
    SetCarryOut(inst, did_underflow);
}

void Translator::V_ADDC_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 carry{GetCarryIn(inst)};
    const IR::U32 result1{ir.IAdd(src0, src1)};
    const IR::U32 result2{ir.IAdd(result1, carry)};
    const IR::U1 carry_out1{ir.ILessThan(result1, src0, false)};
    const IR::U1 carry_out2{ir.ILessThan(result2, result1, false)};
    SetDst(inst.dst[0], result2);

    const IR::U1 did_overflow{ir.LogicalOr(carry_out1, carry_out2)};
    SetCarryOut(inst, did_overflow);
}

void Translator::V_SUBB_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 carry{GetCarryIn(inst)};
    const IR::U32 result{ir.ISub(ir.ISub(src0, src1), carry)};
    SetDst(inst.dst[0], result);

    const IR::U1 underflow{ir.IGreaterThan(src1, src0, false)};
    const IR::U32 difference{ir.ISub(src0, src1)};
    const IR::U1 borrow_underflow{ir.IGreaterThan(carry, difference, false)};
    SetCarryOut(inst, ir.LogicalOr(underflow, borrow_underflow));
}

void Translator::V_SUBBREV_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 carry{GetCarryIn(inst)};
    const IR::U32 result{ir.ISub(ir.ISub(src1, src0), carry)};
    SetDst(inst.dst[0], result);

    const IR::U1 underflow{ir.IGreaterThan(src0, src1, false)};
    const IR::U32 difference{ir.ISub(src1, src0)};
    const IR::U1 borrow_underflow{ir.IGreaterThan(carry, difference, false)};
    SetCarryOut(inst, ir.LogicalOr(underflow, borrow_underflow));
}

void Translator::V_LDEXP_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.FPLdexp(src0, src1));
}

void Translator::V_CVT_PKNORM_U16_F32(const GcnInst& inst) {
    const IR::Value vec_f32 =
        ir.CompositeConstruct(GetSrc<IR::F32>(inst.src[0]), GetSrc<IR::F32>(inst.src[1]));
    SetDst(inst.dst[0], ir.Pack2x16(AmdGpu::NumberFormat::Unorm, vec_f32));
}

void Translator::V_CVT_PKNORM_I16_F32(const GcnInst& inst) {
    const IR::Value vec_f32 =
        ir.CompositeConstruct(GetSrc<IR::F32>(inst.src[0]), GetSrc<IR::F32>(inst.src[1]));
    SetDst(inst.dst[0], ir.Pack2x16(AmdGpu::NumberFormat::Snorm, vec_f32));
}

void Translator::V_CVT_PKRTZ_F16_F32(const GcnInst& inst) {
    const IR::Value vec_f32 =
        ir.CompositeConstruct(GetSrc<IR::F32>(inst.src[0]), GetSrc<IR::F32>(inst.src[1]));
    SetDst(inst.dst[0], ir.Pack2x16(AmdGpu::NumberFormat::Float, vec_f32));
}

void Translator::V_RCP_F16(const GcnInst& inst) {
    SetDst16(inst.dst[0], ir.FPRecip(GetSrc16<IR::F32>(inst.src[0])));
}

void Translator::V_FLOOR_F16(const GcnInst& inst) {
    SetDst16(inst.dst[0], IR::F32{ir.FPFloor(GetSrc16<IR::F32>(inst.src[0]))});
}

void Translator::V_CEIL_F16(const GcnInst& inst) {
    SetDst16(inst.dst[0], IR::F32{ir.FPCeil(GetSrc16<IR::F32>(inst.src[0]))});
}

void Translator::V_ADD_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);

    const auto result = ir.FPAdd(src0, src1);

    SetDst16(inst.dst[0], result);
}

void Translator::V_SUB_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);

    const auto result = ir.FPSub(src0, src1);

    SetDst16(inst.dst[0], result);
}

void Translator::V_MUL_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);

    const auto result = ir.FPMul(src0, src1);

    SetDst16(inst.dst[0], result);
}

void Translator::V_MAX_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);

    const auto result = ir.FPMax(src0, src1);

    SetDst16(inst.dst[0], result);
}

void Translator::V_MIN_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);

    const auto result = ir.FPMin(src0, src1);

    SetDst16(inst.dst[0], result);
}

// VOP1

void Translator::V_MOV(const GcnInst& inst) {
    SetDst(inst.dst[0], GetSrc<IR::F32>(inst.src[0]));
}

void Translator::V_CVT_I32_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertFToS(32, src0));
}

void Translator::V_CVT_F64_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst64(inst.dst[0], ir.ConvertSToF(64, 32, src0));
}

void Translator::V_CVT_F64_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst64(inst.dst[0], ir.ConvertUToF(64, 32, src0));
}

void Translator::V_CVT_F32_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertSToF(32, 32, src0));
}

void Translator::V_CVT_F32_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertUToF(32, 32, src0));
}

void Translator::V_CVT_U32_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertFToU(32, src0));
}

void Translator::V_CVT_I32_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertFToS(32, src0));
}

void Translator::V_CVT_F16_F32(const GcnInst& inst) {
    const IR::F32 src0 = GetSrc<IR::F32>(inst.src[0]);

    IR::U32 src0fp16;
    if (profile.support_float16) {
        const IR::F16 converted = ir.FPConvert(16, src0);
        src0fp16 = ir.UConvert(32, ir.BitCast<IR::U16>(converted));
    } else {
        const IR::U32 packed =
            ir.Pack2x16(AmdGpu::NumberFormat::Float, ir.CompositeConstruct(src0, ir.Imm32(0.f)));
        src0fp16 = ir.BitFieldExtract(packed, ir.Imm32(0U), ir.Imm32(16U));
    }

    SetDst(inst.dst[0], src0fp16);
}

void Translator::V_CVT_F32_F16(const GcnInst& inst) {
    const IR::U32 src0 = GetSrc(inst.src[0]);

    IR::F32 src0l;
    if (profile.support_float16) {
        const IR::U16 converted = ir.UConvert(16, src0);
        src0l = ir.FPConvert(32, ir.BitCast<IR::F16>(converted));
    } else {
        const IR::Value unpacked = ir.Unpack2x16(AmdGpu::NumberFormat::Float, src0);
        src0l = IR::F32{ir.CompositeExtract(unpacked, 0)};
    }

    SetDst(inst.dst[0], src0l);
}

void Translator::V_CVT_RPI_I32_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertFToI(32, true, ir.FPFloor(ir.FPAdd(src0, ir.Imm32(0.5f)))));
}

void Translator::V_CVT_FLR_I32_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.ConvertFToI(32, true, ir.FPFloor(src0)));
}

void Translator::V_CVT_OFF_F32_I4(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    ASSERT(src0.IsImmediate());
    static constexpr std::array IntToFloat = {
        0.0f,     0.0625f,  0.1250f,  0.1875f,  0.2500f,  0.3125f,  0.3750f,  0.4375f,
        -0.5000f, -0.4375f, -0.3750f, -0.3125f, -0.2500f, -0.1875f, -0.1250f, -0.0625f};
    SetDst(inst.dst[0], ir.Imm32(IntToFloat[src0.U32() & 0xF]));
}

void Translator::V_CVT_F32_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPConvert(32, src0));
}

void Translator::V_CVT_F64_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst64(inst.dst[0], ir.FPConvert(64, src0));
}

void Translator::V_CVT_F32_UBYTE(u32 index, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 byte = ir.BitFieldExtract(src0, ir.Imm32(8 * index), ir.Imm32(8));
    SetDst(inst.dst[0], ir.ConvertUToF(32, 32, byte));
}

void Translator::V_TRUNC_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst64(inst.dst[0], ir.FPTrunc(src0));
}

void Translator::V_FLOOR_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst64(inst.dst[0], ir.FPFloor(src0));
}

void Translator::V_FRACT_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPFract(src0));
}

void Translator::V_TRUNC_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPTrunc(src0));
}

void Translator::V_CEIL_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPCeil(src0));
}

void Translator::V_RNDNE_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPRoundEven(src0));
}

void Translator::V_FLOOR_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPFloor(src0));
}

void Translator::V_EXP_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPExp2(src0));
}

void Translator::V_LOG_CLAMP_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 result{ir.FPLog2(src0)};
    const IR::F32 max_val{ir.Imm32(std::numeric_limits<float>::max())};
    const IR::F32 min_val{ir.Imm32(-std::numeric_limits<float>::max())};
    SetDst(inst.dst[0], ir.FPClamp(result, min_val, max_val));
}

void Translator::V_LOG_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPLog2(src0));
}

void Translator::V_RCP_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPRecip(src0));
}

void Translator::V_RCP_LEGACY_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const auto result = ir.FPRecip(src0);
    const auto inf = ir.FPIsInf(result);

    const auto raw_result = ir.ConvertFToU(32, result);
    const auto sign_bit = ir.ShiftRightLogical(raw_result, ir.Imm32(31u));
    const auto sign_bit_set = ir.INotEqual(sign_bit, ir.Imm32(0u));
    const IR::F32 inf_result{ir.Select(sign_bit_set, ir.Imm32(-0.0f), ir.Imm32(0.0f))};
    const IR::F32 val{ir.Select(inf, inf_result, result)};

    SetDst(inst.dst[0], val);
}

void Translator::V_RCP_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst64(inst.dst[0], ir.FPRecip(src0));
}

void Translator::V_RSQ_LEGACY_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 result{ir.FPRecipSqrt(src0)};
    const IR::F32 max_val{ir.Imm32(std::numeric_limits<float>::max())};
    const IR::F32 min_val{ir.Imm32(-std::numeric_limits<float>::max())};
    const IR::F32 clamped{ir.FPClamp(result, min_val, max_val)};
    const IR::F32 zero{ir.Imm32(0.0f)};
    const IR::F32 output{ir.Select(ir.FPEqual(src0, zero), zero, clamped)};
    SetDst(inst.dst[0], output);
}

void Translator::V_RSQ_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPRecipSqrt(src0));
}

void Translator::V_RCP_CLAMP_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 result{ir.FPRecip(src0)};
    const IR::F32 max_val{ir.Imm32(std::numeric_limits<float>::max())};
    const IR::F32 min_val{ir.Imm32(-std::numeric_limits<float>::max())};
    SetDst(inst.dst[0], ir.FPClamp(result, min_val, max_val));
}

void Translator::V_RSQ_CLAMP_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 result{ir.FPRecipSqrt(src0)};
    const IR::F32 max_val{ir.Imm32(std::numeric_limits<float>::max())};
    const IR::F32 min_val{ir.Imm32(-std::numeric_limits<float>::max())};
    SetDst(inst.dst[0], ir.FPClamp(result, min_val, max_val));
}

void Translator::V_SQRT_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPSqrt(src0));
}

void Translator::V_SIN_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPSin(src0));
}

void Translator::V_COS_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPCos(src0));
}

void Translator::V_NOT_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst(inst.dst[0], ir.BitwiseNot(src0));
}

void Translator::V_BFREV_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst(inst.dst[0], ir.BitReverse(src0));
}

void Translator::V_FFBH_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    // Gcn wants the MSB position counting from the left, but SPIR-V counts from the rightmost (LSB)
    // position
    const IR::U32 msb_pos = ir.FindUMsb(src0);
    const IR::U32 pos_from_left = ir.ISub(ir.Imm32(31), msb_pos);
    // Select 0xFFFFFFFF if src0 was 0
    const IR::U1 cond = ir.INotEqual(src0, ir.Imm32(0));
    SetDst(inst.dst[0], IR::U32{ir.Select(cond, pos_from_left, ir.Imm32(~0U))});
}

void Translator::V_FFBL_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    SetDst(inst.dst[0], ir.FindILsb(src0));
}

void Translator::V_FFBH_I32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    // Gcn wants the MSB position counting from the left, but SPIR-V counts from the rightmost (LSB)
    // position
    const IR::U32 msb_pos = ir.FindSMsb(src0);
    const IR::U32 pos_from_left = ir.ISub(ir.Imm32(31), msb_pos);
    // Select 0xFFFFFFFF if src0 was 0 or -1
    const IR::U32 minusOne = ir.Imm32(~0U);
    const IR::U1 cond =
        ir.LogicalAnd(ir.INotEqual(src0, ir.Imm32(0)), ir.INotEqual(src0, minusOne));
    SetDst(inst.dst[0], IR::U32{ir.Select(cond, pos_from_left, minusOne)});
}

void Translator::V_FREXP_EXP_I32_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPFrexpExp(src0));
}

void Translator::V_FREXP_MANT_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst64(inst.dst[0], ir.FPFrexpSig(src0));
}

void Translator::V_FRACT_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    SetDst64(inst.dst[0], ir.FPFract(src0));
}

void Translator::V_FREXP_EXP_I32_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPFrexpExp(src0));
}

void Translator::V_FREXP_MANT_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    SetDst(inst.dst[0], ir.FPFrexpSig(src0));
}

void Translator::V_MOVRELD_B32(const GcnInst& inst) {
    info.has_movrel = true;
    const IR::U32 src_val{GetSrc(inst.src[0])};
    const IR::VectorReg dst_reg{inst.dst[0].code};
    const IR::U32 m0 = ir.GetM0();

    ir.VMovRelD(dst_reg, src_val, m0);
}

void Translator::V_MOVRELS_B32(const GcnInst& inst) {
    info.has_movrel = true;
    const IR::VectorReg src_reg{inst.src[0].code};
    const IR::U32 m0 = ir.GetM0();

    SetDst(inst.dst[0], ir.VMovRelS(src_reg, m0));
}

void Translator::V_MOVRELSD_B32(const GcnInst& inst) {
    info.has_movrel = true;
    const IR::VectorReg src_reg{inst.src[0].code};
    const IR::VectorReg dst_reg{inst.dst[0].code};
    const IR::U32 m0 = ir.GetM0();

    const IR::U32 src_val = ir.VMovRelS(src_reg, m0);
    ir.VMovRelD(dst_reg, src_val, m0);
}

// VOPC

void Translator::V_CMP_F32(ConditionOp op, bool ordered, bool set_exec, const GcnInst& inst,
                           bool is_16_bit) {
    const auto read = [&](const InstOperand& operand) {
        return is_16_bit ? GetSrc16<IR::F32>(operand) : GetSrc<IR::F32>(operand);
    };
    const IR::F32 src0{read(inst.src[0])};
    const IR::F32 src1{read(inst.src[1])};
    const IR::U1 result = [&] {
        switch (op) {
        case ConditionOp::F:
            return ir.Imm1(false);
        case ConditionOp::EQ:
            return ir.FPEqual(src0, src1, ordered);
        case ConditionOp::LG:
            return ir.FPNotEqual(src0, src1, ordered);
        case ConditionOp::GT:
            return ir.FPGreaterThan(src0, src1, ordered);
        case ConditionOp::LT:
            return ir.FPLessThan(src0, src1, ordered);
        case ConditionOp::LE:
            return ir.FPLessThanEqual(src0, src1, ordered);
        case ConditionOp::GE:
            return ir.FPGreaterThanEqual(src0, src1, ordered);
        case ConditionOp::U:
            return ir.LogicalOr(ir.FPIsNan(src0), ir.FPIsNan(src1));
        default:
            UNREACHABLE();
        }
    }();
    if (set_exec) {
        // V_CMPX evaluates on active lanes only. gfx10, the PS5's, writes exec & result to EXEC
        // alone, not to VCC or the SDST destination as the PS4 does.
        const IR::U1 masked{ir.LogicalAnd(ir.GetExec(), result)};
        ir.SetExec(masked);
        return;
    }
    SetMask(inst.dst[1], result);
}

void Translator::V_CMP_F64(ConditionOp op, bool ordered, bool set_exec, const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    const IR::F64 src1{GetSrc64<IR::F64>(inst.src[1])};
    const IR::U1 result = [&] {
        switch (op) {
        case ConditionOp::F:
            return ir.Imm1(false);
        case ConditionOp::EQ:
            return ir.FPEqual(src0, src1, ordered);
        case ConditionOp::LG:
            return ir.FPNotEqual(src0, src1, ordered);
        case ConditionOp::GT:
            return ir.FPGreaterThan(src0, src1, ordered);
        case ConditionOp::LT:
            return ir.FPLessThan(src0, src1, ordered);
        case ConditionOp::LE:
            return ir.FPLessThanEqual(src0, src1, ordered);
        case ConditionOp::GE:
            return ir.FPGreaterThanEqual(src0, src1, ordered);
        case ConditionOp::U:
            return ir.LogicalOr(ir.FPIsNan(src0), ir.FPIsNan(src1));
        default:
            UNREACHABLE();
        }
    }();
    if (set_exec) {
        // See the V_CMPX note in V_CMP_F32.
        const IR::U1 masked{ir.LogicalAnd(ir.GetExec(), result)};
        ir.SetExec(masked);
        return;
    }
    SetMask(inst.dst[1], result);
}

void Translator::V_CMP_U32(ConditionOp op, bool is_signed, bool set_exec, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U1 result = [&] {
        switch (op) {
        case ConditionOp::F:
            return ir.Imm1(false);
        case ConditionOp::TRU:
            return ir.Imm1(true);
        case ConditionOp::EQ:
            return ir.IEqual(src0, src1);
        case ConditionOp::LG:
            return ir.INotEqual(src0, src1);
        case ConditionOp::GT:
            return ir.IGreaterThan(src0, src1, is_signed);
        case ConditionOp::LT:
            return ir.ILessThan(src0, src1, is_signed);
        case ConditionOp::LE:
            return ir.ILessThanEqual(src0, src1, is_signed);
        case ConditionOp::GE:
            return ir.IGreaterThanEqual(src0, src1, is_signed);
        default:
            UNREACHABLE();
        }
    }();
    if (set_exec) {
        // See the V_CMPX note in V_CMP_F32.
        const IR::U1 masked{ir.LogicalAnd(ir.GetExec(), result)};
        ir.SetExec(masked);
        return;
    }
    SetMask(inst.dst[1], result);
}

void Translator::V_CMP_U64(ConditionOp op, bool is_signed, bool set_exec, const GcnInst& inst) {
    const IR::U64 src0{GetSrc64(inst.src[0])};
    const IR::U64 src1{GetSrc64(inst.src[1])};
    const IR::U1 result = [&] {
        switch (op) {
        case ConditionOp::F:
            return ir.Imm1(false);
        case ConditionOp::TRU:
            return ir.Imm1(true);
        case ConditionOp::EQ:
            return ir.IEqual(src0, src1);
        case ConditionOp::LG:
            return ir.INotEqual(src0, src1);
        case ConditionOp::GT:
            return ir.IGreaterThan(src0, src1, is_signed);
        case ConditionOp::LT:
            return ir.ILessThan(src0, src1, is_signed);
        case ConditionOp::LE:
            return ir.ILessThanEqual(src0, src1, is_signed);
        case ConditionOp::GE:
            return ir.IGreaterThanEqual(src0, src1, is_signed);
        default:
            UNREACHABLE();
        }
    }();
    if (set_exec) {
        // See the V_CMPX note in V_CMP_F32.
        const IR::U1 masked{ir.LogicalAnd(ir.GetExec(), result)};
        ir.SetExec(masked);
        return;
    }
    SetMask(inst.dst[1], result);
}

void Translator::V_CMP_U16(ConditionOp op, bool is_signed, bool set_exec, const GcnInst& inst) {
    const auto read = [&](const InstOperand& operand) {
        return is_signed ? GetSrc16<IR::U32, true>(operand) : GetSrc16<IR::U32, false>(operand);
    };
    const IR::U32 src0{read(inst.src[0])};
    const IR::U32 src1{read(inst.src[1])};
    const IR::U1 result = [&] {
        switch (op) {
        case ConditionOp::EQ:
            return ir.IEqual(src0, src1);
        case ConditionOp::LG:
            return ir.INotEqual(src0, src1);
        case ConditionOp::GT:
            return ir.IGreaterThan(src0, src1, is_signed);
        case ConditionOp::LT:
            return ir.ILessThan(src0, src1, is_signed);
        case ConditionOp::LE:
            return ir.ILessThanEqual(src0, src1, is_signed);
        case ConditionOp::GE:
            return ir.IGreaterThanEqual(src0, src1, is_signed);
        default:
            UNREACHABLE();
        }
    }();
    if (set_exec) {
        // See the V_CMPX note in V_CMP_F32.
        ir.SetExec(ir.LogicalAnd(ir.GetExec(), result));
        return;
    }
    SetMask(inst.dst[1], result);
}

void Translator::V_CMP_CLASS_F32(bool set_exec, const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    IR::U1 value;
    if (src1.IsImmediate()) {
        value = ir.FPIsOfClass(src0, src1.U32());
    } else {
        // We don't know the type yet, delay its resolution.
        value = ir.FPCmpClass32(src0, src1);
    }
    if (set_exec) {
        // See the V_CMPX note in V_CMP_F32.
        ir.SetExec(ir.LogicalAnd(ir.GetExec(), value));
        return;
    }
    SetMask(inst.dst[1], value);
}

// The bits of a 16-bit float, a NaN's or a denormal's too.
IR::U32 Translator::GetSrc16Bits(const InstOperand& operand) {
    InstOperand plain = operand;
    plain.input_modifier.abs = false;
    plain.input_modifier.neg = false;
    IR::U32 value = GetSrc16<IR::U32, false>(plain);
    if (operand.input_modifier.abs) {
        value = ir.BitwiseAnd(value, ir.Imm32(0x7FFFu));
    }
    if (operand.input_modifier.neg) {
        value = ir.BitwiseXor(value, ir.Imm32(0x8000u));
    }
    return value;
}

void Translator::V_CMP_CLASS_F16(bool set_exec, const GcnInst& inst) {
    // From the bits, as a denormal is a normal number once it's of 32 bits.
    const IR::U32 bits = GetSrc16Bits(inst.src[0]);
    const IR::U32 mask = GetSrc(inst.src[1]);
    const IR::U32 magnitude = ir.BitwiseAnd(bits, ir.Imm32(0x7FFFu));
    const IR::U1 is_negative = ir.INotEqual(ir.BitwiseAnd(bits, ir.Imm32(0x8000u)), ir.Imm32(0u));
    // Which bit of the mask the value is, by its sign.
    const auto bit = [&](u32 negative, u32 positive) {
        return IR::U32{ir.Select(is_negative, ir.Imm32(negative), ir.Imm32(positive))};
    };
    const auto below = [&](u32 limit) { return ir.ILessThan(magnitude, ir.Imm32(limit), false); };
    IR::U32 index = ir.Imm32(1u);                                   // a quiet NaN
    index = IR::U32{ir.Select(below(0x7E00), ir.Imm32(0u), index)}; // a signaling one
    index = IR::U32{ir.Select(below(0x7C01), bit(2, 9), index)};    // infinity
    index = IR::U32{ir.Select(below(0x7C00), bit(3, 8), index)};    // normal
    index = IR::U32{ir.Select(below(0x0400), bit(4, 7), index)};    // denormal
    index = IR::U32{ir.Select(below(0x0001), bit(5, 6), index)};    // zero
    const IR::U1 value = ir.INotEqual(ir.BitFieldExtract(mask, index, ir.Imm32(1u)), ir.Imm32(0u));
    if (set_exec) {
        // See the V_CMPX note in V_CMP_F32.
        ir.SetExec(ir.LogicalAnd(ir.GetExec(), value));
        return;
    }
    SetMask(inst.dst[1], value);
}

// VOP3a

// Each byte of the third source picks a byte of the result: 0 to 3 of the second source, 4 to 7 of
// the first, 8 to 11 the sign of a half of either, 12 zero, and any other 0xFF.
void Translator::V_PERM_B32(const GcnInst& inst) {
    const IR::U32 high = GetSrc(inst.src[0]);
    const IR::U32 low = GetSrc(inst.src[1]);
    const IR::U32 selectors = GetSrc(inst.src[2]);
    IR::U32 result = ir.Imm32(0u);
    for (u32 i = 0; i < 4; ++i) {
        const IR::U32 selector = ir.BitFieldExtract(selectors, ir.Imm32(i * 8), ir.Imm32(8u));
        const auto below = [&](u32 limit) {
            return ir.ILessThan(selector, ir.Imm32(limit), false);
        };
        const IR::U32 is_odd = ir.BitwiseAnd(selector, ir.Imm32(1u));
        const IR::U32 byte_shift =
            ir.ShiftLeftLogical(ir.BitwiseAnd(selector, ir.Imm32(3u)), ir.Imm32(3u));
        const IR::U32 half_shift = ir.ShiftLeftLogical(is_odd, ir.Imm32(4u));
        const IR::U32 byte =
            ir.BitFieldExtract(IR::U32{ir.Select(below(4), low, high)}, byte_shift, ir.Imm32(8u));
        const IR::U32 half =
            ir.BitFieldExtract(IR::U32{ir.Select(below(10), low, high)}, half_shift, ir.Imm32(16u));
        const IR::U1 is_signed = ir.INotEqual(ir.BitwiseAnd(half, ir.Imm32(0x8000u)), ir.Imm32(0u));
        IR::U32 value = ir.Imm32(0xFFu);
        value = IR::U32{ir.Select(below(13), ir.Imm32(0u), value)};
        value = IR::U32{ir.Select(
            below(12), IR::U32{ir.Select(is_signed, ir.Imm32(0xFFu), ir.Imm32(0u))}, value)};
        value = IR::U32{ir.Select(below(8), byte, value)};
        result = ir.BitwiseOr(result, ir.ShiftLeftLogical(value, ir.Imm32(i * 8)));
    }
    SetDst(inst.dst[0], result);
}

void Translator::V_MAD_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 src2{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPAdd(ir.FPMul(src0, src1), src2));
}

void Translator::V_MAD_I32_I24(const GcnInst& inst, bool is_signed) {
    const IR::U32 src0{
        ir.BitFieldExtract(GetSrc(inst.src[0]), ir.Imm32(0), ir.Imm32(24), is_signed)};
    const IR::U32 src1{
        ir.BitFieldExtract(GetSrc(inst.src[1]), ir.Imm32(0), ir.Imm32(24), is_signed)};
    const IR::U32 src2{GetSrc(inst.src[2])};
    SetDst(inst.dst[0], ir.IAdd(ir.IMul(src0, src1), src2));
}

void Translator::V_MAD_U32_U24(const GcnInst& inst) {
    V_MAD_I32_I24(inst, false);
}

void Translator::V_CUBEID_F32(const GcnInst& inst) {
    const auto x = GetSrc<IR::F32>(inst.src[0]);
    const auto y = GetSrc<IR::F32>(inst.src[1]);
    const auto z = GetSrc<IR::F32>(inst.src[2]);

    SetDst(inst.dst[0], ir.CubeFaceIndex(x, y, z));
}

void Translator::V_CUBESC_F32(const GcnInst& inst) {
    const auto x = GetSrc<IR::F32>(inst.src[0]);
    const auto y = GetSrc<IR::F32>(inst.src[1]);
    const auto z = GetSrc<IR::F32>(inst.src[2]);

    SetDst(inst.dst[0], ir.CubeFaceCoordS(x, y, z));
}

void Translator::V_CUBETC_F32(const GcnInst& inst) {
    const auto x = GetSrc<IR::F32>(inst.src[0]);
    const auto y = GetSrc<IR::F32>(inst.src[1]);
    const auto z = GetSrc<IR::F32>(inst.src[2]);

    SetDst(inst.dst[0], ir.CubeFaceCoordT(x, y, z));
}

void Translator::V_CUBEMA_F32(const GcnInst& inst) {
    const auto x = GetSrc<IR::F32>(inst.src[0]);
    const auto y = GetSrc<IR::F32>(inst.src[1]);
    const auto z = GetSrc<IR::F32>(inst.src[2]);

    SetDst(inst.dst[0], ir.CubeFaceMajorAxis(x, y, z));
}

void Translator::V_BFE_U32(bool is_signed, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    IR::U32 src1{GetSrc(inst.src[1])};
    IR::U32 src2{GetSrc(inst.src[2])};
    if (!src1.IsImmediate()) {
        src1 = ir.BitwiseAnd(src1, ir.Imm32(0x1F));
    }
    if (!src2.IsImmediate()) {
        src2 = ir.BitwiseAnd(src2, ir.Imm32(0x1F));
    }
    SetDst(inst.dst[0], ir.BitFieldExtract(src0, src1, src2, is_signed));
}

void Translator::V_BFI_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{GetSrc(inst.src[2])};
    SetDst(inst.dst[0],
           ir.BitwiseOr(ir.BitwiseAnd(src0, src1), ir.BitwiseAnd(ir.BitwiseNot(src0), src2)));
}

void Translator::V_FMA_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 src2{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPFma(src0, src1, src2));
}

void Translator::V_FMA_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    const IR::F64 src1{GetSrc64<IR::F64>(inst.src[1])};
    const IR::F64 src2{GetSrc64<IR::F64>(inst.src[2])};
    SetDst64(inst.dst[0], ir.FPFma(src0, src1, src2));
}

void Translator::V_MIN3_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 src2{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPMinTri(src0, src1, src2));
}

void Translator::V_MIN3_U32(bool is_signed, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{GetSrc(inst.src[2])};
    SetDst(inst.dst[0], ir.IMinTri(src0, src1, src2, is_signed));
}

void Translator::V_MAX3_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 src2{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPMaxTri(src0, src1, src2));
}

void Translator::V_MAX3_U32(bool is_signed, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{GetSrc(inst.src[2])};
    SetDst(inst.dst[0], ir.IMaxTri(src0, src1, src2, is_signed));
}

void Translator::V_MED3_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::F32 src1{GetSrc<IR::F32>(inst.src[1])};
    const IR::F32 src2{GetSrc<IR::F32>(inst.src[2])};
    SetDst(inst.dst[0], ir.FPMedTri(src0, src1, src2));
}

void Translator::V_MED3_U32(bool is_signed, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{GetSrc(inst.src[2])};
    SetDst(inst.dst[0], ir.IMedTri(src0, src1, src2, is_signed));
}

void Translator::V_SAD(const GcnInst& inst) {
    const IR::U32 abs_diff = ir.IAbs(ir.ISub(GetSrc(inst.src[0]), GetSrc(inst.src[1])));
    SetDst(inst.dst[0], ir.IAdd(abs_diff, GetSrc(inst.src[2])));
}

void Translator::V_SAD_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{GetSrc(inst.src[2])};
    IR::U32 result;
    if (src0.IsImmediate() && src0.U32() == 0U) {
        result = src1;
    } else if (src1.IsImmediate() && src1.U32() == 0U) {
        result = src0;
    } else {
        const IR::U32 max{ir.IMax(src0, src1, false)};
        const IR::U32 min{ir.IMin(src0, src1, false)};
        result = ir.ISub(max, min);
    }
    SetDst(inst.dst[0], ir.IAdd(result, src2));
}

void Translator::V_CVT_PK_U16_U32(const GcnInst& inst) {
    const IR::Value vec_u32 =
        ir.CompositeConstruct(ir.BitCast<IR::F32>(GetSrc<IR::U32>(inst.src[0])),
                              ir.BitCast<IR::F32>(GetSrc<IR::U32>(inst.src[1])));
    SetDst(inst.dst[0], ir.Pack2x16(AmdGpu::NumberFormat::Uint, vec_u32));
}

void Translator::V_CVT_PK_I16_I32(const GcnInst& inst) {
    const IR::Value vec_u32 =
        ir.CompositeConstruct(ir.BitCast<IR::F32>(GetSrc<IR::U32>(inst.src[0])),
                              ir.BitCast<IR::F32>(GetSrc<IR::U32>(inst.src[1])));
    SetDst(inst.dst[0], ir.Pack2x16(AmdGpu::NumberFormat::Sint, vec_u32));
}

void Translator::V_CVT_PK_U8_F32(const GcnInst& inst) {
    const IR::F32 src0{GetSrc<IR::F32>(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{GetSrc(inst.src[2])};

    const IR::F32 clamped{ir.FPClamp(ir.FPRoundEven(src0), ir.Imm32(0.0f), ir.Imm32(255.0f))};
    const IR::F32 value{ir.Select(ir.FPIsNan(src0), ir.Imm32(0.0f), clamped)};
    const IR::U32 value_uint{ir.ConvertFToU(32, value)};
    const IR::U32 offset{ir.ShiftLeftLogical(ir.BitwiseAnd(src1, ir.Imm32(3)), ir.Imm32(3))};
    SetDst(inst.dst[0], ir.BitFieldInsert(src2, value_uint, offset, ir.Imm32(8)));
}

void Translator::V_LSHL_B64(const GcnInst& inst) {
    const IR::U64 src0{GetSrc64(inst.src[0])};
    const IR::U64 src1{GetSrc64(inst.src[1])};
    SetDst64(inst.dst[0], ir.ShiftLeftLogical(src0, ir.BitwiseAnd(src1, ir.Imm64(u64(0x3F)))));
}

void Translator::V_LSHR_B64(const GcnInst& inst) {
    const IR::U64 src0{GetSrc64(inst.src[0])};
    const IR::U64 src1{GetSrc64(inst.src[1])};
    SetDst64(inst.dst[0], ir.ShiftRightLogical(src0, ir.BitwiseAnd(src1, ir.Imm64(u64(0x3F)))));
}

void Translator::V_ASHR_I64(const GcnInst& inst) {
    const IR::U64 src0{GetSrc64(inst.src[0])};
    const IR::U64 src1{GetSrc64(inst.src[1])};
    SetDst64(inst.dst[0], ir.ShiftRightArithmetic(src0, ir.BitwiseAnd(src1, ir.Imm64(u64(0x3F)))));
}

void Translator::V_LSHLREV_B64(const GcnInst& inst) {
    const IR::U32 shift{ir.BitwiseAnd(GetSrc(inst.src[0]), ir.Imm32(0x3Fu))};
    SetDst64(inst.dst[0], ir.ShiftLeftLogical(GetSrc64(inst.src[1]), shift));
}

void Translator::V_LSHRREV_B64(const GcnInst& inst) {
    const IR::U32 shift{ir.BitwiseAnd(GetSrc(inst.src[0]), ir.Imm32(0x3Fu))};
    SetDst64(inst.dst[0], ir.ShiftRightLogical(GetSrc64(inst.src[1]), shift));
}

void Translator::V_ASHRREV_I64(const GcnInst& inst) {
    const IR::U32 shift{ir.BitwiseAnd(GetSrc(inst.src[0]), ir.Imm32(0x3Fu))};
    SetDst64(inst.dst[0], ir.ShiftRightArithmetic(GetSrc64(inst.src[1]), shift));
}

void Translator::V_ADD_NC_U16(const GcnInst& inst) {
    const IR::U32 src0{GetSrc16<IR::U32>(inst.src[0])};
    const IR::U32 src1{GetSrc16<IR::U32>(inst.src[1])};
    SetDst16(inst.dst[0], ir.BitwiseAnd(ir.IAdd(src0, src1), ir.Imm32(0xFFFFu)));
}

void Translator::V_ALIGNBIT_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{ir.BitwiseAnd(GetSrc(inst.src[2]), ir.Imm32(0x1F))};
    const IR::U32 lo{ir.ShiftRightLogical(src1, src2)};
    const IR::U32 hi{
        ir.ShiftLeftLogical(ir.ShiftLeftLogical(src0, ir.Imm32(1)), ir.ISub(ir.Imm32(31), src2))};
    SetDst(inst.dst[0], ir.BitwiseOr(lo, hi));
}

void Translator::V_ALIGNBYTE_B32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 src2{ir.BitwiseAnd(GetSrc(inst.src[2]), ir.Imm32(0x3))};
    const IR::U32 shift{ir.ShiftLeftLogical(src2, ir.Imm32(3))};
    const IR::U32 lo{ir.ShiftRightLogical(src1, shift)};
    const IR::U32 hi{
        ir.ShiftLeftLogical(ir.ShiftLeftLogical(src0, ir.Imm32(1)), ir.ISub(ir.Imm32(31), shift))};
    SetDst(inst.dst[0], ir.BitwiseOr(lo, hi));
}

void Translator::V_MUL_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    const IR::F64 src1{GetSrc64<IR::F64>(inst.src[1])};
    SetDst64(inst.dst[0], ir.FPMul(src0, src1));
}

void Translator::V_MIN_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    const IR::F64 src1{GetSrc64<IR::F64>(inst.src[1])};
    SetDst64(inst.dst[0], ir.FPMin(src0, src1));
}

void Translator::V_MAX_F64(const GcnInst& inst) {
    const IR::F64 src0{GetSrc64<IR::F64>(inst.src[0])};
    const IR::F64 src1{GetSrc64<IR::F64>(inst.src[1])};
    SetDst64(inst.dst[0], ir.FPMax(src0, src1));
}

void Translator::V_MUL_LO_U32(const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    SetDst(inst.dst[0], ir.IMul(src0, src1));
}

void Translator::V_MUL_HI_U32(bool is_signed, const GcnInst& inst) {
    const IR::U32 src0{GetSrc(inst.src[0])};
    const IR::U32 src1{GetSrc(inst.src[1])};
    const IR::U32 hi{ir.IMulHi(src0, src1, is_signed)};
    SetDst(inst.dst[0], hi);
}

void Translator::V_MAD_U64_U32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc64<IR::U64>(inst.src[2]);

    const IR::U64 mul_result = ir.IMul(ir.UConvert(64, src0), ir.UConvert(64, src1));
    const IR::U64 sum_result = ir.IAdd(mul_result, src2);

    SetDst64(inst.dst[0], sum_result);

    const IR::U1 less_src0 = ir.ILessThan(sum_result, mul_result, false);
    const IR::U1 less_src1 = ir.ILessThan(sum_result, src2, false);
    const IR::U1 did_overflow = ir.LogicalOr(less_src0, less_src1);

    SetMask(VccOperand, did_overflow);
}

void Translator::V_LSHLREV_B16(const GcnInst& inst) {
    const auto shift = GetSrc16<IR::U32>(inst.src[0]);
    const auto src = GetSrc16<IR::U32>(inst.src[1]);

    const auto result = ir.ShiftLeftLogical(src, ir.BitwiseAnd(shift, ir.Imm32(0xF)));

    SetDst16(inst.dst[0], result);
}

void Translator::V_LSHRREV_B16(const GcnInst& inst) {
    const auto shift = GetSrc16<IR::U32>(inst.src[0]);
    const auto src = GetSrc16<IR::U32>(inst.src[1]);

    const auto result = ir.ShiftRightLogical(src, ir.BitwiseAnd(shift, ir.Imm32(0xF)));

    SetDst16(inst.dst[0], result);
}

void Translator::V_ASHRREV_I16(const GcnInst& inst) {
    const auto shift = GetSrc16<IR::U32, true>(inst.src[0]);
    const auto src = GetSrc16<IR::U32, true>(inst.src[1]);

    const auto result = ir.ShiftRightArithmetic(src, ir.BitwiseAnd(shift, ir.Imm32(0xF)));

    SetDst16<true>(inst.dst[0], result);
}

void Translator::V_ADD_LSHL_U32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);

    const auto shift = ir.BitwiseAnd(src2, ir.Imm32(0x1F));

    const auto result = ir.ShiftLeftLogical(ir.IAdd(src0, src1), shift);

    SetDst(inst.dst[0], result);
}

void Translator::V_LSHL_ADD_U32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);

    const auto shift = ir.BitwiseAnd(src1, ir.Imm32(0x1F));

    const auto result = ir.IAdd(ir.ShiftLeftLogical(src0, shift), src2);

    SetDst(inst.dst[0], result);
}

void Translator::V_MIN3_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);
    const auto src2 = GetSrc16<IR::F32>(inst.src[2]);

    const auto result = ir.FPMinTri(src0, src1, src2);

    SetDst16(inst.dst[0], result);
}

void Translator::V_MAX3_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);
    const auto src2 = GetSrc16<IR::F32>(inst.src[2]);

    const auto result = ir.FPMaxTri(src0, src1, src2);

    SetDst16(inst.dst[0], result);
}

void Translator::V_MED3_F16(const GcnInst& inst) {
    const auto src0 = GetSrc16<IR::F32>(inst.src[0]);
    const auto src1 = GetSrc16<IR::F32>(inst.src[1]);
    const auto src2 = GetSrc16<IR::F32>(inst.src[2]);

    const auto result = ir.FPMedTri(src0, src1, src2);

    SetDst16(inst.dst[0], result);
}

void Translator::V_ADD3_U32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);

    SetDst(inst.dst[0], ir.IAdd(src0, ir.IAdd(src1, src2)));
}

// The PS5's: D = (S0 ^ S1) + S2.
void Translator::V_XAD_U32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);
    SetDst(inst.dst[0], ir.IAdd(ir.BitwiseXor(src0, src1), src2));
}

// The PS5's: D = S0 ^ S1 ^ S2.
void Translator::V_XOR3_B32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);
    SetDst(inst.dst[0], ir.BitwiseXor(ir.BitwiseXor(src0, src1), src2));
}

// The PS5's add without a carry out: D = S0 + S1.
void Translator::V_ADD_NC_U32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    SetDst(inst.dst[0], ir.IAdd(src0, src1));
}

// The PS5's subtract without a borrow out: D = S0 - S1, or S1 - S0 reversed.
void Translator::V_SUB_NC_U32(const GcnInst& inst, bool reverse) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    SetDst(inst.dst[0], reverse ? ir.ISub(src1, src0) : ir.ISub(src0, src1));
}

// The PS5's: D = S0.lo * S1.lo + S0.hi * S1.hi + D, the sources as pairs of 16-bit floats.
void Translator::V_DOT2C_F32_F16(const GcnInst& inst) {
    const auto src0 = ir.Unpack2x16(AmdGpu::NumberFormat::Float, GetSrc<IR::U32>(inst.src[0]));
    const auto src1 = ir.Unpack2x16(AmdGpu::NumberFormat::Float, GetSrc<IR::U32>(inst.src[1]));
    const auto dst = GetSrc<IR::F32>(inst.dst[0]);
    const IR::F32 lo{
        ir.FPMul(IR::F32{ir.CompositeExtract(src0, 0)}, IR::F32{ir.CompositeExtract(src1, 0)})};
    const IR::F32 hi{
        ir.FPMul(IR::F32{ir.CompositeExtract(src0, 1)}, IR::F32{ir.CompositeExtract(src1, 1)})};
    SetDst(inst.dst[0], ir.FPAdd(ir.FPAdd(lo, hi), dst));
}

void Translator::V_PK_MUL_LO_U16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.IMul(src0.first, src1.first);
    const auto result_hi = ir.IMul(src0.second, src1.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_ADD_I16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32, true>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32, true>(inst.src[1]);

    const auto result_lo = ir.IAdd(src0.first, src1.first);
    const auto result_hi = ir.IAdd(src0.second, src1.second);

    SetDstPk<IR::U32, true>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_SUB_I16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32, true>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32, true>(inst.src[1]);

    const auto result_lo = ir.ISub(src0.first, src1.first);
    const auto result_hi = ir.ISub(src0.second, src1.second);

    SetDstPk<IR::U32, true>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_LSHLREV_B16(const GcnInst& inst) {
    const auto shift = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.ShiftLeftLogical(src.first, shift.first);
    const auto result_hi = ir.ShiftLeftLogical(src.second, shift.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_LSHRREV_B16(const GcnInst& inst) {
    const auto shift = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.ShiftRightLogical(src.first, shift.first);
    const auto result_hi = ir.ShiftRightLogical(src.second, shift.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_MAD_U16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32>(inst.src[1]);
    const auto src2 = GetSrcPk<IR::U32>(inst.src[2]);

    const auto result_lo = ir.IAdd(ir.IMul(src0.first, src1.first), src2.first);
    const auto result_hi = ir.IAdd(ir.IMul(src0.second, src1.second), src2.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_ADD_U16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.IAdd(src0.first, src1.first);
    const auto result_hi = ir.IAdd(src0.second, src1.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_SUB_U16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.ISub(src0.first, src1.first);
    const auto result_hi = ir.ISub(src0.second, src1.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_MAX_U16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.UMax(src0.first, src1.first);
    const auto result_hi = ir.UMax(src0.second, src1.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_MIN_U16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::U32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::U32>(inst.src[1]);

    const auto result_lo = ir.UMin(src0.first, src1.first);
    const auto result_hi = ir.UMin(src0.second, src1.second);

    SetDstPk<IR::U32, false>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_FMA_F16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::F32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::F32>(inst.src[1]);
    const auto src2 = GetSrcPk<IR::F32>(inst.src[2]);

    const auto result_lo = ir.FPFma(src0.first, src1.first, src2.first);
    const auto result_hi = ir.FPFma(src0.second, src1.second, src2.second);

    SetDstPk<IR::F32>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_FMAC_F16(const GcnInst& inst) {
    // It isn't VOP3P: each half of the result is of the sources' same halves.
    const auto halves = [&](InstOperand operand) {
        operand.op_sel.op_sel = false;
        operand.op_sel.op_sel_hi = true;
        return GetSrcPk<IR::F32>(operand);
    };
    const auto src0 = halves(inst.src[0]);
    const auto src1 = halves(inst.src[1]);
    const auto dst = halves(inst.dst[0]);
    SetDstPk<IR::F32>(inst.dst[0], {ir.FPFma(src0.first, src1.first, dst.first),
                                    ir.FPFma(src0.second, src1.second, dst.second)});
}

void Translator::V_PK_ADD_F16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::F32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::F32>(inst.src[1]);

    const auto result_lo = ir.FPAdd(src0.first, src1.first);
    const auto result_hi = ir.FPAdd(src0.second, src1.second);

    SetDstPk<IR::F32>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_MUL_F16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::F32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::F32>(inst.src[1]);

    const auto result_lo = ir.FPMul(src0.first, src1.first);
    const auto result_hi = ir.FPMul(src0.second, src1.second);

    SetDstPk<IR::F32>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_MIN_F16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::F32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::F32>(inst.src[1]);

    const auto result_lo = ir.FPMin(src0.first, src1.first);
    const auto result_hi = ir.FPMin(src0.second, src1.second);

    SetDstPk<IR::F32>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_PK_MAX_F16(const GcnInst& inst) {
    const auto src0 = GetSrcPk<IR::F32>(inst.src[0]);
    const auto src1 = GetSrcPk<IR::F32>(inst.src[1]);

    const auto result_lo = ir.FPMax(src0.first, src1.first);
    const auto result_hi = ir.FPMax(src0.second, src1.second);

    SetDstPk<IR::F32>(inst.dst[0], {result_lo, result_hi});
}

void Translator::V_LSHL_OR_B32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);

    const auto shift = ir.BitwiseAnd(src1, ir.Imm32(0x1F));

    const auto result = ir.BitwiseOr(ir.ShiftLeftLogical(src0, shift), src2);

    SetDst(inst.dst[0], result);
}

void Translator::V_AND_OR_B32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);

    const auto result = ir.BitwiseOr(ir.BitwiseAnd(src0, src1), src2);

    SetDst(inst.dst[0], result);
}

void Translator::V_OR3_B32(const GcnInst& inst) {
    const auto src0 = GetSrc<IR::U32>(inst.src[0]);
    const auto src1 = GetSrc<IR::U32>(inst.src[1]);
    const auto src2 = GetSrc<IR::U32>(inst.src[2]);

    const auto result = ir.BitwiseOr(ir.BitwiseOr(src0, src1), src2);

    SetDst(inst.dst[0], result);
}

void Translator::V_MAD_MIX_F32(const GcnInst& inst) {
    const auto src0 = GetSrcMix(inst.src[0]);
    const auto src1 = GetSrcMix(inst.src[1]);
    const auto src2 = GetSrcMix(inst.src[2]);

    const IR::F32 result = ir.FPAdd(ir.FPMul(src0, src1), src2);

    SetDst(inst.dst[0], result);
}

void Translator::V_MAD_MIXLO_F16(const GcnInst& inst) {
    const auto src0 = GetSrcMix(inst.src[0]);
    const auto src1 = GetSrcMix(inst.src[1]);
    const auto src2 = GetSrcMix(inst.src[2]);

    IR::F32 result = ir.FPAdd(ir.FPMul(src0, src1), src2);
    if (inst.dst[0].output_modifier.clamp) {
        result = ir.FPSaturate(result);
    }
    const IR::F16 result_f16 = ir.FPConvert(16, result);
    const IR::U16 result_f16_u16 = ir.BitCast<IR::U16, IR::F16>(result_f16);

    const IR::U32 old_value{GetSrc(inst.dst[0])};
    const IR::U32 new_value{
        ir.BitFieldInsert(old_value, ir.UConvert(32, result_f16_u16), ir.Imm32(0U), ir.Imm32(16U))};
    ir.SetVectorReg(IR::VectorReg{inst.dst[0].code}, new_value);
}

void Translator::V_MAD_MIXHI_F16(const GcnInst& inst) {
    const auto src0 = GetSrcMix(inst.src[0]);
    const auto src1 = GetSrcMix(inst.src[1]);
    const auto src2 = GetSrcMix(inst.src[2]);

    IR::F32 result = ir.FPAdd(ir.FPMul(src0, src1), src2);
    if (inst.dst[0].output_modifier.clamp) {
        result = ir.FPSaturate(result);
    }
    const IR::F16 result_f16 = ir.FPConvert(16, result);
    const IR::U16 result_f16_u16 = ir.BitCast<IR::U16, IR::F16>(result_f16);

    const IR::U32 old_value{GetSrc(inst.dst[0])};
    const IR::U32 new_value{ir.BitFieldInsert(old_value, ir.UConvert(32, result_f16_u16),
                                              ir.Imm32(16U), ir.Imm32(16U))};
    ir.SetVectorReg(IR::VectorReg{inst.dst[0].code}, new_value);
}

IR::U32 Translator::GetCarryIn(const GcnInst& inst) {
    // VOP3 names it, VOP2 doesn't.
    const IR::U64 carry{GetMask(inst.src_count == 3 ? inst.src[2] : VccOperand)};
    return IR::U32{ir.Select(ir.InverseBallot(carry), ir.Imm32(1), ir.Imm32(0))};
}

void Translator::SetCarryOut(const GcnInst& inst, const IR::U1& carry) {
    // VOP3 names it, VOP2 doesn't.
    SetMask(inst.dst_count == 2 ? inst.dst[1] : VccOperand, carry);
}

IR::F32 Translator::LegacyMul(const IR::F32& a, const IR::F32& b) {
    // DX9 rules, 0.0 * x = 0.0
    const IR::F32 zero{ir.Imm32(0.0f)};
    const IR::U1 either_zero{ir.LogicalOr(ir.FPEqual(a, zero), ir.FPEqual(b, zero))};
    return IR::F32{ir.Select(either_zero, zero, ir.FPMul(a, b))};
}

} // namespace Shader::Gcn
