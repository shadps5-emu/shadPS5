// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's linker.h: loading and finding modules. The memory manager is
//               given to it, and loading reports failure instead of asserting. The game's own
//               modules that the eboot needs are loaded with it, as the PS5's kernel does.
//               Relocations are checked before they're written.
//   2026-11-24  shadPS4's TLS: static TLS, the DTV and TLS blocks. The linker is a singleton
//               again, with Reset for each game.
//   2026-12-08  WithModules, for the devtools.
//   2026-12-10  DescribeAddress, as the playground's crash report had it.

#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>
#include "core/module.h"

namespace Libraries::Kernel {
struct Pthread;
}

namespace Core {

class MemoryManager;

// TODO: ProsperoKernelMemParam and ProsperoProcParam, with the PS5's layout, once the memory params
// are used.

struct EntryParams {
    int argc;
    u32 padding;
    const char* argv[33];
    VAddr entry_addr;
};

struct HeapAPI {
    PS5_SYSV_ABI void* (*heap_malloc)(u64);
    PS5_SYSV_ABI void (*heap_free)(void*);
    PS5_SYSV_ABI void* (*heap_calloc)(u64, u64);
    PS5_SYSV_ABI void* (*heap_realloc)(void*, u64);
    PS5_SYSV_ABI void* (*heap_memalign)(u64, u64);
    PS5_SYSV_ABI s32 (*heap_posix_memalign)(void**, u64, u64);
    PS5_SYSV_ABI s32 (*heap_reallocalign)(void*, u64, u64);
    PS5_SYSV_ABI s32 (*heap_malloc_stats)(void*);
    PS5_SYSV_ABI s32 (*heap_malloc_stats_fast)(void*);
    PS5_SYSV_ABI u64 (*heap_malloc_usable_size)(void*);
};

using AppHeapAPI = HeapAPI*;

class Linker {
public:
    explicit Linker();
    ~Linker();

    // Unloads every module and forgets the HLE libraries and TLS state, for the next game.
    void Reset();

    Loader::SymbolsResolver& GetHLESymbols() {
        return m_hle_symbols;
    }

    void* GetProcParam() const {
        return m_modules.empty() ? nullptr : m_modules[0]->GetProcParam<void*>();
    }

    Module* GetModule(s32 index) const {
        if (index >= 0 && index < static_cast<s32>(m_modules.size())) {
            return m_modules.at(index).get();
        }
        return nullptr;
    }

    // Calls func with the loaded modules, holding the linker's lock so none is loaded or unloaded
    // meanwhile. func mustn't call what takes the lock.
    template <typename Func>
    decltype(auto) WithModules(Func&& func) {
        std::scoped_lock lk{mutex};
        return func(static_cast<const std::vector<std::unique_ptr<Module>>&>(m_modules));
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

    u32 GenerationCounter() const {
        return dtv_generation_counter;
    }

    size_t StaticTlsSize() const noexcept {
        return static_tls_size;
    }

    // Relocates every module. False if one has a relocation that can't be applied.
    // TODO: shadPS4 takes the linker's mutex here, once modules are loaded while the game runs.
    bool RelocateAllImports();

    // Starts each dependent module once, after its dependencies when possible.
    // The caller must set up the guest thread and relocate the modules first.
    bool StartAllModules();

    // Starts the loaded executable on the first guest pthread.
    Libraries::Kernel::Pthread* Execute(const std::vector<std::string>& args);

    const EntryParams& GetEntryParams() const {
        return entry_params;
    }

    // Read after the first guest thread has been joined.
    bool StartupFailed() const {
        return startup_failed;
    }

    /**
     * Finds an imported symbol: in the HLE libraries, then in the loaded modules' exports.
     *
     * @param from_hle Set to whether it was found in the HLE libraries
     *
     * @returns False if it isn't found. A function then gets a stub's address, an object 0.
     */
    bool Resolve(const std::string& name, Loader::SymbolType type, Module* module,
                 Loader::SymbolRecord* return_info, bool* from_hle = nullptr);

    void SetHeapAPI(void* func[]) {
        heap_api = reinterpret_cast<AppHeapAPI>(func);
    }

    void AdvanceGenerationCounter() noexcept {
        dtv_generation_counter++;
    }

    void* TlsGetAddr(u64 module_index, u64 offset);
    void* AllocateTlsForThread(bool is_primary);
    void FreeTlsForNonPrimaryThread(void* pointer);

    // Whether the TLS block is the primary thread's, which is flexible memory, not the heap's.
    bool IsPrimaryTls(const void* pointer) const {
        return pointer != nullptr && pointer == primary_tls;
    }
    // Unmaps the primary thread's TLS block. shadPS4 frees it as heap memory.
    void FreePrimaryTls();

    // TODO: RelocateAnyImports, with loading modules while the game runs. LoadLibcInternal,
    // LoadAndStartModule, Execute and DebugDump, with running the game.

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
    // "eboot.bin+0x1234" for an address in a module, empty otherwise.
    std::string DescribeAddress(VAddr address);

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
    u32 dtv_generation_counter{1};
    size_t static_tls_size{};
    u32 max_tls_index{};
    u32 num_static_modules{};
    AppHeapAPI heap_api{};
    void* primary_tls{};
    u64 primary_tls_size{};
    std::vector<std::unique_ptr<Module>> m_modules;
    std::unordered_set<Module*> started_modules;
    std::vector<std::string> entry_args;
    EntryParams entry_params{};
    bool startup_failed = false;
    Loader::SymbolsResolver m_hle_symbols{};
};

} // namespace Core
