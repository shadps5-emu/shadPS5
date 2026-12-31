// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-24  The dumps go to the game's folder.
//   2026-12-26  Sharps that the shader works out from user data and constants.
//   2026-12-29  The walker reads an offset that's in memory itself before what's there, wherever
//   the
//               shader has them. Offsets past the end give zeros, as do pointers that are null, and
//               a read that faults is tried again for the next draw.
//   2026-12-30  The shader cache's walkers have their faults handled too.

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <boost/container/flat_map.hpp>
#include <boost/container/static_vector.hpp>
#include <queue>
#include <xbyak/xbyak.h>
#include <xbyak/xbyak_util.h>
#include "common/arch.h"
#include "common/assert.h"
#include "common/decoder.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/signal_context.h"
#include "core/emulator_settings.h"
#include "core/signals.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/opcodes.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/srt_gvn_table.h"
#include "shader_recompiler/ir/value.h"

namespace Shader {

bool SharpProgram::IsSupported(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::UndefU32:
    case IR::Opcode::PackUint2x32:
    case IR::Opcode::UnpackUint2x32:
    case IR::Opcode::CompositeConstructU32x2:
    case IR::Opcode::CompositeExtractU32x2:
    case IR::Opcode::SelectU32:
    case IR::Opcode::SelectU64:
    case IR::Opcode::IAdd32:
    case IR::Opcode::IAdd64:
    case IR::Opcode::ISub32:
    case IR::Opcode::ISub64:
    case IR::Opcode::IMul32:
    case IR::Opcode::ShiftLeftLogical32:
    case IR::Opcode::ShiftLeftLogical64:
    case IR::Opcode::ShiftRightLogical32:
    case IR::Opcode::ShiftRightLogical64:
    case IR::Opcode::ShiftRightArithmetic32:
    case IR::Opcode::BitwiseAnd32:
    case IR::Opcode::BitwiseAnd64:
    case IR::Opcode::BitwiseOr32:
    case IR::Opcode::BitwiseOr64:
    case IR::Opcode::BitwiseXor32:
    case IR::Opcode::BitwiseNot32:
    case IR::Opcode::BitFieldInsert32:
    case IR::Opcode::BitFieldUExtract:
    case IR::Opcode::UMin32:
    case IR::Opcode::UMax32:
    case IR::Opcode::ULessThan32:
    case IR::Opcode::ULessThanEqual32:
    case IR::Opcode::UGreaterThan32:
    case IR::Opcode::UGreaterThanEqual32:
    case IR::Opcode::IEqual32:
    case IR::Opcode::INotEqual32:
    case IR::Opcode::LogicalAnd:
    case IR::Opcode::LogicalOr:
    case IR::Opcode::LogicalNot:
        return true;
    default:
        return false;
    }
}

void SharpProgram::Run(std::span<u32> flatbuf) const {
    if (results.empty()) {
        return;
    }
    boost::container::small_vector<u64, 64> done(values.size());
    const auto field_mask = [](u32 count) { return static_cast<u32>((1ull << (count & 63)) - 1); };
    for (size_t i = 0; i < values.size(); i++) {
        const Value& value = values[i];
        const u64 a = done[value.args[0]], b = done[value.args[1]], c = done[value.args[2]],
                  d = done[value.args[3]];
        const u32 a32 = static_cast<u32>(a), b32 = static_cast<u32>(b), c32 = static_cast<u32>(c),
                  d32 = static_cast<u32>(d);
        const auto compute = [&]() -> u64 {
            switch (value.opcode) {
            case IR::Opcode::Void:
                return value.constant;
            case IR::Opcode::GetUserData:
                return flatbuf[value.constant];
            case IR::Opcode::UndefU32:
                return 0;
            case IR::Opcode::PackUint2x32:
            case IR::Opcode::UnpackUint2x32:
                return a;
            case IR::Opcode::CompositeConstructU32x2:
                return a32 | b << 32;
            case IR::Opcode::CompositeExtractU32x2:
                return static_cast<u32>(b != 0 ? a >> 32 : a);
            case IR::Opcode::SelectU32:
            case IR::Opcode::SelectU64:
                return a != 0 ? b : c;
            case IR::Opcode::IAdd32:
                return a32 + b32;
            case IR::Opcode::IAdd64:
                return a + b;
            case IR::Opcode::ISub32:
                return a32 - b32;
            case IR::Opcode::ISub64:
                return a - b;
            case IR::Opcode::IMul32:
                return a32 * b32;
            case IR::Opcode::ShiftLeftLogical32:
                return a32 << (b32 & 31);
            case IR::Opcode::ShiftLeftLogical64:
                return a << (b32 & 63);
            case IR::Opcode::ShiftRightLogical32:
                return a32 >> (b32 & 31);
            case IR::Opcode::ShiftRightLogical64:
                return a >> (b32 & 63);
            case IR::Opcode::ShiftRightArithmetic32:
                return static_cast<u32>(static_cast<s32>(a32) >> (b32 & 31));
            case IR::Opcode::BitwiseAnd32:
            case IR::Opcode::BitwiseAnd64:
                return a & b;
            case IR::Opcode::BitwiseOr32:
            case IR::Opcode::BitwiseOr64:
                return a | b;
            case IR::Opcode::BitwiseXor32:
                return a ^ b;
            case IR::Opcode::BitwiseNot32:
                return ~a32;
            case IR::Opcode::BitFieldInsert32: {
                const u32 mask = field_mask(d32) << (c32 & 31);
                return (a32 & ~mask) | (b32 << (c32 & 31) & mask);
            }
            case IR::Opcode::BitFieldUExtract:
                return a32 >> (b32 & 31) & field_mask(c32);
            case IR::Opcode::UMin32:
                return std::min(a32, b32);
            case IR::Opcode::UMax32:
                return std::max(a32, b32);
            case IR::Opcode::ULessThan32:
                return a32 < b32;
            case IR::Opcode::ULessThanEqual32:
                return a32 <= b32;
            case IR::Opcode::UGreaterThan32:
                return a32 > b32;
            case IR::Opcode::UGreaterThanEqual32:
                return a32 >= b32;
            case IR::Opcode::IEqual32:
                return a32 == b32;
            case IR::Opcode::INotEqual32:
                return a32 != b32;
            case IR::Opcode::LogicalAnd:
                return a & b;
            case IR::Opcode::LogicalOr:
                return a | b;
            case IR::Opcode::LogicalNot:
                return a == 0;
            default:
                UNREACHABLE();
            }
        };
        done[i] = compute();
    }
    for (const Result& result : results) {
        flatbuf[result.location] = static_cast<u32>(done[result.value]);
    }
}

} // namespace Shader

