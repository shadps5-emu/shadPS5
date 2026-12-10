// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's module.h. Loading reports failure instead of asserting, and a
//               module gives its memory back when it goes. PS5 dynamic info.
//               No trampoline, Start, kernel module info queries or system modules yet.
//   2026-12-08  GetTrampolineSize, for the devtools.
//   2026-12-10  A module's EH frames: eh_frame_addr and eh_frame_size, as in shadPS4.

#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "common/types.h"
#include "core/loader/elf.h"
#include "core/loader/symbols_resolver.h"

namespace Core {

static constexpr size_t SCE_DBG_MAX_NAME_LENGTH = 256;
static constexpr size_t SCE_DBG_MAX_SEGMENTS = 4;
static constexpr size_t SCE_DBG_NUM_FINGERPRINT = 20;

struct ProsperoKernelModuleSegmentInfo {
    VAddr address;
    u32 size;
    s32 prot;
};

struct ProsperoKernelModuleInfo {
    u64 st_size = sizeof(ProsperoKernelModuleInfo);
    std::array<char, SCE_DBG_MAX_NAME_LENGTH> name;
    std::array<ProsperoKernelModuleSegmentInfo, SCE_DBG_MAX_SEGMENTS> segments;
    u32 num_segments;
    std::array<u8, SCE_DBG_NUM_FINGERPRINT> fingerprint;
};

// TODO: ProsperoKernelModuleInfoEx, with the kernel's module queries.

struct ModuleInfo {
    bool operator==(const ModuleInfo& other) const {
        return name == other.name;
    }
    std::string name;
    union {
        u64 value;
        struct {
            u32 name_offset;
            u8 version_minor;
            u8 version_major;
            u16 id;
        };
    };
    std::string enc_id;
};

struct LibraryInfo {
    bool operator==(const LibraryInfo& other) const {
        return version == other.version && name == other.name;
    }
    std::string name;
    union {
        u64 value;
        struct {
            u32 name_offset;
            u16 version;
            u16 id;
        };
    };
    std::string enc_id;
};

struct ThreadLocalImage {
    u32 align;
    u32 image_size;
    u32 offset;
    u32 modid;
    VAddr image_virtual_addr;
    u32 init_image_size;
};

// PS4 modules keep their tables in PT_SCE_DYNLIBDATA and point at them with DT_SCE_* offsets. PS5
// modules use the standard tags, whose addresses are in the loaded image
struct DynamicModuleInfo {
    void* hash_table = nullptr;
    u64 hash_table_size = 0;

    char* str_table = nullptr;
    u64 str_table_size = 0;

    elf_symbol* symbol_table = nullptr;
    u64 symbol_table_total_size = 0;
    u64 symbol_table_entries_size = 0;

    u64 init_virtual_addr = 0;
    u64 fini_virtual_addr = 0;
    u64 pltgot_virtual_addr = 0;
    u64 init_array_virtual_addr = 0;
    u64 fini_array_virtual_addr = 0;
    u64 preinit_array_virtual_addr = 0;
    u64 init_array_size = 0;
    u64 fini_array_size = 0;
    u64 preinit_array_size = 0;

    elf_relocation* jmp_relocation_table = nullptr;
    u64 jmp_relocation_table_size = 0;
    s64 jmp_relocation_type = 0;

    elf_relocation* relocation_table = nullptr;
    u64 relocation_table_size = 0;
    u64 relocation_table_entries_size = 0;
    u64 relative_relocation_count = 0; // DT_RELACOUNT

    u64 debug = 0;
    u64 textrel = 0;
    u64 flags = 0;

    std::vector<const char*> needed;
    std::vector<ModuleInfo> import_modules;
    std::vector<ModuleInfo> export_modules;
    std::vector<LibraryInfo> import_libs;
    std::vector<LibraryInfo> export_libs;

    std::string filename;
    std::string so_name; // DT_SONAME
};

class MemoryManager;

class Module {
public:
    /**
     * Loads the module into the guest's memory and reads its dynamic info.
     *
     * @param max_tls_index The last TLS module ID handed out; a module with TLS takes the next.
     *
     * Check IsValid(): a module that can't be loaded has given back all memory it took.
     */
    explicit Module(Core::MemoryManager* memory, const std::filesystem::path& file,
                    std::unique_ptr<Core::FileSys::IFile> handle, u32& max_tls_index, s32 id);
    // Unmaps the module.
    ~Module();

    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    VAddr GetBaseAddress() const noexcept {
        return base_virtual_addr;
    }

