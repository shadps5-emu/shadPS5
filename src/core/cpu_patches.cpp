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
//   2026-12-05  shadPS4's Windows patches: trampolines that read the TCB from its TLS slot,
//               patched when the instruction faults. The store to fs:[0x28] has a Windows
//               generator too. cmp and xor keep the flags they set.
//   2026-12-05  macOS patches like Windows, reading the TCB from its pthread key through gs
//               instead of shadPS4's LDT.
//   2026-12-13  A patch made when the instruction faults makes the instruction's pages writable
//               while it writes them: the new linker leaves a module's code read-only.
//   2026-12-26  The guest's rdtsc and rdtscp, ahead of time on every platform. They never fault, so
//               they're looked for: one is a pair of halves that the code shifts together. Where
//               the code after it can't be moved for a jump, it traps instead.
//   2026-12-26  Windows and macOS patch the fs accesses ahead of time too, where they find them.
//   One
//               that faults takes more stack than a fiber may have: Windows puts the exception on
//               the stack, and the handler runs there. The others are still patched then.
//   2026-12-28  SSE4a, which only AMD's CPUs have. extrq and insertq with constants are patched
//               ahead of time, and the others are executed when they fault. shadPS4 patches the
//               former with SSE; here they keep the flags and the registers' upper halves. movntss
//               and movntsd become plain stores.
//   2026-12-28  ProtectRedZones.
//   2026-12-29  WriteCode and WriteReadOnly, for the memory patches.

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <Zydis/Zydis.h>
#include <fmt/format.h>
#include <xbyak/xbyak.h>
#include <xbyak/xbyak_util.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#include "common/assert.h"
#include "common/decoder.h"
#include "common/logging/log.h"
#include "common/signal_context.h"
#include "common/types.h"
#include "core/cpu_patches.h"
#include "core/debug_state.h"
#include "core/signals.h"
#include "core/tls.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace Xbyak::util;

// Platforms whose fs register points at the host's TLS: the guest's fs accesses go to gs instead,
// patched when a module is loaded.
#if !defined(_WIN32) && !defined(__APPLE__)
#define PATCH_FS_AHEAD_OF_TIME 1
#endif
// The guest's fs accesses are patched.
#define PATCH_FS 1
// Platforms whose fs register can't be used: the guest's fs accesses fault, and are patched then
// with a jump to a trampoline that reads the TCB from the host's TLS.
#if defined(_WIN32) || defined(__APPLE__)
#define PATCH_FS_WITH_TRAMPOLINES 1
#endif

