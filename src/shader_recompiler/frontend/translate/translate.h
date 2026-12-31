// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  The PS5's S_BFE_U64, S_LSHL4_ADD_U32, S_ANDN1_SAVEEXEC_B64, V_XAD_U32, V_XOR3_B32,
//               V_ADD_NC_U32, V_SUB_NC_U32, V_SUBREV_NC_U32 and V_DOT2C_F32_F16.
//   2026-12-18  ScanVertexFetch and EmitVertexFetchLoad, the PS5's vertex fetch.
//   2026-12-23  The lane masks of the PS5's 32-lane waves: GetMask, GetMask32 and SetMask. The
//               S_PACKs and DPP's row shifts.
//   2026-12-24  EmitMeshPrologue and LoadMeshAttribute, the PS5's geometry shader's.
//   2026-12-24  SelectSubDword and InsertSubDword.
//   2026-12-24  S_LSHL1_ADD_U32, S_LSHL2_ADD_U32 and S_LSHL3_ADD_U32, and ScalarMemoryOffset.
//   2026-12-24  S_MUL_HI.
//   2026-12-25  V_FMAC, V_FMAMK, V_FMA_F16 and DS_ADDTID.
//   2026-12-25  The rest of DPP, and V_PERMLANE16_B32.
//   2026-12-25  The instructions Unreal Engine's shaders were missing.
//   2026-12-25  CullsPrimitives.
//   2026-12-29  RegPart, and S_QUADMASK.

#pragma once

#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/instruction.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/condition.h"
#include "shader_recompiler/ir/ir_emitter.h"

namespace Shader {
struct Info;
struct Profile;
} // namespace Shader

namespace Shader::Gcn {

enum class ConditionOp : u32 {
    F,
    EQ,
    LG, // NE
    GT,
    GE,
    LT,
    LE,
    TRU,
    U,
};

enum class AtomicOp : u32 {
    Swap,
    CmpSwap,
    Add,
    Sub,
    Smin,
    Umin,
    Smax,
    Umax,
    And,
    Or,
    Xor,
    Inc,
    Dec,
    FCmpSwap,
    Fmin,
    Fmax,
};

enum class NegateMode : u32 {
    None,
    Src1,
    Result,
};

template <typename T>
using pk_type = std::pair<T, T>;

static constexpr size_t MaxInterpVgpr = 16;

// What of a register an instruction reads or writes.
enum class RegPart : u32 {
    All,
    Low,
    High,
};

// Where a shader that traces rays calls the one for what a ray has hit, or for a miss, and the VGPR
// where that one leaves the distance, which is negative for a miss. A shader that tells whether a
// hit counts leaves that in the SGPR instead.
struct RayCall {
    u32 pc;
    std::optional<u32> distance_vgpr;
    std::optional<u32> accepts_sgpr;
};

/// The calls in a program that's known, which one that calls others needs to run.
[[nodiscard]] std::span<const RayCall> FindRayCalls(u64 pgm_hash);

class Translator {
public:
    explicit Translator(Info& info, const RuntimeInfo& runtime_info, const Profile& profile);

    void Translate(IR::Block* block, u32 pc, IR::Condition cond,
                   std::span<const GcnInst> inst_list);
    void TranslateInstruction(const GcnInst& inst);

    // Instruction categories
    void EmitPrologue(IR::Block* first_block);
    void EmitMeshPrologue();
    void EmitFetch(const GcnInst& inst);
    // The PS5's vertex fetch: finds the buffer loads of the vertex shader's attributes.
    void ScanVertexFetch(std::span<const GcnInst> inst_list);

    // Finds whether the shader traces rays.
    void ScanRayTracing(std::span<const GcnInst> inst_list);

