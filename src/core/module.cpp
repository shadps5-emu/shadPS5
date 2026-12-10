// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's module.cpp. A module that can't be loaded is reported and its memory
//               given back, instead of asserting; its segments, TLS, params and dynamic info must
//               lie inside the module. Segments are placed on 16 KiB pages. PS5 modules'
//               no-access segments stay accessible, and their dynamic info uses the standard tags
//               No trampoline, CPU patches, EH frame decoding or memory patches yet.
//               Symbols must name a library and module the module has, and lie inside it.
//   2026-12-05  The guest's fs accesses are patched where the host needs it, with shadPS4's
//               trampoline area after each module.
//   2026-12-06  The module info reports a segment's CPU protection, not its ELF flags.
//   2026-12-08  GetTrampolineSize, for the devtools.
//   2026-12-10  The EH frame header is decoded (shadPS4's Dwarf), once the segments are loaded and
//               only if it lies inside them, for the frames' address and size.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fmt/format.h>
#include "common/alignment.h"
#include "common/arch.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "core/aerolib/aerolib.h"
#include "core/cpu_patches.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/loader/dwarf.h"
#include "core/memory.h"
#include "core/module.h"

namespace Core {

static constexpr u64 ExecutableLoadBase = 0x400000;
static constexpr u64 GameModuleLoadBase = 0x80000000;
// TODO: SystemModuleLoadBase (0x800000000), once there are system modules.

// Neither a module nor any of its parts can be bigger than a PS5 game's memory.
static constexpr u64 MaxModuleSize = GUEST_MEMORY_BUDGET;
#ifdef ARCH_X86_64
// After each module, for the code that patched instructions jump to.
static constexpr u64 TrampolineSize = 8_MB;
#else
static constexpr u64 TrampolineSize = 0;
#endif

// The standard dynamic tags that PS5 modules use in place of the DT_SCE_* ones.
static constexpr s64 DT_PLTRELSZ = 0x00000002;
static constexpr s64 DT_PLTGOT = 0x00000003;
static constexpr s64 DT_HASH = 0x00000004;
static constexpr s64 DT_STRTAB = 0x00000005;
static constexpr s64 DT_SYMTAB = 0x00000006;
static constexpr s64 DT_RELASZ = 0x00000008;
static constexpr s64 DT_RELAENT = 0x00000009;
static constexpr s64 DT_STRSZ = 0x0000000a;
static constexpr s64 DT_SYMENT = 0x0000000b;
static constexpr s64 DT_SONAME = 0x0000000e;
static constexpr s64 DT_PLTREL = 0x00000014;
static constexpr s64 DT_JMPREL = 0x00000017;
static constexpr s64 DT_RELACOUNT = 0x6ffffff9;

static u64 GetAlignedSize(const elf_program_header& phdr) {
    return (phdr.p_align != 0 ? (phdr.p_memsz + (phdr.p_align - 1)) & ~(phdr.p_align - 1)
                              : phdr.p_memsz);
}

// No alignment, or a power of two.
static bool IsValidAlignment(u64 align) {
    return align == 0 || std::has_single_bit(align);
}

// The pages the segment is on, as offsets in the module. Segments needn't start on a page: a PS5
// module's segments can share pages. Empty if the segment is too big or its alignment isn't a
// power of two.
static std::pair<u64, u64> GetPages(const elf_program_header& phdr) {
    if (phdr.p_memsz > MaxModuleSize || !IsValidAlignment(phdr.p_align) ||
        phdr.p_align > MaxModuleSize || phdr.p_vaddr > MaxModuleSize) {
        return {};
    }
    return {Common::AlignDown(phdr.p_vaddr, GUEST_PAGE_SIZE),
            Common::AlignUp(phdr.p_vaddr + GetAlignedSize(phdr), GUEST_PAGE_SIZE)};
}

static bool IsLoadable(const elf_program_header& phdr) {
    return phdr.p_memsz != 0 && (phdr.p_type == PT_LOAD || phdr.p_type == PT_SCE_RELRO);
}

static std::string EncodeId(u64 nVal) {
    std::string enc;
    static constexpr std::string_view codes =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";
    if (nVal < 0x40u) {
        enc += codes[nVal];
    } else {
        if (nVal < 0x1000u) {
            enc += codes[static_cast<u16>(nVal >> 6u) & 0x3fu];
            enc += codes[nVal & 0x3fu];
        } else {
            enc += codes[static_cast<u16>(nVal >> 12u) & 0x3fu];
            enc += codes[static_cast<u16>(nVal >> 6u) & 0x3fu];
            enc += codes[nVal & 0x3fu];
        }
    }
    return enc;
}

Module::Module(Core::MemoryManager* memory_, const std::filesystem::path& file_,
               std::unique_ptr<Core::FileSys::IFile> handle, u32& max_tls_index, s32 id_)
    : memory{memory_}, file{file_}, name{file.filename().string()}, id{id_} {
    elf.Open(std::move(handle));
    if (!elf.IsElfFile()) {
        LOG_ERROR(Core_Linker, "{} is not a module", name);
        return;
    }
    if (!LoadModuleToMemory(max_tls_index) || !LoadDynamicInfo() || !LoadSymbols()) {
        Unload();
    }
}

Module::~Module() {
    Unload();
}

void Module::Unload() {
    if (base_virtual_addr != 0) {
#ifdef ARCH_X86_64
        UnregisterPatchModule(std::bit_cast<void*>(base_virtual_addr));
#endif
        memory->UnmapMemory(base_virtual_addr, aligned_base_size + TrampolineSize);
        base_virtual_addr = 0;
    }
}

bool Module::LoadModuleToMemory(u32& max_tls_index) {
    // Retrieve elf header and program header
    const auto elf_header = elf.GetElfHeader();
    const auto elf_pheader = elf.GetProgramHeader();

    // Check where the segments go, before anything is mapped.
    u64 base_size = 0;
    std::vector<std::pair<u64, u64>> segment_ranges;
    for (u16 i = 0; i < elf_header.e_phnum; i++) {
        const auto& phdr = elf_pheader[i];
        if (!IsLoadable(phdr)) {
            continue;
        }
        const auto [first_page, end_page] = GetPages(phdr);
        if (end_page == 0 || end_page > MaxModuleSize) {
            LOG_ERROR(Core_Linker, "{}: segment {} is too big or wrongly aligned", name, i);
            return false;
        }
        if (phdr.p_filesz > phdr.p_memsz) {
            LOG_ERROR(Core_Linker, "{}: segment {} has more data than room for it", name, i);
            return false;
        }
        // Segments may share a page, but not bytes.
        const u64 end = phdr.p_vaddr + phdr.p_memsz;
        for (const auto& [other_start, other_end] : segment_ranges) {
            if (phdr.p_vaddr < other_end && other_start < end) {
                LOG_ERROR(Core_Linker, "{}: segment {} overlaps another one", name, i);
                return false;
            }
        }
        segment_ranges.emplace_back(phdr.p_vaddr, end);
        base_size = std::max(base_size, phdr.p_vaddr + GetAlignedSize(phdr));
    }
    if (base_size == 0) {
        LOG_ERROR(Core_Linker, "{} has nothing to load", name);
        return false;
    }
    aligned_base_size = Common::AlignUp(base_size, GUEST_PAGE_SIZE);
    if (elf.GetElfEntry() >= aligned_base_size) {
        LOG_ERROR(Core_Linker, "{}: the entry point {:#x} is outside the module", name,
                  elf.GetElfEntry());
        return false;
    }
    // Whether [vaddr, vaddr + size) is inside the module.
    const auto in_module = [this](u64 vaddr, u64 size) {
        return vaddr <= aligned_base_size && size <= aligned_base_size - vaddr;
    };

    // Reserve memory area for module
    const bool is_executable =
        elf_header.e_type == ET_SCE_EXEC || elf_header.e_type == ET_SCE_DYNEXEC;
    const u64 load_base = is_executable ? ExecutableLoadBase : GameModuleLoadBase;
    void** out_addr = reinterpret_cast<void**>(&base_virtual_addr);
    s32 result =
        memory->MapMemory(out_addr, load_base, aligned_base_size + TrampolineSize,
                          MemoryProt::NoAccess, MemoryMapFlags::NoFlags, VMAType::Reserved, name);
    if (result != PROSPERO_OK) {
        LOG_ERROR(Core_Linker, "Failed to reserve memory for module {}", name);
        base_virtual_addr = 0;
        return false;
    }
    LOG_INFO(Core_Linker, "Loading module {} to {}", name, fmt::ptr(*out_addr));

#ifdef ARCH_X86_64
    // Initialize trampoline generator.
    VAddr trampoline_vaddr = base_virtual_addr + aligned_base_size;
    void* trampoline_addr = std::bit_cast<void*>(trampoline_vaddr);
    result = memory->MapMemory(&trampoline_addr, trampoline_vaddr, TrampolineSize,
                               MemoryProt::CpuReadWrite | MemoryProt::CpuExec,
                               MemoryMapFlags::Fixed, VMAType::Code, name);
    if (result != PROSPERO_OK) {
        LOG_ERROR(Core_Linker, "Failed to map trampoline area for module {}", name);
        return false;
    }
    RegisterPatchModule(*out_addr, aligned_base_size, trampoline_addr, TrampolineSize);
#endif

    LOG_INFO(Core_Linker, "======== Load Module to Memory ========");
    LOG_INFO(Core_Linker, "base_virtual_addr ......: {:#018x}", base_virtual_addr);
    LOG_INFO(Core_Linker, "base_size ..............: {:#018x}", base_size);
    LOG_INFO(Core_Linker, "aligned_base_size ......: {:#018x}", aligned_base_size);

    // The pages mapped so far, as offsets in the module. A page that two segments share is mapped
    // for the first one.
    mapped_pages.clear();
    const auto map_pages = [&](const elf_program_header& phdr, MemoryProt prot, VMAType type) {
        const auto [first_page, end_page] = GetPages(phdr);
        u64 at = first_page;
        while (at < end_page) {
            const auto mapped = std::ranges::find_if(mapped_pages, [at](const auto& range) {
                return range.first <= at && at < range.second;
            });
            if (mapped != mapped_pages.end()) {
                at = mapped->second;
                continue;
            }
            u64 piece_end = end_page;
            for (const auto& [start, end] : mapped_pages) {
                if (start > at) {
                    piece_end = std::min(piece_end, start);
                }
            }
            void* piece_addr = std::bit_cast<void*>(base_virtual_addr + at);
            if (memory->MapMemory(&piece_addr, base_virtual_addr + at, piece_end - at, prot,
                                  MemoryMapFlags::Fixed, type, name) != PROSPERO_OK) {
                return false;
            }
            mapped_pages.emplace_back(at, piece_end);
            at = piece_end;
        }
        return true;
    };

    const auto add_segment = [&](const elf_program_header& phdr, bool do_map = true) {
        const VAddr segment_vaddr = base_virtual_addr + phdr.p_vaddr;
        const u64 segment_size = GetAlignedSize(phdr);
        auto prot = MemoryProt::NoAccess;
        if ((phdr.p_flags & PF_READ) != 0) {
            prot |= MemoryProt::CpuRead;
        }
        if ((phdr.p_flags & PF_WRITE) != 0) {
            prot |= MemoryProt::CpuWrite;
        }
        if ((phdr.p_flags & PF_EXEC) != 0) {
            prot |= MemoryProt::CpuExec;
        }
        if (do_map) {
            auto segment_prot = prot;
            // TODO: system modules' segments are VMAType::Code.
            auto memory_type = VMAType::Flexible;
            // A PS5 module's no-access segment holds what the loader reads: the dynamic info and
            // its tables. We leave it as the module's memory is, readable, writable and
            // executable, and doesn't count it as flexible memory.
            if (segment_prot == MemoryProt::NoAccess && phdr.p_type == PT_LOAD && elf.IsNextGen()) {
                LOG_INFO(Core_Linker, "Segment at {:#x} has no access flags, left accessible",
                         segment_vaddr);
                segment_prot = MemoryProt::CpuReadWrite | MemoryProt::CpuExec;
                memory_type = VMAType::Code;
            }

            // Map module segments
            if (!map_pages(phdr, segment_prot, memory_type)) {
                LOG_ERROR(Core_Linker, "Failed to map segment at {:#x} for module {}",
                          segment_vaddr, name);
                return false;
            }
            if (!elf.TryLoadSegment(segment_vaddr, phdr.p_offset, phdr.p_filesz)) {
                LOG_ERROR(Core_Linker, "Unable to read segment at {:#x} of module {}",
                          segment_vaddr, name);
                return false;
            }
        }
        const bool ps5_loader_segment = elf.IsNextGen() && phdr.p_type == PT_LOAD &&
                                        (phdr.p_flags & (PF_READ | PF_WRITE | PF_EXEC)) == 0;
        if (elf.IsNextGen() && (phdr.p_type == PT_DYNAMIC || ps5_loader_segment)) {
            return true;
        }
        if (info.num_segments < info.segments.size()) {
            auto& segment = info.segments[info.num_segments++];
            segment.address = segment_vaddr;
            segment.prot = static_cast<s32>(prot);
            segment.size = segment_size;
        } else {
            LOG_WARNING(Core_Linker, "The info of module {} has no room for its segment at {:#x}",
                        name, segment_vaddr);
        }
        return true;
    };

    // Copies a segment that isn't mapped, in full.
    const auto read_segment = [this](const elf_program_header& phdr, std::vector<u8>& out) {
        if (phdr.p_filesz > MaxModuleSize) {
            return false;
        }
        out.resize(phdr.p_filesz);
        return elf.TryLoadSegment(std::bit_cast<VAddr>(out.data()), phdr.p_offset, phdr.p_filesz);
    };

    u64 patched_instructions = 0;
    for (u16 i = 0; i < elf_header.e_phnum; i++) {
        const auto header_type = elf.ElfPheaderTypeStr(elf_pheader[i].p_type);
        switch (elf_pheader[i].p_type) {
        case PT_LOAD:
        case PT_SCE_RELRO: {
            if (elf_pheader[i].p_memsz == 0) {
                LOG_ERROR(Core_Linker, "p_memsz==0 in type {}", header_type);
                continue;
            }

            const u64 segment_addr = elf_pheader[i].p_vaddr + base_virtual_addr;
            const u64 segment_file_size = elf_pheader[i].p_filesz;
            const u64 segment_memory_size = GetAlignedSize(elf_pheader[i]);
            const auto segment_mode = elf.ElfPheaderFlagsStr(elf_pheader[i].p_flags);
            LOG_INFO(Core_Linker, "program header = [{}] type = {}", i, header_type);
            LOG_INFO(Core_Linker, "segment_addr ..........: {:#018x}", segment_addr);
            LOG_INFO(Core_Linker, "segment_file_size .....: {:#018x}", segment_file_size);
            LOG_INFO(Core_Linker, "segment_memory_size ...: {:#018x}", segment_memory_size);
            LOG_INFO(Core_Linker, "segment_mode ..........: {}", segment_mode);

            if (!add_segment(elf_pheader[i])) {
                return false;
            }
#ifdef ARCH_X86_64
            if (elf_pheader[i].p_flags & PF_EXEC) {
                patched_instructions += PrePatchInstructions(segment_addr, segment_file_size);
            }
#endif
            break;
        }
        case PT_DYNAMIC:
            add_segment(elf_pheader[i], false);
            if (elf_pheader[i].p_filesz != 0) {
                if (!read_segment(elf_pheader[i], m_dynamic)) {
                    LOG_ERROR(Core_Linker, "Unable to read {} segment of module {}", header_type,
                              name);
                    return false;
                }
            } else {
                LOG_ERROR(Core_Linker, "p_filesz==0 in type {}", header_type);
            }
            break;
        case PT_SCE_DYNLIBDATA:
            if (elf_pheader[i].p_filesz != 0) {
                if (!read_segment(elf_pheader[i], m_dynamic_data)) {
                    LOG_ERROR(Core_Linker, "Unable to read {} segment of module {}", header_type,
                              name);
                    return false;
                }
            } else {
                LOG_ERROR(Core_Linker, "p_filesz==0 in type {}", header_type);
            }
            break;
        case PT_TLS: {
            const u64 image_size = GetAlignedSize(elf_pheader[i]);
            if (!IsValidAlignment(elf_pheader[i].p_align) || elf_pheader[i].p_align > UINT32_MAX ||
                image_size > UINT32_MAX || image_size < elf_pheader[i].p_memsz ||
                !in_module(elf_pheader[i].p_vaddr, image_size)) {
                LOG_ERROR(Core_Linker, "{}: the TLS image is outside the module", name);
                return false;
            }
            // only the part of the file data that is in the image initializes it.
            tls.init_image_size = std::min(elf_pheader[i].p_filesz, image_size);
            tls.align = elf_pheader[i].p_align;
            tls.image_virtual_addr = elf_pheader[i].p_vaddr + base_virtual_addr;
            tls.image_size = image_size;
            tls.modid = ++max_tls_index;
            LOG_INFO(Core_Linker, "TLS virtual address = {:#x}", tls.image_virtual_addr);
            LOG_INFO(Core_Linker, "TLS image size      = {}", tls.image_size);
            break;
        }
        case PT_SCE_PROCPARAM:
            // one, inside the module.
            if (proc_param_virtual_addr != 0 || elf_pheader[i].p_vaddr >= aligned_base_size) {
                LOG_ERROR(Core_Linker, "{}: a second PROCPARAM, or one outside the module", name);
                return false;
            }
            proc_param_virtual_addr = elf_pheader[i].p_vaddr + base_virtual_addr;
            break;
        case PT_SCE_MODULE_PARAM:
            if (elf_pheader[i].p_vaddr >= aligned_base_size) {
                LOG_ERROR(Core_Linker, "{}: the module param is outside the module", name);
                return false;
            }
            module_param_virtual_addr = elf_pheader[i].p_vaddr + base_virtual_addr;
            break;
        case PT_INTERP: {
            if (elf_pheader[i].p_filesz != 0) {
                interpreter_path.resize(elf_pheader[i].p_filesz);
                if (!elf.TryLoadSegment(std::bit_cast<VAddr>(interpreter_path.data()),
                                        elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                    LOG_WARNING(Core_Linker, "Unable to read {} segment of module {}", header_type,
                                name);
                    interpreter_path.clear();
                    break;
                }
                while (!interpreter_path.empty() && interpreter_path.back() == '\0') {
                    interpreter_path.pop_back();
                }
                LOG_INFO(Core_Linker, "Module interpreter: '{}'", interpreter_path);
            }
            break;
        }
        case PT_SCE_COMMENT: {
            if (elf_pheader[i].p_filesz != 0) {
                comment.resize(elf_pheader[i].p_filesz);
                if (!elf.TryLoadSegment(std::bit_cast<VAddr>(comment.data()),
                                        elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                    LOG_WARNING(Core_Linker, "Unable to read {} segment of module {}", header_type,
                                name);
                    comment.clear();
                    break;
                }
                if (comment.starts_with("PATH") && comment.size() > 12) {
                    comment = comment.substr(12);
                    comment = comment.substr(0, comment.find('\0'));
                } else {
                    for (char& c : comment) {
                        if (c == '\0') {
                            c = ' ';
                        }
                    }
                    while (!comment.empty() && (comment.back() == ' ' || comment.back() == '\0')) {
                        comment.pop_back();
                    }
                }
                LOG_INFO(Core_Linker, "Module comment: '{}'", comment);
            }
            break;
        }
        case PT_SCE_LIBVERSION: {
            if (elf_pheader[i].p_filesz != 0 && elf.IsSelfFile() &&
                !elf.HoldsFileRange(elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                LOG_DEBUG(Core_Linker, "The SELF of module {} has no {} data", name, header_type);
                break;
            }
            if (elf_pheader[i].p_filesz != 0) {
                std::vector<u8> libver_data(elf_pheader[i].p_filesz);
                if (!elf.TryLoadSegment(std::bit_cast<VAddr>(libver_data.data()),
                                        elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                    LOG_WARNING(Core_Linker, "Unable to read {} segment of module {}", header_type,
                                name);
                    break;
                }
                if (!libver_data.empty()) {
                    const u8 rec_len = libver_data[0];
                    if (rec_len > 4 && 1u + rec_len <= libver_data.size()) {
                        const std::string_view rec(
                            reinterpret_cast<const char*>(libver_data.data() + 1), rec_len);
                        const auto colon = rec.find(':');
                        if (colon != std::string_view::npos && colon + 5 <= rec_len) {
                            const u8* ver_bytes =
                                reinterpret_cast<const u8*>(rec.data() + colon + 1);
                            const u32 sdk_ver = (u32(ver_bytes[0]) << 24) |
                                                (u32(ver_bytes[1]) << 16) |
                                                (u32(ver_bytes[2]) << 8) | u32(ver_bytes[3]);
                            LOG_INFO(Core_Linker, "SCE SDK version: {:x}.{:02x} [{:#010x}]",
                                     ver_bytes[0], ver_bytes[1], sdk_ver);
                        }
                    }
                }
            }
            break;
        }
        case PT_GNU_STACK:
        case PT_GNU_RELRO:
        case PT_NOTE:
        case PT_PHDR:
            // Non-loadable metadata/flags segments; nothing to map
            break;
        case PT_GNU_EH_FRAME:
            eh_frame_hdr_addr = elf_pheader[i].p_vaddr;
            eh_frame_hdr_size = elf_pheader[i].p_memsz;
            break;
        default:
            LOG_ERROR(Core_Linker, "Unimplemented type {}", header_type);
        }
    }
    if (patched_instructions != 0) {
        LOG_INFO(Core_Linker, "{}: {} instructions patched for the host", name,
                 patched_instructions);
    }

    // Neighbouring ranges as one, so a range can be checked across segments.
    std::ranges::sort(mapped_pages);
    for (size_t i = 1; i < mapped_pages.size();) {
        if (mapped_pages[i - 1].second == mapped_pages[i].first) {
            mapped_pages[i - 1].second = mapped_pages[i].second;
            mapped_pages.erase(mapped_pages.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            i++;
        }
    }

    // TODO: the header's search table, the function starts that static CPU patching needs.
    if (eh_frame_hdr_size != 0) {
        const VAddr eh_hdr_start = base_virtual_addr + eh_frame_hdr_addr;
        const VAddr eh_hdr_end = eh_hdr_start + eh_frame_hdr_size;
        Dwarf::EHHeaderInfo hdr_info;
        if (!IsMapped(eh_frame_hdr_addr, eh_frame_hdr_size)) {
            LOG_ERROR(Core_Linker, "The EH frame header of {} is outside its segments", name);
        } else if (Dwarf::DecodeEHHdr(eh_hdr_start, eh_hdr_end, hdr_info)) {
            eh_frame_addr = hdr_info.eh_frame_ptr - base_virtual_addr;
            if (eh_frame_hdr_addr > eh_frame_addr) {
                eh_frame_size = (eh_frame_hdr_addr - eh_frame_addr);
            } else {
                eh_frame_size = (aligned_base_size - eh_frame_hdr_addr);
            }
        }
    }

    const VAddr entry_addr = base_virtual_addr + elf.GetElfEntry();
    LOG_INFO(Core_Linker, "program entry addr ..........: {:#018x}", entry_addr);

    // TODO: MemoryPatcher (the game's memory patches), and static CPU patching after them.
    return true;
}

bool Module::LoadDynamicInfo() {
    // The tags up to DT_NULL, never past the segment.
    std::vector<elf_dynamic> tags;
    bool terminated = false;
    for (u64 at = 0; at + sizeof(elf_dynamic) <= m_dynamic.size(); at += sizeof(elf_dynamic)) {
        elf_dynamic dyn;
        std::memcpy(&dyn, m_dynamic.data() + at, sizeof(dyn));
        if (dyn.d_tag == DT_NULL) {
            terminated = true;
            break;
        }
        tags.push_back(dyn);
    }
    if (!m_dynamic.empty() && !terminated) {
        LOG_WARNING(Core_Linker, "{}: the dynamic segment has no DT_NULL", name);
    }
    const auto find = [&tags](s64 tag) -> const elf_dynamic* {
        const auto it = std::ranges::find(tags, tag, &elf_dynamic::d_tag);
        return it != tags.end() ? &*it : nullptr;
    };

    // A PS4 tag and the PS5 tag for the same thing
    static constexpr std::pair<s64, s64> alternatives[] = {
        {DT_SCE_HASH, DT_HASH},
        {DT_SCE_STRTAB, DT_STRTAB},
        {DT_SCE_STRSZ, DT_STRSZ},
        {DT_SCE_SYMTAB, DT_SYMTAB},
        {DT_SCE_SYMENT, DT_SYMENT},
        {DT_SCE_PLTGOT, DT_PLTGOT},
        {DT_SCE_JMPREL, DT_JMPREL},
        {DT_SCE_PLTRELSZ, DT_PLTRELSZ},
        {DT_SCE_PLTREL, DT_PLTREL},
        {DT_SCE_RELA, DT_RELA},
        {DT_SCE_RELASZ, DT_RELASZ},
        {DT_SCE_RELAENT, DT_RELAENT},
        {DT_SCE_ORIGINAL_FILENAME, DT_SCE_ORIGINAL_FILENAME_1},
        {DT_SCE_MODULE_INFO, DT_SCE_MODULE_INFO_1},
        {DT_SCE_NEEDED_MODULE, DT_SCE_NEEDED_MODULE_1},
        {DT_SCE_EXPORT_LIB, DT_SCE_EXPORT_LIB_1},
        {DT_SCE_IMPORT_LIB, DT_SCE_IMPORT_LIB_1},
    };
    for (const auto& [ps4_tag, ps5_tag] : alternatives) {
        if (find(ps4_tag) != nullptr && find(ps5_tag) != nullptr) {
            LOG_ERROR(Core_Linker, "{}: dynamic tags {:#x} and {:#x} are both there", name, ps4_tag,
                      ps5_tag);
            return false;
        }
    }
    // The value of whichever of the two tags is there.
    const auto value = [&find](s64 ps4_tag, s64 ps5_tag) -> u64 {
        const auto* dyn = find(ps4_tag);
        dyn = dyn != nullptr ? dyn : find(ps5_tag);
        return dyn != nullptr ? dyn->d_un.d_val : 0;
    };
    // A table of size bytes: an offset into PT_SCE_DYNLIBDATA (PS4), or an address in the module
    // (PS5).
    const auto table = [&]<typename T>(s64 ps4_tag, s64 ps5_tag, u64 size, T*& out) {
        if (const auto* dyn = find(ps4_tag)) {
            const u64 offset = dyn->d_un.d_ptr;
            if (offset > m_dynamic_data.size() || size > m_dynamic_data.size() - offset) {
                LOG_ERROR(Core_Linker, "{}: dynamic tag {:#x} is outside the dynamic data", name,
                          ps4_tag);
                return false;
            }
            out = reinterpret_cast<T*>(m_dynamic_data.data() + offset);
        } else if (const auto* ps5_dyn = find(ps5_tag)) {
            const u64 vaddr = ps5_dyn->d_un.d_ptr;
            if (vaddr > aligned_base_size || size > aligned_base_size - vaddr) {
                LOG_ERROR(Core_Linker, "{}: dynamic tag {:#x} is outside the module", name,
                          ps5_tag);
                return false;
            }
            out = reinterpret_cast<T*>(base_virtual_addr + vaddr);
        }
        return true;
    };

    dynamic_info.hash_table_size = value(DT_SCE_HASHSZ, DT_SCE_HASHSZ);
    dynamic_info.str_table_size = value(DT_SCE_STRSZ, DT_STRSZ);
    // TODO: the size of a PS5 module's symbol table, which has no DT_SCE_SYMTABSZ.
    dynamic_info.symbol_table_total_size = value(DT_SCE_SYMTABSZ, DT_SCE_SYMTABSZ);
    dynamic_info.symbol_table_entries_size = value(DT_SCE_SYMENT, DT_SYMENT);
    dynamic_info.pltgot_virtual_addr = value(DT_SCE_PLTGOT, DT_PLTGOT);
    dynamic_info.jmp_relocation_table_size = value(DT_SCE_PLTRELSZ, DT_PLTRELSZ);
    dynamic_info.jmp_relocation_type = static_cast<s64>(value(DT_SCE_PLTREL, DT_PLTREL));
    dynamic_info.relocation_table_size = value(DT_SCE_RELASZ, DT_RELASZ);
    dynamic_info.relocation_table_entries_size = value(DT_SCE_RELAENT, DT_RELAENT);
    if (!table(DT_SCE_HASH, DT_HASH, dynamic_info.hash_table_size, dynamic_info.hash_table) ||
        !table(DT_SCE_STRTAB, DT_STRTAB, dynamic_info.str_table_size, dynamic_info.str_table) ||
        !table(DT_SCE_SYMTAB, DT_SYMTAB, dynamic_info.symbol_table_total_size,
               dynamic_info.symbol_table) ||
        !table(DT_SCE_JMPREL, DT_JMPREL, dynamic_info.jmp_relocation_table_size,
               dynamic_info.jmp_relocation_table) ||
        !table(DT_SCE_RELA, DT_RELA, dynamic_info.relocation_table_size,
               dynamic_info.relocation_table)) {
        return false;
    }
    if (dynamic_info.relocation_table_size % sizeof(elf_relocation) != 0 ||
        dynamic_info.jmp_relocation_table_size % sizeof(elf_relocation) != 0) {
        LOG_ERROR(Core_Linker, "{}: a relocation table isn't whole relocations", name);
        return false;
    }
    if (find(DT_SCE_PLTREL) != nullptr || find(DT_PLTREL) != nullptr) {
        // The type of relocations in the relocation table. Should be DT_RELA
        if (dynamic_info.jmp_relocation_type != DT_RELA) {
            LOG_WARNING(Core_Linker, "DT_SCE_PLTREL is NOT DT_RELA should check!");
        }
    }
    if (find(DT_SCE_RELAENT) != nullptr || find(DT_RELAENT) != nullptr) {
        // The size of relocation table entries.
        if (dynamic_info.relocation_table_entries_size != 0x18) {
            LOG_WARNING(Core_Linker, "DT_SCE_RELAENT is NOT 0x18 should check!");
        }
    }
    if (find(DT_SCE_SYMENT) != nullptr || find(DT_SYMENT) != nullptr) {
        // The size of symbol table entries
        if (dynamic_info.symbol_table_entries_size != 0x18) {
            LOG_WARNING(Core_Linker, "DT_SCE_SYMENT is NOT 0x18 should check!");
        }
    }

    // A name in the string table.
    const auto name_at = [this](u64 offset, const char*& out) {
        const char* strings = dynamic_info.str_table;
        const u64 size = dynamic_info.str_table_size;
        if (strings == nullptr || offset >= size ||
            std::memchr(strings + offset, '\0', size - offset) == nullptr) {
            LOG_ERROR(Core_Linker, "{}: name {:#x} is not in the string table", name, offset);
            return false;
        }
        out = strings + offset;
        return true;
    };
    const auto add_module = [&](std::vector<ModuleInfo>& modules, u64 value) {
        ModuleInfo& module = modules.emplace_back();
        module.value = value;
        const char* module_name = nullptr;
        if (!name_at(module.name_offset, module_name)) {
            return false;
        }
        module.name = module_name;
        module.enc_id = EncodeId(module.id);
        return true;
    };
    const auto add_library = [&](std::vector<LibraryInfo>& libraries, u64 value) {
        LibraryInfo& library = libraries.emplace_back();
        library.value = value;
        const char* library_name = nullptr;
        if (!name_at(library.name_offset, library_name)) {
            return false;
        }
        library.name = library_name;
        library.enc_id = EncodeId(library.id);
        return true;
    };
    // An address in the module, or an array of size bytes there.
    const auto check_address = [&](const elf_dynamic& dyn, u64 size = 0) {
        if (dyn.d_un.d_ptr > aligned_base_size || size > aligned_base_size - dyn.d_un.d_ptr) {
            LOG_ERROR(Core_Linker, "{}: dynamic tag {:#x} is outside the module", name, dyn.d_tag);
            return false;
        }
        return true;
    };

    for (const auto& tag : tags) {
        const auto* dyn = &tag;
        bool ok = true;
        const char* str = nullptr;
        switch (dyn->d_tag) {
        // Tables and their sizes, read above.
        case DT_SCE_HASH:
        case DT_HASH:
        case DT_SCE_HASHSZ:
        case DT_SCE_STRTAB:
        case DT_STRTAB:
        case DT_SCE_STRSZ:
        case DT_STRSZ:
        case DT_SCE_SYMTAB:
        case DT_SYMTAB:
        case DT_SCE_SYMTABSZ:
        case DT_SCE_SYMENT:
        case DT_SYMENT:
        case DT_SCE_PLTGOT:
        case DT_PLTGOT:
        case DT_SCE_JMPREL:
        case DT_JMPREL:
        case DT_SCE_PLTRELSZ:
        case DT_PLTRELSZ:
        case DT_SCE_PLTREL:
        case DT_PLTREL:
        case DT_SCE_RELA:
        case DT_RELA:
        case DT_SCE_RELASZ:
        case DT_RELASZ:
        case DT_SCE_RELAENT:
        case DT_RELAENT:
            break;
        case DT_RELACOUNT:
            dynamic_info.relative_relocation_count = dyn->d_un.d_val;
            break;
        case DT_INIT:
            ok = check_address(*dyn);
            dynamic_info.init_virtual_addr = dyn->d_un.d_ptr;
            break;
        case DT_FINI:
            ok = check_address(*dyn);
            dynamic_info.fini_virtual_addr = dyn->d_un.d_ptr;
            break;
        case DT_INIT_ARRAY: // Address of the array of pointers to initialization functions
            dynamic_info.init_array_virtual_addr = dyn->d_un.d_ptr;
            break;
        case DT_FINI_ARRAY: // Address of the array of pointers to termination functions
            dynamic_info.fini_array_virtual_addr = dyn->d_un.d_ptr;
            break;
        case DT_INIT_ARRAYSZ: // Size in bytes of the array of initialization functions
            dynamic_info.init_array_size = dyn->d_un.d_val;
            break;
        case DT_FINI_ARRAYSZ: // Size in bytes of the array of terminationfunctions
            dynamic_info.fini_array_size = dyn->d_un.d_val;
            break;
        case DT_PREINIT_ARRAY: // Address of the array of pointers to pre - initialization functions
            dynamic_info.preinit_array_virtual_addr = dyn->d_un.d_ptr;
            break;
        case DT_PREINIT_ARRAYSZ: // Size in bytes of the array of pre - initialization functions
            dynamic_info.preinit_array_size = dyn->d_un.d_val;
            break;
        case DT_DEBUG:
            dynamic_info.debug = dyn->d_un.d_val;
            break;
        case DT_TEXTREL:
            dynamic_info.textrel = dyn->d_un.d_val;
            break;
        case DT_FLAGS:
            dynamic_info.flags = dyn->d_un.d_val;
            // This value should always be DF_TEXTREL (0x04)
            if (dynamic_info.flags != 0x04) {
                LOG_WARNING(Core_Linker, "DT_FLAGS is NOT 0x04 should check!");
            }
            break;
        case DT_NEEDED:
            // Offset of the library string in the string table to be linked in.
            ok = name_at(dyn->d_un.d_val, str);
            if (ok) {
                dynamic_info.needed.push_back(str);
            }
            break;
        case DT_SONAME:
            ok = name_at(dyn->d_un.d_val, str);
            if (ok) {
                dynamic_info.so_name = str;
            }
            break;
        case DT_SCE_NEEDED_MODULE:
        case DT_SCE_NEEDED_MODULE_1:
            ok = add_module(dynamic_info.import_modules, dyn->d_un.d_val);
            break;
        case DT_SCE_IMPORT_LIB:
        case DT_SCE_IMPORT_LIB_1:
            ok = add_library(dynamic_info.import_libs, dyn->d_un.d_val);
            break;
        case DT_SCE_FINGERPRINT:
            // The fingerprint is a 24 byte (0x18) size buffer that contains a unique identifier for
            // the given app. How exactly this is generated isn't known, however it is not necessary
            // to have a valid fingerprint. While an invalid fingerprint will cause a warning to be
            // printed to the kernel log, the ELF will still load and run.
            LOG_INFO(Core_Linker, "DT_SCE_FINGERPRINT value = {:#018x}", dyn->d_un.d_val);
            std::memcpy(info.fingerprint.data(), &dyn->d_un.d_val, sizeof(SCE_DBG_NUM_FINGERPRINT));
            break;
        case DT_SCE_IMPORT_LIB_ATTR:
            // The upper 32-bits should contain the module index multiplied by 0x10000. The lower
            // 32-bits should be a constant 0x9.
            LOG_INFO(Core_Linker, "unsupported DT_SCE_IMPORT_LIB_ATTR value = ......: {:#018x}",
                     dyn->d_un.d_val);
            break;
        case DT_SCE_ORIGINAL_FILENAME:
        case DT_SCE_ORIGINAL_FILENAME_1:
            ok = name_at(dyn->d_un.d_val, str);
            if (ok) {
                dynamic_info.filename = str;
            }
            break;
        case DT_SCE_MODULE_INFO:
        case DT_SCE_MODULE_INFO_1: {
            ok = add_module(dynamic_info.export_modules, dyn->d_un.d_val);
            if (ok) {
                // The kernel's name for the module, cut to fit with its terminator.
                const std::string full_name = dynamic_info.export_modules.back().name + ".sprx";
                this->info.name = {};
                full_name.copy(this->info.name.data(), this->info.name.size() - 1);
            }
            break;
        }
        case DT_SCE_MODULE_ATTR:
            LOG_INFO(Core_Linker, "unsupported DT_SCE_MODULE_ATTR value = ..........: {:#018x}",
                     dyn->d_un.d_val);
            break;
        case DT_SCE_EXPORT_LIB:
        case DT_SCE_EXPORT_LIB_1:
            ok = add_library(dynamic_info.export_libs, dyn->d_un.d_val);
            break;
        default:
            LOG_INFO(Core_Linker, "unsupported dynamic tag ..........: {:#018x}", dyn->d_tag);
        }
        if (!ok) {
            return false;
        }
    }
    if (!check_address({DT_INIT_ARRAY, {dynamic_info.init_array_virtual_addr}},
                       dynamic_info.init_array_size) ||
        !check_address({DT_FINI_ARRAY, {dynamic_info.fini_array_virtual_addr}},
                       dynamic_info.fini_array_size) ||
        !check_address({DT_PREINIT_ARRAY, {dynamic_info.preinit_array_virtual_addr}},
                       dynamic_info.preinit_array_size)) {
        return false;
    }

    const u64 relabits_num = dynamic_info.relocation_table_size / sizeof(elf_relocation) +
                             dynamic_info.jmp_relocation_table_size / sizeof(elf_relocation);
    rela_bits.resize((relabits_num + 7) / 8);
    return true;
}

bool Module::LoadSymbols() {
    const auto symbol_database = [this](Loader::SymbolsResolver& symbol, bool export_func) {
        if (!dynamic_info.symbol_table || !dynamic_info.str_table ||
            dynamic_info.symbol_table_total_size == 0) {
            LOG_INFO(Core_Linker, "Symbol table not found!");
            return true;
        }
        if (dynamic_info.symbol_table_total_size % sizeof(elf_symbol) != 0) {
            LOG_ERROR(Core_Linker, "{}: the symbol table isn't whole symbols", name);
            return false;
        }
        for (auto* sym = dynamic_info.symbol_table;
             reinterpret_cast<u8*>(sym) < reinterpret_cast<u8*>(dynamic_info.symbol_table) +
                                              dynamic_info.symbol_table_total_size;
             sym++) {
            const u8 bind = sym->GetBind();
            const u8 type = sym->GetType();
            // A name in the string table.
            if (sym->st_name >= dynamic_info.str_table_size ||
                std::memchr(dynamic_info.str_table + sym->st_name, '\0',
                            dynamic_info.str_table_size - sym->st_name) == nullptr) {
                LOG_ERROR(Core_Linker, "{}: symbol name {:#x} is not in the string table", name,
                          sym->st_name);
                return false;
            }
            const auto id = std::string(dynamic_info.str_table + sym->st_name);
            const auto ids = Common::SplitString(id, '#');
            if (ids.size() != 3) {
                continue;
            }

            const auto* library = FindLibrary(ids[1]);
            const auto* module = FindModule(ids[2]);
            if (!library || !module) {
                LOG_ERROR(Core_Linker, "{}: unable to find library and module of symbol {}", name,
                          id);
                return false;
            }
            if ((bind != STB_GLOBAL && bind != STB_WEAK) ||
                (type != STT_FUN && type != STT_OBJECT) || export_func != (sym->st_value != 0)) {
                continue;
            }
            if (export_func && sym->st_value >= aligned_base_size) {
                LOG_ERROR(Core_Linker, "{}: symbol {} is outside the module", name, id);
                return false;
            }

            const auto aeronid = AeroLib::FindByNid(ids.at(0).c_str());
            const auto nid_name = aeronid ? aeronid->name : "UNK";

            Loader::SymbolResolver sym_r{};
            sym_r.name = ids.at(0);
            sym_r.nidName = nid_name;
            sym_r.library = library->name;
            sym_r.library_version = library->version;
            sym_r.module = module->name;
            switch (type) {
            case STT_NOTYPE:
                sym_r.type = Loader::SymbolType::NoType;
                break;
            case STT_FUN:
                sym_r.type = Loader::SymbolType::Function;
                break;
            case STT_OBJECT:
                sym_r.type = Loader::SymbolType::Object;
                break;
            default:
                sym_r.type = Loader::SymbolType::Unknown;
                break;
            }
            const VAddr sym_addr = export_func ? sym->st_value + base_virtual_addr : 0;
            symbol.AddSymbol(sym_r, sym_addr);
        }
        return true;
    };
    return symbol_database(export_sym, true) && symbol_database(import_sym, false);
}

const ModuleInfo* Module::FindModule(std::string_view id) {
    const auto& import_modules = dynamic_info.import_modules;
    for (u32 i = 0; const auto& mod : import_modules) {
        if (mod.enc_id == id) {
            return &import_modules[i];
        }
        i++;
    }
    const auto& export_modules = dynamic_info.export_modules;
    for (u32 i = 0; const auto& mod : export_modules) {
        if (mod.enc_id == id) {
            return &export_modules[i];
        }
        i++;
    }
    // shadPS4 returns the first export for an empty ID even when there is none.
    return id.empty() && !export_modules.empty() ? &export_modules[0] : nullptr;
}

const LibraryInfo* Module::FindLibrary(std::string_view id) {
    const auto& import_libs = dynamic_info.import_libs;
    for (u32 i = 0; const auto& lib : import_libs) {
        if (lib.enc_id == id) {
            return &import_libs[i];
        }
        i++;
    }
    const auto& export_libs = dynamic_info.export_libs;
    for (u32 i = 0; const auto& lib : export_libs) {
        if (lib.enc_id == id) {
            return &export_libs[i];
        }
        i++;
    }
    return id.empty() && !export_libs.empty() ? &export_libs[0] : nullptr;
}

u64 Module::GetTrampolineSize() {
    return TrampolineSize;
}

bool Module::IsMapped(u64 offset, u64 size) const {
    for (const auto& [start, end] : mapped_pages) {
        if (offset >= start && offset <= end && size <= end - offset) {
            return true;
        }
    }
    return false;
}

bool Module::IsExecutable(u64 offset) const {
    if (!IsMapped(offset, 1)) {
        return false;
    }
    u32 prot = 0;
    return memory->QueryProtection(base_virtual_addr + offset, nullptr, nullptr, &prot) ==
               PROSPERO_OK &&
           (prot & static_cast<u32>(MemoryProt::CpuExec)) != 0;
}

s32 Module::Start(u64 args, const void* argp, void* param) {
    using EntryFunc = s32(PS5_SYSV_ABI*)(u64, const void*, void*);
    auto entry = reinterpret_cast<EntryFunc>(base_virtual_addr + dynamic_info.init_virtual_addr);
    return entry(args, argp, param);
}

void* Module::FindByNid(std::string_view nid) {
    const auto symbols = export_sym.GetSymbols();
    const auto it = std::ranges::find_if(
        symbols, [&](const Loader::SymbolRecord& record) { return record.symbol.name == nid; });
    if (it != symbols.end()) {
        return reinterpret_cast<void*>(it->virtual_address);
    }
    return nullptr;
}

} // namespace Core
