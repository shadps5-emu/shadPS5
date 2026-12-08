// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The guest's code and memory, for the devtools; see guest_code.h.

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <optional>
#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include "common/decoder.h"
#include "common/string_util.h"
#include "core/aerolib/aerolib.h"
#include "core/devtools/guest_code.h"
#include "core/linker.h"
#include "core/memory.h"
#include "core/module.h"

namespace Core::Devtools::GuestCode {

namespace {

using Modules = std::vector<std::unique_ptr<Core::Module>>;

constexpr std::size_t MaxLength = 15; // the longest x86-64 instruction
// How far back DisassembleAround looks for a start that lines up with pc.
constexpr u64 MaxLookBack = 96;

// --- The linker's modules ---------------------------------------------------------------------

Core::Module* ModuleAt(const Modules& modules, u64 address) {
    for (const auto& module : modules) {
        const u64 base = module->GetBaseAddress();
        if (module->IsValid() && address >= base &&
            address - base < module->aligned_base_size + Core::Module::GetTrampolineSize()) {
            return module.get();
        }
    }
    return nullptr;
}

std::vector<CodeRange> CodeOf(const Core::Module& module) {
    std::vector<CodeRange> code;
    const u64 base = module.GetBaseAddress();
    for (const auto& phdr : module.elf.GetProgramHeader()) {
        if ((phdr.p_type == PT_LOAD || phdr.p_type == PT_SCE_RELRO) && phdr.p_memsz != 0 &&
            (phdr.p_flags & PF_EXEC) != 0) {
            code.push_back({base + phdr.p_vaddr, base + phdr.p_vaddr + phdr.p_memsz});
        }
    }
    std::ranges::sort(code, {}, &CodeRange::start);
    if (const u64 size = Core::Module::GetTrampolineSize(); size != 0) {
        const u64 start = base + module.aligned_base_size;
        code.push_back({start, start + size});
    }
    return code;
}

// The code range of the modules that holds address, or none.
std::optional<CodeRange> CodeAt(const Modules& modules, u64 address) {
    const auto* module = ModuleAt(modules, address);
    if (module == nullptr) {
        return std::nullopt;
    }
    for (const auto& range : CodeOf(*module)) {
        if (address >= range.start && address < range.end) {
            return range;
        }
    }
    return std::nullopt;
}

std::string Locate(const Modules& modules, u64 address) {
    const auto* module = ModuleAt(modules, address);
    if (module == nullptr) {
        return {};
    }
    return fmt::format("{}+{:#x}", module->name, address - module->GetBaseAddress());
}

// The bytes of the ELF file at address, in an executable segment's file part.
std::size_t ReadElf(const Modules& modules, u64 address, void* dst, std::size_t size) {
    auto* module = ModuleAt(modules, address);
    if (module == nullptr) {
        return 0;
    }
    const u64 offset = address - module->GetBaseAddress();
    for (const auto& phdr : module->elf.GetProgramHeader()) {
        if ((phdr.p_type != PT_LOAD && phdr.p_type != PT_SCE_RELRO) ||
            (phdr.p_flags & PF_EXEC) == 0 || offset < phdr.p_vaddr ||
            offset - phdr.p_vaddr >= phdr.p_filesz) {
            continue;
        }
        const u64 in_segment = offset - phdr.p_vaddr;
        const u64 count = std::min<u64>(size, phdr.p_filesz - in_segment);
        if (!module->elf.HoldsFileRange(phdr.p_offset + in_segment, count) ||
            !module->elf.TryLoadSegment(reinterpret_cast<u64>(dst), phdr.p_offset + in_segment,
                                        count)) {
            return 0;
        }
        return count;
    }
    return 0;
}

// The import whose GOT slot is at slot: its name, library and what the slot holds.
std::string ImportName(Linker& linker, MemoryManager& memory, const Modules& modules, u64 slot) {
    auto* module = ModuleAt(modules, slot);
    if (module == nullptr || module->dynamic_info.symbol_table == nullptr ||
        module->dynamic_info.str_table == nullptr) {
        return {};
    }
    const u64 offset = slot - module->GetBaseAddress();
    const u64 num_symbols = module->dynamic_info.symbol_table_total_size / sizeof(elf_symbol);
    std::string out;
    module->ForEachRelocation([&](elf_relocation* rel, u32, bool) {
        const auto type = rel->GetType();
        if (!out.empty() || rel->rel_offset != offset ||
            (type != R_X86_64_JUMP_SLOT && type != R_X86_64_GLOB_DAT && type != R_X86_64_64) ||
            rel->GetSymbol() >= num_symbols) {
            return;
        }
        const auto& sym = module->dynamic_info.symbol_table[rel->GetSymbol()];
        if (sym.GetBind() != STB_GLOBAL && sym.GetBind() != STB_WEAK) {
            return;
        }
        const std::string full = module->dynamic_info.str_table + sym.st_name;
        const auto ids = Common::SplitString(full, '#');
        if (ids.size() != 3) {
            return;
        }
        const auto* library = module->FindLibrary(ids[1]);
        const auto* from = module->FindModule(ids[2]);
        const auto* aeronid = AeroLib::FindByNid(ids[0].c_str());
        const std::string name = aeronid != nullptr ? aeronid->name : ids[0];
        const std::string library_name = library != nullptr ? library->name : ids[1];

        u64 value = 0;
        std::string where;
        if (memory.ReadMapped(slot, &value, sizeof(value)) != sizeof(value)) {
            where = "?";
        } else if (value == 0) {
            where = "not resolved";
        } else if (ModuleAt(modules, value) != nullptr) {
            where = Locate(modules, value);
        } else {
            where = fmt::format("{:#x}", value);
            if (library != nullptr && from != nullptr) {
                Loader::SymbolResolver sr{};
                sr.name = ids[0];
                sr.library = library->name;
                sr.library_version = library->version;
                sr.module = from->name;
                sr.type = sym.GetType() == STT_OBJECT ? Loader::SymbolType::Object
                                                      : Loader::SymbolType::Function;
                const auto* record = linker.GetHLESymbols().FindSymbol(sr);
                if (record != nullptr && record->virtual_address == value) {
                    where = "HLE";
                }
            }
        }
        out = fmt::format("{} ({}) -> {}", name, library_name, where);
    });
    return out;
}

std::string SymbolName(const Modules& modules, u64 address) {
    for (const auto& module : modules) {
        for (const auto& record : module->export_sym.GetSymbols()) {
            if (record.virtual_address != address) {
                continue;
            }
            const auto* aeronid = AeroLib::FindByNid(record.symbol.name.c_str());
            return fmt::format("{} ({})",
                               aeronid != nullptr ? aeronid->name : record.symbol.name.c_str(),
                               record.symbol.library);
        }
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

std::vector<Module> ListModules(Linker& linker) {
    return linker.WithModules([](const Modules& modules) {
        std::vector<Module> out;
        for (const auto& module : modules) {
            if (!module->IsValid()) {
                continue;
            }
            Module m;
            m.name = module->name;
            m.base = module->GetBaseAddress();
            m.size = module->aligned_base_size + Core::Module::GetTrampolineSize();
            m.entry = module->elf.GetElfEntry() != 0 ? module->GetEntryAddress() : 0;
            m.code = CodeOf(*module);
            out.push_back(std::move(m));
        }
        return out;
    });
}

Reader LiveReader(Linker& linker, MemoryManager& memory) {
    Reader reader;
    reader.read = [&linker, &memory](u64 address, void* dst, std::size_t size) -> std::size_t {
        return linker.WithModules([&](const Modules& modules) -> std::size_t {
            const auto range = CodeAt(modules, address);
            if (!range) {
                return 0;
            }
            return memory.ReadMapped(address, dst, std::min<u64>(size, range->end - address));
        });
    };
    reader.read_elf = [&linker](u64 address, void* dst, std::size_t size) {
        return linker.WithModules(
            [&](const Modules& modules) { return ReadElf(modules, address, dst, size); });
    };
    reader.import_name = [&linker, &memory](u64 slot) {
        return linker.WithModules(
            [&](const Modules& modules) { return ImportName(linker, memory, modules, slot); });
    };
    reader.symbol_name = [&linker](u64 address) {
        return linker.WithModules(
            [&](const Modules& modules) { return SymbolName(modules, address); });
    };
    reader.locate = [&linker](u64 address) {
        return linker.WithModules([&](const Modules& modules) { return Locate(modules, address); });
    };
    return reader;
}

std::vector<VirtualArea> ListAreas(MemoryManager& memory) {
    std::vector<VirtualArea> out;
    memory.ForEachArea([&out](const VirtualMemoryArea& vma) {
        out.push_back({
            .start = vma.base,
            .size = vma.size,
            .readable =
                vma.IsMapped() &&
                True(vma.prot & (MemoryProt::CpuRead | MemoryProt::GpuRead | MemoryProt::CpuExec)),
            .type = std::string(magic_enum::enum_name(vma.type)),
            .name = vma.name,
        });
    });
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
