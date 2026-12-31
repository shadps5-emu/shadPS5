// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-23  DS_READ_B96, DS_READ_B128, DS_WRITE_B96 and DS_WRITE_B128.
//   2026-12-24  DS_MIN_F32 and DS_MAX_F32 return nothing, and wrote v0.
//   2026-12-25  The PS5's DS_READ_ADDTID_B32 and DS_WRITE_ADDTID_B32.
//   2026-12-25  Those in a pixel shader, and DS_BPERMUTE_B32.
//   2026-12-25  A vertex shader that culls its primitives has no shared memory.
//   2026-12-29  DS_READ_I16, and the PS5's that read or write a half of a register.
//   2026-12-29  DS_OR_B64 and DS_MAX_RTN_U64.

#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Gcn {

// The dwords an instruction reads from shared memory.
static u32 SharedReadDwords(Opcode opcode) {
    switch (opcode) {
    case Opcode::DS_READ_B32:
    case Opcode::DS_READ_I8:
    case Opcode::DS_READ_U8:
    case Opcode::DS_READ_I16:
    case Opcode::DS_READ_U16:
    case Opcode::DS_READ_U8_D16:
    case Opcode::DS_READ_U8_D16_HI:
    case Opcode::DS_READ_I8_D16:
    case Opcode::DS_READ_I8_D16_HI:
    case Opcode::DS_READ_U16_D16:
    case Opcode::DS_READ_U16_D16_HI:
    case Opcode::DS_READ_ADDTID_B32:
        return 1;
    case Opcode::DS_READ_B64:
    case Opcode::DS_READ2_B32:
    case Opcode::DS_READ2ST64_B32:
        return 2;
    case Opcode::DS_READ_B96:
        return 3;
    case Opcode::DS_READ_B128:
    case Opcode::DS_READ2_B64:
    case Opcode::DS_READ2ST64_B64:
        return 4;
    default:
        return 0;
    }
}

