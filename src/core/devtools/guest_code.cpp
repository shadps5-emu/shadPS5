// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The guest's code and memory, for the devtools; see guest_code.h.
//   2026-12-17  On the dynamic linker's objects and the memory manager's mappings.

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <optional>
#include <shared_mutex>
#include <fmt/format.h>

#include "common/decoder.h"
#include "core/aerolib/aerolib.h"
#include "core/devtools/guest_code.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"

namespace Core::Devtools::GuestCode {

namespace {

constexpr std::size_t MaxLength = 15; // the longest x86-64 instruction
// How far back DisassembleAround looks for a start that lines up with pc.
constexpr u64 MaxLookBack = 96;

// --- The linker's objects ---------------------------------------------------------------------

// Objects made from files. HLE modules have no code of their own.
bool HasCode(const LibraryInfo& object) {
    return object.IsValid() && !object.is_hle;
}

LibraryInfo* ObjectAt(DynlibsInfo& dynlib, u64 address) {
    for (auto& object : dynlib.objects) {
        if (HasCode(object) && address >= object.mapbase && address - object.mapbase < object.mapsize) {
            return &object;
        }
    }
    return nullptr;
}

bool IsCodeSegment(const elf_program_header& phdr) {
    return (phdr.p_type == PT_LOAD || phdr.p_type == PT_SCE_RELRO) && phdr.p_memsz != 0 &&
           (phdr.p_flags & PF_EXEC) != 0;
}

std::vector<CodeRange> CodeOf(const LibraryInfo& object) {
    std::vector<CodeRange> code;
    for (const auto& phdr : object.elf.GetProgramHeader()) {
        if (IsCodeSegment(phdr)) {
            code.push_back({object.relocbase + phdr.p_vaddr,
                            object.relocbase + phdr.p_vaddr + phdr.p_memsz});
        }
    }
    std::ranges::sort(code, {}, &CodeRange::start);
    return code;
}

std::optional<CodeRange> CodeAt(DynlibsInfo& dynlib, u64 address) {
    const auto* object = ObjectAt(dynlib, address);
    if (object == nullptr) {
        return std::nullopt;
    }
    for (const auto& range : CodeOf(*object)) {
        if (address >= range.start && address < range.end) {
            return range;
        }
    }
    return std::nullopt;
}

std::string Locate(DynlibsInfo& dynlib, u64 address) {
    const auto* object = ObjectAt(dynlib, address);
    if (object == nullptr) {
        return {};
    }
    return fmt::format("{}+{:#x}", object->name, address - object->relocbase);
}

// The bytes of the ELF file at address, in an executable segment's file part.
std::size_t ReadElf(DynlibsInfo& dynlib, u64 address, void* dst, std::size_t size) {
    auto* object = ObjectAt(dynlib, address);
    if (object == nullptr) {
        return 0;
    }
    const u64 offset = address - object->relocbase;
    for (const auto& phdr : object->elf.GetProgramHeader()) {
        if (!IsCodeSegment(phdr) || offset < phdr.p_vaddr ||
            offset - phdr.p_vaddr >= phdr.p_filesz) {
            continue;
        }
        const u64 in_segment = offset - phdr.p_vaddr;
        const u64 count = std::min<u64>(size, phdr.p_filesz - in_segment);
        if (!object->elf.HoldsFileRange(phdr.p_offset + in_segment, count) ||
            !object->elf.TryLoadSegment(reinterpret_cast<u64>(dst), phdr.p_offset + in_segment,
                                        count)) {
            return 0;
        }
        return count;
    }
    return 0;
}

// The name of a symbol in a NID-named table: its NID's name, when the NID is known.
std::string NameOf(const std::string& described) {
    const auto end = described.find(' ');
    const std::string nid = described.substr(0, end);
    const auto* entry = AeroLib::FindByNid(nid.c_str());
    if (entry == nullptr) {
        return described;
    }
    return end == std::string::npos ? std::string{entry->name}
                                    : std::string{entry->name} + described.substr(end);
}

// The import whose GOT slot is at slot: its name, library and what the slot holds.
std::string ImportName(DynlibsInfo& dynlib, MemoryManager& memory, u64 slot) {
    auto* object = ObjectAt(dynlib, slot);
    if (object == nullptr || object->rel_data == nullptr ||
        object->rel_data->symbol_table == nullptr) {
        return {};
    }
    const auto& rel = *object->rel_data;
    const u64 offset = slot - object->relocbase;
    const u64 symbol_count = rel.symbol_table_total_size / sizeof(elf_symbol);

    const auto find = [&](const elf_relocation* table, u64 bytes) -> std::string {
        for (u64 i = 0; table != nullptr && i < bytes / sizeof(elf_relocation); ++i) {
            const auto& entry = table[i];
            const auto type = entry.GetType();
            if (entry.rel_offset != offset ||
                (type != R_X86_64_JUMP_SLOT && type != R_X86_64_GLOB_DAT &&
                 type != R_X86_64_64) ||
                entry.GetSymbol() >= symbol_count) {
                continue;
            }
            const auto& symbol = rel.symbol_table[entry.GetSymbol()];
            if (symbol.GetBind() != STB_GLOBAL && symbol.GetBind() != STB_WEAK) {
                continue;
            }
            return NameOf(object->DescribeSymbolName(symbol.st_name));
        }
        return {};
    };
    std::string name = find(rel.jmp_relocation_table, rel.jmp_relocation_table_size);
    if (name.empty()) {
        name = find(rel.relocation_table, rel.relocation_table_size);
    }
    if (name.empty()) {
        return {};
    }

    u64 value = 0;
    std::string where;
    if (memory.ReadMapped(slot, &value, sizeof(value)) != sizeof(value)) {
        where = "?";
    } else if (value == 0) {
        where = "not resolved";
    } else if (const auto* target = ObjectAt(dynlib, value); target != nullptr) {
        where = Locate(dynlib, value);
    } else {
        where = "HLE";
    }
    return fmt::format("{} -> {}", name, where);
}

// The symbol the loaded modules export at exactly address.
std::string SymbolName(DynlibsInfo& dynlib, u64 address) {
    auto* object = ObjectAt(dynlib, address);
    if (object == nullptr || object->rel_data == nullptr ||
        object->rel_data->symbol_table == nullptr) {
        return {};
    }
    const auto& rel = *object->rel_data;
    const u64 symbol_count = rel.symbol_table_total_size / sizeof(elf_symbol);
    for (u64 i = 0; i < symbol_count; ++i) {
        const auto& symbol = rel.symbol_table[i];
        if (symbol.st_shndx == 0 || symbol.st_value == 0 ||
            (symbol.GetBind() != STB_GLOBAL && symbol.GetBind() != STB_WEAK) ||
            object->relocbase + symbol.st_value != address) {
            continue;
        }
        return NameOf(object->DescribeSymbolName(symbol.st_name));
    }
    return {};
}

// --- Decoding ---------------------------------------------------------------------------------

struct Decoded {
    bool ok = false;
    ZydisDecodedInstruction inst{};
    std::array<ZydisDecodedOperand, ZYDIS_MAX_OPERAND_COUNT> ops{};
};

Decoded DecodeBytes(const u8* bytes, std::size_t size) {
    Decoded d;
    d.ok = size != 0 && ZYAN_SUCCESS(Common::Decoder::Instance()->decodeInstruction(
                            d.inst, d.ops.data(), const_cast<u8*>(bytes), size));
    return d;
}

std::string Text(const Decoded& d, u64 address) {
    auto inst = d.inst;
    auto ops = d.ops;
    return Common::Decoder::Instance()->disassembleInst(inst, ops.data(), address);
}

// The address a RIP-relative memory operand refers to, or 0.
u64 RipMemory(const Decoded& d, u64 address) {
    for (std::size_t i = 0; i < d.inst.operand_count_visible; ++i) {
        const auto& op = d.ops[i];
        if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP) {
            ZyanU64 result = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.inst, &op, address, &result))) {
                return result;
            }
        }
    }
    return 0;
}

