// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's cpu_patches.cpp: the guest's fs accesses, patched ahead of time on
//               Linux and other platforms whose fs register points at the host's TLS. PS5 libc's
//               stores to fs:[0x28] are patched too. Modules can be unregistered, and the module
//               map has a lock. An instruction that can't be patched is logged, not thrown.
//               No trampolines, patching at run time (signals), Windows or macOS
//               patches, SSE4a, RCP/RSQRT, MOVNT, TSC or red-zone patches yet.

#include <array>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>
#include <Zydis/Zydis.h>
#include <fmt/format.h>
#include <xbyak/xbyak.h>
#include "common/assert.h"
#include "common/decoder.h"
#include "common/logging/log.h"
#include "common/types.h"
#include "core/cpu_patches.h"
#include "core/tls.h"

using namespace Xbyak::util;

// Platforms whose fs register points at the host's TLS: the guest's fs accesses go to gs instead,
// patched when a module is loaded.
#if !defined(_WIN32) && !defined(__APPLE__)
#define PATCH_FS_AHEAD_OF_TIME 1
#endif

namespace Core {

#ifdef PATCH_FS_AHEAD_OF_TIME
static Xbyak::Reg ZydisToXbyakRegister(const ZydisRegister reg) {
    if (reg >= ZYDIS_REGISTER_EAX && reg <= ZYDIS_REGISTER_R15D) {
        return Xbyak::Reg32(reg - ZYDIS_REGISTER_EAX + Xbyak::Operand::EAX);
    }
    if (reg >= ZYDIS_REGISTER_RAX && reg <= ZYDIS_REGISTER_R15) {
        return Xbyak::Reg64(reg - ZYDIS_REGISTER_RAX + Xbyak::Operand::RAX);
    }
    if (reg >= ZYDIS_REGISTER_XMM0 && reg <= ZYDIS_REGISTER_XMM31) {
        return Xbyak::Xmm(reg - ZYDIS_REGISTER_XMM0 + xmm0.getIdx());
    }
    if (reg >= ZYDIS_REGISTER_YMM0 && reg <= ZYDIS_REGISTER_YMM31) {
        return Xbyak::Ymm(reg - ZYDIS_REGISTER_YMM0 + ymm0.getIdx());
    }
    UNREACHABLE_MSG("Unsupported register: {}", static_cast<u32>(reg));
}

static Xbyak::Reg ZydisToXbyakRegisterOperand(const ZydisDecodedOperand& operand) {
    ASSERT_MSG(operand.type == ZYDIS_OPERAND_TYPE_REGISTER,
               "Expected register operand, got type: {}", static_cast<u32>(operand.type));

    return ZydisToXbyakRegister(operand.reg.value);
}

static Xbyak::Address ZydisToXbyakMemoryOperand(void* address,
                                                const ZydisDecodedInstruction& instruction,
                                                const ZydisDecodedOperand& operand) {
    ASSERT_MSG(operand.type == ZYDIS_OPERAND_TYPE_MEMORY, "Expected memory operand, got type: {}",
               static_cast<u32>(operand.type));

    if (operand.mem.base == ZYDIS_REGISTER_RIP || operand.mem.base == ZYDIS_REGISTER_EIP) {
        ZyanU64 target{};
        ASSERT(ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operand,
                                                     reinterpret_cast<ZyanU64>(address), &target)));
        return ptr[rip + reinterpret_cast<const void*>(target)];
    }

    Xbyak::RegExp expression{};
    if (operand.mem.base != ZYDIS_REGISTER_NONE) {
        expression = expression + ZydisToXbyakRegister(operand.mem.base);
    }
    if (operand.mem.index != ZYDIS_REGISTER_NONE) {
        if (operand.mem.scale != 0) {
            expression = expression + ZydisToXbyakRegister(operand.mem.index) * operand.mem.scale;
        } else {
            expression = expression + ZydisToXbyakRegister(operand.mem.index);
        }
    }
    if (operand.mem.disp.size != 0 && operand.mem.disp.value != 0) {
        expression = expression + operand.mem.disp.value;
    }

    return ptr[expression];
}

static bool IsGeneralRegister(ZydisRegister reg) {
    return (reg >= ZYDIS_REGISTER_RAX && reg <= ZYDIS_REGISTER_R15) ||
           (reg >= ZYDIS_REGISTER_EAX && reg <= ZYDIS_REGISTER_R15D);
}

// Whether the operand is fs:[disp], inside the TCB.
static bool IsTcbOperand(const ZydisDecodedOperand& operand) {
    return operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.mem.segment == ZYDIS_REGISTER_FS &&
           operand.mem.base == ZYDIS_REGISTER_NONE && operand.mem.index == ZYDIS_REGISTER_NONE &&
           operand.mem.disp.value >= 0 &&
           static_cast<u64>(operand.mem.disp.value) < sizeof(Core::Tcb);
}