void Translator::EmitDataShare(const GcnInst& inst) {
    if (CullsPrimitives() && !inst.control.ds.gds) {
        // Only the culling reads its shared memory.
        const bool is_read = inst.dst_count != 0 && inst.dst[0].field == OperandField::VectorGPR;
        for (u32 i = 0; is_read && i < SharedReadDwords(inst.opcode); i++) {
            ir.SetVectorReg(IR::VectorReg(inst.dst[0].code + i), ir.Imm32(0u));
        }
        return;
    }
    switch (inst.opcode) {
        // DS
    case Opcode::DS_ADD_U32:
        return DS_OP(inst, AtomicOp::Add, false);
    case Opcode::DS_ADD_U64:
        return DS_OP<IR::U64>(inst, AtomicOp::Add, false);
    case Opcode::DS_OR_B64:
        return DS_OP<IR::U64>(inst, AtomicOp::Or, false);
    case Opcode::DS_MAX_RTN_U64:
        return DS_OP<IR::U64>(inst, AtomicOp::Umax, true);
    case Opcode::DS_SUB_U32:
        return DS_OP(inst, AtomicOp::Sub, false);
    case Opcode::DS_INC_U32:
        return DS_OP(inst, AtomicOp::Inc, false);
    case Opcode::DS_DEC_U32:
        return DS_OP(inst, AtomicOp::Dec, false);
    case Opcode::DS_MIN_I32:
        return DS_OP(inst, AtomicOp::Smin, false);
    case Opcode::DS_MAX_I32:
        return DS_OP(inst, AtomicOp::Smax, false);
    case Opcode::DS_MIN_U32:
        return DS_OP(inst, AtomicOp::Umin, false);
    case Opcode::DS_MAX_U32:
        return DS_OP(inst, AtomicOp::Umax, false);
    case Opcode::DS_MAX_F32:
        return DS_OP_F32(inst, AtomicOp::Fmax);
    case Opcode::DS_MIN_F32:
        return DS_OP_F32(inst, AtomicOp::Fmin);
    case Opcode::DS_AND_B32:
        return DS_OP(inst, AtomicOp::And, false);
    case Opcode::DS_OR_B32:
        return DS_OP(inst, AtomicOp::Or, false);
    case Opcode::DS_XOR_B32:
        return DS_OP(inst, AtomicOp::Xor, false);
    case Opcode::DS_WRITE_B32:
        return DS_WRITE(32, false, false, false, inst);
    case Opcode::DS_WRITE2_B32:
        return DS_WRITE(32, false, true, false, inst);
    case Opcode::DS_WRITE2ST64_B32:
        return DS_WRITE(32, false, true, true, inst);
    case Opcode::DS_ADD_RTN_U32:
        return DS_OP(inst, AtomicOp::Add, true);
    case Opcode::DS_SUB_RTN_U32:
        return DS_OP(inst, AtomicOp::Sub, true);
    case Opcode::DS_MIN_RTN_U32:
        return DS_OP(inst, AtomicOp::Umin, true);
    case Opcode::DS_MAX_RTN_U32:
        return DS_OP(inst, AtomicOp::Umax, true);
    case Opcode::DS_AND_RTN_B32:
        return DS_OP(inst, AtomicOp::And, true);
    case Opcode::DS_OR_RTN_B32:
        return DS_OP(inst, AtomicOp::Or, true);
    case Opcode::DS_XOR_RTN_B32:
        return DS_OP(inst, AtomicOp::Xor, true);
    case Opcode::DS_CMPST_B32:
        return DS_CMPST(32, false, inst);
    case Opcode::DS_CMPST_RTN_B32:
        return DS_CMPST(32, true, inst);
    case Opcode::DS_CMPST_B64:
        return DS_CMPST(64, false, inst);
    case Opcode::DS_CMPST_RTN_B64:
        return DS_CMPST(64, true, inst);
    case Opcode::DS_SWIZZLE_B32:
        return DS_SWIZZLE_B32(inst);
    case Opcode::DS_READ_B32:
        return DS_READ(32, false, false, false, inst);
    case Opcode::DS_READ2_B32:
        return DS_READ(32, false, true, false, inst);
    case Opcode::DS_READ2ST64_B32:
        return DS_READ(32, false, true, true, inst);
    case Opcode::DS_READ_I8:
        return DS_READ(8, true, false, false, inst);
    case Opcode::DS_READ_U8:
        return DS_READ(8, false, false, false, inst);
    case Opcode::DS_READ_U16:
        return DS_READ(16, false, false, false, inst);
    case Opcode::DS_READ_I16:
        return DS_READ(16, true, false, false, inst);
    case Opcode::DS_READ_U8_D16:
        return DS_READ(8, false, false, false, inst, RegPart::Low);
    case Opcode::DS_READ_U8_D16_HI:
        return DS_READ(8, false, false, false, inst, RegPart::High);
    case Opcode::DS_READ_I8_D16:
        return DS_READ(8, true, false, false, inst, RegPart::Low);
    case Opcode::DS_READ_I8_D16_HI:
        return DS_READ(8, true, false, false, inst, RegPart::High);
    case Opcode::DS_READ_U16_D16:
        return DS_READ(16, false, false, false, inst, RegPart::Low);
    case Opcode::DS_READ_U16_D16_HI:
        return DS_READ(16, false, false, false, inst, RegPart::High);
    case Opcode::DS_CONSUME:
        return DS_CONSUME(inst);
    case Opcode::DS_APPEND:
        return DS_APPEND(inst);
    case Opcode::DS_WRITE_B8:
        return DS_WRITE(8, false, false, false, inst);
    case Opcode::DS_WRITE_B16:
        return DS_WRITE(16, false, false, false, inst);
    case Opcode::DS_WRITE_B8_D16_HI:
        return DS_WRITE(8, false, false, false, inst, RegPart::High);
    case Opcode::DS_WRITE_B16_D16_HI:
        return DS_WRITE(16, false, false, false, inst, RegPart::High);
    case Opcode::DS_WRITE_B64:
        return DS_WRITE(64, false, false, false, inst);
    case Opcode::DS_WRITE2_B64:
        return DS_WRITE(64, false, true, false, inst);
    case Opcode::DS_WRITE2ST64_B64:
        return DS_WRITE(64, false, true, true, inst);
    case Opcode::DS_WRITE_B96:
        return DS_WRITE(96, false, false, false, inst);
    case Opcode::DS_WRITE_B128:
        return DS_WRITE(128, false, false, false, inst);
    case Opcode::DS_READ_B96:
        return DS_READ(96, false, false, false, inst);
    case Opcode::DS_READ_B128:
        return DS_READ(128, false, false, false, inst);
    case Opcode::DS_READ_B64:
        return DS_READ(64, false, false, false, inst);
    case Opcode::DS_READ2_B64:
        return DS_READ(64, false, true, false, inst);
    case Opcode::DS_READ2ST64_B64:
        return DS_READ(64, false, true, true, inst);
    case Opcode::DS_BPERMUTE_B32:
        return DS_BPERMUTE_B32(inst);
    case Opcode::DS_READ_ADDTID_B32:
        return DS_ADDTID(inst, false);
    case Opcode::DS_WRITE_ADDTID_B32:
        return DS_ADDTID(inst, true);
    case Opcode::DS_ORDERED_COUNT:
        return DS_ORDERED_COUNT(inst);
    default:
        LogMissingOpcode(inst);
    }
}