namespace Core {

#ifdef PATCH_FS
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

[[maybe_unused]] static Xbyak::Address ZydisToXbyakMemoryOperand(
    void* address, const ZydisDecodedInstruction& instruction, const ZydisDecodedOperand& operand) {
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

#if defined(_WIN32)
static void RetrieveTcbPointer(Xbyak::Reg dst, Xbyak::CodeGenerator& c, ZyanI64 offset) {
    // The following logic is based on the Kernel32.dll asm of TlsGetValue
    static constexpr u32 TlsSlotsOffset = 0x1480;
    static constexpr u32 TlsExpansionSlotsOffset = 0x1780;
    static constexpr u32 TlsMinimumAvailable = 64;

    const auto slot = GetTcbKey();

    // Load the pointer to the table of TLS slots.
    c.putSeg(gs);
    if (slot < TlsMinimumAvailable) {
        // Load the pointer to TLS slots.
        c.mov(dst, ptr[reinterpret_cast<void*>(TlsSlotsOffset + slot * sizeof(LPVOID))]);
    } else {
        const u32 tls_index = slot - TlsMinimumAvailable;

        // Load the pointer to the table of TLS expansion slots.
        c.mov(dst, ptr[reinterpret_cast<void*>(TlsExpansionSlotsOffset)]);
        // Load the pointer to our buffer.
        c.mov(dst, qword[dst + tls_index * sizeof(LPVOID)]);
    }
    if (offset > 0) {
        // TCB starts with a pointer to self. Dereference this to get the correct data.
        c.mov(dst, qword[dst + offset]);
    }
}
#elif defined(__APPLE__)
static void RetrieveTcbPointer(Xbyak::Reg dst, Xbyak::CodeGenerator& c, ZyanI64 offset) {
    // gs points at the thread's pthread key values: a key's value is at gs:[key * 8], as Apple's
    // _os_tsd_get_direct reads it.
    const u64 slot_offset = u64{GetTcbKey()} * sizeof(void*);
    ASSERT_MSG(slot_offset <= static_cast<u64>(std::numeric_limits<s32>::max()),
               "The TCB's pthread key {} is out of reach", GetTcbKey());

    // Load the TCB's address from its key.
    c.putSeg(gs);
    c.mov(dst, ptr[reinterpret_cast<void*>(slot_offset)]);
    if (offset > 0) {
        // TCB starts with a pointer to self. Dereference this to get the correct data.
        c.mov(dst, qword[dst + offset]);
    }
}
#endif

static void GenerateTcbAccess([[maybe_unused]] void* address,
                              [[maybe_unused]] const ZydisDecodedInstruction& instruction,
                              const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const auto dst = ZydisToXbyakRegisterOperand(operands[0]);

#ifdef PATCH_FS_WITH_TRAMPOLINES
    RetrieveTcbPointer(dst, c, operands[1].mem.disp.value);
#else
    const auto src = ZydisToXbyakMemoryOperand(address, instruction, operands[1]);

    // Replace fs read with gs read.
    c.putSeg(gs);
    c.mov(dst, src);
#endif
}

static void GenerateTcbCompare([[maybe_unused]] void* address,
                               [[maybe_unused]] const ZydisDecodedInstruction& instruction,
                               const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const auto dst = ZydisToXbyakRegisterOperand(operands[0]);

#ifdef PATCH_FS_WITH_TRAMPOLINES
    // Prepare a scratch register. Use rax where possible, rbx if rax is in use.
    const Xbyak::Reg64 scratch = operands[0].reg.value == ZYDIS_REGISTER_RAX ? rbx : rax;

    // Set rsp to before red zone and save scratch register. lea, push, pop and mov leave the
    // flags alone, and the flags are what the instruction sets: shadPS4's pushfq and popfq
    // around it threw them away.
    c.lea(rsp, ptr[rsp - 128]);
    c.push(scratch);

    // Retrieve value from TCB and store it in the scratch register
    RetrieveTcbPointer(scratch, c, operands[1].mem.disp.value);

    // Perform compare op
    c.cmp(dst, scratch);

    // Restore registers
    c.pop(scratch);
    c.lea(rsp, ptr[rsp + 128]);
#else
    const auto src = ZydisToXbyakMemoryOperand(address, instruction, operands[1]);

    // Replace fs compare with gs compare.
    c.putSeg(gs);
    c.cmp(dst, src);
#endif
}

static void GenerateTcbExclusiveOr([[maybe_unused]] void* address,
                                   [[maybe_unused]] const ZydisDecodedInstruction& instruction,
                                   const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const auto dst = ZydisToXbyakRegisterOperand(operands[0]);

#ifdef PATCH_FS_WITH_TRAMPOLINES
    // Prepare a scratch register. Use rax where possible, rbx if rax is in use.
    const Xbyak::Reg64 scratch = operands[0].reg.value == ZYDIS_REGISTER_RAX ? rbx : rax;

    // Set rsp to before red zone and save scratch register. lea, push, pop and mov leave the
    // flags alone, and the flags are what the instruction sets: shadPS4's pushfq and popfq
    // around it threw them away.
    c.lea(rsp, ptr[rsp - 128]);
    c.push(scratch);

    // Retrieve value from TCB and store it in the scratch register
    RetrieveTcbPointer(scratch, c, operands[1].mem.disp.value);

    // Perform xor
    c.xor_(dst, scratch);

    // Restore registers
    c.pop(scratch);
    c.lea(rsp, ptr[rsp + 128]);
#else
    const auto src = ZydisToXbyakMemoryOperand(address, instruction, operands[1]);

    // Replace fs xor with gs xor.
    c.putSeg(gs);
    c.xor_(dst, src);
#endif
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
#ifdef PATCH_FS_WITH_TRAMPOLINES
    // Prepare a scratch register: rax, or rbx if rax is stored.
    const bool stores_rax = operands[1].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                            (operands[1].reg.value == ZYDIS_REGISTER_RAX ||
                             operands[1].reg.value == ZYDIS_REGISTER_EAX);
    const Xbyak::Reg64 scratch = stores_rax ? rbx : rax;

    // Set rsp to before red zone and save scratch register. mov doesn't change the flags.
    c.lea(rsp, ptr[rsp - 128]);
    c.push(scratch);

    // The TCB's address in the scratch register, and the store through it.
    RetrieveTcbPointer(scratch, c, 0);
    const auto disp = scratch + operands[0].mem.disp.value;
#else
    Xbyak::RegExp disp{};
    disp = disp + operands[0].mem.disp.value;

    // Replace fs store with gs store.
    c.putSeg(gs);
#endif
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

#ifdef PATCH_FS_WITH_TRAMPOLINES
    // Restore registers
    c.pop(scratch);
    c.lea(rsp, ptr[rsp + 128]);
#endif
}
#endif

using PatchFilter = bool (*)(const ZydisDecodedOperand*);
using InstructionGenerator = void (*)(void*, const ZydisDecodedInstruction&,
                                      const ZydisDecodedOperand*, Xbyak::CodeGenerator&);
static bool HostHasSse4a() {
    static const bool has = Cpu{}.has(Cpu::tSSE4a);
    return has;
}

// The bits that extrq takes from a register and insertq puts in one, from the low 6 bits of the
// length and of the index. A length of 0 is 64.
static u64 BitFieldMask(u64 length, u64 index) {
    length &= 0x3F;
    const u64 bits = length == 0 ? ~u64{0} : (u64{1} << length) - 1;
    return bits << (index & 0x3F);
}

static u64 ExtractBits(u64 value, u64 length, u64 index) {
    return (value & BitFieldMask(length, index)) >> (index & 0x3F);
}

static u64 InsertBits(u64 value, u64 bits, u64 length, u64 index) {
    const u64 mask = BitFieldMask(length, index);
    return (value & ~mask) | ((bits << (index & 0x3F)) & mask);
}

static Xbyak::Xmm ToXmm(const ZydisDecodedOperand& operand) {
    return Xbyak::Xmm(operand.reg.value - ZYDIS_REGISTER_XMM0);
}

static bool FilterExtrq(const ZydisDecodedOperand* operands) {
    return !HostHasSse4a() && operands[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
}

static bool FilterInsertq(const ZydisDecodedOperand* operands) {
    return !HostHasSse4a() && operands[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
}

static bool FilterMovnts(const ZydisDecodedOperand* /* operands */) {
    return !HostHasSse4a();
}

// The guest uses the 128 bytes below its stack pointer.
constexpr s32 RedZoneSize = 128;

// These leave the flags alone, as the instructions do: pext, pdep, mov and lea don't set them. Like
// AMD's CPUs, they clear the upper 64 bits of the register.
static void GenerateExtrq(void* /* address */, const ZydisDecodedInstruction& /* instruction */,
                          const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const Xbyak::Xmm dst = ToXmm(operands[0]);
    c.lea(rsp, ptr[rsp - RedZoneSize]);
    c.push(rax);
    c.push(rcx);
    c.mov(rax, BitFieldMask(operands[1].imm.value.u, operands[2].imm.value.u));
    c.movq(rcx, dst);
    c.pext(rcx, rcx, rax);
    c.movq(dst, rcx);
    c.pop(rcx);
    c.pop(rax);
    c.lea(rsp, ptr[rsp + RedZoneSize]);
}

static void GenerateInsertq(void* /* address */, const ZydisDecodedInstruction& /* instruction */,
                            const ZydisDecodedOperand* operands, Xbyak::CodeGenerator& c) {
    const Xbyak::Xmm dst = ToXmm(operands[0]);
    const Xbyak::Xmm src = ToXmm(operands[1]);
    const u64 mask = BitFieldMask(operands[2].imm.value.u, operands[3].imm.value.u);
    c.lea(rsp, ptr[rsp - RedZoneSize]);
    c.push(rax);
    c.push(rcx);
    c.push(rdx);
    // The bits that stay: gathered, and put back where they were.
    c.mov(rax, ~mask);
    c.movq(rcx, dst);
    c.pext(rcx, rcx, rax);
    c.pdep(rcx, rcx, rax);
    // The new ones.
    c.mov(rax, mask);
    c.movq(rdx, src);
    c.pdep(rdx, rdx, rax);
    c.lea(rcx, ptr[rcx + rdx]);
    c.movq(dst, rcx);
    c.pop(rdx);
    c.pop(rcx);
    c.pop(rax);
    c.lea(rsp, ptr[rsp + RedZoneSize]);
}

// movntss and movntsd only tell the CPU not to cache what they store. movss and movsd have the same
// encoding but for the opcode's last byte.
static void GenerateMovnts(void* address, const ZydisDecodedInstruction& instruction,
                           const ZydisDecodedOperand* /* operands */, Xbyak::CodeGenerator& c) {
    std::array<u8, ZYDIS_MAX_INSTRUCTION_LENGTH> bytes;
    std::memcpy(bytes.data(), address, instruction.length);
    // No prefix is 0x0F.
    *(std::ranges::find(bytes, 0x0F) + 1) = 0x11;
    c.db(bytes.data(), instruction.length);
}

struct PatchInfo {
    /// Filter for more granular patch conditions past just the instruction mnemonic.
    PatchFilter filter;

    /// Generator for the patch/trampoline.
    InstructionGenerator generator;

    /// Whether to use a trampoline for this patch.
    bool trampoline;
};

constexpr size_t NearJumpSize = 5;

#ifdef PATCH_FS
#ifdef PATCH_FS_WITH_TRAMPOLINES
static const bool need_tcb_trampoline = true;
#else
static const bool need_tcb_trampoline = false;
#endif
#endif

static const std::unordered_map<ZydisMnemonic, std::vector<PatchInfo>> Patches = {
#ifdef PATCH_FS
    // FS segment patches
    // For most of these, Windows and macOS need a trampoline while other platforms do not.
    {ZYDIS_MNEMONIC_XOR, {{FilterTcbAccess, GenerateTcbExclusiveOr, need_tcb_trampoline}}},
    {ZYDIS_MNEMONIC_MOV,
     {{FilterTcbAccess, GenerateTcbAccess, need_tcb_trampoline},
      {FilterTcbStore, GenerateTcbStore, need_tcb_trampoline}}},
    {ZYDIS_MNEMONIC_CMP, {{FilterTcbAccess, GenerateTcbCompare, need_tcb_trampoline}}},
#endif
    // SSE4a
    {ZYDIS_MNEMONIC_EXTRQ, {{FilterExtrq, GenerateExtrq, true}}},
    {ZYDIS_MNEMONIC_INSERTQ, {{FilterInsertq, GenerateInsertq, true}}},
    {ZYDIS_MNEMONIC_MOVNTSS, {{FilterMovnts, GenerateMovnts, false}}},
    {ZYDIS_MNEMONIC_MOVNTSD, {{FilterMovnts, GenerateMovnts, false}}},
};

static std::once_flag init_flag;

struct PatchModule {
    /// Mutex controlling access to module code regions.
    std::mutex mutex{};

    /// Start of the module.
    u8* start;

    /// End of the module.
    u8* end;

    /// Tracker for patched code locations, and how much code each replaced.
    std::map<u8*, u32> patched;

    /// The reads of the TSC that trap, and whether each is an rdtscp.
    std::map<u8*, bool> trapped_tsc_reads;
    /// What the host's TSC is scaled by for them, as 32.32 fixed point.
    u64 tsc_multiplier{};

    /// Code generator for patching the module.
    Xbyak::CodeGenerator patch_gen;

    /// Code generator for writing trampoline patches.
    Xbyak::CodeGenerator trampoline_gen;

    /// Prevents repeated generation attempts after the fixed trampoline area is exhausted.
    bool trampoline_exhausted{};

    u64 trampoline_size;

    PatchModule(u8* module_ptr, const u64 module_size, u8* trampoline_ptr,
                const u64 trampoline_size_)
        : start(module_ptr), end(module_ptr + module_size), patch_gen(module_size, module_ptr),
          trampoline_gen(trampoline_size_, trampoline_ptr), trampoline_size(trampoline_size_) {}
};
static std::mutex modules_mutex;
static std::map<u64, PatchModule> modules;

static bool HandleTrampolineError(PatchModule* module, const Xbyak::Error& error) {
    if (static_cast<int>(error) != Xbyak::ERR_CODE_IS_TOO_BIG) {
        return false;
    }
    if (!module->trampoline_exhausted) {
        LOG_WARNING(Core, "Patch trampoline space exhausted for module at {}",
                    fmt::ptr(module->start));
        module->trampoline_exhausted = true;
    }
    return true;
}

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
static std::pair<bool, u64> TryPatch(u8* code, PatchModule* module, bool allow_trampoline = true) {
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
            bool needs_trampoline = patch_info.trampoline;
            if (patch_info.filter(operands)) {
                auto& patch_gen = module->patch_gen;

                if (needs_trampoline && instruction.length < NearJumpSize) {
                    // Trampoline is needed but instruction is too short to patch.
                    // Return false and length to signal to AOT compilation that this instruction
                    // should be skipped and handled at runtime.
                    return std::make_pair(false, instruction.length);
                }

                if (needs_trampoline && (!allow_trampoline || module->trampoline_exhausted)) {
                    return std::make_pair(false, instruction.length);
                }

                // Reset state and move to current code position.
                patch_gen.reset();
                patch_gen.setSize(code - patch_gen.getCode());
                std::array<u8, ZYDIS_MAX_INSTRUCTION_LENGTH> original;
                std::memcpy(original.data(), code, instruction.length);

                if (needs_trampoline) {
                    auto& trampoline_gen = module->trampoline_gen;
                    const size_t trampoline_offset = trampoline_gen.getSize();
                    const auto trampoline_ptr = trampoline_gen.getCurr();
                    try {
                        patch_info.generator(code, instruction, operands, trampoline_gen);

                        // Return to the following instruction at the end of the trampoline.
                        trampoline_gen.jmp(code + instruction.length);
                    } catch (const Xbyak::Error& error) {
                        trampoline_gen.setSize(trampoline_offset);
                        if (!HandleTrampolineError(module, error)) {
                            LOG_ERROR(Core, "Failed to patch '{}' at {}: {}",
                                      ZydisMnemonicGetString(instruction.mnemonic), fmt::ptr(code),
                                      error.what());
                        }
                        return std::make_pair(false, instruction.length);
                    }

                    // Replace instruction with near jump to the trampoline.
                    patch_gen.jmp(trampoline_ptr, Xbyak::CodeGenerator::LabelType::T_NEAR);
                } else {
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
                }

                const auto patch_size = patch_gen.getCurr() - code;
                if (patch_size > 0) {
                    ASSERT_MSG(instruction.length >= patch_size,
                               "Instruction {} with length {} is too short to replace at: {}",
                               ZydisMnemonicGetString(instruction.mnemonic), instruction.length,
                               fmt::ptr(code));

                    // Fill remaining space with nops.
                    patch_gen.nop(instruction.length - patch_size);

                    module->patched.emplace(code, instruction.length);
                    LOG_DEBUG(Core, "Patched instruction '{}' at: {}",
                              ZydisMnemonicGetString(instruction.mnemonic), fmt::ptr(code));
                    return std::make_pair(true, instruction.length);
                }
            }
        }
    }

    return std::make_pair(false, instruction.length);
}

#ifdef PATCH_FS_AHEAD_OF_TIME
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
        const auto [was_patched, length] = TryPatch(code, module, false);
        patched += was_patched ? 1 : 0;
        code += length;
    }
    return patched;
}
#endif