#ifdef ARCH_X86_64

using namespace Xbyak::util;

static Xbyak::CodeGenerator g_srt_codegen(128_MB);
static const u8* g_srt_codegen_start = nullptr;

// A pointer below this is null, and reads through it are zeros. So are those with an offset of more
// than the other in bytes: it's the index of nothing, -1, that a shader has for a descriptor.
static constexpr u32 MIN_POINTER = 0x10000;
static constexpr u32 MAX_OFFSET = 0x10000000;

// Where null pointers go.
alignas(8) static constexpr std::array<u8, MIN_POINTER> g_null_memory{};

namespace {
bool SrtWalkerSignalHandler(void* context, void* fault_address);
}

// Before the first walker is there.
static void RegisterSrtSignalHandler() {
    if (g_srt_codegen_start == nullptr) {
        g_srt_codegen_start = g_srt_codegen.getCurr();
        auto* signals = Core::Signals::Instance();
        // Call after the memory invalidation handler
        constexpr u32 priority = 1;
        signals->RegisterAccessViolationHandler(SrtWalkerSignalHandler, priority);
    }
}

// The walker's reads that faulted since it was called, with the instructions that were there.
struct FaultedRead {
    u8* code;
    std::array<u8, 15> bytes;
    u8 length;
};
static boost::container::static_vector<FaultedRead, 256> g_faulted_reads;

namespace Shader {

PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size) {
    RegisterSrtSignalHandler();
    const auto func_addr = (PFN_SrtWalker)g_srt_codegen.getCurr();
    g_srt_codegen.db(ptr, size);
    g_srt_codegen.ready();
    return func_addr;
}

void RunSrtWalker(PFN_SrtWalker walker, const u32* user_data, u32* flat_dst) {
    walker(user_data, flat_dst, 0, 0, g_null_memory.data());
    // What another draw has there may be good.
    for (const FaultedRead& read : g_faulted_reads) {
        std::memcpy(read.code, read.bytes.data(), read.length);
    }
    g_faulted_reads.clear();
}

} // namespace Shader