    // Finds the VGPRs that a wave keeps values of its own in, by a lane's number.
    void ScanLaneRegisters(std::span<const GcnInst> inst_list);
    void EmitVertexFetchLoad(const GcnInst& inst, u32 attribute);
    IR::Value LoadMeshAttribute(const IR::U32& index, u32 attribute);
    void EmitExport(const GcnInst& inst);
    void EmitFlowControl(const GcnInst& inst);
    void EmitScalarAlu(const GcnInst& inst);
    void EmitScalarMemory(const GcnInst& inst);
    void EmitVectorAlu(const GcnInst& inst);
    void EmitShortVectorAlu(const GcnInst& inst);
    void EmitVectorInterpolation(const GcnInst& inst);
    void EmitDataShare(const GcnInst& inst);
    void EmitVectorMemory(const GcnInst& inst);

    // Instruction encodings
    void EmitSOPC(const GcnInst& inst);
    void EmitSOPK(const GcnInst& inst);

    // Scalar ALU
    // SOP2
    void S_ADD_U32(const GcnInst& inst);
    void S_SUB_U32(const GcnInst& inst);
    void S_SUBB_U32(const GcnInst& inst);
    void S_ADD_I32(const GcnInst& inst);
    void S_SUB_I32(const GcnInst& inst);
    void S_ADDC_U32(const GcnInst& inst);
    void S_MIN_U32(bool is_signed, const GcnInst& inst);
    void S_MAX_U32(bool is_signed, const GcnInst& inst);
    void S_CSELECT_B32(const GcnInst& inst);
    void S_CSELECT_B64(const GcnInst& inst);
    void S_AND_B32(NegateMode negate, const GcnInst& inst);
    void S_AND_B64(NegateMode negate, const GcnInst& inst);
    void S_OR_B32(const GcnInst& inst);
    void S_OR_B64(NegateMode negate, bool is_xor, const GcnInst& inst);
    void S_XOR_B32(const GcnInst& inst);
    void S_LSHL_B32(const GcnInst& inst);
    void S_LSHL_B64(const GcnInst& inst);
    void S_LSHR_B32(const GcnInst& inst);
    void S_LSHR_B64(const GcnInst& inst);
    void S_ASHR_I32(const GcnInst& inst);
    void S_ASHR_I64(const GcnInst& inst);
    void S_BFM_B32(const GcnInst& inst);
    void S_BFM_B64(const GcnInst& inst);
    void S_MUL_I32(const GcnInst& inst);
    void S_MUL_HI(const GcnInst& inst, bool is_signed);
    void S_BFE(const GcnInst& inst, bool is_signed);
    void S_BFE_U64(const GcnInst& inst);
    void S_PACK_B32_B16(bool src0_high, bool src1_high, const GcnInst& inst);
    void S_LSHL_ADD_U32(const GcnInst& inst, u32 shift);
    void S_BFE_I32(const GcnInst& inst);
    void S_ABSDIFF_I32(const GcnInst& inst);
    void S_NOT_B32(const GcnInst& inst);

    // SOPK
    void S_MOVK(const GcnInst& inst, bool is_conditional);
    void S_CMPK(ConditionOp cond, bool is_signed, const GcnInst& inst);
    void S_ADDK_I32(const GcnInst& inst);
    void S_MULK_I32(const GcnInst& inst);

    // SOP1
    void S_MOV(const GcnInst& inst);
    void S_MOV_B64(const GcnInst& inst);
    void S_NOT_B64(const GcnInst& inst);
    void S_BREV_B32(const GcnInst& inst);
    void S_BITREPLICATE_B64_B32(const GcnInst& inst);
    void S_QUADMASK(bool is_64, const GcnInst& inst);
    void S_BREV_B64(const GcnInst& inst);
    void S_NOR_B32(const GcnInst& inst);
    void S_CMP_U64(ConditionOp cond, const GcnInst& inst);
    void S_BCNT1_I32_B32(const GcnInst& inst);
    void S_BCNT1_I32_B64(const GcnInst& inst);
    void S_FF1_I32_B32(const GcnInst& inst);
    void S_FF1_I32_B64(const GcnInst& inst);
    void S_FLBIT_I32_B32(const GcnInst& inst);
    void S_FLBIT_I32_B64(const GcnInst& inst);
    void S_BITSET_B32(const GcnInst& inst, u32 bit_value);
    void S_BITSET_B64(const GcnInst& inst, u32 bit_value);
    void S_GETREG_B32(const GcnInst& inst);
    void S_GETPC_B64(const GcnInst& inst);
    void S_SAVEEXEC(NegateMode negate, bool is_or, bool is_32, const GcnInst& inst);
    void S_ABS_I32(const GcnInst& inst);
    void S_ANDN1_SAVEEXEC(bool is_32, const GcnInst& inst);

