// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-28  First version.

#include <algorithm>
#include <array>
#include <bitset>
#include <cstring>
#include <optional>
#include <Zydis/Zydis.h>
#include <xbyak/xbyak.h>

#include "common/decoder.h"
#include "core/red_zone.h"

using namespace Xbyak::util;

namespace Core::RedZone {

namespace {

constexpr s64 ZoneSize = 128;
constexpr size_t NearJumpSize = 5;
// More up to the next one in the table is code that has no entries there, not a function.
constexpr size_t MaxFunctionSize = 1_MB;

// Bytes of the red zone. Bit i is the byte at rsp - 128 + i.
using Mask = std::bitset<ZoneSize>;

// Where the stack pointer and the frame pointer are, from the stack pointer at the function's
// start.
struct Stack {
    bool is_reached{};
    std::optional<s64> rsp{};
    std::optional<s64> rbp{};

    bool operator==(const Stack&) const = default;
};

struct Instruction {
    VAddr address{};
    u32 length{};
    // Patched already: what it does isn't known.
    bool is_replaced{};
    // Accesses memory that may fault, outside of the stack.
    bool accesses_memory{};
    bool uses_rsp{};
    bool can_move{};
    // The function gets to it. Between functions are zeros, or others that aren't in the table.
    bool is_reached{};
    // A function that calls another has no red zone.
    bool is_call{};
    // Into another instruction, so that one of them isn't what runs.
    bool has_wrong_target{};
    // Doesn't go on to the next one.
    bool ends_block{};
    bool is_target{};
    bool is_moved{};
    // A direct branch's, or 0.
    VAddr target{};
    // jcc's condition, or -1.
    s32 condition = -1;
    // Where the offset from the instruction pointer is, or 0.
    u32 relative_offset{};
    Mask uses{};
    Mask writes{};
    Mask live{};
    // What it adds to the stack pointer.
    std::optional<s64> delta{};
    ZydisDecodedInstruction decoded{};
    std::array<ZydisDecodedOperand, ZYDIS_MAX_OPERAND_COUNT> operands{};