// Makes the host pages of [code, code + size) writable, as well as what they are, for as long as it
// lives. A module's code is read-only and executable once it's loaded, and the rest of what it
// can't write only read-only. The caller says so if it can't: logging has to wait if the game is
// paused.
class CodeWriteScope {
public:
    CodeWriteScope(u8* code, u64 size, bool executable = true) {
#ifdef _WIN32
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        const u64 page_size = info.dwPageSize;
#else
        const u64 page_size = static_cast<u64>(getpagesize());
#endif
        const auto first = reinterpret_cast<uintptr_t>(code) & ~(page_size - 1);
        const auto last =
            (reinterpret_cast<uintptr_t>(code) + size + page_size - 1) & ~(page_size - 1);
        start = reinterpret_cast<void*>(first);
        length = last - first;
#ifdef _WIN32
        writable =
            VirtualProtect(start, length, executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE,
                           &old_protection) != 0;
#else
        protection = PROT_READ | (executable ? PROT_EXEC : 0);
        writable = mprotect(start, length, protection | PROT_WRITE) == 0;
#endif
    }

    ~CodeWriteScope() {
        if (!writable) {
            return;
        }
#ifdef _WIN32
        DWORD previous{};
        VirtualProtect(start, length, old_protection, &previous);
#else
        mprotect(start, length, protection);
#endif
    }