static bool FilterTcbAccess(const ZydisDecodedOperand* operands) {
    const auto& dst_op = operands[0];
    const auto& src_op = operands[1];

    // Patch only 'mov (64-bit register), fs:[0]'
    return src_op.type == ZYDIS_OPERAND_TYPE_MEMORY && src_op.mem.segment == ZYDIS_REGISTER_FS &&
           src_op.mem.base == ZYDIS_REGISTER_NONE && src_op.mem.index == ZYDIS_REGISTER_NONE &&
           src_op.mem.disp.value < static_cast<ZyanI64>(sizeof(Core::Tcb)) &&
           dst_op.reg.value >= ZYDIS_REGISTER_RAX && dst_op.reg.value <= ZYDIS_REGISTER_R15;
}

static void GenerateTcbAccess(void* address, const ZydisDecodedInstruction& instruction,
                              const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const auto dst = ZydisToXbyakRegisterOperand(operands[0]);
    const auto src = ZydisToXbyakMemoryOperand(address, instruction, operands[1]);

    // Replace fs read with gs read.
    c.putSeg(gs);
    c.mov(dst, src);
}

static void GenerateTcbCompare(void* address, const ZydisDecodedInstruction& instruction,
                               const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const auto dst = ZydisToXbyakRegisterOperand(operands[0]);
    const auto src = ZydisToXbyakMemoryOperand(address, instruction, operands[1]);

    // Replace fs compare with gs compare.
    c.putSeg(gs);
    c.cmp(dst, src);
}

static void GenerateTcbExclusiveOr(void* address, const ZydisDecodedInstruction& instruction,
                                   const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const auto dst = ZydisToXbyakRegisterOperand(operands[0]);
    const auto src = ZydisToXbyakMemoryOperand(address, instruction, operands[1]);

    // Replace fs xor with gs xor.
    c.putSeg(gs);
    c.xor_(dst, src);
}

// PS5 libc reports a fatal error with 'mov dword fs:[0x28], <code>' and then 'int 0x45'.
static bool FilterTcbStore(const ZydisDecodedOperand* operands) {
    const auto& dst_op = operands[0];
    const auto& src_op = operands[1];

    // Patch only 'mov fs:[disp], (32 or 64-bit immediate or register)'
    if (!IsTcbOperand(dst_op) || (dst_op.size != 32 && dst_op.size != 64)) {
        return false;
    }
    return src_op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE ||
           (src_op.type == ZYDIS_OPERAND_TYPE_REGISTER && IsGeneralRegister(src_op.reg.value));
}