// VOP2

void Translator::V_READFIRSTLANE_B32(const GcnInst& inst) {
    const IR::U32 value{GetSrc(inst.src[0])};
    SetDst(inst.dst[0], ir.ReadFirstLane(value));
}

// Where private memory has the lane, of those from base on.
IR::U32 Translator::GetLaneIndex(u32 base, const IR::U32& lane) {
    const u32 last_lane = runtime_info.props.wave32 ? 31 : 63;
    return ir.IAdd(ir.BitwiseAnd(lane, ir.Imm32(last_lane)), ir.Imm32(base));
}

void Translator::V_READLANE_B32(const GcnInst& inst) {
    ASSERT(inst.src[0].field == OperandField::VectorGPR);
    const IR::U32 value{GetSrc(inst.src[0])};
    if (CullsPrimitives()) {
        return SetDst(inst.dst[0], value);
    }
    const IR::U32 lane{GetSrc(inst.src[1])};
    if (const auto it = lane_registers.find(inst.src[0].code); it != lane_registers.end()) {
        return SetDst(inst.dst[0], ir.LoadPrivateU32(GetLaneIndex(it->second, lane)));
    }
    SetDst(inst.dst[0], ir.ReadLane(value, lane));
}

void Translator::V_WRITELANE_B32(const GcnInst& inst) {
    const IR::VectorReg dst{inst.dst[0].code};
    const IR::U32 value{GetSrc(inst.src[0])};
    const IR::U32 lane{GetSrc(inst.src[1])};
    if (const auto it = lane_registers.find(inst.dst[0].code); it != lane_registers.end()) {
        // Every thread has all of the lanes, as the one with the lane may not run now.
        return ir.WritePrivateU32(GetLaneIndex(it->second, lane), value);
    }
    const IR::U32 old_value{GetSrc(inst.dst[0])};
    ir.SetVectorReg(dst, ir.WriteLane(old_value, value, lane));
}

// DS