    CodeWriteScope(const CodeWriteScope&) = delete;
    CodeWriteScope& operator=(const CodeWriteScope&) = delete;

    bool writable{};

private:
    void* start{};
    u64 length{};
#ifdef _WIN32
    DWORD old_protection{};
#else
    int protection{};
#endif
};

static bool TryPatchJit(void* code_address) {
    auto* code = static_cast<u8*>(code_address);
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return false;
    }

    std::unique_lock lock{module->mutex};

    // Return early if already patched, in case multiple threads signaled at the same time.
    if (module->patched.contains(code)) {
        return true;
    }

    const CodeWriteScope write_scope{code, ZYDIS_MAX_INSTRUCTION_LENGTH};
    if (!write_scope.writable) {
        LOG_ERROR(Core, "Can't make the code at {} writable to patch it", fmt::ptr(code));
        return false;
    }
    return TryPatch(code, module).first;
}

static bool PatchesAccessViolationHandler(void* context, void* /* fault_address */) {
    return TryPatchJit(Common::GetRip(context));
}

// Carries out a read of the TSC that was replaced with an illegal instruction.
static bool TryReadTsc(void* context) {
    auto* const code = static_cast<u8*>(Common::GetRip(context));
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return false;
    }
    std::unique_lock lock{module->mutex};
    const auto read = module->trapped_tsc_reads.find(code);
    if (read == module->trapped_tsc_reads.end()) {
        return false;
    }
    unsigned int cpu = 0;
    const u64 host = read->second ? __rdtscp(&cpu) : __rdtsc();