static void GenerateTcbStore(void* /* address */, const ZydisDecodedInstruction& /* instruction */,
                             const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    Xbyak::RegExp disp{};
    disp = disp + operands[0].mem.disp.value;

    // Replace fs store with gs store.
    c.putSeg(gs);
    if (operands[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
        // The immediate is 32 bits, sign-extended for a 64-bit store, as Zydis decodes it.
        const auto imm = static_cast<u64>(operands[1].imm.value.s);
        if (operands[0].size == 64) {
            c.mov(qword[disp], imm);
        } else {
            c.mov(dword[disp], imm);
        }
    } else {
        c.mov(ptr[disp], ZydisToXbyakRegisterOperand(operands[1]));
    }
}
#endif

using PatchFilter = bool (*)(const ZydisDecodedOperand*);
using InstructionGenerator = void (*)(void*, const ZydisDecodedInstruction&,
                                      const ZydisDecodedOperand*, Xbyak::CodeGenerator&);
struct PatchInfo {
    /// Filter for more granular patch conditions past just the instruction mnemonic.
    PatchFilter filter;

    /// Generator for the patch/trampoline.
    InstructionGenerator generator;

    /// Whether to use a trampoline for this patch.
    bool trampoline;
};

static const std::unordered_map<ZydisMnemonic, std::vector<PatchInfo>> Patches = {
#ifdef PATCH_FS_AHEAD_OF_TIME
    // FS segment patches
    // TODO: Windows (trampolines) and macOS.
    {ZYDIS_MNEMONIC_XOR, {{FilterTcbAccess, GenerateTcbExclusiveOr, false}}},
    {ZYDIS_MNEMONIC_MOV,
     {{FilterTcbAccess, GenerateTcbAccess, false}, {FilterTcbStore, GenerateTcbStore, false}}},
    {ZYDIS_MNEMONIC_CMP, {{FilterTcbAccess, GenerateTcbCompare, false}}},
#endif
};

struct PatchModule {
    /// Mutex controlling access to module code regions.
    std::mutex mutex{};

    /// Start of the module.
    u8* start;

    /// End of the module.
    u8* end;

    /// Tracker for patched code locations.
    std::set<u8*> patched;

    /// Code generator for patching the module.
    Xbyak::CodeGenerator patch_gen;

    PatchModule(u8* module_ptr, const u64 module_size)
        : start(module_ptr), end(module_ptr + module_size), patch_gen(module_size, module_ptr) {}
};
static std::mutex modules_mutex;
static std::map<u64, PatchModule> modules;

// The module that holds ptr.
static PatchModule* GetModule(const void* ptr) {
    auto upper_bound = modules.upper_bound(reinterpret_cast<u64>(ptr));
    if (upper_bound == modules.begin()) {
        return nullptr;
    }
    auto* module = &(std::prev(upper_bound)->second);
    return static_cast<const u8*>(ptr) < module->end ? module : nullptr;
}

/// Returns a boolean indicating whether the instruction was patched, and the offset to advance past
/// whatever is at the current code pointer.
static std::pair<bool, u64> TryPatch(u8* code, PatchModule* module) {
    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    const auto status = Common::Decoder::Instance()->decodeInstruction(instruction, operands, code,
                                                                       module->end - code);
    if (!ZYAN_SUCCESS(status)) {
        return std::make_pair(false, 1);
    }

    if (Patches.contains(instruction.mnemonic)) {
        const auto& patches = Patches.at(instruction.mnemonic);
        for (const auto& patch_info : patches) {
            if (patch_info.filter(operands)) {
                if (patch_info.trampoline) {
                    // TODO: trampolines, for Windows.
                    return std::make_pair(false, instruction.length);
                }
                auto& patch_gen = module->patch_gen;

                // Reset state and move to current code position.
                patch_gen.reset();
                patch_gen.setSize(code - patch_gen.getCode());
                std::array<u8, ZYDIS_MAX_INSTRUCTION_LENGTH> original;
                std::memcpy(original.data(), code, instruction.length);
                try {
                    patch_info.generator(code, instruction, operands, patch_gen);
                } catch (const Xbyak::Error& error) {
                    // Put back what the generator wrote before it failed.
                    std::memcpy(code, original.data(), instruction.length);
                    LOG_ERROR(Core, "Failed to patch '{}' at {}: {}",
                              ZydisMnemonicGetString(instruction.mnemonic), fmt::ptr(code),
                              error.what());
                    return std::make_pair(false, instruction.length);
                }

                const auto patch_size = patch_gen.getCurr() - code;
                if (patch_size > 0) {
                    ASSERT_MSG(instruction.length >= patch_size,
                               "Instruction {} with length {} is too short to replace at: {}",
                               ZydisMnemonicGetString(instruction.mnemonic), instruction.length,
                               fmt::ptr(code));

                    // Fill remaining space with nops.
                    patch_gen.nop(instruction.length - patch_size);

                    module->patched.insert(code);
                    LOG_DEBUG(Core, "Patched instruction '{}' at: {}",
                              ZydisMnemonicGetString(instruction.mnemonic), fmt::ptr(code));
                    return std::make_pair(true, instruction.length);
                }
            }
        }
    }

    return std::make_pair(false, instruction.length);
}

static u64 TryPatchAot(void* code_address, u64 code_size) {
    auto* code = static_cast<u8*>(code_address);
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return 0;
    }

    std::unique_lock lock{module->mutex};

    const auto* end = std::min(code + code_size, module->end);
    u64 patched = 0;
    while (code < end) {
        const auto [was_patched, length] = TryPatch(code, module);
        patched += was_patched ? 1 : 0;
        code += length;
    }
    return patched;
}

void RegisterPatchModule(void* module_ptr, u64 module_size) {
    // TODO: the signal handlers that patch at run time.
    std::scoped_lock lock{modules_mutex};
    const auto module_addr = reinterpret_cast<u64>(module_ptr);
    modules.erase(module_addr);
    modules.emplace(std::piecewise_construct, std::forward_as_tuple(module_addr),
                    std::forward_as_tuple(static_cast<u8*>(module_ptr), module_size));
}

void UnregisterPatchModule(void* module_ptr) {
    std::scoped_lock lock{modules_mutex};
    modules.erase(reinterpret_cast<u64>(module_ptr));
}

u64 PrePatchInstructions(u64 segment_addr, u64 segment_size) {
#ifdef PATCH_FS_AHEAD_OF_TIME
    // Linux and others have an FS segment pointing to valid memory, so continue to do full
    // ahead-of-time patching for now until a better solution is worked out.
    if (!Patches.empty()) {
        return TryPatchAot(reinterpret_cast<void*>(segment_addr), segment_size);
    }
#endif
    return 0;
}

} // namespace Core