    VAddr GetEntryAddress() const noexcept {
        return base_virtual_addr + elf.GetElfEntry();
    }

    ProsperoKernelModuleInfo GetModuleInfo() const noexcept {
        return info;
    }

    bool IsValid() const noexcept {
        return base_virtual_addr != 0;
    }

    bool IsSharedLib() const noexcept {
        return elf.IsSharedLib();
    }

    // TODO: IsSystemLib, once there are system modules to load.

    template <typename T = VAddr>
    T GetProcParam() const noexcept {
        return reinterpret_cast<T>(proc_param_virtual_addr);
    }

    template <typename T = VAddr>
    T GetModuleParam() const noexcept {
        return reinterpret_cast<T>(module_param_virtual_addr);
    }

    std::span<const ModuleInfo> GetImportModules() const {
        return dynamic_info.import_modules;
    }

    std::span<const ModuleInfo> GetExportModules() const {
        return dynamic_info.export_modules;
    }

    std::span<const LibraryInfo> GetImportLibs() const {
        return dynamic_info.import_libs;
    }

    std::span<const LibraryInfo> GetExportLibs() const {
        return dynamic_info.export_libs;
    }

    void ForEachRelocation(auto&& func) {
        for (u32 i = 0; i < dynamic_info.relocation_table_size / sizeof(elf_relocation); i++) {
            func(&dynamic_info.relocation_table[i], i, false);
        }
        for (u32 i = 0; i < dynamic_info.jmp_relocation_table_size / sizeof(elf_relocation); i++) {
            func(&dynamic_info.jmp_relocation_table[i], i, true);
        }
    }

    void SetRelaBit(u32 index) {
        rela_bits[index >> 3] |= (1 << (index & 7));
    }

    bool TestRelaBit(u32 index) const {
        return (rela_bits[index >> 3] >> (index & 7)) & 1;
    }

    // Whether the offset identifies executable mapped memory belonging to this module.
    bool IsExecutable(u64 offset) const;

    // Calls DT_INIT. The caller must validate the address and arrange guest thread state.
    s32 Start(u64 args, const void* argp, void* param);

    bool LoadModuleToMemory(u32& max_tls_index);
    bool LoadDynamicInfo();
    bool LoadSymbols();

    // Whether [offset, offset + size) of the module is on one range of mapped pages.
    bool IsMapped(u64 offset, u64 size) const;

    // The size of the area after the module where the instruction patcher puts trampolines.
    static u64 GetTrampolineSize();

    // TODO: FindByName, with libc internal's LLE (it needs the NID hash).
    void* FindByNid(std::string_view nid);

    // TODO: GetModuleInfoEx, with the kernel's module queries.
    const ModuleInfo* FindModule(std::string_view id);
    const LibraryInfo* FindLibrary(std::string_view id);

public:
    Core::MemoryManager* memory;
    std::filesystem::path file;
    std::string name;
    Loader::Elf elf;
    s32 id{};
    u64 aligned_base_size{};
    VAddr base_virtual_addr{};
    VAddr proc_param_virtual_addr{};
    VAddr module_param_virtual_addr{};
    std::string interpreter_path{};
    std::string comment{};
    VAddr eh_frame_hdr_addr{};
    u32 eh_frame_hdr_size{};
    VAddr eh_frame_addr{};
    u32 eh_frame_size{};
    DynamicModuleInfo dynamic_info{};
    std::vector<u8> m_dynamic;
    std::vector<u8> m_dynamic_data;
    Loader::SymbolsResolver export_sym;
    Loader::SymbolsResolver import_sym;
    ThreadLocalImage tls{};
    ProsperoKernelModuleInfo info{};
    std::vector<u8> rela_bits;
    // The module's mapped pages, as offsets in it.
    std::vector<std::pair<u64, u64>> mapped_pages;

private:
    void Unload();
};

} // namespace Core