    // SOPC
    void S_CMP(ConditionOp cond, bool is_signed, const GcnInst& inst);
    void S_BITCMP(bool compare_mode, u32 bits, const GcnInst& inst);

    // SOPP
    void S_BARRIER();
    void S_SENDMSG(const GcnInst& inst);

    // Scalar Memory
    // SMRD
    IR::U32 ScalarMemoryOffset(const GcnInst& inst);
    void S_LOAD_DWORD(int num_dwords, const GcnInst& inst);
    void S_BUFFER_LOAD_DWORD(int num_dwords, const GcnInst& inst);
    void S_MEMTIME(const GcnInst& inst);

    // Vector ALU
    // VOP2
    void V_CNDMASK_B32(const GcnInst& inst);
    IR::U32 GetLaneIndex(u32 base, const IR::U32& lane);
    void V_READLANE_B32(const GcnInst& inst);
    void V_WRITELANE_B32(const GcnInst& inst);
    void V_ADD_F32(const GcnInst& inst);
    void V_ADD_F64(const GcnInst& inst);
    void V_SUB_F32(const GcnInst& inst);
    void V_SUBREV_F32(const GcnInst& inst);
    void V_MUL_F32(const GcnInst& inst);
    void V_MUL_LEGACY_F32(const GcnInst& inst);
    void V_MAC_LEGACY_F32(const GcnInst& inst);
    void V_MAD_LEGACY_F32(const GcnInst& inst);
    void V_MUL_I32_I24(const GcnInst& inst, bool is_signed);
    void V_MIN_F32(const GcnInst& inst, bool is_legacy = false);
    void V_MAX_F32(const GcnInst& inst, bool is_legacy = false);
    void V_MIN_I32(const GcnInst& inst);
    void V_MIN_U32(const GcnInst& inst);
    void V_MAX_U32(bool is_signed, const GcnInst& inst);
    void V_LSHR_B32(const GcnInst& inst);
    void V_LSHRREV_B32(const GcnInst& inst);
    void V_ASHR_I32(const GcnInst& inst);
    void V_ASHRREV_I32(const GcnInst& inst);
    void V_LSHL_B32(const GcnInst& inst);
    void V_LSHLREV_B32(const GcnInst& inst);
    void V_AND_B32(const GcnInst& inst);
    void V_OR_B32(bool is_xor, const GcnInst& inst);
    void V_BFM_B32(const GcnInst& inst);
    void V_MAC_F32(const GcnInst& inst);
    void V_MADMK_F32(const GcnInst& inst);
    void V_FMAC_F32(const GcnInst& inst);
    void V_FMAMK_F32(const GcnInst& inst);
    void V_FMAC_F16(const GcnInst& inst);
    void V_FMAMK_F16(const GcnInst& inst);
    void V_FMA_F16(const GcnInst& inst);
    void V_PERMLANE16_B32(const GcnInst& inst, bool is_other_row);
    void V_BCNT_U32_B32(const GcnInst& inst);
    void V_MBCNT_U32_B32(bool hi, const GcnInst& inst);
    void V_ADD_I32(const GcnInst& inst);
    void V_SUB_I32(const GcnInst& inst);
    void V_SUBREV_I32(const GcnInst& inst);
    void V_ADDC_U32(const GcnInst& inst);
    void V_SUBB_U32(const GcnInst& inst);
    void V_SUBBREV_U32(const GcnInst& inst);
    void V_LDEXP_F32(const GcnInst& inst);
    void V_CVT_PKNORM_U16_F32(const GcnInst& inst);
    void V_CVT_PKNORM_I16_F32(const GcnInst& inst);
    void V_CVT_PKRTZ_F16_F32(const GcnInst& inst);
    void V_ADD_F16(const GcnInst& inst);
    void V_RCP_F16(const GcnInst& inst);
    void V_FLOOR_F16(const GcnInst& inst);
    void V_CEIL_F16(const GcnInst& inst);
    void V_SUB_F16(const GcnInst& inst);
    void V_MUL_F16(const GcnInst& inst);
    void V_MAX_F16(const GcnInst& inst);
    void V_MIN_F16(const GcnInst& inst);