template <typename T>
void Translator::DS_OP(const GcnInst& inst, AtomicOp op, bool rtn) {
    const bool is_gds = inst.control.ds.gds;
    const IR::U32 addr{GetSrc(inst.src[0])};
    const T data = [&] {
        if (op == AtomicOp::Inc || op == AtomicOp::Dec) {
            return T{};
        }
        if constexpr (std::is_same_v<T, IR::U32>) {
            return GetSrc(inst.src[1]);
        } else {
            return GetSrc64(inst.src[1]);
        }
    }();
    const IR::U32 offset =
        ir.Imm32((u32(inst.control.ds.offset1) << 8u) + u32(inst.control.ds.offset0));
    const IR::U32 addr_offset = ir.IAdd(addr, offset);
    const T original_val = [&] -> T {
        switch (op) {
        case AtomicOp::Add:
            return ir.SharedAtomicIAdd(addr_offset, data, is_gds);
        case AtomicOp::Umin:
            return ir.SharedAtomicIMin(addr_offset, data, false, is_gds);
        case AtomicOp::Smin:
            return ir.SharedAtomicIMin(addr_offset, data, true, is_gds);
        case AtomicOp::Umax:
            return ir.SharedAtomicIMax(addr_offset, data, false, is_gds);
        case AtomicOp::Smax:
            return ir.SharedAtomicIMax(addr_offset, data, true, is_gds);
        case AtomicOp::And:
            return ir.SharedAtomicAnd(addr_offset, data, is_gds);
        case AtomicOp::Or:
            return ir.SharedAtomicOr(addr_offset, data, is_gds);
        case AtomicOp::Xor:
            return ir.SharedAtomicXor(addr_offset, data, is_gds);
        case AtomicOp::Sub:
            return ir.SharedAtomicISub(addr_offset, data, is_gds);
        case AtomicOp::Inc:
            return ir.SharedAtomicInc<T>(addr_offset, is_gds);
        case AtomicOp::Dec:
            return ir.SharedAtomicDec<T>(addr_offset, is_gds);
        default:
            UNREACHABLE();
        }
    }();
    if (rtn) {
        if constexpr (std::is_same_v<T, IR::U32>) {
            SetDst(inst.dst[0], original_val);
        } else {
            SetDst64(inst.dst[0], original_val);
        }
    }
}

void Translator::DS_OP_F32(const GcnInst& inst, AtomicOp op) {
    const bool is_gds = inst.control.ds.gds;
    const IR::U32 addr{GetSrc(inst.src[0])};
    const IR::F32 data{GetSrc<IR::F32>(inst.src[1])};

    const IR::U32 offset =
        ir.Imm32((u32(inst.control.ds.offset1) << 8u) + u32(inst.control.ds.offset0));
    const IR::U32 addr_offset = ir.IAdd(addr, offset);
    [[maybe_unused]] const IR::F32 original_val = [&] {
        switch (op) {
        case AtomicOp::Fmax:
            return ir.SharedAtomicFMax(addr_offset, data, is_gds);
        case AtomicOp::Fmin:
            return ir.SharedAtomicFMin(addr_offset, data, is_gds);
        default:
            UNREACHABLE();
        }
    }();
}

void Translator::DS_CMPST(int bit_size, bool rtn, const GcnInst& inst) {
    const bool is_gds = inst.control.ds.gds;
    const IR::U32 addr{GetSrc(inst.src[0])};
    const IR::U32 offset =
        ir.Imm32((u32(inst.control.ds.offset1) << 8u) + u32(inst.control.ds.offset0));
    const IR::U32 addr_offset = ir.IAdd(addr, offset);
    if (bit_size == 64) {
        const IR::U64 cmp_value{GetSrc64(inst.src[1])};
        const IR::U64 write_value{GetSrc64(inst.src[2])};
        const IR::U64 original_val =
            ir.SharedAtomicCmpSwap(addr_offset, write_value, cmp_value, is_gds);
        if (rtn) {
            SetDst64(inst.dst[0], original_val);
        }
    } else {
        const IR::U32 cmp_value{GetSrc(inst.src[1])};
        const IR::U32 write_value{GetSrc(inst.src[2])};
        const IR::U32 original_val =
            ir.SharedAtomicCmpSwap(addr_offset, write_value, cmp_value, is_gds);
        if (rtn) {
            SetDst(inst.dst[0], original_val);
        }
    }
}