#ifdef _MSC_VER
    u64 high;
    const u64 low = _umul128(host, module->tsc_multiplier, &high);
    const u64 tsc = (high << 32) | (low >> 32);
#else
    const u64 tsc =
        static_cast<u64>((static_cast<unsigned __int128>(host) * module->tsc_multiplier) >> 32);
#endif
    const u32 cpu_id = cpu;
    Common::SetTsc(context, tsc, read->second ? &cpu_id : nullptr);
    Common::IncrementRip(context, read->second ? 3 : 2);
    return true;
}

// Carries out an extrq or insertq that isn't patched: those whose length and index are in a
// register are too short for a jump, and the others may find no room for a trampoline.
static bool TryExecuteSse4a(void* context) {
    if (HostHasSse4a()) {
        return false;
    }
    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(Common::Decoder::Instance()->decodeInstruction(instruction, operands,
                                                                     Common::GetRip(context)))) {
        return false;
    }
    const bool is_extrq = instruction.mnemonic == ZYDIS_MNEMONIC_EXTRQ;
    if (!is_extrq && instruction.mnemonic != ZYDIS_MNEMONIC_INSERTQ) {
        return false;
    }
    using Xmm = std::array<u64, 2>;
    const auto xmm = [context](const ZydisDecodedOperand& operand) {
        return Common::GetXmmPointer(context, operand.reg.value - ZYDIS_REGISTER_XMM0);
    };
    Xmm dst;
    std::memcpy(&dst, xmm(operands[0]), sizeof(dst));
    // The length and the index, if they're constants: insertq's are after its source.
    const auto* const field = is_extrq ? &operands[1] : &operands[2];
    const bool is_constant = instruction.operand_count_visible > (is_extrq ? 1 : 2) &&
                             field->type == ZYDIS_OPERAND_TYPE_IMMEDIATE;
    Xmm src{};
    if (!is_extrq || !is_constant) {
        std::memcpy(&src, xmm(operands[1]), sizeof(src));
    }
    u64 length;
    u64 index;
    if (is_constant) {
        length = field[0].imm.value.u;
        index = field[1].imm.value.u;
    } else {
        // In extrq's source, and in the upper half of insertq's.
        length = src[is_extrq ? 0 : 1];
        index = length >> 8;
    }
    dst[0] =
        is_extrq ? ExtractBits(dst[0], length, index) : InsertBits(dst[0], src[0], length, index);
    dst[1] = 0;
    std::memcpy(xmm(operands[0]), &dst, sizeof(dst));
    Common::IncrementRip(context, instruction.length);
    return true;
}

static bool PatchesIllegalInstructionHandler(void* context) {
    return TryReadTsc(context) || TryPatchJit(Common::GetRip(context)) || TryExecuteSse4a(context);
}