    // VOP1
    void V_MOV(const GcnInst& inst);
    void V_READFIRSTLANE_B32(const GcnInst& inst);
    void V_CVT_I32_F64(const GcnInst& inst);
    void V_CVT_F64_I32(const GcnInst& inst);
    void V_CVT_F64_U32(const GcnInst& inst);
    void V_CVT_F32_I32(const GcnInst& inst);
    void V_CVT_F32_U32(const GcnInst& inst);
    void V_CVT_U32_F32(const GcnInst& inst);
    void V_CVT_I32_F32(const GcnInst& inst);
    void V_CVT_F16_F32(const GcnInst& inst);
    void V_CVT_F32_F16(const GcnInst& inst);
    void V_CVT_RPI_I32_F32(const GcnInst& inst);
    void V_CVT_FLR_I32_F32(const GcnInst& inst);
    void V_CVT_OFF_F32_I4(const GcnInst& inst);
    void V_CVT_F32_F64(const GcnInst& inst);
    void V_CVT_F64_F32(const GcnInst& inst);
    void V_CVT_F32_UBYTE(u32 index, const GcnInst& inst);
    void V_TRUNC_F64(const GcnInst& inst);
    void V_FLOOR_F64(const GcnInst& inst);
    void V_FRACT_F32(const GcnInst& inst);
    void V_TRUNC_F32(const GcnInst& inst);
    void V_CEIL_F32(const GcnInst& inst);
    void V_RNDNE_F32(const GcnInst& inst);
    void V_FLOOR_F32(const GcnInst& inst);
    void V_EXP_F32(const GcnInst& inst);
    void V_LOG_CLAMP_F32(const GcnInst& inst);
    void V_LOG_F32(const GcnInst& inst);
    void V_RCP_F32(const GcnInst& inst);
    void V_RCP_CLAMP_F32(const GcnInst& inst);
    void V_RCP_LEGACY_F32(const GcnInst& inst);
    void V_RCP_F64(const GcnInst& inst);
    void V_RSQ_LEGACY_F32(const GcnInst& inst);
    void V_RSQ_F32(const GcnInst& inst);
    void V_RSQ_CLAMP_F32(const GcnInst& inst);
    void V_SQRT_F32(const GcnInst& inst);
    void V_SIN_F32(const GcnInst& inst);
    void V_COS_F32(const GcnInst& inst);
    void V_NOT_B32(const GcnInst& inst);
    void V_BFREV_B32(const GcnInst& inst);
    void V_FFBH_U32(const GcnInst& inst);
    void V_FFBH_I32(const GcnInst& inst);
    void V_FFBL_B32(const GcnInst& inst);
    void V_FREXP_EXP_I32_F64(const GcnInst& inst);
    void V_FREXP_MANT_F64(const GcnInst& inst);
    void V_FRACT_F64(const GcnInst& inst);
    void V_FREXP_EXP_I32_F32(const GcnInst& inst);
    void V_FREXP_MANT_F32(const GcnInst& inst);
    void V_MOVRELD_B32(const GcnInst& inst);
    void V_MOVRELS_B32(const GcnInst& inst);
    void V_MOVRELSD_B32(const GcnInst& inst);