void Translator::DS_WRITE(int bit_size, bool is_signed, bool is_pair, bool stride64,
                          const GcnInst& inst, RegPart part) {
    const bool is_gds = inst.control.ds.gds;
    const IR::U32 addr{ir.GetVectorReg(IR::VectorReg(inst.src[0].code))};
    const IR::VectorReg data0{inst.src[1].code};
    const IR::VectorReg data1{inst.src[2].code};
    const u32 offset = (inst.control.ds.offset1 << 8u) + inst.control.ds.offset0;
    if (info.hw_stage == HwStage::Fragment) {
        ASSERT_MSG(!is_pair && bit_size == 32 && offset % 256 == 0,
                   "Unexpected shared memory offset alignment: {}", offset);
        ir.SetVectorReg(GetScratchVgpr(offset), ir.GetVectorReg(data0));
        return;
    }
    if (is_pair) {
        const u32 adj = (bit_size == 32 ? 4 : 8) * (stride64 ? 64 : 1);
        const IR::U32 addr0 = ir.IAdd(addr, ir.Imm32(u32(inst.control.ds.offset0 * adj)));
        if (bit_size == 64) {
            ir.WriteShared(64,
                           ir.PackUint2x32(ir.CompositeConstruct(ir.GetVectorReg(data0),
                                                                 ir.GetVectorReg(data0 + 1))),
                           addr0, is_gds);
        } else if (bit_size == 32) {
            ir.WriteShared(32, ir.GetVectorReg(data0), addr0, is_gds);
        } else if (bit_size == 16) {
            ir.WriteShared(16, ir.UConvert(16, ir.GetVectorReg(data0)), addr0, is_gds);
        }
        const IR::U32 addr1 = ir.IAdd(addr, ir.Imm32(u32(inst.control.ds.offset1 * adj)));
        if (bit_size == 64) {
            ir.WriteShared(64,
                           ir.PackUint2x32(ir.CompositeConstruct(ir.GetVectorReg(data1),
                                                                 ir.GetVectorReg(data1 + 1))),
                           addr1, is_gds);
        } else if (bit_size == 32) {
            ir.WriteShared(32, ir.GetVectorReg(data1), addr1, is_gds);
        } else if (bit_size == 16) {
            ir.WriteShared(16, ir.UConvert(16, ir.GetVectorReg(data1)), addr1, is_gds);
        }
    } else {
        const IR::U32 addr0 = ir.IAdd(addr, ir.Imm32(offset));
        const auto short_data = [&] -> IR::U32 {
            const IR::U32 value{ir.GetVectorReg(data0)};
            return part == RegPart::High ? IR::U32{ir.ShiftRightLogical(value, ir.Imm32(16u))}
                                         : value;
        };
        if (bit_size > 64) {
            for (int i = 0; i < bit_size / 32; i++) {
                const IR::U32 dword_addr = ir.IAdd(addr, ir.Imm32(offset + i * 4));
                ir.WriteShared(32, ir.GetVectorReg(data0 + i), dword_addr, is_gds);
            }
        } else if (bit_size == 64) {
            const IR::Value data =
                ir.CompositeConstruct(ir.GetVectorReg(data0), ir.GetVectorReg(data0 + 1));
            ir.WriteShared(bit_size, ir.PackUint2x32(data), addr0, is_gds);
        } else if (bit_size == 32) {
            ir.WriteShared(bit_size, ir.GetVectorReg(data0), addr0, is_gds);
        } else if (bit_size == 16) {
            ir.WriteShared(bit_size, ir.UConvert(16, short_data()), addr0, is_gds);
        } else if (bit_size == 8) {
            // Its dword's other bytes may be other lanes': they're only touched by atomics.
            const IR::U32 dword_addr = ir.BitwiseAnd(addr0, ir.Imm32(~3u));
            const IR::U32 shift =
                ir.ShiftLeftLogical(ir.BitwiseAnd(addr0, ir.Imm32(3u)), ir.Imm32(3u));
            const IR::U32 byte = ir.BitwiseAnd(short_data(), ir.Imm32(0xFFu));
            const IR::U32 mask = ir.ShiftLeftLogical(ir.Imm32(0xFFu), shift);
            ir.SharedAtomicAnd(dword_addr, ir.BitwiseNot(mask), is_gds);
            ir.SharedAtomicOr(dword_addr, ir.ShiftLeftLogical(byte, shift), is_gds);
        }
    }
}