    VAddr End() const {
        return address + length;
    }
};

bool IsRegister(ZydisRegister reg, ZydisRegister full) {
    return reg != ZYDIS_REGISTER_NONE &&
           ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg) == full;
}

bool IsWritten(const ZydisDecodedOperand& operand) {
    return (operand.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0;
}

s64 Immediate(const ZydisDecodedOperand& operand) {
    return operand.imm.is_signed ? operand.imm.value.s : static_cast<s64>(operand.imm.value.u);
}

// A function's code, from its start to the next one's.
class Function {
public:
    Function(std::span<u8> code_, const std::map<u8*, u32>& replaced_,
             std::span<const std::span<const u8>> segments_)
        : code{code_}, replaced{replaced_}, segments{segments_} {}

    // False if there's nothing to do, or it can't be told what the function does.
    bool Analyze() {
        if (!HasStackData() || HasCall() || !Decode()) {
            return false;
        }
        FindTargets();
        if (!FindStack() || !IsUnderstood()) {
            return false;
        }
        FindUses();
        if (!uses_red_zone) {
            return false;
        }
        FindLive();
        return std::ranges::any_of(instructions, [](const auto& i) { return IsSite(i); });
    }

    void Protect(Xbyak::CodeGenerator& trampolines, size_t max_size, Result& result) {
        ++result.functions;
        for (size_t i = 0; i < instructions.size(); ++i) {
            if (!IsSite(instructions[i]) || instructions[i].is_moved) {
                continue;
            }
            const auto range = FindRange(i);
            if (!range || trampolines.getSize() >= max_size ||
                !Move(range->first, range->second, trampolines)) {
                ++result.missed;
                continue;
            }
            const VAddr start = instructions[range->first].address;
            result.moved.emplace_back(reinterpret_cast<u8*>(start),
                                      static_cast<u32>(instructions[range->second].End() - start));
            for (size_t moved = range->first; moved <= range->second; ++moved) {
                auto& instruction = instructions[moved];
                instruction.is_moved = true;
                if (IsSite(instruction)) {
                    ++(CanLower(instruction) ? result.is_protected : result.missed);
                }
            }
        }
    }

private:
    // Whether the bytes may have an access below the stack pointer, or below the frame pointer:
    // most functions have none, and needn't be decoded.
    bool HasStackData() const {
        // All of the module's code goes through here: plain pointers, for the debug builds.
        const u8* const end = code.data() + code.size();
        for (const u8* at = code.data(); end - at > 1; ++at) {
            const u8 mode = *at >> 6;
            if (mode != 1 && mode != 2) {
                continue;
            }
            const u8 base = *at & 7;
            const bool has_sib = base == 4 && ((at[1] & 7) == 4 || (at[1] & 7) == 5);
            if (!has_sib && base != 5) {
                continue;
            }
            // The displacement's sign is in its last byte.
            const u32 sign = (has_sib ? 1 : 0) + (mode == 1 ? 1 : 4);
            if (end - at > sign && (at[sign] & 0x80) != 0) {
                return true;
            }
        }
        return false;
    }

    // Whether there's a call before the first jump: a quick look, as most functions have one.
    bool HasCall() const {
        static const ZydisDecoder decoder = [] {
            ZydisDecoder d;
            ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
            return d;
        }();
        ZydisDecodedInstruction decoded;
        for (size_t at = 0; at < code.size(); at += decoded.length) {
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder, nullptr, code.data() + at,
                                                            code.size() - at, &decoded))) {
                return false;
            }
            const auto category = decoded.meta.category;
            if (category == ZYDIS_CATEGORY_CALL) {
                return true;
            }
            if (category == ZYDIS_CATEGORY_UNCOND_BR || category == ZYDIS_CATEGORY_RET) {
                return false;
            }
        }
        return false;
    }

    bool Decode() {
        const VAddr start = reinterpret_cast<VAddr>(code.data());
        instructions.reserve(std::min<size_t>(code.size() / 4, 1024));
        for (size_t at = 0; at < code.size();) {
            auto& i = instructions.emplace_back();
            i.address = start + at;
            if (const auto patch = replaced.find(code.data() + at); patch != replaced.end()) {
                i.length = patch->second;
                i.is_replaced = true;
                at += i.length;
                continue;
            }
            if (!ZYAN_SUCCESS(Common::Decoder::Instance()->decodeInstruction(
                    i.decoded, i.operands.data(), code.data() + at, code.size() - at))) {
                // Data after the code, unless the code gets here.
                instructions.pop_back();
                break;
            }
            i.length = i.decoded.length;
            i.is_call = i.decoded.meta.category == ZYDIS_CATEGORY_CALL;
            Describe(i);
            at += i.length;
        }
        return !instructions.empty();
    }

    static void Describe(Instruction& i) {
        const auto& decoded = i.decoded;
        const auto category = decoded.meta.category;
        // movntss and movntsd are patched when they fault, by their address.
        i.can_move = category != ZYDIS_CATEGORY_SYSCALL && category != ZYDIS_CATEGORY_SYSRET &&
                     category != ZYDIS_CATEGORY_INTERRUPT &&
                     decoded.mnemonic != ZYDIS_MNEMONIC_MOVNTSS &&
                     decoded.mnemonic != ZYDIS_MNEMONIC_MOVNTSD;
        i.ends_block = category == ZYDIS_CATEGORY_UNCOND_BR || category == ZYDIS_CATEGORY_RET ||
                       category == ZYDIS_CATEGORY_INTERRUPT ||
                       decoded.mnemonic == ZYDIS_MNEMONIC_UD2;
        for (u32 index = 0; index < decoded.operand_count; ++index) {
            const auto& operand = i.operands[index];
            if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                i.uses_rsp |= IsRegister(operand.reg.value, ZYDIS_REGISTER_RSP);
            } else if (operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && operand.imm.is_relative) {
                ZyanU64 target{};
                ZydisCalcAbsoluteAddress(&decoded, &operand, i.address, &target);
                i.target = target;
            } else if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY) {
                i.uses_rsp |= IsRegister(operand.mem.base, ZYDIS_REGISTER_RSP);
                if (operand.mem.segment == ZYDIS_REGISTER_FS) {
                    // Patched when it faults too.
                    i.can_move = false;
                }
                const bool is_accessed = operand.mem.type != ZYDIS_MEMOP_TYPE_AGEN &&
                                         decoded.mnemonic != ZYDIS_MNEMONIC_NOP &&
                                         (operand.actions & (ZYDIS_OPERAND_ACTION_MASK_READ |
                                                             ZYDIS_OPERAND_ACTION_MASK_WRITE)) != 0;
                // The thread's data and the module's constants never fault.
                i.accesses_memory |=
                    is_accessed && operand.mem.segment != ZYDIS_REGISTER_FS &&
                    operand.mem.segment != ZYDIS_REGISTER_GS &&
                    (operand.mem.base != ZYDIS_REGISTER_RIP || IsWritten(operand)) &&
                    !IsRegister(operand.mem.base, ZYDIS_REGISTER_RSP);
            }
        }
        // AMD's, which fault where the CPU doesn't have them.
        i.accesses_memory |=
            decoded.mnemonic == ZYDIS_MNEMONIC_EXTRQ || decoded.mnemonic == ZYDIS_MNEMONIC_INSERTQ;
        if (i.target != 0) {
            const auto* const bytes = reinterpret_cast<const u8*>(i.address);
            if (bytes[0] >= 0x70 && bytes[0] <= 0x7F) {
                i.condition = bytes[0] & 0xF;
            } else if (bytes[0] == 0x0F && bytes[1] >= 0x80 && bytes[1] <= 0x8F) {
                i.condition = bytes[1] & 0xF;
            } else if (bytes[0] != 0xEB && bytes[0] != 0xE9) {
                // loop and jrcxz only have short jumps, and prefixes aren't used.
                i.can_move = false;
            }
        } else if ((decoded.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0) {
            i.can_move &= decoded.raw.disp.size == 32;
            i.relative_offset = decoded.raw.disp.offset;
        }
    }

    Instruction* Find(VAddr address) {
        const auto found =
            std::ranges::lower_bound(instructions, address, {}, &Instruction::address);
        return found != instructions.end() && found->address == address ? &*found : nullptr;
    }

    // Marks where the code may be entered.
    void FindTargets() {
        const VAddr start = instructions.front().address;
        const VAddr end = instructions.back().End();
        bool loads_offset = false;
        for (size_t index = 0; index < instructions.size(); ++index) {
            auto& i = instructions[index];
            if (i.ends_block && index + 1 < instructions.size()) {
                instructions[index + 1].is_target = true;
            }
            if (i.target >= start && i.target < end) {
                auto* const target = Find(i.target);
                if (target != nullptr) {
                    target->is_target = true;
                } else {
                    i.has_wrong_target = true;
                }
            }
            loads_offset |= i.decoded.mnemonic == ZYDIS_MNEMONIC_MOVSXD &&
                            i.operands[1].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                            i.operands[1].mem.scale == sizeof(s32);
            has_indirect_jump |= !i.is_replaced && i.ends_block && i.target == 0 &&
                                 i.decoded.meta.category == ZYDIS_CATEGORY_UNCOND_BR;
        }
        if (!has_indirect_jump) {
            return;
        }
        // A switch: its table has the cases' offsets from the table. Another indirect jump goes to
        // another function.
        for (const auto& i : instructions) {
            if (i.decoded.mnemonic == ZYDIS_MNEMONIC_LEA && i.relative_offset != 0) {
                AddTable(i.End() + i.operands[1].mem.disp.value);
            }
        }
        if (switch_targets.empty() && loads_offset) {
            // Its table wasn't found: the cases may start anywhere.
            has_unknown_targets = true;
            is_all_live = true;
            for (auto& i : instructions) {
                i.is_target = true;
            }
        }
    }

    void AddTable(VAddr table) {
        constexpr size_t MaxCases = 4096;
        const auto segment = std::ranges::find_if(segments, [table](const auto& s) {
            return table - reinterpret_cast<VAddr>(s.data()) < s.size();
        });
        if (segment == segments.end()) {
            return;
        }
        const VAddr segment_end = reinterpret_cast<VAddr>(segment->data()) + segment->size();
        for (size_t index = 0; index < MaxCases; ++index) {
            const VAddr entry = table + index * sizeof(s32);
            if (entry + sizeof(s32) > segment_end) {
                return;
            }
            s32 offset;
            std::memcpy(&offset, reinterpret_cast<const void*>(entry), sizeof(offset));
            // Past its end is another table, whose cases are another function's.
            auto* const target = Find(table + offset);
            if (target == nullptr) {
                return;
            }
            // Several cases may have the same code.
            const auto found = static_cast<size_t>(target - instructions.data());
            if (!std::ranges::contains(switch_targets, found)) {
                switch_targets.push_back(found);
            }
            target->is_target = true;
        }
    }

    // The instructions that may be next.
    template <typename Func>
    void ForEachNext(size_t index, Func&& func) {
        const auto& i = instructions[index];
        if (!i.ends_block && index + 1 < instructions.size()) {
            func(index + 1);
        }
        if (i.target != 0) {
            if (const auto* const target = Find(i.target)) {
                func(static_cast<size_t>(target - instructions.data()));
            }
        } else if (i.ends_block && i.decoded.meta.category == ZYDIS_CATEGORY_UNCOND_BR) {
            std::ranges::for_each(switch_targets, func);
        }
    }

    // Where the stack is after an instruction.
    static Stack Step(const Instruction& i, Stack stack) {
        if (i.is_replaced) {
            // Neither the thread's pointer nor the time goes to these registers.
            return stack;
        }
        const auto& operands = i.operands;
        const auto mnemonic = i.decoded.mnemonic;
        std::optional<s64> value;
        if (mnemonic == ZYDIS_MNEMONIC_LEAVE) {
            stack.rsp = stack.rbp ? std::optional{*stack.rbp + 8} : std::nullopt;
            stack.rbp.reset();
            return stack;
        }
        const auto read = [&stack](ZydisRegister reg) -> std::optional<s64> {
            return reg == ZYDIS_REGISTER_RSP   ? stack.rsp
                   : reg == ZYDIS_REGISTER_RBP ? stack.rbp
                                               : std::nullopt;
        };
        if (operands[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            const auto to = operands[0].reg.value;
            if ((mnemonic == ZYDIS_MNEMONIC_ADD || mnemonic == ZYDIS_MNEMONIC_SUB) &&
                operands[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && read(to)) {
                const s64 amount = Immediate(operands[1]);
                value = *read(to) + (mnemonic == ZYDIS_MNEMONIC_ADD ? amount : -amount);
            } else if (mnemonic == ZYDIS_MNEMONIC_MOV &&
                       operands[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                value = read(operands[1].reg.value);
            } else if (mnemonic == ZYDIS_MNEMONIC_LEA &&
                       operands[1].mem.index == ZYDIS_REGISTER_NONE && read(operands[1].mem.base)) {
                value = *read(operands[1].mem.base) + operands[1].mem.disp.value;
            }
        }
        if (stack.rsp && (mnemonic == ZYDIS_MNEMONIC_PUSH || mnemonic == ZYDIS_MNEMONIC_PUSHFQ)) {
            *stack.rsp -= i.decoded.operand_width == 16 ? 2 : 8;
            return stack;
        }
        const bool is_pop = mnemonic == ZYDIS_MNEMONIC_POP || mnemonic == ZYDIS_MNEMONIC_POPFQ;
        for (u32 index = 0; index < i.decoded.operand_count; ++index) {
            const auto& operand = operands[index];
            if (operand.type != ZYDIS_OPERAND_TYPE_REGISTER || !IsWritten(operand)) {
                continue;
            }
            if (IsRegister(operand.reg.value, ZYDIS_REGISTER_RBP)) {
                stack.rbp = index == 0 && !is_pop ? value : std::nullopt;
            } else if (IsRegister(operand.reg.value, ZYDIS_REGISTER_RSP) && !is_pop) {
                stack.rsp = index == 0 ? value : std::nullopt;
            }
        }
        if (is_pop && stack.rsp) {
            *stack.rsp += i.decoded.operand_width == 16 ? 2 : 8;
        }
        return stack;
    }

    // False if there's a call.
    bool FindStack() {
        stacks.resize(instructions.size());
        stacks[0] = {.is_reached = true, .rsp = 0};
        std::vector<size_t> pending{0};
        while (!pending.empty()) {
            const size_t index = pending.back();
            pending.pop_back();
            if (instructions[index].is_call) {
                return false;
            }
            const Stack before = stacks[index];
            Stack after = Step(instructions[index], before);
            instructions[index].delta =
                before.rsp && after.rsp ? std::optional{*after.rsp - *before.rsp} : std::nullopt;
            ForEachNext(index, [&](size_t next) {
                Stack merged = after;
                if (stacks[next].is_reached) {
                    if (stacks[next].rsp != after.rsp) {
                        merged.rsp.reset();
                    }
                    if (stacks[next].rbp != after.rbp) {
                        merged.rbp.reset();
                    }
                }
                if (merged != stacks[next]) {
                    stacks[next] = merged;
                    pending.push_back(next);
                }
            });
        }
        return true;
    }

    // Marks what the function gets to. False if it can't be told what that does, or it has a call.
    bool IsUnderstood() {
        for (size_t index = 0; index < instructions.size(); ++index) {
            auto& i = instructions[index];
            i.is_reached = stacks[index].is_reached || has_unknown_targets;
            if (!i.is_reached) {
                continue;
            }
            const bool runs_out = index + 1 == instructions.size() && !i.ends_block &&
                                  i.End() != reinterpret_cast<VAddr>(code.data() + code.size());
            if (i.is_call || i.has_wrong_target || runs_out) {
                return false;
            }
        }
        return true;
    }

    // What of the red zone each instruction reads and writes.
    void FindUses() {
        for (size_t index = 0; index < instructions.size(); ++index) {
            auto& i = instructions[index];
            const auto& stack = stacks[index];
            if (!i.is_reached) {
                continue;
            }
            if (i.is_replaced) {
                // The read of the time has other instructions with it.
                is_all_live = true;
                continue;
            }
            if (!stack.rsp) {
                is_all_live = true;
            }
            for (u32 operand_index = 0; operand_index < i.decoded.operand_count; ++operand_index) {
                const auto& operand = i.operands[operand_index];
                const bool is_accessed = (operand.actions & (ZYDIS_OPERAND_ACTION_MASK_READ |
                                                             ZYDIS_OPERAND_ACTION_MASK_WRITE)) != 0;
                if (operand.type != ZYDIS_OPERAND_TYPE_MEMORY ||
                    (!is_accessed && operand.mem.type != ZYDIS_MEMOP_TYPE_AGEN)) {
                    continue;
                }
                s64 offset = operand.mem.disp.value;
                if (operand.mem.base == ZYDIS_REGISTER_RBP && stack.rbp) {
                    if (!stack.rsp) {
                        // Below an aligned stack pointer, or above it.
                        uses_red_zone |= offset < 0;
                        continue;
                    }
                    offset += *stack.rbp - *stack.rsp;
                } else if (operand.mem.base != ZYDIS_REGISTER_RSP) {
                    continue;
                }
                if (operand.mem.base == ZYDIS_REGISTER_RBP && i.accesses_memory) {
                    // It's the stack after all. An instruction has one such operand, but for the
                    // string ones, which don't use it.
                    i.accesses_memory = false;
                }
                const bool is_hidden = operand.visibility == ZYDIS_OPERAND_VISIBILITY_HIDDEN;
                if (offset >= 0 || is_hidden) {
                    continue;
                }
                if (operand.mem.type == ZYDIS_MEMOP_TYPE_AGEN) {
                    // The stack pointer's own changes don't make a pointer to the data.
                    if (!IsRegister(i.operands[0].reg.value, ZYDIS_REGISTER_RSP)) {
                        uses_red_zone = true;
                        is_all_live = true;
                    }
                    continue;
                }
                uses_red_zone = true;
                if (operand.mem.index != ZYDIS_REGISTER_NONE) {
                    // Any of an array, from here on.
                    i.uses.set();
                    continue;
                }
                const s64 first = std::max(offset, -ZoneSize);
                const s64 last = std::min<s64>(offset + std::max(operand.size / 8, 1), 0);
                for (s64 byte = first; byte < last; ++byte) {
                    if ((operand.actions & ZYDIS_OPERAND_ACTION_MASK_READ) != 0) {
                        i.uses.set(byte + ZoneSize);
                    }
                    // Not one that's written only if a condition holds.
                    if ((operand.actions & ZYDIS_OPERAND_ACTION_WRITE) != 0) {
                        i.writes.set(byte + ZoneSize);
                    }
                }
            }
        }
    }

    // What's read later of what's in the red zone before each instruction.
    void FindLive() {
        if (is_all_live) {
            for (auto& i : instructions) {
                i.live.set();
            }
            return;
        }
        bool has_changed = true;
        while (has_changed) {
            has_changed = false;
            for (size_t index = instructions.size(); index-- > 0;) {
                auto& i = instructions[index];
                Mask after;
                ForEachNext(index, [&](size_t next) { after |= instructions[next].live; });
                // The same bytes, from the stack pointer before it.
                const s64 delta = i.delta.value_or(0);
                if (delta != 0) {
                    after = std::abs(delta) >= ZoneSize ? Mask{}
                            : delta > 0                 ? after << delta
                                                        : after >> -delta;
                }
                const Mask live = i.uses | (after & ~i.writes);
                if (live != i.live) {
                    i.live = live;
                    has_changed = true;
                }
            }
        }
    }

    static bool IsSite(const Instruction& i) {
        return i.is_reached && i.accesses_memory && i.live.any();
    }

    // Whether the stack pointer can be elsewhere while it runs.
    static bool CanLower(const Instruction& i) {
        return !i.uses_rsp && i.target == 0 && !i.ends_block;
    }

    // The instructions to move so that there's room for a jump where they were.
    std::optional<std::pair<size_t, size_t>> FindRange(size_t site) const {
        if (!instructions[site].can_move || !CanLower(instructions[site])) {
            return std::nullopt;
        }
        size_t first = site;
        size_t last = site;
        const auto size = [&] { return instructions[last].End() - instructions[first].address; };
        const auto can_add_next = [&] {
            return last + 1 < instructions.size() && !instructions[last].ends_block &&
                   !instructions[last + 1].is_target && !instructions[last + 1].is_moved &&
                   instructions[last + 1].can_move && instructions[last + 1].is_reached;
        };
        while (size() < NearJumpSize) {
            if (can_add_next()) {
                ++last;
            } else if (first > 0 && !instructions[first].is_target &&
                       !instructions[first - 1].is_moved && instructions[first - 1].can_move &&
                       instructions[first - 1].is_reached && !instructions[first - 1].ends_block) {
                --first;
            } else {
                return std::nullopt;
            }
        }
        // Its neighbors go with it, for one jump instead of several.
        while (can_add_next() && IsSite(instructions[last + 1]) &&
               CanLower(instructions[last + 1])) {
            ++last;
        }
        return std::pair{first, last};
    }

    bool Move(size_t first, size_t last, Xbyak::CodeGenerator& c) {
        const size_t size_before = c.getSize();
        const u8* const trampoline = c.getCurr();
        const VAddr start = instructions[first].address;
        const VAddr end = instructions[last].End();
        try {
            bool is_lowered = false;
            const auto lower = [&](bool lowers) {
                if (lowers != is_lowered) {
                    c.lea(rsp, ptr[rsp + (lowers ? -ZoneSize : ZoneSize)]);
                    is_lowered = lowers;
                }
            };
            for (size_t index = first; index <= last; ++index) {
                const auto& i = instructions[index];
                if (IsSite(i) && CanLower(i)) {
                    lower(true);
                } else if (!CanLower(i)) {
                    lower(false);
                }
                if (!Copy(i, c)) {
                    c.setSize(size_before);
                    return false;
                }
            }
            lower(false);
            if (!instructions[last].ends_block) {
                c.jmp(reinterpret_cast<const void*>(end), Xbyak::CodeGenerator::T_NEAR);
            }
        } catch (const Xbyak::Error&) {
            c.setSize(size_before);
            return false;
        }
        // jmp trampoline, and int3 where nothing gets to.
        auto* const at = reinterpret_cast<u8*>(start);
        const s64 distance = trampoline - (at + NearJumpSize);
        const s32 displacement = static_cast<s32>(distance);
        if (displacement != distance) {
            c.setSize(size_before);
            return false;
        }
        std::memset(at, 0xCC, end - start);
        at[0] = 0xE9;
        std::memcpy(at + 1, &displacement, sizeof(displacement));
        return true;
    }

    static bool Copy(const Instruction& i, Xbyak::CodeGenerator& c) {
        if (i.target != 0) {
            const auto* const target = reinterpret_cast<const void*>(i.target);
            if (i.condition < 0) {
                c.jmp(target, Xbyak::CodeGenerator::T_NEAR);
                return true;
            }
            c.db(0x0F);
            c.db(0x80 | i.condition);
            const s64 distance = static_cast<s64>(i.target - reinterpret_cast<VAddr>(c.getCurr())) -
                                 static_cast<s64>(sizeof(s32));
            c.dd(static_cast<u32>(distance));
            return static_cast<s32>(distance) == distance;
        }
        std::array<u8, ZYDIS_MAX_INSTRUCTION_LENGTH> bytes;
        std::memcpy(bytes.data(), reinterpret_cast<const void*>(i.address), i.length);
        if (i.relative_offset != 0) {
            s32 displacement;
            std::memcpy(&displacement, bytes.data() + i.relative_offset, sizeof(displacement));
            const s64 moved =
                displacement + static_cast<s64>(i.address - reinterpret_cast<VAddr>(c.getCurr()));
            displacement = static_cast<s32>(moved);
            if (displacement != moved) {
                return false;
            }
            std::memcpy(bytes.data() + i.relative_offset, &displacement, sizeof(displacement));
        }
        c.db(bytes.data(), i.length);
        return true;
    }

    std::span<u8> code;
    const std::map<u8*, u32>& replaced;
    std::span<const std::span<const u8>> segments;
    std::vector<Instruction> instructions;
    std::vector<Stack> stacks;
    std::vector<size_t> switch_targets;
    bool has_indirect_jump{};
    bool has_unknown_targets{};
    bool uses_red_zone{};
    // It can't be told what is read later.
    bool is_all_live{};
};

} // namespace

std::vector<VAddr> FindFunctions(VAddr eh_frame_hdr, u64 size) {
    // The version, the encodings of the frames' address, of the count and of the table, then the
    // frames' address, the count, and pairs of a function's start and its frame's address, both
    // from the header.
    constexpr std::array<u8, 4> Usual = {1, 0x1B, 0x03, 0x3B};
    constexpr u64 HeaderSize = 12;
    constexpr u64 EntrySize = 8;
    const auto* const header = reinterpret_cast<const u8*>(eh_frame_hdr);
    if (eh_frame_hdr == 0 || size < HeaderSize || !std::equal(Usual.begin(), Usual.end(), header)) {
        return {};
    }
    u32 count;
    std::memcpy(&count, header + 8, sizeof(count));
    count = static_cast<u32>(std::min<u64>(count, (size - HeaderSize) / EntrySize));
    std::vector<VAddr> functions(count);
    for (u32 i = 0; i < count; ++i) {
        s32 offset;
        std::memcpy(&offset, header + HeaderSize + i * EntrySize, sizeof(offset));
        functions[i] = eh_frame_hdr + offset;
    }
    std::ranges::sort(functions);
    const auto repeated = std::ranges::unique(functions);
    functions.erase(repeated.begin(), repeated.end());
    return functions;
}

Result Protect(std::span<u8> code, std::span<const VAddr> functions,
               const std::map<u8*, u32>& replaced, std::span<const std::span<const u8>> segments,
               Xbyak::CodeGenerator& trampolines, size_t max_size) {
    Result result;
    const VAddr start = reinterpret_cast<VAddr>(code.data());
    const VAddr end = start + code.size();
    for (size_t i = 0; i < functions.size(); ++i) {
        const VAddr from = functions[i];
        const VAddr to = i + 1 < functions.size() ? std::min(functions[i + 1], end) : end;
        if (from < start || from >= to || to - from > MaxFunctionSize) {
            continue;
        }
        Function function{code.subspan(from - start, to - from), replaced, segments};
        if (function.Analyze()) {
            function.Protect(trampolines, max_size, result);
        }
    }
    return result;
}

} // namespace Core::RedZone