namespace {

static void DumpSrtProgram(const Shader::Info& info, const u8* code, size_t codesize) {
    using namespace Common::FS;

    const auto dump_dir = MakeShaderDumpDir();
    const auto filename = fmt::format("{}_{:#018x}.srtprogram.txt", info.hw_stage, info.pgm_hash);
    const auto file = IOFile{dump_dir / filename, FileAccessMode::Create, FileType::TextFile};

    u64 address = reinterpret_cast<u64>(code);
    u64 code_end = address + codesize;
    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    ZyanStatus status = ZYAN_STATUS_SUCCESS;
    while (address < code_end && ZYAN_SUCCESS(Common::Decoder::Instance()->decodeInstruction(
                                     instruction, operands, reinterpret_cast<void*>(address)))) {
        std::string s =
            Common::Decoder::Instance()->disassembleInst(instruction, operands, address);
        s += "\n";
        file.WriteString(s);
        address += instruction.length;
    }
}

bool SrtWalkerSignalHandler(void* context, void* fault_address) {
    // Only handle if the fault address is within the SRT code range
    const u8* code_start = g_srt_codegen_start;
    const u8* code_end = code_start + g_srt_codegen.getSize();
    const void* code = Common::GetRip(context);
    if (code < code_start || code >= code_end) {
        return false; // Not in SRT code range
    }

    // Patch instruction to zero register
    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    ZyanStatus status = Common::Decoder::Instance()->decodeInstruction(instruction, operands,
                                                                       const_cast<void*>(code), 15);

    ASSERT(ZYAN_SUCCESS(status) && instruction.mnemonic == ZYDIS_MNEMONIC_MOV &&
           operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
           operands[1].type == ZYDIS_OPERAND_TYPE_MEMORY);

    size_t len = instruction.length;
    const size_t patch_size = 3;
    u8* code_patch = const_cast<u8*>(reinterpret_cast<const u8*>(code));

    if (g_faulted_reads.size() < g_faulted_reads.capacity()) {
        auto& read = g_faulted_reads.emplace_back(code_patch, std::array<u8, 15>{}, len);
        std::memcpy(read.bytes.data(), code_patch, len);
    }

    // We can only encounter rdi or r10d as the first operand in a
    // fault memory access for SRT walker.
    switch (operands[0].reg.value) {
    case ZYDIS_REGISTER_RDI:
        // mov rdi, [rdi + (off_dw << 2)] -> xor rdi, rdi
        code_patch[0] = 0x48;
        code_patch[1] = 0x31;
        code_patch[2] = 0xFF;
        break;
    case ZYDIS_REGISTER_R10D:
        // mov r10d, [rdi + (off_dw << 2)] -> xor r10d, r10d
        code_patch[0] = 0x45;
        code_patch[1] = 0x31;
        code_patch[2] = 0xD2;
        break;
    default:
        UNREACHABLE_MSG("Unsupported register for SRT walker patch");
        return false;
    }

    // Fill nops
    memset(code_patch + patch_size, 0x90, len - patch_size);

    static u32 num_logged = 0;
    if (num_logged < 64) {
        num_logged++;
        LOG_WARNING(Render_Recompiler, "Patched SRT walker at {}, fault address {}", code,
                    fault_address);
    }

    return true;
}

using namespace Shader;

struct PassInfo {
    struct PointerListCompare {
        bool operator()(const IR::Value& a, const IR::Value& b) const {
            // Keep order with the following criteria:
            // 1. If immediate, sort by immediate value
            // 2. If not immediate, sort by instruction order
            // 3. Immediates come first, then instructions
            if (a.IsImmediate() && b.IsImmediate()) {
                return a.U32() < b.U32();
            } else if (!a.IsImmediate() && !b.IsImmediate()) {
                auto a_inst = a.Inst();
                auto b_inst = b.Inst();
                auto a_block = a_inst->GetParent();
                auto b_block = b_inst->GetParent();
                if (a_block != b_block) {
                    return a_block < b_block; // Sort by block address
                }

                auto it = a_block->Instructions().iterator_to(*a_inst);
                auto end = a_block->Instructions().end();
                for (; it != end; ++it) {
                    if (&*it == b_inst) {
                        return true;
                    }
                }
                return false;
            } else {
                return a.IsImmediate(); // Immediates come first
            }
        }
    };

    // map offset to inst
    using PtrUserList =
        boost::container::flat_map<IR::Value, Shader::IR::Inst*, PointerListCompare>;

    Optimization::SrtGvnTable gvn_table;
    // keys are GetUserData, ReadConst or ReadConstBuffer instructions that are used as pointers
    std::unordered_map<IR::Inst*, PtrUserList> pointer_uses;
    // GetUserData instructions corresponding to sgpr_base of SRT roots
    boost::container::small_flat_map<IR::ScalarReg, IR::Inst*, 1> srt_roots;

    // pick a single inst for a given value number
    std::unordered_map<u32, IR::Inst*> vn_to_inst;

    // The values that the walker can work out by now.
    std::unordered_set<const IR::Inst*> known_offsets;

    // Bumped during codegen to assign offsets to readconsts
    u16 dst_off_dw;

    PtrUserList* GetUsesAsPointer(IR::Inst* inst) {
        auto it = pointer_uses.find(inst);
        if (it != pointer_uses.end()) {
            return &it->second;
        }
        return nullptr;
    }

    // Return a single instruction that this instruction is identical to, according
    // to value number
    // The "original" is arbitrary. Here it's the first instruction found for a given value number
    IR::Inst* DeduplicateInstruction(IR::Inst* inst) {
        auto it = vn_to_inst.try_emplace(gvn_table.GetValueNumber(inst), inst);
        return it.first->second;
    }
};
} // namespace