// Each lane reads the lane that its address says, of the 32 it's in, or zero from one that's off.
void Translator::DS_BPERMUTE_B32(const GcnInst& inst) {
    const u32 offset = (inst.control.ds.offset1 << 8u) + inst.control.ds.offset0;
    const IR::U32 addr{ir.GetVectorReg(IR::VectorReg(inst.src[0].code))};
    const IR::U32 value{ir.GetVectorReg(IR::VectorReg(inst.src[1].code))};
    const IR::U32 lane{ir.LaneId()};
    const IR::U32 index{
        ir.BitFieldExtract(ir.IAdd(addr, ir.Imm32(offset)), ir.Imm32(2), ir.Imm32(5))};
    const IR::U32 source{ir.BitwiseOr(ir.BitwiseAnd(lane, ir.Imm32(~31u)), index)};
    const IR::U1 is_on{IsLaneOn(source)};
    // The device may have no lane that's off.
    const IR::U32 result{ir.Shuffle(value, IR::U32{ir.Select(is_on, source, lane)})};
    ir.SetVectorReg(IR::VectorReg(inst.dst[0].code),
                    IR::U32{ir.Select(is_on, result, ir.Imm32(0u))});
}

// A dword for each lane, from M0's low half on: a shader puts registers away with these.
void Translator::DS_ADDTID(const GcnInst& inst, bool is_write) {
    const bool is_gds = inst.control.ds.gds;
    const u32 offset = (inst.control.ds.offset1 << 8u) + inst.control.ds.offset0;
    if (info.hw_stage == HwStage::Fragment) {
        // As in DS_WRITE: a pixel shader has no shared memory, and only puts registers away, each
        // at an offset of its own.
        ASSERT_MSG(offset % 256 == 0, "Unexpected shared memory offset alignment: {}", offset);
        const IR::VectorReg scratch{GetScratchVgpr(offset)};
        if (is_write) {
            ir.SetVectorReg(scratch, ir.GetVectorReg(IR::VectorReg(inst.src[1].code)));
        } else {
            ir.SetVectorReg(IR::VectorReg(inst.dst[0].code), ir.GetVectorReg(scratch));
        }
        return;
    }
    const IR::U32 base = ir.BitFieldExtract(ir.GetM0(), ir.Imm32(0), ir.Imm32(16));
    const IR::U32 lane = ir.ShiftLeftLogical(ir.LaneId(), ir.Imm32(2));
    const IR::U32 addr = ir.IAdd(ir.IAdd(base, lane), ir.Imm32(offset));
    if (is_write) {
        ir.WriteShared(32, ir.GetVectorReg(IR::VectorReg(inst.src[1].code)), addr, is_gds);
    } else {
        ir.SetVectorReg(IR::VectorReg(inst.dst[0].code),
                        IR::U32{ir.LoadShared(32, false, addr, is_gds)});
    }
}