// What a call or jump to target reaches: the import behind a PLT entry (jmp [rip+slot]), else
// the symbol there. Calls also get the module and offset when nothing else is known; jumps don't,
// as most stay in their function.
std::string NameTarget(const Reader& reader, u64 target, bool is_call) {
    std::array<u8, MaxLength> bytes{};
    const auto n = reader.read(target, bytes.data(), bytes.size());
    if (n != 0 && reader.import_name) {
        const auto d = DecodeBytes(bytes.data(), n);
        if (d.ok && d.inst.mnemonic == ZYDIS_MNEMONIC_JMP) {
            if (const auto slot = RipMemory(d, target); slot != 0) {
                if (auto name = reader.import_name(slot); !name.empty()) {
                    return name;
                }
            }
        }
    }
    if (reader.symbol_name) {
        if (auto name = reader.symbol_name(target); !name.empty()) {
            return name;
        }
    }
    return is_call && reader.locate ? reader.locate(target) : std::string{};
}

// One instruction at address; length 0 when there's no code there.
Instruction DecodeAt(const Reader& reader, u64 address) {
    Instruction out;
    out.address = address;
    std::array<u8, MaxLength> bytes{};
    const auto n = reader.read(address, bytes.data(), bytes.size());
    if (n == 0) {
        return out;
    }
    const auto d = DecodeBytes(bytes.data(), n);
    if (!d.ok) {
        out.length = 1;
        out.bytes[0] = bytes[0];
        out.text = fmt::format("db 0x{:02x}", bytes[0]);
    } else {
        out.valid = true;
        out.length = d.inst.length;
        std::memcpy(out.bytes, bytes.data(), out.length);
        out.text = Text(d, address);

        const auto category = d.inst.meta.category;
        for (std::size_t i = 0; i < d.inst.operand_count_visible; ++i) {
            const auto& op = d.ops[i];
            if (op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op.imm.is_relative &&
                (category == ZYDIS_CATEGORY_CALL || category == ZYDIS_CATEGORY_COND_BR ||
                 category == ZYDIS_CATEGORY_UNCOND_BR)) {
                ZyanU64 result = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.inst, &op, address, &result))) {
                    out.is_branch = true;
                    out.is_call = category == ZYDIS_CATEGORY_CALL;
                    out.target = result;
                }
            }
        }
        out.memory = RipMemory(d, address);

        if (out.is_branch) {
            out.comment = NameTarget(reader, out.target, out.is_call);
        } else if (out.memory != 0) {
            if (reader.import_name) {
                out.comment = reader.import_name(out.memory);
            }
            if (out.comment.empty() && reader.symbol_name) {
                out.comment = reader.symbol_name(out.memory);
            }
        }
    }

    if (reader.read_elf) {
        std::array<u8, MaxLength> elf{};
        const auto m = reader.read_elf(address, elf.data(), elf.size());
        if (m >= out.length && std::memcmp(elf.data(), out.bytes, out.length) != 0) {
            out.patched = true;
            const auto e = DecodeBytes(elf.data(), m);
            out.elf_text = e.ok ? Text(e, address) : fmt::format("db 0x{:02x}", elf[0]);
        }
    }
    return out;
}

} // namespace

