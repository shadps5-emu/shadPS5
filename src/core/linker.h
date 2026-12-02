// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's linker.h: loading and finding modules. The memory manager is
//               given to it, and loading reports failure instead of asserting. The game's own
//               modules that the eboot needs are loaded with it, as the PS5's kernel does.
//               Relocations are checked before they're written.

#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "core/module.h"

namespace Core {

class MemoryManager;

// TODO: ProsperoKernelMemParam and ProsperoProcParam, with the PS5's layout, once the memory params
// are used. EntryParams and HeapAPI, with running the game.

class Linker {
public:
    explicit Linker(MemoryManager* memory);
    ~Linker();

    Loader::SymbolsResolver& GetHLESymbols() {
        return m_hle_symbols;
    }

    // TODO: GetProcParam, with ProsperoProcParam.

    Module* GetModule(s32 index) const {
        if (index >= 0 && index < static_cast<s32>(m_modules.size())) {
            return m_modules.at(index).get();
        }
        return nullptr;
    }

    u32 FindByName(const std::filesystem::path& name) const {
        for (u32 i = 0; i < m_modules.size(); i++) {
            if (name == m_modules[i]->file) {
                return i;
            }
        }
        return -1;
    }

    u32 MaxTlsIndex() const {
        return max_tls_index;
    }

    // Relocates every module. False if one has a relocation that can't be applied.
    // TODO: shadPS4 takes the linker's mutex here, once modules are loaded while the game runs.
    bool RelocateAllImports();

    /**
     * Finds an imported symbol: in the HLE libraries, then in the loaded modules' exports.
     *
     * @param from_hle Set to whether it was found in the HLE libraries
     *
     * @returns False if it isn't found. A function then gets a stub's address, an object 0.
     */
    bool Resolve(const std::string& name, Loader::SymbolType type, Module* module,
                 Loader::SymbolRecord* return_info, bool* from_hle = nullptr);

    // TODO: GenerationCounter, StaticTlsSize, TlsGetAddr, AllocateTlsForThread and
    // FreeTlsForNonPrimaryThread, with TLS. RelocateAnyImports, with loading modules while the game
    // runs. LoadLibcInternal, SetHeapAPI, LoadAndStartModule, Execute and
    // DebugDump, with running the game.

    /**
     * Loads a module.
     *
     * @param elf_name   Its guest path, such as /app0/eboot.bin
     * @param is_dynamic Loaded while the game runs, not with the eboot
     *
     * @returns The module's ID, or -1 if it can't be loaded.
     */
    s32 LoadModule(const std::filesystem::path& elf_name, bool is_dynamic = false);

    /**
     * Loads the game's modules that the loaded modules need (DT_NEEDED), from /app0/sce_module
     * or else /app0, and the ones those need. Needed modules the game doesn't have are left to
     * HLE, and libkernel always is.
     *
     * @returns False if a module the game has can't be loaded.
     */
    bool LoadNeededModules();
    Module* FindByAddress(VAddr address);

    /**
     * Applies the module's relocations: imports that resolve, and the rest. Each is applied once,
     * so imports that didn't resolve can be on a later call.
     *
     * @returns False if a relocation is outside the module, names a symbol that isn't in the
     *          symbol table, or is of a type that isn't handled.
     */
    bool Relocate(Module* module);

private:
    MemoryManager* memory;
    std::mutex mutex;
    u32 max_tls_index{};
    u32 num_static_modules{};
    std::vector<std::unique_ptr<Module>> m_modules;
    Loader::SymbolsResolver m_hle_symbols{};
};

} // namespace Core