void Translator::DS_READ(int bit_size, bool is_signed, bool is_pair, bool stride64,
                         const GcnInst& inst, RegPart part) {
    const bool is_gds = inst.control.ds.gds;
    const IR::U32 addr{ir.GetVectorReg(IR::VectorReg(inst.src[0].code))};
    IR::VectorReg dst_reg{inst.dst[0].code};
    const u32 offset = (inst.control.ds.offset1 << 8u) + inst.control.ds.offset0;
    if (info.hw_stage == HwStage::Fragment) {
        ASSERT_MSG(!is_pair && bit_size == 32 && offset % 256 == 0,
                   "Unexpected shared memory offset alignment: {}", offset);
        ir.SetVectorReg(dst_reg, ir.GetVectorReg(GetScratchVgpr(offset)));
        return;
    }
    if (is_pair) {
        // Pair loads are either 32 or 64-bit
        const u32 adj = (bit_size == 32 ? 4 : 8) * (stride64 ? 64 : 1);
        const IR::U32 addr0 = ir.IAdd(addr, ir.Imm32(u32(inst.control.ds.offset0 * adj)));
        const IR::Value data0 = ir.LoadShared(bit_size, is_signed, addr0, is_gds);
        if (bit_size == 64) {
            const auto vector = ir.UnpackUint2x32(IR::U64{data0});
            ir.SetVectorReg(dst_reg++, IR::U32{ir.CompositeExtract(vector, 0)});
            ir.SetVectorReg(dst_reg++, IR::U32{ir.CompositeExtract(vector, 1)});
        } else if (bit_size == 32) {
            ir.SetVectorReg(dst_reg++, IR::U32{data0});
        } else if (bit_size == 16) {
            ir.SetVectorReg(dst_reg++, IR::U32{ir.UConvert(32, IR::U16{data0})});
        }
        const IR::U32 addr1 = ir.IAdd(addr, ir.Imm32(u32(inst.control.ds.offset1 * adj)));
        const IR::Value data1 = ir.LoadShared(bit_size, is_signed, addr1, is_gds);
        if (bit_size == 64) {
            const auto vector = ir.UnpackUint2x32(IR::U64{data1});
            ir.SetVectorReg(dst_reg++, IR::U32{ir.CompositeExtract(vector, 0)});
            ir.SetVectorReg(dst_reg++, IR::U32{ir.CompositeExtract(vector, 1)});
        } else if (bit_size == 32) {
            ir.SetVectorReg(dst_reg++, IR::U32{data1});
        } else if (bit_size == 16) {
            ir.SetVectorReg(dst_reg++, IR::U32{ir.UConvert(32, IR::U16{data1})});
        }
    } else if (bit_size > 64) {
        for (int i = 0; i < bit_size / 32; i++) {
            const IR::U32 dword_addr = ir.IAdd(addr, ir.Imm32(offset + i * 4));
            ir.SetVectorReg(dst_reg + i, IR::U32{ir.LoadShared(32, is_signed, dword_addr, is_gds)});
        }
    } else {
        const IR::U32 addr0 = ir.IAdd(addr, ir.Imm32(offset));
        if (bit_size == 8) {
            const IR::U32 dword{
                ir.LoadShared(32, false, ir.BitwiseAnd(addr0, ir.Imm32(~3u)), is_gds)};
            const IR::U32 shift =
                ir.ShiftLeftLogical(ir.BitwiseAnd(addr0, ir.Imm32(3u)), ir.Imm32(3u));
            SetVectorRegPart(dst_reg, ir.BitFieldExtract(dword, shift, ir.Imm32(8u), is_signed),
                             part);
            return;
        }
        const IR::Value data = ir.LoadShared(bit_size, is_signed, addr0, is_gds);
        if (bit_size == 64) {
            const auto vector = ir.UnpackUint2x32(IR::U64{data});
            ir.SetVectorReg(dst_reg, IR::U32{ir.CompositeExtract(vector, 0)});
            ir.SetVectorReg(dst_reg + 1, IR::U32{ir.CompositeExtract(vector, 1)});
        } else if (bit_size == 32) {
            ir.SetVectorReg(dst_reg, IR::U32{data});
        } else if (bit_size == 16) {
            const IR::U16 value{data};
            SetVectorRegPart(dst_reg,
                             IR::U32{is_signed ? ir.SConvert(32, value) : ir.UConvert(32, value)},
                             part);
        }
    }
}

