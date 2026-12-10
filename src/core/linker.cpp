// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's linker.cpp: loading and finding modules. Modules are opened by
//               their guest path only, and one that can't be loaded is reported, not asserted.
//               LoadNeededModules is shadPS5's: shadPS4 waits for the game to load them.
//               Relocate refuses relocations outside the module, symbols outside the symbol
//               table, and types it doesn't handle, where shadPS4 asserts or writes nothing.
//   2026-11-24  shadPS4's TLS. TlsGetAddr finds a module by its TLS ID, not by its position, and
//               the primary thread's TLS is unmapped, not freed as heap memory. The eboot's
//               static TLS is set when it loads, where shadPS4 sets it in Execute.
//   2026-12-08  Loaded modules and HLE libraries are added to the devtools' module list.
//   2026-12-10  DescribeAddress, and an import from a module can be wrapped to log the game's
//               exceptions.

#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include <fmt/ranges.h>
#include "common/alignment.h"
#include "common/arch.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "common/string_util.h"
#include "core/aerolib/aerolib.h"
#include "core/aerolib/stubs.h"
#include "core/devtools/widget/module_list.h"
#include "core/exception_log.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/linker.h"
#include "core/memory.h"
#include "core/tls.h"

namespace Core {

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
static void PS5_SYSV_ABI ProgramExitFunc() {
    LOG_INFO(Core_Linker, "The game's exit function was called");
}

[[noreturn]] static void RunMainEntry(EntryParams* params) {
    asm volatile("andq $-16, %%rsp\n"
                 "subq $8, %%rsp\n"
                 "pushq 8(%1)\n"
                 "pushq 0(%1)\n"
                 "movq %1, %%rdi\n"
                 "movq %2, %%rsi\n"
                 "jmp *%0\n"
                 :
                 : "r"(params->entry_addr), "r"(params), "r"(ProgramExitFunc)
                 : "rax", "rsi", "rdi");
    __builtin_unreachable();
}

static void* PS5_SYSV_ABI RunGame(void* argument) {
    auto* linker = static_cast<Linker*>(argument);
    if (!linker->StartAllModules()) {
        return nullptr;
    }
    RunMainEntry(const_cast<EntryParams*>(&linker->GetEntryParams()));
}
#endif

Linker::Linker() : memory{Memory::Instance()} {}

Linker::~Linker() = default;

void Linker::Reset() {
    std::scoped_lock lk{mutex};
    FreePrimaryTls();
    // Modules give their memory back as they go.
    m_modules.clear();
    ExceptionLog::Reset();
    started_modules.clear();
    entry_args.clear();
    entry_params = {};
    startup_failed = false;
    m_hle_symbols = {};
    max_tls_index = 0;
    num_static_modules = 0;
    static_tls_size = 0;
    dtv_generation_counter = 1;
    heap_api = nullptr;
}

s32 Linker::LoadModule(const std::filesystem::path& elf_name, bool is_dynamic) {
    std::scoped_lock lk{mutex};
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const std::string as_guest = elf_name.generic_string();
    std::unique_ptr<Core::FileSys::IFile> handle;
    if (!as_guest.empty() && as_guest.front() == '/') {
        handle = mnt->Open(as_guest, /*writable=*/false);
    }
    // TODO: host paths, for the system modules folder.
    if (!handle) {
        LOG_ERROR(Core_Linker, "Provided file {} does not exist", as_guest);
        return -1;
    }

    s32 mod_id = static_cast<s32>(m_modules.size());
    auto module =
        std::make_unique<Module>(memory, elf_name, std::move(handle), max_tls_index, mod_id);
    if (!module->IsValid()) {
        LOG_ERROR(
            Core_Linker,
            "Provided file {} is not valid ELF file. This usually indicated a corrupted dump.",
            as_guest);
        return -1;
    }

    num_static_modules += !is_dynamic;
    m_modules.emplace_back(std::move(module));

    // The eboot's TLS is the static TLS, in front of each thread's TCB. shadPS4 sets this in
    // Execute.
    if (mod_id == 0) {
        Module* eboot = m_modules[0].get();
        static_tls_size = eboot->tls.offset = eboot->tls.image_size;
    }

    Core::Devtools::Widget::ModuleList::AddModule(elf_name.filename().string(), elf_name);

    return mod_id;
}

bool Linker::LoadNeededModules() {
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    std::vector<std::string> left_to_hle;
    const auto leave_to_hle = [&left_to_hle](const std::string& name) {
        if (std::ranges::find(left_to_hle, name) == left_to_hle.end()) {
            left_to_hle.push_back(name);
        }
    };

    // Modules loaded here are added to the end, and their needs are looked at in turn.
    for (size_t i = 0; i < m_modules.size(); i++) {
        for (const std::string name : m_modules[i]->dynamic_info.needed) {
            if (name.empty() || name.find_first_of("/\\") != std::string::npos) {
                LOG_WARNING(Core_Linker, "{} needs '{}', which is not a module's name",
                            m_modules[i]->name, name);
                continue;
            }
            std::string lower = name;
            std::ranges::transform(lower, lower.begin(),
                                   [](unsigned char c) { return std::tolower(c); });
            // libkernel is always HLE
            if (lower.starts_with("libkernel")) {
                leave_to_hle(name);
                continue;
            }

            std::string path;
            for (const char* folder : {"/app0/sce_module/", "/app0/"}) {
                if (mnt->Exists(folder + name)) {
                    path = folder + name;
                    break;
                }
            }
            if (path.empty()) {
                leave_to_hle(name);
                continue;
            }
            if (FindByName(path) != u32(-1)) {
                continue;
            }
            const s32 id = LoadModule(path);
            if (id == -1) {
                LOG_CRITICAL(Core_Linker, "Can't load {}", path);
                return false;
            }
            LOG_INFO(Core_Linker, "Loaded {} at {:#x}", path, GetModule(id)->GetBaseAddress());
        }
    }
    if (!left_to_hle.empty()) {
        LOG_INFO(Core_Linker, "Left to HLE: {}", fmt::join(left_to_hle, ", "));
    }
    return true;
}

Module* Linker::FindByAddress(VAddr address) {
    for (auto& module : m_modules) {
        const VAddr base = module->GetBaseAddress();
        if (address >= base && address < base + module->aligned_base_size) {
            return module.get();
        }
    }
    return nullptr;
}

std::string Linker::DescribeAddress(VAddr address) {
    const Module* module = FindByAddress(address);
    if (module == nullptr) {
        return {};
    }
    return fmt::format("{}+{:#x}", module->name, address - module->GetBaseAddress());
}

bool Linker::RelocateAllImports() {
    for (auto& module : m_modules) {
        if (!Relocate(module.get())) {
            return false;
        }
    }
    return true;
}

bool Linker::StartAllModules() {
    std::vector<Module*> pending;
    for (size_t i = 1; i < m_modules.size(); ++i) {
        Module* module = m_modules[i].get();
        if (module->dynamic_info.init_virtual_addr == 0 || started_modules.contains(module)) {
            continue;
        }
        if (!module->IsExecutable(module->dynamic_info.init_virtual_addr)) {
            LOG_ERROR(Core_Linker, "{}: module start address is not executable", module->name);
            startup_failed = true;
            return false;
        }
        pending.push_back(module);
    }

    const auto is_pending = [&pending](std::string_view name) {
        return std::ranges::any_of(pending,
                                   [name](const Module* module) { return module->name == name; });
    };
    const auto start = [this, &pending](Module* module) {
        const s32 result = module->Start(0, nullptr, nullptr);
        LOG_INFO(Core_Linker, "{}: module_start returned {:#x}", module->name, result);
        started_modules.insert(module);
        std::erase(pending, module);
    };
    for (bool progressed = true; progressed && !pending.empty();) {
        progressed = false;
        for (Module* module : std::vector<Module*>{pending}) {
            const bool ready =
                std::ranges::none_of(module->dynamic_info.needed, [&](const char* name) {
                    return name != module->name && is_pending(name);
                });
            if (ready) {
                start(module);
                progressed = true;
            }
        }
    }
    for (Module* module : std::vector<Module*>{pending}) {
        LOG_WARNING(Core_Linker, "{} has a dependency cycle; starting in load order", module->name);
        start(module);
    }
    return true;
}

Libraries::Kernel::Pthread* Linker::Execute(const std::vector<std::string>& args) {
#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
    if (this != Common::Singleton<Linker>::Instance()) {
        LOG_ERROR(Core_Linker, "Guest execution requires the emulator's linker");
        return nullptr;
    }
    Module* eboot = GetModule(0);
    if (!eboot || !eboot->IsExecutable(eboot->GetEntryAddress() - eboot->GetBaseAddress())) {
        LOG_ERROR(Core_Linker, "The executable's entry point is not executable");
        return nullptr;
    }
    entry_args = args;
    entry_params = {};
    startup_failed = false;
    entry_params.argc =
        static_cast<int>(std::min(entry_args.size(), std::size(entry_params.argv) - 1));
    for (int i = 0; i < entry_params.argc; ++i) {
        entry_params.argv[i] = entry_args[i].c_str();
    }
    entry_params.entry_addr = eboot->GetEntryAddress();
    Libraries::Kernel::Pthread* main_thread = nullptr;
    const int result = Libraries::Kernel::posix_pthread_create_name_np(
        &main_thread, nullptr, RunGame, this, "GAME_MainThread");
    if (result != 0) {
        LOG_ERROR(Core_Linker, "Can't create the game's first thread: {}", result);
        return nullptr;
    }
    return main_thread;
#else
    (void)args;
    LOG_ERROR(Core_Linker, "Guest execution is not supported on this architecture or compiler");
    return nullptr;
#endif
}

bool Linker::Relocate(Module* module) {
    const u64 num_symbols = module->dynamic_info.symbol_table_total_size / sizeof(elf_symbol);
    bool ok = true;
    u32 applied = 0;
    // Imports, by symbol: a symbol can have many relocations.
    std::set<u32> from_hle_symbols;
    std::set<u32> from_module_symbols;
    std::set<u32> stubbed_symbols;
    std::set<u32> unresolved_symbols;
    module->ForEachRelocation([&](elf_relocation* rel, u32 i, bool is_jmp_rel) {
        if (!ok) {
            return;
        }
        const u32 num_relocs = module->dynamic_info.relocation_table_size / sizeof(elf_relocation);
        const u32 bit_idx = (is_jmp_rel ? num_relocs : 0) + i;
        if (module->TestRelaBit(bit_idx)) {
            return;
        }
        auto type = rel->GetType();
        auto symbol = rel->GetSymbol();
        auto addend = rel->rel_addend;
        auto* symbol_table = module->dynamic_info.symbol_table;

        const VAddr rel_base_virtual_addr = module->GetBaseAddress();
        const VAddr rel_virtual_addr = rel_base_virtual_addr + rel->rel_offset;
        // The 8 bytes written must be on the module's mapped pages.
        if (!module->IsMapped(rel->rel_offset, sizeof(u64))) {
            LOG_ERROR(Core_Linker, "{}: relocation {:#x} is outside the module", module->name,
                      rel->rel_offset);
            ok = false;
            return;
        }
        bool rel_is_resolved = false;
        u64 rel_value = 0;

        switch (type) {
        case R_X86_64_RELATIVE:
            rel_value = rel_base_virtual_addr + addend;
            rel_is_resolved = true;
            module->SetRelaBit(bit_idx);
            break;
        case R_X86_64_DTPMOD64:
            rel_value = static_cast<u64>(module->tls.modid);
            rel_is_resolved = true;
            module->SetRelaBit(bit_idx);
            break;
        case R_X86_64_GLOB_DAT:
        case R_X86_64_JUMP_SLOT:
            addend = 0;
            [[fallthrough]];
        case R_X86_64_64: {
            if (symbol_table == nullptr || symbol >= num_symbols) {
                LOG_ERROR(Core_Linker, "{}: relocation {:#x} names symbol {}, which isn't there",
                          module->name, rel->rel_offset, symbol);
                ok = false;
                return;
            }
            auto sym = symbol_table[symbol];
            auto sym_bind = sym.GetBind();
            auto sym_type = sym.GetType();
            Loader::SymbolType rel_sym_type;
            switch (sym_type) {
            case STT_FUN:
                rel_sym_type = Loader::SymbolType::Function;
                break;
            case STT_OBJECT:
                rel_sym_type = Loader::SymbolType::Object;
                break;
            case STT_NOTYPE:
                rel_sym_type = Loader::SymbolType::NoType;
                break;
            default:
                LOG_ERROR(Core_Linker, "{}: unknown symbol type {}", module->name, sym_type);
                ok = false;
                return;
            }

            switch (sym_bind) {
            case STB_LOCAL:
                if (sym.st_value >= module->aligned_base_size) {
                    LOG_ERROR(Core_Linker, "{}: local symbol {} is outside the module",
                              module->name, symbol);
                    ok = false;
                    return;
                }
                rel_value = rel_base_virtual_addr + sym.st_value + addend;
                rel_is_resolved = true;
                module->SetRelaBit(bit_idx);
                break;
            case STB_GLOBAL:
            case STB_WEAK: {
                // LoadSymbols checked the names of a symbol table with a string table.
                const char* names_tlb = module->dynamic_info.str_table;
                if (names_tlb == nullptr) {
                    LOG_ERROR(Core_Linker, "{}: symbol {} has no name", module->name, symbol);
                    ok = false;
                    return;
                }
                const std::string rel_name = names_tlb + sym.st_name;
                Loader::SymbolRecord symrec{};
                bool from_hle = false;
                if (Resolve(rel_name, rel_sym_type, module, &symrec, &from_hle)) {
                    // Only set the rela bit if the symbol was actually resolved and not stubbed.
                    module->SetRelaBit(bit_idx);
                    (from_hle ? from_hle_symbols : from_module_symbols).insert(symbol);
                } else if (symrec.virtual_address != 0) {
                    stubbed_symbols.insert(symbol);
                } else {
                    unresolved_symbols.insert(symbol);
                }
                rel_is_resolved = symrec.virtual_address != 0;
                rel_value = rel_is_resolved ? symrec.virtual_address + addend : 0;
                break;
            }
            default:
                LOG_ERROR(Core_Linker, "{}: unknown bind type {}", module->name, sym_bind);
                ok = false;
                return;
            }
            break;
        }
        default:
            LOG_ERROR(Core_Linker, "{}: relocation type {:#x} isn't handled", module->name, type);
            ok = false;
            return;
        }

        if (rel_is_resolved) {
            std::memcpy(reinterpret_cast<void*>(rel_virtual_addr), &rel_value, sizeof(rel_value));
            // A stub's address is written but not applied: a later pass may find the function.
            if (module->TestRelaBit(bit_idx)) {
                applied++;
            }
        }
    });
    if (ok) {
        LOG_INFO(Core_Linker,
                 "{}: {} relocations applied, {} imports resolved ({} HLE, {} from modules), {} "
                 "stubbed, {} not resolved",
                 module->name, applied, from_hle_symbols.size() + from_module_symbols.size(),
                 from_hle_symbols.size(), from_module_symbols.size(), stubbed_symbols.size(),
                 unresolved_symbols.size());
    }
    return ok;
}

bool Linker::Resolve(const std::string& name, Loader::SymbolType sym_type, Module* m,
                     Loader::SymbolRecord* return_info, bool* from_hle) {
    if (from_hle) {
        *from_hle = false;
    }
    const auto ids = Common::SplitString(name, '#');
    const LibraryInfo* library = nullptr;
    const ModuleInfo* module = nullptr;
    if (ids.size() == 3) {
        library = m->FindLibrary(ids[1]);
        module = m->FindModule(ids[2]);
    } else if (ids.size() == 1 && sym_type == Loader::SymbolType::NoType) {
        LOG_DEBUG(Core_Linker, "NoType export {}", name);
        library = m->FindLibrary("");
        module = m->FindModule("");
    }
    // shadPS4 asserts here, and reads past the name's parts if it has two.
    if (!library || !module) {
        return_info->virtual_address = 0;
        return_info->symbol.name = ids.empty() ? name : ids.at(0);
        LOG_ERROR(Core_Linker, "Not Resolved {}", name);
        return false;
    }

    Loader::SymbolResolver sr{};
    sr.name = ids.at(0);
    sr.library = library->name;
    sr.library_version = library->version;
    sr.module = module->name;
    sr.type = sym_type;

    const auto* record = m_hle_symbols.FindSymbol(sr);
    if (record) {
        *return_info = *record;
        Core::Devtools::Widget::ModuleList::AddModule(sr.library);
        if (from_hle) {
            *from_hle = true;
        }
        return true;
    }

    // Check if it an exported function from one of our loaded libraries
    for (const auto& mod : m_modules) {
        if (!std::ranges::contains(mod->GetExportLibs(), *library) ||
            !std::ranges::contains(mod->GetExportModules(), *module)) {
            continue;
        }
        if (mod->export_sym.GetSize() == 0) {
            continue;
        }
        record = mod->export_sym.FindSymbol(sr);
        if (record) {
            *return_info = *record;
            return_info->virtual_address =
                ExceptionLog::Hook(sr.name, return_info->virtual_address);
            return true;
        }
    }

    return_info->symbol = sr;
    const auto aeronid = AeroLib::FindByNid(sr.name.c_str());
    if (sym_type == Loader::SymbolType::Object) {
        return_info->symbol.nidName = aeronid ? aeronid->name : "Unknown object";
        return_info->virtual_address = 0;
    } else if (aeronid) {
        return_info->symbol.nidName = aeronid->name;
        return_info->virtual_address = AeroLib::GetStub(aeronid->nid);
    } else {
        return_info->virtual_address = AeroLib::GetStub(sr.name.c_str());
        return_info->symbol.nidName = "Unknown !!!";
    }
    // shadPS4 doesn't warn for libc and libSceFios2, which its sysmodule loads on PS4. PS5 games
    // bring libc with them, and have no libSceFios2.
    LOG_WARNING(Core_Linker, "Linker: Stub resolved {} as {} (lib: {}, mod: {})", sr.name,
                return_info->symbol.nidName, library->name, module->name);
    return false;
}

void* Linker::TlsGetAddr(u64 module_index, u64 offset) {
    std::scoped_lock lk{mutex};

    DtvEntry* dtv_table = GetTcbBase()->tcb_dtv;
    if (dtv_table[0].counter != dtv_generation_counter) {
        // Generation counter changed, a dynamic module was either loaded or unloaded.
        const u32 old_num_dtvs = dtv_table[1].counter;
        ASSERT_MSG(max_tls_index > old_num_dtvs, "Module unloading unsupported");
        // Module was loaded, increase DTV table size.
        DtvEntry* new_dtv_table = new DtvEntry[max_tls_index + 2]{};
        std::memcpy(new_dtv_table + 2, dtv_table + 2, old_num_dtvs * sizeof(DtvEntry));
        new_dtv_table[0].counter = dtv_generation_counter;
        new_dtv_table[1].counter = max_tls_index;
        delete[] dtv_table;

        // Update TCB pointer.
        GetTcbBase()->tcb_dtv = new_dtv_table;
        dtv_table = new_dtv_table;
    }

    // shadPS4 reads past the table for an ID that isn't a module's.
    ASSERT_MSG(module_index > 0 && module_index <= dtv_table[1].counter,
               "TLS module ID {} isn't a module's", module_index);
    u8* addr = dtv_table[module_index + 1].pointer;
    if (!addr) {
        // Module was just loaded by above code. Allocate TLS block for it.
        // shadPS4 takes the module at position ID - 1, which is the right one only while every
        // module before it has TLS.
        const auto it = std::ranges::find_if(m_modules, [module_index](const auto& module) {
            return module->tls.modid == module_index;
        });
        ASSERT_MSG(it != m_modules.end(), "No module has TLS module ID {}", module_index);
        Module* module = it->get();
        const u32 init_image_size = module->tls.init_image_size;
        u8* dest{};
        if (heap_api && heap_api->heap_malloc) {
            dest = reinterpret_cast<u8*>(heap_api->heap_malloc(module->tls.image_size));
        } else {
            dest = reinterpret_cast<u8*>(std::malloc(module->tls.image_size));
        }
        const u8* src = reinterpret_cast<const u8*>(module->tls.image_virtual_addr);
        std::memcpy(dest, src, init_image_size);
        std::memset(dest + init_image_size, 0, module->tls.image_size - init_image_size);
        dtv_table[module_index + 1].pointer = dest;
        addr = dest;
    }
    return addr + offset;
}

void* Linker::AllocateTlsForThread(bool is_primary) {
    static constexpr size_t TcbSize = 0x40;
    static constexpr size_t TlsAllocAlign = 0x20;
    const size_t total_tls_size = Common::AlignUp(static_tls_size, TlsAllocAlign) + TcbSize;

    // If sceKernelMapNamedFlexibleMemory is being called from libkernel and addr = 0
    // it automatically places mappings in system reserved area instead of managed.
    // Since the system reserved area already has a mapping in it, this address is slightly higher.
    static constexpr VAddr KernelAllocBase = 0x881000000ULL;

    // The kernel module has a few different paths for TLS allocation.
    // For SDK < 1.7 it allocates both main and secondary thread blocks using libc mspace/malloc.
    // In games compiled with newer SDK, the main thread gets mapped from flexible memory,
    // with addr = 0, so system managed area. Here we will only implement the latter.
    void* addr_out{reinterpret_cast<void*>(KernelAllocBase)};
    if (is_primary && primary_tls == nullptr) {
        const size_t tls_aligned = Common::AlignUp(total_tls_size, 16_KB);
        // TODO: shadPS4 calls sceKernelMapNamedFlexibleMemory, with libkernel's memory functions.
        const s32 ret =
            memory->MapMemory(&addr_out, KernelAllocBase, tls_aligned, MemoryProt::CpuReadWrite,
                              MemoryMapFlags::NoFlags, VMAType::Flexible, "SceKernelPrimaryTcbTls");
        if (ret != 0) {
            LOG_ERROR(Core_Linker, "Unable to allocate TLS+TCB for the primary thread: {:#x}", ret);
            return nullptr;
        }
        primary_tls = addr_out;
        primary_tls_size = tls_aligned;
    } else {
        if (heap_api && heap_api->heap_malloc) {
            addr_out = heap_api->heap_malloc(total_tls_size);
        } else {
            addr_out = std::malloc(total_tls_size);
        }
    }
    return addr_out;
}

void Linker::FreeTlsForNonPrimaryThread(void* pointer) {
    if (heap_api && heap_api->heap_free) {
        heap_api->heap_free(pointer);
    } else {
        std::free(pointer);
    }
}

void Linker::FreePrimaryTls() {
    if (primary_tls != nullptr) {
        memory->UnmapMemory(reinterpret_cast<VAddr>(primary_tls), primary_tls_size);
        primary_tls = nullptr;
        primary_tls_size = 0;
    }
}

} // namespace Core