namespace Shader::Optimization {

namespace {

static inline u16 GetFlatbufOffset(const IR::Inst* inst) {
    if (inst->GetOpcode() == IR::Opcode::ReadConstBuffer) {
        auto inst_info = inst->Flags<IR::BufferInstInfo>();
        return inst_info.flatbuf_off_dw;
    }
    if (inst->GetOpcode() == IR::Opcode::ReadConst) {
        return inst->Flags<u16>();
    }
    UNREACHABLE_MSG("Instruction not supported");
}

static inline void SetFlatbufOffset(IR::Inst* inst, u16 offset) {
    if (inst->GetOpcode() == IR::Opcode::ReadConstBuffer) {
        auto inst_info = inst->Flags<IR::BufferInstInfo>();
        inst_info.flatbuf_off_dw.Assign(offset);
        inst->SetFlags(inst_info);
        return;
    }
    if (inst->GetOpcode() == IR::Opcode::ReadConst) {
        inst->SetFlags(offset);
        return;
    }
    UNREACHABLE_MSG("Instruction not supported");
}

static bool ComputeOffset(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                          const IR::Value& off_dw);

#define ABORT_ON_FAILURE(expr)                                                                     \
    if (!(expr)) {                                                                                 \
        return false;                                                                              \
    }

#define POP_ABORT_ON_FAILURE(expr)                                                                 \
    if (!(expr)) {                                                                                 \
        c.add(rsp, 8);                                                                             \
        return false;                                                                              \
    }

static bool EmitComputeOffsetIAdd32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                                    IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.add(reg, inst->Arg(0).U32());
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.add(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.add(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetISub32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                                    IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.neg(reg);
        c.add(reg, inst->Arg(0).U32());
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.sub(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.neg(reg);
        c.add(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetIMul32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                                    IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.imul(reg, reg, inst->Arg(0).U32());
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.imul(reg, reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.imul(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetShiftLeftLogical32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                                PassInfo& pass_info, IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.shl(reg, inst->Arg(0).U32());
        c.mov(ecx, reg);
        c.mov(reg, inst->Arg(0).U32());
        c.shl(reg, cl);
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.shl(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.pop(rcx);
        c.shl(reg, cl);
    }
    return true;
}

static bool EmitComputeOffsetShiftRightLogical32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                                 PassInfo& pass_info, IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.mov(ecx, reg);
        c.mov(reg, inst->Arg(0).U32());
        c.shr(reg, cl);
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.shr(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.pop(rcx);
        c.shr(reg, cl);
    }
    return true;
}

static bool EmitComputeOffsetBitwiseAnd32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                          PassInfo& pass_info, IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.and_(reg, inst->Arg(0).U32());
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.and_(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.and_(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetBitwiseOr32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                         PassInfo& pass_info, IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.or_(reg, inst->Arg(0).U32());
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.or_(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.or_(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetBitwiseXor32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                          PassInfo& pass_info, IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.xor_(reg, inst->Arg(0).U32());
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.xor_(reg, inst->Arg(1).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.xor_(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetBitwiseNot32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                          PassInfo& pass_info, IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
    c.not_(reg);
    return true;
}

static bool EmitComputeOffsetUMin32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                                    IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.mov(ecx, inst->Arg(0).U32());
        c.cmp(reg, ecx);
        c.cmova(reg, ecx);
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.mov(ecx, inst->Arg(1).U32());
        c.cmp(reg, ecx);
        c.cmova(reg, ecx);
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.cmp(reg, dword[rsp]);
        c.cmova(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetUMax32(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                                    IR::Inst* inst) {
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.mov(ecx, inst->Arg(0).U32());
        c.cmp(reg, ecx);
        c.cmovb(reg, ecx);
    } else if (inst->Arg(1).IsImmediate()) {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.mov(ecx, inst->Arg(1).U32());
        c.cmp(reg, ecx);
        c.cmovb(reg, ecx);
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
        c.push(reg.cvt64());
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.cmp(reg, dword[rsp]);
        c.cmovb(reg, dword[rsp]);
        c.add(rsp, 8);
    }
    return true;
}

static bool EmitComputeOffsetBitFieldUExtract(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg,
                                              PassInfo& pass_info, IR::Inst* inst) {
    // We asume that the count is always less than 32, Is this correct?
    ASSERT(!inst->AreAllArgsImmediates());
    if (inst->Arg(0).IsImmediate()) {
        c.mov(reg, inst->Arg(0).U32());
    } else {
        ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(0)));
    }
    bool in_stack = false;
    if (inst->Arg(1).IsImmediate()) {
        c.shr(reg, inst->Arg(1).U32());
    } else {
        c.push(reg.cvt64());
        in_stack = true;
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(1)));
        c.mov(ecx, reg);
        c.shr(dword[rsp], cl);
    }
    if (inst->Arg(2).IsImmediate()) {
        if (in_stack) {
            c.pop(reg.cvt64());
        }
        c.and_(reg, (1U << inst->Arg(2).U32()) - 1);
    } else {
        if (!in_stack) {
            c.push(reg.cvt64());
        }
        POP_ABORT_ON_FAILURE(ComputeOffset(c, reg, pass_info, inst->Arg(2)));
        c.mov(ecx, reg);
        c.mov(edx, 1);
        c.shl(edx, cl);
        c.dec(edx);
        c.and_(dword[rsp], edx);
        c.pop(reg.cvt64());
    }
    return true;
}

static bool IsReadConstSource(const IR::Value base) {
    auto* inst = base.TryInst();
    if (!inst) {
        return false;
    }
    return inst->GetOpcode() == IR::Opcode::GetUserData ||
           inst->GetOpcode() == IR::Opcode::ReadConst ||
           inst->GetOpcode() == IR::Opcode::ReadConstBuffer;
}

static bool IsAllowedOffsetInstruction(const IR::Inst* inst) {
    switch (inst->GetOpcode()) {
    case IR::Opcode::GetUserData:
    case IR::Opcode::ReadConst:
    case IR::Opcode::ReadConstBuffer:
    case IR::Opcode::IAdd32:
    case IR::Opcode::ISub32:
    case IR::Opcode::IMul32:
    case IR::Opcode::ShiftLeftLogical32:
    case IR::Opcode::ShiftRightLogical32:
    case IR::Opcode::BitwiseAnd32:
    case IR::Opcode::BitwiseOr32:
    case IR::Opcode::BitwiseXor32:
    case IR::Opcode::BitwiseNot32:
    case IR::Opcode::UMin32:
    case IR::Opcode::UMax32:
    case IR::Opcode::BitFieldUExtract:
        return true;
    default:
        return false;
    }
}

static bool ComputeOffset(Xbyak::CodeGenerator& c, Xbyak::Reg32 reg, PassInfo& pass_info,
                          const IR::Value& off_dw) {
    ASSERT(reg != ecx && reg != edx);
    const IR::Value value = SeeThroughPhis(off_dw);
    if (value.IsImmediate()) {
        c.mov(reg, value.U32());
        return true;
    }
    auto inst = value.Inst();
    switch (inst->GetOpcode()) {
    case IR::Opcode::GetUserData:
        c.mov(reg, ptr[rsi + (static_cast<u32>(inst->Arg(0).ScalarReg()) << 2)]);
        return true;
    case IR::Opcode::ReadConst:
    case IR::Opcode::ReadConstBuffer:
        if (u16 offset = GetFlatbufOffset(pass_info.DeduplicateInstruction(inst)); offset != 0) {
            c.mov(reg, ptr[rsi + (offset << 2)]);
            return true;
        }
        return false;
    case IR::Opcode::IAdd32:
        ABORT_ON_FAILURE(EmitComputeOffsetIAdd32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::ISub32:
        ABORT_ON_FAILURE(EmitComputeOffsetISub32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::IMul32:
        ABORT_ON_FAILURE(EmitComputeOffsetIMul32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::ShiftLeftLogical32:
        ABORT_ON_FAILURE(EmitComputeOffsetShiftLeftLogical32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::ShiftRightLogical32:
        ABORT_ON_FAILURE(EmitComputeOffsetShiftRightLogical32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::BitwiseAnd32:
        ABORT_ON_FAILURE(EmitComputeOffsetBitwiseAnd32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::BitwiseOr32:
        ABORT_ON_FAILURE(EmitComputeOffsetBitwiseOr32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::BitwiseXor32:
        ABORT_ON_FAILURE(EmitComputeOffsetBitwiseXor32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::BitwiseNot32:
        ABORT_ON_FAILURE(EmitComputeOffsetBitwiseNot32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::UMin32:
        ABORT_ON_FAILURE(EmitComputeOffsetUMin32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::UMax32:
        ABORT_ON_FAILURE(EmitComputeOffsetUMax32(c, reg, pass_info, inst));
        return true;
    case IR::Opcode::BitFieldUExtract:
        ABORT_ON_FAILURE(EmitComputeOffsetBitFieldUExtract(c, reg, pass_info, inst));
        return true;
    default:
        LOG_ERROR(Render_Recompiler, "Unexpected instruction for offset computation, {}",
                  magic_enum::enum_name(inst->GetOpcode()));
        return false;
    }
}

// Whether the walker has all that an offset is worked out from.
static bool IsOffsetKnown(PassInfo& pass_info, const IR::Value& off_dw) {
    const IR::Value value = SeeThroughPhis(off_dw);
    if (value.IsImmediate()) {
        return true;
    }
    IR::Inst* inst = value.Inst();
    if (const auto it = pass_info.known_offsets.find(inst); it != pass_info.known_offsets.end()) {
        return true;
    }
    const bool is_known = [&] {
        switch (inst->GetOpcode()) {
        case IR::Opcode::GetUserData:
            return true;
        case IR::Opcode::ReadConst:
        case IR::Opcode::ReadConstBuffer:
            return GetFlatbufOffset(pass_info.DeduplicateInstruction(inst)) != 0;
        default:
            break;
        }
        if (!IsAllowedOffsetInstruction(inst)) {
            return false;
        }
        for (size_t i = 0; i < inst->NumArgs(); i++) {
            if (!IsOffsetKnown(pass_info, inst->Arg(i))) {
                return false;
            }
        }
        return true;
    }();
    if (is_known) {
        pass_info.known_offsets.insert(inst);
    }
    return is_known;
}

// Reads what's at an offset from the pointer in rdi.
static bool ReadPtr(Xbyak::CodeGenerator& c, PassInfo& pass_info, const Xbyak::Reg& dst,
                    const IR::Value& off_dw) {
    if (off_dw.IsImmediate()) {
        c.mov(dst, ptr[rdi + (off_dw.U32() << 2)]);
        return true;
    }
    ABORT_ON_FAILURE(ComputeOffset(c, r10d, pass_info, off_dw));
    Xbyak::Label is_in_range, end;
    c.shl(r10d, 2);
    c.cmp(r10d, MAX_OFFSET);
    c.jb(is_in_range);
    c.xor_(dst.cvt32(), dst.cvt32());
    c.jmp(end);
    c.L(is_in_range);
    c.mov(dst, ptr[rdi + r10]);
    c.L(end);
    return true;
}

static bool PushPtr(Xbyak::CodeGenerator& c, PassInfo& pass_info, const IR::Value& off_dw) {
    c.push(rdi);
    ABORT_ON_FAILURE(ReadPtr(c, pass_info, rdi, off_dw));
    c.mov(r10, 0xFFFFFFFFFFFFULL);
    c.and_(rdi, r10);
    c.cmp(rdi, MIN_POINTER);
    c.cmovb(rdi, r8);
    return true;
}

static inline void PopPtr(Xbyak::CodeGenerator& c) {
    c.pop(rdi);
}

// Whether there's something behind a pointer that wasn't read yet and can be now.
static bool HasReads(IR::Inst* subtree, PassInfo& pass_info) {
    const auto* use_list = pass_info.GetUsesAsPointer(subtree);
    if (use_list == nullptr) {
        return false;
    }
    return std::ranges::any_of(*use_list, [&](const auto& entry) {
        const auto& [src_off_dw, use] = entry;
        return IsOffsetKnown(pass_info, src_off_dw) &&
               (GetFlatbufOffset(use) == 0 || HasReads(use, pass_info));
    });
}

// Reads all that's behind a pointer whose place is known.
static void VisitPointer(const IR::Value& off_dw, IR::Inst* subtree, PassInfo& pass_info,
                         Xbyak::CodeGenerator& c) {
    if (!HasReads(subtree, pass_info)) {
        return;
    }
    const bool is_pushed = PushPtr(c, pass_info, off_dw);
    ASSERT(is_pushed);
    PassInfo::PtrUserList* use_list = pass_info.GetUsesAsPointer(subtree);

    // First copy all the src data from this tree level
    // That way, all data that was contiguous in the guest SRT is also contiguous in the
    // flattened buffer.
    // TODO src and dst are contiguous. Optimize with wider loads/stores
    // TODO if this subtree is dynamically indexed, don't compact it (keep it sparse)
    for (auto [src_off_dw, use] : *use_list) {
        if (GetFlatbufOffset(use) != 0 || !IsOffsetKnown(pass_info, src_off_dw)) {
            continue;
        }
        const bool is_read = ReadPtr(c, pass_info, r10d, src_off_dw);
        ASSERT(is_read);
        c.mov(ptr[rsi + (pass_info.dst_off_dw << 2)], r10d);

        SetFlatbufOffset(use, pass_info.dst_off_dw);
        pass_info.dst_off_dw++;
    }

    // Then visit any children used as pointers
    for (const auto [src_off_dw, use] : *use_list) {
        if (GetFlatbufOffset(use) != 0) {
            VisitPointer(src_off_dw, use, pass_info, c);
        }
    }

    PopPtr(c);
}

// Logs what kept the walker from the constants that it left out.
static void LogUnknownReads(const Info& info, PassInfo& pass_info) {
    u32 num_reads = 0;
    IR::Opcode reason{};
    for (const auto& [pointer, use_list] : pass_info.pointer_uses) {
        for (const auto& [off_dw, use] : use_list) {
            if (GetFlatbufOffset(use) != 0) {
                continue;
            }
            num_reads++;
            const IR::Inst* inst = SeeThroughPhis(off_dw).TryInst();
            while (inst != nullptr && IsAllowedOffsetInstruction(inst) &&
                   !IsReadConstSource(IR::Value{const_cast<IR::Inst*>(inst)})) {
                const IR::Inst* next = nullptr;
                for (size_t i = 0; i < inst->NumArgs() && next == nullptr; i++) {
                    if (!IsOffsetKnown(pass_info, inst->Arg(i))) {
                        next = SeeThroughPhis(inst->Arg(i)).TryInst();
                    }
                }
                inst = next;
            }
            if (inst != nullptr && !IsReadConstSource(IR::Value{const_cast<IR::Inst*>(inst)})) {
                reason = inst->GetOpcode();
            }
        }
    }
    // With direct memory access the shader reads them itself.
    if (num_reads != 0 && !EmulatorSettings.IsDirectMemoryAccessEnabled()) {
        LOG_ERROR(Render_Recompiler,
                  "Shader {:#x}: {} constants' places are only known when it runs, as they take {}",
                  info.pgm_hash, num_reads, IR::NameOf(reason));
    }
}

static void GenerateSrtProgram(Info& info, PassInfo& pass_info) {
    Xbyak::CodeGenerator& c = g_srt_codegen;

    if (pass_info.srt_roots.empty()) {
        return;
    }

    RegisterSrtSignalHandler();

    info.srt_info.walker_func = c.getCurr<PFN_SrtWalker>();
    pass_info.dst_off_dw = NUM_USER_DATA_REGS;
    ASSERT(pass_info.dst_off_dw == info.srt_info.flattened_bufsize_dw);

    // An offset may be in memory that's behind another root: what's left out is visited again, for
    // as long as there's more to read.
    u32 last_dst_off_dw;
    do {
        last_dst_off_dw = pass_info.dst_off_dw;
        for (const auto& [sgpr_base, root] : pass_info.srt_roots) {
            VisitPointer(IR::Value(static_cast<u32>(sgpr_base)), root, pass_info, c);
        }
    } while (pass_info.dst_off_dw != last_dst_off_dw);

    LogUnknownReads(info, pass_info);

    c.ret();
    c.ready();

    info.srt_info.walker_func_size =
        c.getCurr() - reinterpret_cast<const u8*>(info.srt_info.walker_func);

    if (EmulatorSettings.IsDumpShaders()) {
        DumpSrtProgram(info, reinterpret_cast<const u8*>(info.srt_info.walker_func),
                       info.srt_info.walker_func_size);
    }

    info.srt_info.flattened_bufsize_dw = pass_info.dst_off_dw;
}

void SimplifyReadConstAddressAdd(IR::Inst& inst) {
    // This handles the following pattern by combining the addition with the offset
    // s_add_u32    s12, s2, <offset>
    // s_addc_u32   s13, s3, 0
    // s_load_dword s16, s[12:13], 0x0

    if (inst.GetOpcode() != IR::Opcode::ReadConst) {
        return;
    }
    IR::Inst* addr = inst.Arg(0).Inst();
    IR::Inst* hi = addr->Arg(1).TryInst();
    IR::Inst* lo = addr->Arg(0).TryInst();
    if (!hi || !lo) {
        return;
    }

    if (lo->GetOpcode() != IR::Opcode::IAdd32 || hi->GetOpcode() != IR::Opcode::IAdd32) {
        return;
    }

    IR::Value add_offset;
    IR::Value base;
    if (base = lo->Arg(0); IsReadConstSource(base)) {
        add_offset = lo->Arg(1);
    } else if (base = lo->Arg(1); IsReadConstSource(base)) {
        add_offset = lo->Arg(0);
    } else {
        return;
    }

    IR::Inst* sel = hi->Arg(1).TryInst();
    if (!sel || sel->GetOpcode() != IR::Opcode::SelectU32) {
        return;
    }

    IR::Value sel_true = sel->Arg(1);
    IR::Value sel_false = sel->Arg(2);
    if (!sel_true.IsImmediate() || !sel_false.IsImmediate() || sel_true.U32() != 1 ||
        sel_false.U32() != 0) {
        return;
    }

    addr->SetArg(0, base);
    addr->SetArg(1, hi->Arg(0));
    for (auto [user, operand] : addr->Uses()) {
        ASSERT(user->GetOpcode() == IR::Opcode::ReadConst && operand == 0);
        IR::IREmitter ir{*user->GetParent(), IR::Block::InstructionList::s_iterator_to(*user)};
        IR::U32 offset = IR::U32{user->Arg(1)};
        IR::U32 dw_add_offset =
            add_offset.IsImmediate()
                ? ir.Imm32(add_offset.U32() >> 2u)
                : IR::U32{ir.ShiftRightLogical(IR::U32{add_offset}, ir.Imm32(2u))};
        if (offset.IsImmediate() && dw_add_offset.IsImmediate()) {
            user->SetArg(1, ir.Imm32(offset.U32() + dw_add_offset.U32()));
        } else {
            user->SetArg(1, ir.IAdd(offset, dw_add_offset));
        }
    }
}

// The dwords of sharps that aren't constants as they are go to the end of the flattened buffer,
// which the program made here fills.
static void ComputeSharps(Info& info, ResourceDiscoveryList& resources) {
    using Value = SharpProgram::Value;
    SharpProgram& program = info.srt_info.sharp_program;
    std::unordered_map<const IR::Inst*, std::optional<u16>> known;

    // The same value is worked out once, so that the same sharp is the same resource.
    const auto add = [&](const Value& value) {
        const auto it = std::ranges::find(program.values, value);
        const auto index = static_cast<u16>(it - program.values.begin());
        if (it == program.values.end()) {
            program.values.push_back(value);
        }
        return index;
    };
    const auto visit = [&](auto&& self, const IR::Value& any_value) -> std::optional<u16> {
        const IR::Value value = SeeThroughPhis(any_value);
        if (value.IsImmediate()) {
            const u64 constant = value.Type() == IR::Type::U64  ? value.U64()
                                 : value.Type() == IR::Type::U1 ? u64{value.U1()}
                                                                : u64{value.U32()};
            return add({.opcode = IR::Opcode::Void, .constant = constant});
        }
        const IR::Inst* inst = value.Inst();
        if (const auto it = known.find(inst); it != known.end()) {
            return it->second;
        }
        Value result{.opcode = IR::Opcode::GetUserData};
        if (inst->GetOpcode() == IR::Opcode::GetUserData) {
            result.constant = static_cast<u32>(inst->Arg(0).ScalarReg());
        } else if (IsReadConstSource(value)) {
            result.constant = GetFlatbufOffset(inst);
            if (result.constant == 0) {
                return known[inst] = std::nullopt;
            }
        } else if (SharpProgram::IsSupported(inst->GetOpcode())) {
            result.opcode = inst->GetOpcode();
            for (size_t i = 0; i < inst->NumArgs(); i++) {
                const auto arg = self(self, inst->Arg(i));
                if (!arg) {
                    return known[inst] = std::nullopt;
                }
                result.args[i] = *arg;
            }
        } else {
            return known[inst] = std::nullopt;
        }
        return known[inst] = add(result);
    };

    for (auto& resource : resources) {
        for (auto& sharp : resource.sharps) {
            for (u32 i = 0; i < sharp.num_dwords; i++) {
                const IR::Value& dword = sharp.dwords[i];
                if (dword.IsImmediate() || IsReadConstSource(dword)) {
                    continue;
                }
                const auto value = visit(visit, dword);
                if (!value) {
                    continue;
                }
                const auto it =
                    std::ranges::find(program.results, *value, &SharpProgram::Result::value);
                if (it != program.results.end()) {
                    sharp.locations[i] = it->location;
                    continue;
                }
                sharp.locations[i] = static_cast<u16>(info.srt_info.flattened_bufsize_dw++);
                program.results.push_back({*value, sharp.locations[i]});
            }
        }
    }
}

} // Anonymous namespace

void FlattenExtendedUserdataPass(IR::Program& program, ResourceDiscoveryList& resources) {
    auto& post_order = program.post_order_blocks;
    PassInfo pass_info;

    // traverse at end and assign offsets to duplicate readconsts, using
    // vn_to_inst as the source
    boost::container::small_vector<IR::Inst*, 32> all_readconsts, visited;
    std::queue<IR::Inst*> queue;

    for (auto it = post_order.rbegin(); it != post_order.rend(); it++) {
        IR::Block* block{*it};
        for (IR::Inst& inst : *block) {
            if (inst.GetOpcode() != IR::Opcode::ReadConst &&
                inst.GetOpcode() != IR::Opcode::ReadConstBuffer) {
                continue;
            }

            if (inst.GetOpcode() == IR::Opcode::ReadConstBuffer) {
                // Only flatten ReadConstBuffer if it was marked as a sharp source in the
                // resource discovery pass
                auto inst_info = inst.Flags<IR::BufferInstInfo>();
                if (!inst_info.sharp_source) {
                    continue;
                }
            }

            SimplifyReadConstAddressAdd(inst);

            all_readconsts.push_back(&inst);

            // What its place takes, and its pointer.
            const auto visit_place = [&](const IR::Inst* read) {
                const IR::Inst* base = read->Arg(0).Inst();
                for (const IR::Value& value : {read->Arg(1), base->Arg(0), base->Arg(1)}) {
                    IR::Inst* value_inst = SeeThroughPhis(value).TryInst();
                    if (value_inst && std::ranges::find(visited, value_inst) == visited.end()) {
                        visited.push_back(value_inst);
                        queue.push(value_inst);
                    }
                }
            };
            visit_place(&inst);
            while (!queue.empty()) {
                IR::Inst* inst{queue.front()};
                queue.pop();

                if (inst->GetOpcode() == IR::Opcode::ReadConstBuffer) {
                    auto buffer_inst_info = inst->Flags<IR::BufferInstInfo>();
                    if (!buffer_inst_info.sharp_source.Value()) {
                        all_readconsts.push_back(inst);
                        visit_place(inst);
                    }
                    continue;
                }
                if (inst->GetOpcode() == IR::Opcode::GetUserData ||
                    inst->GetOpcode() == IR::Opcode::ReadConst ||
                    !IsAllowedOffsetInstruction(inst)) {
                    continue;
                }
                for (size_t arg = inst->NumArgs(); arg--;) {
                    const IR::Value arg_value = SeeThroughPhis(inst->Arg(arg));
                    if (arg_value.IsImmediate()) {
                        continue;
                    }
                    IR::Inst* arg_inst = arg_value.Inst();
                    if (std::ranges::find(visited, arg_inst) == visited.end()) {
                        visited.push_back(arg_inst);
                        queue.push(arg_inst);
                    }
                }
            }
        }
    }

    for (auto inst : all_readconsts) {
        if (pass_info.DeduplicateInstruction(inst) != inst) {
            // This is a duplicate of a readconst we've already visited
            continue;
        }

        IR::Inst* base = inst->Arg(0).Inst();
        const IR::Value base_lo = SeeThroughPhis(base->Arg(0));
        if (auto* inst = base_lo.TryInst();
            inst && inst->GetOpcode() == IR::Opcode::ReadFirstLane) {
            continue;
        }
        if (!IsReadConstSource(base_lo) || !IsReadConstSource(SeeThroughPhis(base->Arg(1)))) {
            // The walker only follows pointers that are in memory as they are.
            if (!EmulatorSettings.IsDirectMemoryAccessEnabled()) {
                LOG_ERROR(Render_Recompiler, "(STUBBED) A constant's pointer is worked out by the "
                                             "shader: it isn't read");
            }
            continue;
        }

        IR::Inst* ptr_lo = base_lo.Inst();
        ptr_lo = pass_info.DeduplicateInstruction(ptr_lo);

        auto ptr_uses_kv = pass_info.pointer_uses.try_emplace(ptr_lo, PassInfo::PtrUserList{});
        PassInfo::PtrUserList& user_list = ptr_uses_kv.first->second;

        const auto [it, is_new] = user_list.try_emplace(inst->Arg(1), inst);
        if (!is_new) {
            // Another kind of read of the same place.
            pass_info.vn_to_inst[pass_info.gvn_table.GetValueNumber(inst)] = it->second;
        }

        if (ptr_lo->GetOpcode() == IR::Opcode::GetUserData) {
            IR::ScalarReg ud_reg = ptr_lo->Arg(0).ScalarReg();
            pass_info.srt_roots[ud_reg] = ptr_lo;
        }
    }

    GenerateSrtProgram(program.info, pass_info);

    // Assign offsets to duplicate readconsts
    for (IR::Inst* readconst : all_readconsts) {
        ASSERT(pass_info.vn_to_inst.contains(pass_info.gvn_table.GetValueNumber(readconst)));
        IR::Inst* original = pass_info.DeduplicateInstruction(readconst);
        SetFlatbufOffset(readconst, GetFlatbufOffset(original));
    }

    ComputeSharps(program.info, resources);

    program.info.RefreshFlatBuf();
}

} // namespace Shader::Optimization

#else

namespace Shader {

PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size) {
    UNREACHABLE_MSG("RegisterWalkerCode unimplemented for target architecture.");
}

void RunSrtWalker(PFN_SrtWalker walker, const u32* user_data, u32* flat_dst) {
    UNREACHABLE_MSG("RunSrtWalker unimplemented for target architecture.");
}

namespace Optimization {

void FlattenExtendedUserdataPass(IR::Program& program, ResourceDiscoveryList& resources) {
    UNREACHABLE_MSG("FlattenExtendedUserdataPass unimplemented for target architecture.");
}

} // namespace Optimization

} // namespace Shader

#endif