    // VOPC
    void V_CMP_F32(ConditionOp op, bool ordered, bool set_exec, const GcnInst& inst,
                   bool is_16_bit = false);
    void V_CMP_F64(ConditionOp op, bool ordered, bool set_exec, const GcnInst& inst);
    void V_CMP_U32(ConditionOp op, bool is_signed, bool set_exec, const GcnInst& inst);
    void V_CMP_U64(ConditionOp op, bool is_signed, bool set_exec, const GcnInst& inst);
    void V_CMP_CLASS_F32(bool set_exec, const GcnInst& inst);
    void V_CMP_CLASS_F16(bool set_exec, const GcnInst& inst);
    void V_PERM_B32(const GcnInst& inst);
    void V_CMP_U16(ConditionOp op, bool is_signed, bool set_exec, const GcnInst& inst);

    // VOP3a
    void V_MAD_F32(const GcnInst& inst);
    void V_MAD_I32_I24(const GcnInst& inst, bool is_signed = true);
    void V_MAD_U32_U24(const GcnInst& inst);
    void V_CUBEID_F32(const GcnInst& inst);
    void V_CUBESC_F32(const GcnInst& inst);
    void V_CUBETC_F32(const GcnInst& inst);
    void V_CUBEMA_F32(const GcnInst& inst);
    void V_BFE_U32(bool is_signed, const GcnInst& inst);
    void V_BFI_B32(const GcnInst& inst);
    void V_FMA_F32(const GcnInst& inst);
    void V_FMA_F64(const GcnInst& inst);
    void V_MIN3_F32(const GcnInst& inst);
    void V_MIN3_U32(bool is_signed, const GcnInst& inst);
    void V_MAX3_F32(const GcnInst& inst);
    void V_MAX3_U32(bool is_signed, const GcnInst& inst);
    void V_MED3_F32(const GcnInst& inst);
    void V_MED3_U32(bool is_signed, const GcnInst& inst);
    void V_SAD(const GcnInst& inst);
    void V_SAD_U32(const GcnInst& inst);
    void V_CVT_PK_U16_U32(const GcnInst& inst);
    void V_CVT_PK_I16_I32(const GcnInst& inst);
    void V_CVT_PK_U8_F32(const GcnInst& inst);
    void V_LSHL_B64(const GcnInst& inst);
    void V_LSHR_B64(const GcnInst& inst);
    void V_ASHR_I64(const GcnInst& inst);
    void V_LSHLREV_B64(const GcnInst& inst);
    void V_LSHRREV_B64(const GcnInst& inst);
    void V_ASHRREV_I64(const GcnInst& inst);
    void V_ADD_NC_U16(const GcnInst& inst);
    void V_ALIGNBIT_B32(const GcnInst& inst);
    void V_ALIGNBYTE_B32(const GcnInst& inst);
    void V_MUL_F64(const GcnInst& inst);
    void V_MIN_F64(const GcnInst& inst);
    void V_MAX_F64(const GcnInst& inst);
    void V_MUL_LO_U32(const GcnInst& inst);
    void V_MUL_HI_U32(bool is_signed, const GcnInst& inst);
    void V_MAD_U64_U32(const GcnInst& inst);
    void V_LSHRREV_B16(const GcnInst& inst);
    void V_ASHRREV_I16(const GcnInst& inst);
    void V_LSHLREV_B16(const GcnInst& inst);
    void V_LSHL_ADD_U32(const GcnInst& inst);
    void V_ADD_LSHL_U32(const GcnInst& inst);
    void V_MIN3_F16(const GcnInst& inst);
    void V_MAX3_F16(const GcnInst& inst);
    void V_MED3_F16(const GcnInst& inst);
    void V_ADD3_U32(const GcnInst& inst);
    void V_XAD_U32(const GcnInst& inst);
    void V_XOR3_B32(const GcnInst& inst);
    void V_ADD_NC_U32(const GcnInst& inst);
    void V_SUB_NC_U32(const GcnInst& inst, bool reverse);
    void V_DOT2C_F32_F16(const GcnInst& inst);
    void V_LSHL_OR_B32(const GcnInst& inst);
    void V_AND_OR_B32(const GcnInst& inst);
    void V_OR3_B32(const GcnInst& inst);