static void PatchesInit() {
    if (!Patches.empty()) {
        auto* signals = Signals::Instance();
        // Should be called last.
        constexpr auto priority = std::numeric_limits<u32>::max();
        signals->RegisterAccessViolationHandler(PatchesAccessViolationHandler, priority);
        signals->RegisterIllegalInstructionHandler(PatchesIllegalInstructionHandler, priority);
    }
}

void RegisterPatchModule(void* module_ptr, u64 module_size, void* trampoline_area_ptr,
                         u64 trampoline_area_size) {
    std::call_once(init_flag, PatchesInit);

    std::scoped_lock lock{modules_mutex};
    const auto module_addr = reinterpret_cast<u64>(module_ptr);
    modules.erase(module_addr);
    modules.emplace(std::piecewise_construct, std::forward_as_tuple(module_addr),
                    std::forward_as_tuple(static_cast<u8*>(module_ptr), module_size,
                                          static_cast<u8*>(trampoline_area_ptr),
                                          trampoline_area_size));
}

void UnregisterPatchModule(void* module_ptr) {
    std::scoped_lock lock{modules_mutex};
    modules.erase(reinterpret_cast<u64>(module_ptr));
}

namespace {

// What a read of the TSC and the instructions after it are, to move them to a trampoline.
struct TscRead {
    bool is_rdtscp{};
    // The halves are put together: it's a read, not the same bytes inside something else.
    bool is_read{};
    // The bytes to move, at least a near jump's, or 0 if they can't be.
    u64 length{};
    // Where in them the 32 bit offsets from the instruction pointer are, to be moved along.
    std::vector<u64> relative_offsets;
};

TscRead DecodeTscRead(u8* code, const u8* end) {
    // A compiler puts the halves together soon after.
    constexpr u32 MaxInstructions = 16;
    TscRead read{};
    bool movable = true;
    u8* next = code;
    for (u32 i = 0; i < MaxInstructions && next < end; ++i) {
        ZydisDecodedInstruction instruction;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(Common::Decoder::Instance()->decodeInstruction(instruction, operands,
                                                                         next, end - next))) {
            break;
        }
        const auto category = instruction.meta.category;
        if (category == ZYDIS_CATEGORY_COND_BR || category == ZYDIS_CATEGORY_UNCOND_BR ||
            category == ZYDIS_CATEGORY_CALL || category == ZYDIS_CATEGORY_RET) {
            break;
        }
        if (i == 0) {
            read.is_rdtscp = instruction.mnemonic == ZYDIS_MNEMONIC_RDTSCP;
        } else if (read.length < NearJumpSize) {
            if ((instruction.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0) {
                movable = movable && instruction.raw.disp.size == 32;
                read.relative_offsets.push_back(next - code + instruction.raw.disp.offset);
            }
            // One that may fault to be patched stays.
            movable = movable && (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_FS) == 0;
        }
        if (read.length < NearJumpSize) {
            read.length += instruction.length;
        }
        if (i != 0) {
            const bool writes_rdx = std::ranges::any_of(
                operands, operands + instruction.operand_count, [](const auto& operand) {
                    return operand.type == ZYDIS_OPERAND_TYPE_REGISTER &&
                           (operand.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0 &&
                           ZydisRegisterGetLargestEnclosing(
                               ZYDIS_MACHINE_MODE_LONG_64, operand.reg.value) == ZYDIS_REGISTER_RDX;
                });
            // shl rdx, 32, of the high half
            read.is_read = instruction.mnemonic == ZYDIS_MNEMONIC_SHL &&
                           operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                           operands[0].reg.value == ZYDIS_REGISTER_RDX &&
                           operands[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                           operands[1].imm.value.u == 32;
            if (writes_rdx) {
                break;
            }
        }
        next += instruction.length;
    }
    if (!movable || read.length < NearJumpSize) {
        read.length = 0;
    }
    return read;
}

// The read, with the scaled counter's halves in edx and eax. Like the instruction, it leaves the
// flags and the other registers alone. BMI2 is in every CPU that has the PS5's instructions.
void GenerateTscRead(bool is_rdtscp, u64 multiplier, Xbyak::CodeGenerator& c) {
    if (is_rdtscp) {
        c.rdtscp();
    } else {
        c.rdtsc();
    }
    // The 64 bits in rax.
    c.rorx(rdx, rdx, 32);
    c.lea(rax, ptr[rax + rdx]);
    // The middle 64 bits of the product.
    c.mov(rdx, multiplier);
    c.mulx(rdx, rax, rax);
    c.rorx(rax, rax, 32);
    c.mov(eax, eax);
    c.mov(edx, edx);
}

// The instructions after the read, up to the bytes to move, and back. False if something that they
// use is too far from the trampoline.
bool GenerateMovedCode(const u8* code, const TscRead& read, Xbyak::CodeGenerator& c) {
    const u64 read_length = read.is_rdtscp ? 3 : 2;
    std::vector<u8> moved(code + read_length, code + read.length);
    const s64 distance = (code + read_length) - c.getCurr();
    for (const u64 offset : read.relative_offsets) {
        s32 displacement;
        std::memcpy(&displacement, moved.data() + offset - read_length, sizeof(displacement));
        const s64 from_here = displacement + distance;
        displacement = static_cast<s32>(from_here);
        if (displacement != from_here) {
            return false;
        }
        std::memcpy(moved.data() + offset - read_length, &displacement, sizeof(displacement));
    }
    c.db(moved.data(), moved.size());
    c.jmp(code + read.length);
    return true;
}

} // namespace

u64 PatchTscReads(u64 segment_addr, u64 segment_size, u64 multiplier) {
    auto* code = reinterpret_cast<u8*>(segment_addr);
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return 0;
    }
    std::unique_lock lock{module->mutex};
    module->tsc_multiplier = multiplier;

    u8* const end = std::min(code + segment_size, module->end);
    u64 patched = 0;
    // Slower, but it needs no more bytes than the instruction has. One read at the host's rate
    // among the others would make time jump.
    const auto trap = [&](const TscRead& read) {
        module->trapped_tsc_reads.emplace(code, read.is_rdtscp);
        module->patched.emplace(code, read.is_rdtscp ? 3 : 2);
        code[0] = 0x0F; // ud2
        code[1] = 0x0B;
        LOG_DEBUG(Core, "The read of the TSC at {} traps", fmt::ptr(code));
        code += read.is_rdtscp ? 3 : 2;
        ++patched;
    };
    while (code < end) {
        code = static_cast<u8*>(std::memchr(code, 0x0F, end - code));
        if (code == nullptr) {
            break;
        }
        const bool is_rdtsc = end - code >= 2 && code[1] == 0x31;
        const bool is_rdtscp = end - code >= 3 && code[1] == 0x01 && code[2] == 0xF9;
        if (!is_rdtsc && !is_rdtscp) {
            ++code;
            continue;
        }
        const TscRead read = DecodeTscRead(code, end);
        if (!read.is_read) {
            ++code;
            continue;
        }
        if (read.length == 0) {
            trap(read);
            continue;
        }
        auto& trampoline_gen = module->trampoline_gen;
        const size_t trampoline_offset = trampoline_gen.getSize();
        const u8* const trampoline = trampoline_gen.getCurr();
        try {
            GenerateTscRead(read.is_rdtscp, multiplier, trampoline_gen);
            if (!GenerateMovedCode(code, read, trampoline_gen)) {
                trampoline_gen.setSize(trampoline_offset);
                trap(read);
                continue;
            }
        } catch (const Xbyak::Error& error) {
            trampoline_gen.setSize(trampoline_offset);
            if (!HandleTrampolineError(module, error)) {
                LOG_ERROR(Core, "Failed to patch the read of the TSC at {}: {}", fmt::ptr(code),
                          error.what());
            }
            trap(read);
            continue;
        }
        auto& patch_gen = module->patch_gen;
        patch_gen.reset();
        patch_gen.setSize(code - patch_gen.getCode());
        patch_gen.jmp(trampoline, Xbyak::CodeGenerator::LabelType::T_NEAR);
        patch_gen.nop(read.length - NearJumpSize);
        module->patched.emplace(code, static_cast<u32>(read.length));
        LOG_DEBUG(Core, "Patched the read of the TSC at {}", fmt::ptr(code));
        code += read.length;
        ++patched;
    }
    return patched;
}

std::vector<u64> FindTcbAccesses(std::span<const u8> code) {
    // The fs prefix, maybe a REX one, the opcode, a ModRM byte and a SIB one for no registers, and
    // the displacement.
    constexpr u8 FS_PREFIX = 0x64;
    constexpr u8 OPERAND_SIZE_PREFIX = 0x66;
    std::vector<u64> found;
    const u8* const begin = code.data();
    const u8* const end = begin + code.size();
    for (const u8* at = begin; at < end; ++at) {
        at = static_cast<const u8*>(std::memchr(at, FS_PREFIX, end - at));
        if (at == nullptr) {
            break;
        }
        const u8* next = at + 1;
        if (next < end && (*next & 0xF0) == 0x40) {
            ++next;
        }
        if (end - next < 7) {
            continue;
        }
        const u8 opcode = next[0];
        const bool is_known = opcode == 0x8B || opcode == 0x33 || opcode == 0x3B || opcode == 0xC7;
        u32 displacement = 0;
        std::memcpy(&displacement, next + 3, sizeof(displacement));
        // A jump can't take a prefix that's before the instruction.
        if (is_known && (next[1] & 0xC7) == 0x04 && next[2] == 0x25 &&
            displacement < sizeof(Core::Tcb) && (at == begin || at[-1] != OPERAND_SIZE_PREFIX)) {
            found.push_back(at - begin);
        }
    }
    return found;
}

std::vector<u64> FindBitFieldInstructions(std::span<const u8> code) {
    // The prefix, maybe a REX one, the opcode, a ModRM byte with two registers, the length and the
    // index.
    std::vector<u64> found;
    for (u64 at = 0; at < code.size(); ++at) {
        const u8* const opcode =
            static_cast<const u8*>(std::memchr(code.data() + at, 0x78, code.size() - at));
        if (opcode == nullptr) {
            break;
        }
        at = opcode - code.data();
        if (at < 2 || code.size() - at < 4 || code[at - 1] != 0x0F) {
            continue;
        }
        const u64 start = (code[at - 2] & 0xF0) == 0x40 && at >= 3 ? at - 3 : at - 2;
        const bool is_extrq = code[start] == 0x66 && (code[at + 1] & 0xF8) == 0xC0;
        const bool is_insertq = code[start] == 0xF2 && code[at + 1] >= 0xC0;
        const u32 length = code[at + 2] == 0 ? 64 : code[at + 2];
        // More than the register's bits is undefined.
        if ((is_extrq || is_insertq) && length + code[at + 3] <= 64) {
            found.push_back(start);
            at += 3;
        }
    }
    return found;
}

// Patches the instructions at offsets of a segment, until the trampolines take this much space.
[[maybe_unused]] static u64 PatchFound(PatchModule* module, u8* code,
                                       const std::vector<u64>& offsets, size_t space) {
    u64 patched = 0;
    for (const u64 offset : offsets) {
        if (module->trampoline_gen.getSize() >= space) {
            break;
        }
        patched += TryPatch(code + offset, module).first ? 1 : 0;
    }
    return patched;
}

static u64 PrePatchTcbAccesses([[maybe_unused]] u64 segment_addr,
                               [[maybe_unused]] u64 segment_size) {
#ifdef PATCH_FS_AHEAD_OF_TIME
    // Linux and others have an FS segment pointing to valid memory, so continue to do full
    // ahead-of-time patching for now until a better solution is worked out.
    if (!Patches.empty()) {
        return TryPatchAot(reinterpret_cast<void*>(segment_addr), segment_size);
    }
#elif defined(PATCH_FS_WITH_TRAMPOLINES)
    auto* code = reinterpret_cast<u8*>(segment_addr);
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return 0;
    }
    std::unique_lock lock{module->mutex};
    const u64 size = std::min<u64>(segment_size, module->end - code);
    // Half of the trampolines' space is left for what is patched later.
    const size_t space = module->trampoline_size / 2;
    return PatchFound(module, code, FindTcbAccesses({code, size}), space);
#endif
    return 0;
}