void Translator::DS_SWIZZLE_B32(const GcnInst& inst) {
    const u8 offset0 = inst.control.ds.offset0;
    const u8 offset1 = inst.control.ds.offset1;
    const IR::U32 src{GetSrc(inst.src[0])};
    if (offset1 & 0x80) {
        if (offset0 == 0x0 || offset0 == 0x55 || offset0 == 0xAA || offset0 == 0xFF) {
            SetDst(inst.dst[0], ir.QuadBroadcast(src, ir.Imm32(offset0 & 3)));
        } else {
            const IR::U32 lane_id = ir.LaneId();
            const IR::U32 id_in_quad = ir.BitwiseAnd(lane_id, ir.Imm32(3));
            const IR::U32 base = ir.ShiftLeftLogical(id_in_quad, ir.Imm32(1));
            const IR::U32 sel = ir.BitFieldExtract(ir.Imm32(offset0), base, ir.Imm32(2));
            const IR::U32 quad_base = ir.BitwiseAnd(lane_id, ir.Imm32(~3u));
            SetDst(inst.dst[0], ir.Shuffle(src, ir.BitwiseOr(quad_base, sel)));
        }
    } else {
        const u8 and_mask = (offset0 & 0x1f) | (~u8{0} << 5);
        const u8 or_mask = (offset0 >> 5) | ((offset1 & 0x3) << 3);
        const u8 xor_mask = offset1 >> 2;
        if (or_mask == 0u && and_mask == 255u) {
            SetDst(inst.dst[0], ir.ShuffleXor(src, ir.Imm32(xor_mask)));
        } else {
            const IR::U32 lane_id = ir.LaneId();
            const IR::U32 local = ir.BitwiseAnd(lane_id, ir.Imm32(31u));
            const IR::U32 half = ir.BitwiseAnd(lane_id, ir.Imm32(~31u));
            const IR::U32 index = ir.BitwiseXor(
                ir.BitwiseOr(ir.BitwiseAnd(local, ir.Imm32(and_mask)), ir.Imm32(or_mask)),
                ir.Imm32(xor_mask));
            SetDst(inst.dst[0], ir.Shuffle(src, ir.BitwiseOr(index, half)));
        }
    }
}

void Translator::DS_APPEND(const GcnInst& inst) {
    const u32 inst_offset = (u32(inst.control.ds.offset1) << 8u) + inst.control.ds.offset0;
    const IR::U32 base = ir.BitFieldExtract(ir.GetM0(), ir.Imm32(16), ir.Imm32(16));
    const IR::U32 gds_offset = ir.IAdd(base, ir.Imm32(inst_offset));
    const IR::U32 prev = ir.DataAppend(ir.ShiftRightLogical(gds_offset, ir.Imm32(2u)));
    SetDst(inst.dst[0], prev);
}

void Translator::DS_CONSUME(const GcnInst& inst) {
    const u32 inst_offset = (u32(inst.control.ds.offset1) << 8u) + inst.control.ds.offset0;
    const IR::U32 base = ir.BitFieldExtract(ir.GetM0(), ir.Imm32(16), ir.Imm32(16));
    const IR::U32 gds_offset = ir.IAdd(base, ir.Imm32(inst_offset));
    const IR::U32 prev = ir.DataConsume(ir.ShiftRightLogical(gds_offset, ir.Imm32(2u)));
    SetDst(inst.dst[0], prev);
}

void Translator::DS_ORDERED_COUNT(const GcnInst& inst) {
    ASSERT_MSG(info.sw_stage == SwStage::Compute, "Only supported in compute");
    LOG_ERROR(Render_Recompiler, "Found DS_ORDERED_COUNT");
    const IR::U32 value{GetSrc(inst.src[0])};
    const u32 offset = (inst.control.ds.offset1 << 8) | inst.control.ds.offset0;
    OrderedCount::Flags flags{.raw = offset};

    ASSERT_MSG(flags.wave_release.Value(), "DS_ORDERED_COUNT has release==0");

    const IR::U1 exec = ir.GetExec();
    // we need to execute the op when no lanes are active to advance counter
    // without performing atomic
    const IR::U1 elected = ir.ElectOrLane0(exec);
    const IR::U32 m0{ir.GetM0()};
    const IR::U32 append_term{ir.BitFieldExtract(m0, ir.Imm32(0u), ir.Imm32(16u))};
    const IR::U32 m0_hi{ir.BitFieldExtract(m0, ir.Imm32(16u), ir.Imm32(16u))};
    const IR::U32 gds_offset{ir.IAdd(m0_hi, ir.Imm32(u32(inst.control.ds.offset0)))};
    const IR::U32 ordered_count_result =
        ir.OrderedCount(value, gds_offset, append_term, elected, exec, flags);
    const IR::U32 broadcast = ir.OrderedCountEpilogue(ordered_count_result, elected);
    SetDst(inst.dst[0], broadcast);
}

} // namespace Shader::Gcn