    // VOP3P
    void V_PK_MUL_LO_U16(const GcnInst& inst);
    void V_PK_ADD_I16(const GcnInst& inst);
    void V_PK_SUB_I16(const GcnInst& inst);
    void V_PK_LSHLREV_B16(const GcnInst& inst);
    void V_PK_LSHRREV_B16(const GcnInst& inst);
    void V_PK_MAD_U16(const GcnInst& inst);
    void V_PK_ADD_U16(const GcnInst& inst);
    void V_PK_SUB_U16(const GcnInst& inst);
    void V_PK_MAX_U16(const GcnInst& inst);
    void V_PK_MIN_U16(const GcnInst& inst);
    void V_PK_FMA_F16(const GcnInst& inst);
    void V_PK_FMAC_F16(const GcnInst& inst);
    IR::U32 GetSrc16Bits(const InstOperand& operand);
    void V_PK_ADD_F16(const GcnInst& inst);
    void V_PK_MUL_F16(const GcnInst& inst);
    void V_PK_MIN_F16(const GcnInst& inst);
    void V_PK_MAX_F16(const GcnInst& inst);
    void V_MAD_MIX_F32(const GcnInst& inst);
    void V_MAD_MIXLO_F16(const GcnInst& inst);
    void V_MAD_MIXHI_F16(const GcnInst& inst);

    // Vector interpolation
    // VINTRP
    void V_INTERP_P1_F32(const GcnInst& inst);
    void V_INTERP_P2_F32(const GcnInst& inst);
    void V_INTERP_MOV_F32(const GcnInst& inst);

    // Data share
    // DS
    template <typename T = IR::U32>
    void DS_OP(const GcnInst& inst, AtomicOp op, bool rtn);
    void DS_OP_F32(const GcnInst& inst, AtomicOp op);
    void DS_WRITE(int bit_size, bool is_signed, bool is_pair, bool stride64, const GcnInst& inst,
                  RegPart part = RegPart::All);
    void DS_READ(int bit_size, bool is_signed, bool is_pair, bool stride64, const GcnInst& inst,
                 RegPart part = RegPart::All);
    void DS_ADDTID(const GcnInst& inst, bool is_write);
    void DS_BPERMUTE_B32(const GcnInst& inst);
    void DS_SWIZZLE_B32(const GcnInst& inst);
    void DS_APPEND(const GcnInst& inst);
    void DS_CONSUME(const GcnInst& inst);
    void DS_ORDERED_COUNT(const GcnInst& inst);
    void DS_CMPST(int bit_size, bool rtn, const GcnInst& inst);

    // Buffer Memory
    // MUBUF / MTBUF
    void BUFFER_LOAD(u32 num_dwords, bool is_inst_typed, bool is_buffer_typed, const GcnInst& inst,
                     u32 scalar_width = 32, bool is_signed = false, RegPart part = RegPart::All);
    void FLAT_LOAD(u32 num_dwords, const GcnInst& inst, u32 scalar_width = 32,
                   bool is_signed = false, RegPart part = RegPart::All);
    void BUFFER_STORE(u32 num_dwords, bool is_inst_typed, bool is_buffer_typed, const GcnInst& inst,
                      u32 scalar_width = 32, RegPart part = RegPart::All);
    template <typename T = IR::U32>
    void BUFFER_ATOMIC(AtomicOp op, const GcnInst& inst);