static u64 PrePatchSse4a(u64 segment_addr, u64 segment_size) {
    if (HostHasSse4a()) {
        return 0;
    }
    auto* code = reinterpret_cast<u8*>(segment_addr);
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return 0;
    }
    std::unique_lock lock{module->mutex};
    const u64 size = std::min<u64>(segment_size, module->end - code);
    // The fs accesses that are patched later need the rest.
    const size_t space = module->trampoline_size / 4 * 3;
    return PatchFound(module, code, FindBitFieldInstructions({code, size}), space);
}

u64 PrePatchInstructions(u64 segment_addr, u64 segment_size) {
    const u64 patched = PrePatchTcbAccesses(segment_addr, segment_size);
    return patched + PrePatchSse4a(segment_addr, segment_size);
}

RedZone::Result ProtectRedZones(u64 segment_addr, u64 segment_size,
                                std::span<const VAddr> functions,
                                std::span<const std::span<const u8>> segments) {
    auto* code = reinterpret_cast<u8*>(segment_addr);
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return {};
    }
    std::unique_lock lock{module->mutex};
    const u64 size = std::min<u64>(segment_size, module->end - code);
    // The fs accesses that are patched later need the rest.
    const size_t space = module->trampoline_size / 8 * 7;
    auto result = RedZone::Protect({code, size}, functions, module->patched, segments,
                                   module->trampoline_gen, space);
    module->patched.insert(result.moved.begin(), result.moved.end());
    return result;
}