const char* EntryTypeName(const VmMapEntry& entry) {
    if (entry.IsDmem()) {
        return "Direct";
    }
    if (entry.IsBlockpool()) {
        return "Pooled";
    }
    if (True(entry.eflags & (VmEntryFlags::GrowsUp | VmEntryFlags::GrowsDown))) {
        return "Stack";
    }
    if (entry.object && entry.object->type == VmObjectType::Vnode) {
        return "File";
    }
    if (!entry.object && entry.max_protection == MemoryProt::NoAccess) {
        return "Reserved";
    }
    return "Anonymous";
}

std::vector<Module> ListModules(DynlibsInfo& dynlib) {
    std::shared_lock lock{dynlib.sx_bind};
    std::vector<Module> out;
    for (auto& object : dynlib.objects) {
        if (!HasCode(object)) {
            continue;
        }
        Module m;
        m.name = object.name;
        m.base = object.relocbase;
        m.size = object.mapsize;
        m.entry = object.elf.GetElfEntry() != 0 ? object.GetEntryAddr() : 0;
        m.code = CodeOf(object);
        out.push_back(std::move(m));
    }
    return out;
}

Reader LiveReader(DynlibsInfo& dynlib, MemoryManager& memory) {
    Reader reader;
    reader.read = [&dynlib, &memory](u64 address, void* dst, std::size_t size) -> std::size_t {
        std::shared_lock lock{dynlib.sx_bind};
        const auto range = CodeAt(dynlib, address);
        if (!range) {
            return 0;
        }
        return memory.ReadMapped(address, dst, std::min<u64>(size, range->end - address));
    };
    reader.read_elf = [&dynlib](u64 address, void* dst, std::size_t size) -> std::size_t {
        std::shared_lock lock{dynlib.sx_bind};
        return ReadElf(dynlib, address, dst, size);
    };
    reader.import_name = [&dynlib, &memory](u64 slot) {
        std::shared_lock lock{dynlib.sx_bind};
        return ImportName(dynlib, memory, slot);
    };
    reader.symbol_name = [&dynlib](u64 address) {
        std::shared_lock lock{dynlib.sx_bind};
        return SymbolName(dynlib, address);
    };
    reader.locate = [&dynlib](u64 address) {
        std::shared_lock lock{dynlib.sx_bind};
        return Locate(dynlib, address);
    };
    return reader;
}