    // Image Memory
    // MIMG
    void IMAGE_LOAD(bool has_mip, const GcnInst& inst);
    void IMAGE_STORE(bool has_mip, const GcnInst& inst);
    void IMAGE_GET_RESINFO(const GcnInst& inst);
    void IMAGE_BVH_INTERSECT_RAY(const GcnInst& inst);
    void IMAGE_ATOMIC(AtomicOp op, const GcnInst& inst);
    void IMAGE_SAMPLE(const GcnInst& inst);
    void IMAGE_GATHER(const GcnInst& inst);
    void IMAGE_GET_LOD(const GcnInst& inst);

private:
    // SDWA: the byte or half of a register an operand reads, or writes with the rest of it.
    [[nodiscard]] IR::U32 SelectSubDword(const InstOperand& operand, const IR::U32& value);
    [[nodiscard]] IR::U32 InsertSubDword(const InstOperand& operand, const IR::U32& value);
    template <typename T = IR::U32>
    [[nodiscard]] T GetSrc(const InstOperand& operand);
    template <typename T = IR::U32, bool is_signed = false>
    [[nodiscard]] T GetSrc16(const InstOperand& operand);
    template <typename T = IR::U64>
    [[nodiscard]] T GetSrc64(const InstOperand& operand);
    [[nodiscard]] IR::F32 GetSrcMix(const InstOperand& operand);
    template <typename T = IR::U32, bool is_signed = false>
    [[nodiscard]] pk_type<T> GetSrcPk(const InstOperand& operand);
    void SetDst(const InstOperand& operand, const IR::U32F32& value);
    template <bool is_signed = false>
    void SetDst16(const InstOperand& operand, const IR::U32F32& value);
    void SetDst64(const InstOperand& operand, const IR::U64F64& value_raw);
    void SetVectorRegPart(IR::VectorReg reg, const IR::U32& value, RegPart part);
    template <typename T = IR::U32, bool is_signed = false>
    void SetDstPk(const InstOperand& operand, const pk_type<T>& value);

    // Vector ALU Helpers
    // A lane mask, a bit to a lane: a pair of SGPRs, or one in a wave of 32 lanes. InverseBallot
    // gives the lane's own bit of it.
    [[nodiscard]] IR::U64 GetMask(const InstOperand& operand);
    [[nodiscard]] IR::U64 GetMask32(const InstOperand& operand);
    void SetMask(const InstOperand& operand, const IR::U1& lane_bit);
    [[nodiscard]] IR::U1 IsLaneOn(const IR::U32& lane);
    /// Whether it's a vertex shader that culls its primitives, and each vertex is a wave: it has
    /// one lane, and what its lanes share only goes to the culling.
    [[nodiscard]] bool CullsPrimitives() const {
        return info.sw_stage == SwStage::Vertex && runtime_info.hw.vs.culls;
    }
    [[nodiscard]] std::pair<IR::U32, IR::U1> DppSource(const DppOperation& dpp);
    [[nodiscard]] IR::U32 ReadDpp(const IR::U32& value, const DppOperation& dpp);
    [[nodiscard]] IR::U1 DppWrites(const DppOperation& dpp);
    void EmitVectorAluDpp(const GcnInst& inst);
    IR::U32 GetCarryIn(const GcnInst& inst);
    void SetCarryOut(const GcnInst& inst, const IR::U1& carry);
    IR::F32 LegacyMul(const IR::F32& a, const IR::F32& b);

    void ExportRenderTarget(const GcnInst& inst);
    void ExportDepth(const GcnInst& inst);
    IR::U32 AlphaToMaskLevel(const IR::F32& alpha);
    IR::U32 AlphaToMaskLevel(const IR::U32& packed, AmdGpu::ShaderExportFormat format);
    void ExportAlphaToMask(const IR::U32& level);
    IR::U32 ReplicateSampleMask(const IR::U32& mask, u32 log2_samples);
    void LogMissingOpcode(const GcnInst& inst);

    IR::VectorReg GetScratchVgpr(u32 offset);

private:
    IR::IREmitter ir;
    Info& info;
    const RuntimeInfo& runtime_info;
    const Profile& profile;
    u32 next_vgpr_num;
    std::unordered_map<u32, IR::VectorReg> vgpr_map;
    std::array<IR::Attribute, MaxInterpVgpr> vgpr_to_interp{};
    FetchShaderData fetch_data{};
    // The PS5's vertex fetch: the attribute each of its buffer loads reads, by the load's pc.
    std::unordered_map<u32, u32> vertex_fetch_loads;
    // Where a thread's private memory has the lanes of the VGPRs that ScanLaneRegisters found.
    std::unordered_map<u32, u32> lane_registers;
    // Whether the shader traces rays, which hit nothing.
    bool traces_rays{};
    bool can_hit{}; // the rays are tested, or else they hit nothing
    bool opcode_missing = false;
    bool valid_mask_exported = false;
    u32 pc{};
};

} // namespace Shader::Gcn