bool WriteCode(u8* code, std::span<const u8> bytes) {
    // Before the threads are paused, as one of them may be patching an instruction.
    std::scoped_lock modules_lock{modules_mutex};
    auto* module = GetModule(code);
    if (module == nullptr) {
        return false;
    }
    std::unique_lock lock{module->mutex};

    u8* const end = code + bytes.size();
    auto first = module->patched.lower_bound(code);
    if (first != module->patched.begin()) {
        const auto& [before, length] = *std::prev(first);
        if (before + length > code) {
            LOG_ERROR(Core, "The code at {} was patched for the host with what's before it",
                      fmt::ptr(code));
            return false;
        }
    }
    const auto last = module->patched.lower_bound(end);
    if (first != last) {
        const auto& [at, length] = *std::prev(last);
        if (at + length > end) {
            LOG_ERROR(Core, "The code at {} was patched for the host with what's after it",
                      fmt::ptr(at));
            return false;
        }
    }

    const bool was_paused = DebugState.IsGuestThreadsPaused();
    if (!was_paused) {
        DebugState.PauseGuestThreads();
    }
    bool written = false;
    {
        const CodeWriteScope write_scope{code, bytes.size()};
        written = write_scope.writable;
        if (written) {
            std::memcpy(code, bytes.data(), bytes.size());
        }
    }
    if (!was_paused) {
        DebugState.ResumeGuestThreads();
    }
    if (written) {
        // These are the game's own instructions again, to patch if they need it.
        std::erase_if(module->trapped_tsc_reads,
                      [&](const auto& read) { return read.first >= code && read.first < end; });
        module->patched.erase(first, last);
    }
    return written;
}

bool WriteReadOnly(u8* data, std::span<const u8> bytes) {
    const CodeWriteScope write_scope{data, bytes.size(), /*executable=*/false};
    if (write_scope.writable) {
        std::memcpy(data, bytes.data(), bytes.size());
    }
    return write_scope.writable;
}

} // namespace Core