std::vector<VirtualArea> ListAreas(MemoryManager& memory) {
    auto& map = memory.GetVmMap();
    std::shared_lock lock{map.lock};
    std::vector<VirtualArea> out;
    for (const auto& entry : map.GetTree()) {
        out.push_back({
            .start = entry.start,
            .size = entry.Size(),
            .readable = True(entry.protection &
                             (MemoryProt::CpuRead | MemoryProt::GpuRead | MemoryProt::CpuExec)),
            .type = EntryTypeName(entry),
            .name = entry.name,
        });
    }
    return out;
}

std::vector<Instruction> Disassemble(const Reader& reader, u64 address, std::size_t count) {
    std::vector<Instruction> out;
    out.reserve(count);
    while (out.size() < count) {
        auto i = DecodeAt(reader, address);
        if (i.length == 0) {
            break;
        }
        address += i.length;
        out.push_back(std::move(i));
    }
    return out;
}

std::vector<Instruction> DisassembleAround(const Reader& reader, u64 pc, std::size_t before,
                                           std::size_t after, std::size_t* index_of_pc) {
    // x86 can't be decoded backwards. Decode forward from earlier starts, farthest first, and
    // take the first run of valid instructions that lands exactly on pc: a run that long has
    // almost always fallen into step with the real instruction stream.
    std::vector<Instruction> lead;
    if (before != 0) {
        // The code before pc, as far back as its code range goes. The search decodes the bytes
        // only; the chosen run is decoded fully below.
        std::array<u8, MaxLookBack + MaxLength> window{};
        u64 have = 0;
        for (auto back = std::min<u64>(MaxLookBack, pc); back >= 1; --back) {
            if (reader.read(pc - back, window.data(), back) == back) {
                have = back;
                break;
            }
        }
        const u64 start_of_window = pc - have;
        u64 start = pc;
        for (u64 back = have; back >= 1; --back) {
            u64 at = pc - back;
            bool ok = true;
            while (at < pc) {
                const auto offset = at - start_of_window;
                const auto d =
                    DecodeBytes(window.data() + offset, std::min<u64>(MaxLength, have - offset));
                if (!d.ok) {
                    ok = false;
                    break;
                }
                at += d.inst.length;
            }
            if (ok && at == pc) {
                start = pc - back;
                break;
            }
        }
        while (start < pc) {
            auto i = DecodeAt(reader, start);
            if (i.length == 0) {
                break;
            }
            start += i.length;
            lead.push_back(std::move(i));
        }
        if (lead.size() > before) {
            lead.erase(lead.begin(), lead.end() - static_cast<std::ptrdiff_t>(before));
        }
    }
    if (index_of_pc != nullptr) {
        *index_of_pc = lead.size();
    }
    auto rest = Disassemble(reader, pc, after + 1);
    lead.insert(lead.end(), std::make_move_iterator(rest.begin()),
                std::make_move_iterator(rest.end()));
    return lead;
}

} // namespace Core::Devtools::GuestCode
