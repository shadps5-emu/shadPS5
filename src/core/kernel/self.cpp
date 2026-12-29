// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's self.cpp: loading SELF and ELF images. A PS5 module's no-access
//               loader segment, which holds its dynamic segment and tables, needn't start on a
//               page and may share one with data: its other pages are mapped readable and
//               writable. Its PT_GNU_RELRO is its RELRO. PS5 SELFs without library version data
//               load. No static patching or sandbox paths yet.
//   2026-12-14  A module's data runs from its first writable segment that isn't relro to the end of
//               the last: homebrew can keep its GOT in a writable segment of its own, with no relro
//               header.
//   2026-12-22  The images' areas by the kernel's names, and a random address in them when
//               addresses are randomized. The kernel lets an image it can't fit there go past its
//               area; here it goes to the area's first free address.
//   2026-12-23  An unwind table (.eh_frame) in a PS5 module's read-only data segment is found.
//               Only the text segment was searched, so C++ exceptions were never caught.
//   2026-12-29  The memory patches get the eboot's segments.

#include <algorithm>
#include <cstring>
#include <span>
#include <type_traits>
#include <vector>

#include "common/alignment.h"
#include "common/arch.h"
#include "common/logging/log.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/kernel/self.h"
#include "core/kernel/self_patches.h"

namespace Core {

static u64 GetAlignedSize(const elf_program_header& phdr) {
    return Common::AlignUp(phdr.p_memsz, GUEST_PAGE_SIZE);
}

struct ImageParams {
    u64 min_addr{~0ull};
    u64 max_addr{};
    const elf_program_header* text{};
    const elf_program_header* data{};
    const elf_program_header* relro{};
    const elf_program_header* dynamic{};
    const elf_program_header* dynlib_data{};
    // A PS5 module's tables: a PT_LOAD segment with no access, holding PT_DYNAMIC.
    const elf_program_header* loader{};
};

// A PS5 module's loader segment holds its dynamic info and tables, which only the loader reads.
static bool IsLoaderSegment(const elf_program_header& phdr) {
    return phdr.p_type == PT_LOAD && (phdr.p_flags & (PF_READ | PF_WRITE | PF_EXEC)) == 0;
}

static KernelError ScanPhdr(ImageParams& imgp, std::span<const elf_program_header> headers) {
    for (const auto& phdr : headers) {
        switch (phdr.p_type) {
        case PT_LOAD:
        case PT_SCE_RELRO:
        case PT_DYNAMIC:
        case PT_TLS:
        case PT_GNU_EH_FRAME:
            if (phdr.p_filesz > phdr.p_memsz || phdr.p_memsz > 0x7fffffff ||
                phdr.p_offset > 0xffffffff) {
                return KernelError::NoExec;
            }
            break;
        case PT_SCE_DYNLIBDATA:
        case PT_SCE_COMMENT:
            if (phdr.p_memsz != 0 || phdr.p_filesz > 0x7fffffff || phdr.p_offset > 0xffffffff) {
                return KernelError::NoExec;
            }
            break;
        default:
            break;
        }

        switch (phdr.p_type) {
        case PT_LOAD:
        case PT_SCE_RELRO: {
            // A PS5 module's loader segment needn't start on a page.
            const u64 placement = IsLoaderSegment(phdr) ? 0 : phdr.p_offset | phdr.p_vaddr;
            if ((phdr.p_align | placement) % GUEST_PAGE_SIZE != 0 ||
                phdr.p_vaddr > ~0ull - phdr.p_memsz - GUEST_PAGE_SIZE) {
                return KernelError::NoExec;
            }
            imgp.min_addr = std::min(imgp.min_addr, phdr.p_vaddr);
            imgp.max_addr = std::max(imgp.max_addr,
                                     Common::AlignUp(phdr.p_vaddr + phdr.p_memsz, GUEST_PAGE_SIZE));
            if (phdr.p_type == PT_SCE_RELRO) {
                imgp.relro = &phdr;
            } else if (IsLoaderSegment(phdr)) {
                // Neither text nor data.
            } else if (phdr.p_flags & PF_EXEC) {
                if (!imgp.text || GetAlignedSize(phdr) > GetAlignedSize(*imgp.text)) {
                    imgp.text = &phdr;
                }
            } else {
                imgp.data = &phdr;
            }
            break;
        }
        case PT_TLS:
            if (phdr.p_align > 0x20) {
                return KernelError::NoExec;
            }
            break;
        case PT_DYNAMIC:
            imgp.dynamic = &phdr;
            break;
        case PT_SCE_DYNLIBDATA:
            imgp.dynlib_data = &phdr;
            break;
        default:
            break;
        }
    }

    // A PS5 module has no PT_SCE_DYNLIBDATA: its tables are in the loader segment that holds
    // PT_DYNAMIC, found by address.
    if (imgp.dynamic && !imgp.dynlib_data) {
        const auto& dynamic = *imgp.dynamic;
        for (const auto& phdr : headers) {
            if (IsLoaderSegment(phdr) && phdr.p_vaddr <= dynamic.p_vaddr &&
                dynamic.p_filesz <= phdr.p_filesz &&
                dynamic.p_vaddr - phdr.p_vaddr <= phdr.p_filesz - dynamic.p_filesz) {
                imgp.loader = &phdr;
                break;
            }
        }
    }
    if (imgp.max_addr <= imgp.min_addr ||
        (imgp.dynamic && (!imgp.dynamic->p_filesz ||
                          (!imgp.loader && (!imgp.dynlib_data || !imgp.dynlib_data->p_filesz))))) {
        return KernelError::Inval;
    }
    if (imgp.relro) {
        if (!imgp.text || !imgp.data || !imgp.relro->p_vaddr || !imgp.relro->p_memsz) {
            return KernelError::Inval;
        }
        const auto follows = [](const elf_program_header& first, const elf_program_header& next) {
            const auto end = first.p_vaddr + first.p_memsz;
            return Common::AlignUp(end, GUEST_PAGE_SIZE) == next.p_vaddr ||
                   Common::AlignUp(end, 2_MB) == next.p_vaddr;
        };
        if (!follows(*imgp.text, *imgp.relro) || !follows(*imgp.relro, *imgp.data)) {
            return KernelError::Inval;
        }
    }
    return KernelError::Ok;
}

static BudgetPtype ClassifyModule(std::string_view path, u64 type, BudgetPtype process_budget) {
    if (type >= 4 && type <= 7) {
        return process_budget;
    }
    // TODO: the sandbox's /<random word>/common/lib and /<random word>/priv/lib.
    const bool system_path = path.starts_with("/system/");
    const auto slash = path.find_last_of("/\\");
    const auto filename = slash == std::string_view::npos ? path : path.substr(slash + 1);
    if (system_path && (filename == "libc.sprx" || filename == "libSceFios2.sprx")) {
        return process_budget;
    }
    if (type == 1 || type == 0 || type == PT_FAKE) {
        return system_path ? BudgetPtype::System : process_budget;
    }
    return BudgetPtype::System;
}

void Elf64GetEhFrameInfo(VAddr header, u64 header_size, VAddr relocbase,
                         std::span<const elf_program_header> phdrs, VAddr& frame_addr,
                         u32& frame_size) {
    if (header_size < 8) {
        return;
    }
    const auto* bytes = reinterpret_cast<const u8*>(header);
    u32 value{};
    std::memcpy(&value, bytes + 4, sizeof(value));
    VAddr frame{};
    switch (bytes[1]) {
    case 0x03:
        frame = relocbase + value;
        break;
    case 0x1b:
        frame = header + 4 + static_cast<s32>(value);
        break;
    default:
        return;
    }
    // The table is in the text segment, or in a PS5 module's read-only data segment.
    const auto segment = std::ranges::find_if(phdrs, [&](const elf_program_header& phdr) {
        const VAddr start = relocbase + phdr.p_vaddr;
        return phdr.p_type == PT_LOAD && (phdr.p_flags & (PF_READ | PF_EXEC)) != 0 &&
               frame >= start && frame - start < phdr.p_memsz;
    });
    if (segment == phdrs.end()) {
        return;
    }
    const VAddr segment_end = relocbase + segment->p_vaddr + segment->p_memsz;
    VAddr cursor = frame;
    while (segment_end - cursor >= sizeof(u32)) {
        u32 length{};
        std::memcpy(&length, reinterpret_cast<const void*>(cursor), sizeof(length));
        if (length == 0) {
            cursor += sizeof(length);
            break;
        }
        u64 payload = length;
        u64 prefix = sizeof(length);
        if (length == ~u32{0}) {
            prefix += sizeof(payload);
            if (segment_end - cursor < prefix) {
                return;
            }
            std::memcpy(&payload, reinterpret_cast<const void*>(cursor + sizeof(length)),
                        sizeof(payload));
        }
        if (payload >= segment_end - cursor - prefix) {
            break;
        }
        cursor += prefix + payload;
    }
    frame_addr = frame;
    frame_size = static_cast<u32>(cursor - frame);
}

enum class SelfImageKind {
    SharedObject,
    Executable,
};

void SelfUnloadImage(MemoryManager& memory, VAddr image_base, u64 mapsize) {
    if (!image_base || !mapsize) {
        return;
    }
    MemoryPatcher::ForgetImage(image_base);
#ifdef ARCH_X86_64
    SelfPatches::UnregisterPatchModule(image_base);
    memory.UnmapMemory(image_base + mapsize, SelfPatches::TrampolineSize);
#endif
    memory.UnmapMemory(image_base, mapsize);
}

static MemoryProt ElfSegmentProtection(const elf_program_header& phdr) {
    if (phdr.p_type == PT_SCE_RELRO) {
        return MemoryProt::CpuRead;
    }
    auto protection = MemoryProt::NoAccess;
    if (phdr.p_flags & PF_READ) {
        protection |= MemoryProt::CpuRead;
    }
    if (phdr.p_flags & PF_WRITE) {
        protection |= MemoryProt::CpuWrite;
    }
    if (phdr.p_flags & PF_EXEC) {
        protection |= MemoryProt::CpuExec;
    }
    return protection;
}

static KernelError ProtectFinalSegments(MemoryManager& memory, const Loader::Elf& elf,
                                        VAddr relocbase) {
    for (const auto& phdr : elf.GetProgramHeader()) {
        if ((phdr.p_type != PT_LOAD && phdr.p_type != PT_SCE_RELRO) || phdr.p_memsz == 0) {
            continue;
        }
        if (phdr.p_type != PT_SCE_RELRO && (phdr.p_flags & PF_EXEC) == 0) {
            continue;
        }
        if (const KernelError error = memory.Protect(relocbase + phdr.p_vaddr, GetAlignedSize(phdr),
                                                     ElfSegmentProtection(phdr));
            error != KernelError::Ok) {
            return error;
        }
    }
    return KernelError::Ok;
}

static KernelError SelfLoadSection(Loader::Elf& elf, VmMap& map, MemoryManager& memory,
                                   const std::shared_ptr<VmObject>& object, u16 id, VAddr addr,
                                   const elf_program_header& phdr, std::string_view name) {
    if (phdr.p_memsz < phdr.p_filesz ||
        (phdr.p_flags & (PF_WRITE | PF_EXEC)) == (PF_WRITE | PF_EXEC) || (addr & 0x3fff) != 0) {
        return KernelError::NoExec;
    }
    const u64 size = GetAlignedSize(phdr);
    const u64 file_size =
        phdr.p_filesz == phdr.p_memsz ? size : Common::AlignDown(phdr.p_filesz, GUEST_PAGE_SIZE);
    auto prot = MemoryProt::CpuReadWrite;
    if (phdr.p_type != PT_SCE_RELRO && (phdr.p_flags & PF_EXEC)) {
        prot |= MemoryProt::CpuExec;
    }

    if (file_size) {
        VAddr start = addr;
        if (const KernelError error =
                map.MapMemory(&start, file_size, prot, MemoryProt::All, MemoryMapFlags::Fixed,
                              object, u64{id} << 32, name);
            error != KernelError::Ok) {
            return error;
        }
        if (object->vm_container == VmContainer::Game &&
            map.Wire(start, start + file_size, VmMapWireFlags::User) != KernelError::Ok) {
            return KernelError::NoMem;
        }
        if (!elf.TryLoadSegment(start, phdr.p_offset, std::min(file_size, phdr.p_filesz))) {
            return KernelError::NoExec;
        }
    }

    if (file_size < size) {
        auto tail = std::make_shared<VmObject>();
        tail->type = VmObjectType::Default;
        tail->size = size - file_size;
        tail->budget_ptype = object->budget_ptype;
        tail->vm_container = object->vm_container;
        auto& flex_pool = memory.GetFlexiblePool();
        if (!flex_pool.Allocate(tail->size, tail->anon.backing)) {
            return KernelError::NoMem;
        }
        VAddr start = addr + file_size;
        if (const KernelError error =
                map.MapMemory(&start, tail->size, prot, MemoryProt::All,
                              MemoryMapFlags::Fixed | MemoryMapFlags::Anon, tail, 0, name);
            error != KernelError::Ok) {
            flex_pool.Free(tail->anon.backing);
            return error;
        }
        if (tail->vm_container == VmContainer::Game &&
            map.Wire(start, addr + size, VmMapWireFlags::User) != KernelError::Ok) {
            return KernelError::NoMem;
        }
        if (phdr.p_filesz > file_size &&
            !elf.TryLoadSegment(start, phdr.p_offset + file_size, phdr.p_filesz - file_size)) {
            return KernelError::Io;
        }
    }

    if (phdr.p_type != PT_SCE_RELRO && (phdr.p_flags & PF_EXEC) == 0) {
        const auto final_prot = ElfSegmentProtection(phdr);
        if (final_prot != prot) {
            return memory.Protect(addr, size, final_prot);
        }
    }
    return KernelError::Ok;
}

// A PS5 module's loader segment starts anywhere, often in the last page of the segment before it:
// the pages that aren't mapped yet are mapped readable and writable, as the rest of the module's
// pages are, and the segment is read to its address.
static KernelError SelfLoadLoaderSegment(Loader::Elf& elf, VmMap& map,
                                         const std::shared_ptr<VmObject>& object, u16 id,
                                         VAddr addr, VAddr mapped_end,
                                         const elf_program_header& phdr, std::string_view name) {
    if (phdr.p_memsz < phdr.p_filesz) {
        return KernelError::NoExec;
    }
    VAddr start = std::max(Common::AlignDown(addr, GUEST_PAGE_SIZE), mapped_end);
    const VAddr end = Common::AlignUp(addr + phdr.p_memsz, GUEST_PAGE_SIZE);
    if (start < end) {
        const VAddr map_end = end;
        if (const KernelError error =
                map.MapMemory(&start, map_end - start, MemoryProt::CpuReadWrite, MemoryProt::All,
                              MemoryMapFlags::Fixed, object, u64{id} << 32, name);
            error != KernelError::Ok) {
            return error;
        }
        if (object->vm_container == VmContainer::Game &&
            map.Wire(start, map_end, VmMapWireFlags::User) != KernelError::Ok) {
            return KernelError::NoMem;
        }
    }
    if (!elf.TryLoadSegment(addr, phdr.p_offset, phdr.p_filesz)) {
        return KernelError::Io;
    }
    return KernelError::Ok;
}

static KernelError SelfLoadSectionRelro(Loader::Elf& elf, VmMap& map, MemoryManager& memory,
                                        const VmObject& object, VAddr addr,
                                        const elf_program_header& phdr, std::string_view name) {
    if ((addr & 0x3fff) != 0) {
        return KernelError::Inval;
    }
    auto relro = std::make_shared<VmObject>();
    relro->type = VmObjectType::Default;
    relro->size = GetAlignedSize(phdr);
    relro->budget_ptype = object.budget_ptype;
    relro->vm_container = object.vm_container;
    auto& flex_pool = memory.GetFlexiblePool();
    if (!flex_pool.Allocate(relro->size, relro->anon.backing)) {
        return KernelError::NoMem;
    }
    constexpr auto max_prot = MemoryProt::CpuReadWrite | MemoryProt::GpuReadWrite;
    if (const KernelError error =
            map.MapMemory(&addr, relro->size, MemoryProt::CpuReadWrite, max_prot,
                          MemoryMapFlags::Fixed | MemoryMapFlags::Anon, relro, 0, name);
        error != KernelError::Ok) {
        flex_pool.Free(relro->anon.backing);
        return error;
    }
    if (const KernelError error = map.Wire(addr, addr + relro->size, VmMapWireFlags::User);
        error != KernelError::Ok) {
        return error;
    }
    if (!elf.TryLoadSegment(addr, phdr.p_offset, phdr.p_filesz)) {
        return KernelError::Io;
    }
    return KernelError::Ok;
}

// A free random address in the area for an image, with its trampolines, which go right after it.
// The area's start when ten tries find none, as the kernel tries.
static VAddr PickImageBase(VmMap& vm_map, GuestArea area, u64 mapsize) {
#ifdef ARCH_X86_64
    const u64 size = mapsize + SelfPatches::TrampolineSize;
#else
    const u64 size = mapsize;
#endif
    std::scoped_lock lk{vm_map.lock};
    for (int i = 0; i < 10; i++) {
        const VAddr picked = vm_map.GetAslr().PickAddress(area, size);
        const VAddr base = vm_map.FindSpaceAligned(picked, size, GUEST_PAGE_SIZE);
        if (base != 0 && base + size <= area.end) {
            return base;
        }
    }
    return area.start;
}

template <typename Image>
static KernelError LoadSelfImage(Image& obj, SelfImageKind kind, bool wire = false,
                                 ExecStack* stack = nullptr) {
    const auto& path = obj.lib_path;
    auto* mounts = Common::Singleton<FileSys::MntPoints>::Instance();
    auto handle = mounts->Open(path, false);
    if (!handle) {
        return KernelError::NoEnt;
    }
    if (kind == SelfImageKind::SharedObject) {
        FileSys::FileStat stat{};
        handle->Stat(stat);
        if (stat.is_directory) {
            return KernelError::Acces;
        }
    }
    if (handle->Size() < 0x20) {
        return KernelError::NoExec;
    }
    obj.elf.Open(std::move(handle));
    if (!obj.elf.IsElfFile()) {
        return KernelError::NoExec;
    }
    // Retrieve elf header and program header
    const auto elf_header = obj.elf.GetElfHeader();
    const auto type = elf_header.e_type;
    if ((kind == SelfImageKind::SharedObject && type != ET_SCE_DYNAMIC) ||
        (kind == SelfImageKind::Executable && type != ET_SCE_DYNEXEC && type != ET_SCE_EXEC &&
         type != ET_SCE_REPLAY_EXEC && type != ET_EXEC)) {
        return KernelError::NoExec;
    }
    const bool shared = kind == SelfImageKind::SharedObject;
    const auto elf_pheader = obj.elf.GetProgramHeader();
    ImageParams imgp;
    if (const auto error = ScanPhdr(imgp, elf_pheader); error != KernelError::Ok) {
        return error;
    }
    if (shared && !imgp.dynamic) {
        return KernelError::Inval;
    }
    if (!shared && type == ET_SCE_DYNEXEC && !imgp.dynamic) {
        return KernelError::NoExec;
    }
    if (!shared && type == ET_EXEC && imgp.dynamic) {
        return KernelError::NoExec;
    }
    if (imgp.dynamic) {
        const auto containing = std::ranges::find_if(elf_pheader, [&](const auto& phdr) {
            return &phdr != imgp.dynamic && phdr.p_offset <= imgp.dynamic->p_offset &&
                   imgp.dynamic->p_filesz <= phdr.p_filesz &&
                   imgp.dynamic->p_offset - phdr.p_offset <= phdr.p_filesz - imgp.dynamic->p_filesz;
        });
        if (containing == elf_pheader.end()) {
            return KernelError::Inval;
        }
        const u64 dynamic_offset = imgp.dynamic->p_offset - containing->p_offset;
        if (dynamic_offset % alignof(elf_dynamic) ||
            (imgp.dynlib_data && &*containing == imgp.dynlib_data &&
             (imgp.dynamic->p_filesz > imgp.dynlib_data->p_filesz ||
              dynamic_offset > imgp.dynlib_data->p_filesz - imgp.dynamic->p_filesz))) {
            return KernelError::NoExec;
        }
    }

    if (!shared && stack) {
        if (const KernelError error = ExecMapMainStack(*obj.memory, *stack);
            error != KernelError::Ok) {
            return error;
        }
    }
    const auto unmap_stack = [&] {
        if (!shared && stack && stack->stack_size != 0) {
            obj.memory->UnmapMemory(stack->stack_start, stack->stack_size);
            *stack = {};
        }
    };

    obj.mapsize = imgp.max_addr - imgp.min_addr;

    auto& vm_map = obj.memory->GetVmMap();
#ifdef ARCH_X86_64
    auto& address_space = obj.memory->GetAddressSpace();
#endif

    const auto process_budget = vm_map.GetProcessBudget();
    const auto budget =
        shared ? ClassifyModule(obj.lib_path, obj.elf.GetSelfProgramType() & 0xf, process_budget)
               : process_budget;
    if constexpr (std::is_same_v<Image, LibraryInfo>) {
        if (budget == BudgetPtype::System) {
            obj.rtld_flags |= RtldFlags::System;
        }
        if (path.starts_with("/app0/sce_module/") || path.contains("/lib/libc.sprx") ||
            path.contains("/lib/libSceFios2.sprx")) {
            obj.rtld_flags |= RtldFlags::AppModule;
        }
    }
    const bool fixed = /*!shared && type != ET_SCE_DYNEXEC*/ false;
    VAddr image_base = fixed ? imgp.min_addr : PROC_IMAGE_AREA.start;
    if (shared) {
        image_base = budget == BudgetPtype::System ? SYSTEM_DL_AREA.start : DL_AREA.start;
    }
    if (vm_map.GetAslr().IsEnabled() && (shared || type == ET_SCE_DYNEXEC)) {
        const GuestArea area = !shared                         ? PROC_IMAGE_AREA
                               : budget == BudgetPtype::System ? SYSTEM_DL_AREA
                                                               : DL_AREA;
        image_base = PickImageBase(vm_map, area, obj.mapsize);
    }
    image_base = std::max<VAddr>(image_base, imgp.min_addr);
    auto flags = MemoryMapFlags::Void;
    if (fixed) {
        flags |= MemoryMapFlags::Fixed | MemoryMapFlags::NoOverwrite;
    }
    const KernelError result = vm_map.MapMemory(&image_base, obj.mapsize, MemoryProt::NoAccess,
                                                MemoryProt::NoAccess, flags, nullptr, 0, obj.name);
    if (result != KernelError::Ok) {
        unmap_stack();
        return result;
    }
#ifdef ARCH_X86_64
    if (const KernelError error = SelfPatches::ReserveTrampoline(image_base, obj.mapsize, vm_map);
        error != KernelError::Ok) {
        obj.memory->UnmapMemory(image_base, obj.mapsize);
        unmap_stack();
        return error;
    }
#endif
    obj.image_base = image_base;
    obj.relocbase = image_base - imgp.min_addr;
    const auto unmap_image = [&] {
        SelfUnloadImage(*obj.memory, std::exchange(obj.image_base, 0), obj.mapsize);
        unmap_stack();
    };
    if (imgp.text) {
        obj.mapbase = obj.relocbase + imgp.text->p_vaddr;
        obj.text_size = GetAlignedSize(*imgp.text);
    }
    if (imgp.data) {
        // Data runs from the first writable segment that isn't relro to the end of the last
        // segment. Homebrew can keep the GOT in a writable segment of its own, with no relro
        // header.
        const auto in_relro = [&](VAddr addr) {
            return std::ranges::any_of(elf_pheader, [&](const elf_program_header& relro) {
                return (relro.p_type == PT_SCE_RELRO || relro.p_type == PT_GNU_RELRO) &&
                       addr >= relro.p_vaddr && addr - relro.p_vaddr < relro.p_memsz;
            });
        };
        VAddr data_start = imgp.data->p_vaddr;
        for (const auto& phdr : elf_pheader) {
            if (phdr.p_type == PT_LOAD && (phdr.p_flags & PF_WRITE) && !in_relro(phdr.p_vaddr)) {
                data_start = std::min<VAddr>(data_start, phdr.p_vaddr);
            }
        }
        obj.data_addr = obj.relocbase + data_start;
        obj.data_size = imgp.data->p_vaddr + GetAlignedSize(*imgp.data) - data_start;
    } else if (shared) {
        obj.data_addr = obj.mapbase;
        obj.data_size = obj.text_size;
    }
    LOG_INFO(Core_Linker, "Loading module {} to {:#x}", obj.name, obj.image_base);

    auto object = std::make_shared<VmObject>();
    object->type = VmObjectType::Self;
    object->budget_ptype = budget;
    object->vm_container = budget == BudgetPtype::BigApp ? VmContainer::Game : VmContainer::System;
    obj.name.copy(object->vnode.name, sizeof(object->vnode.name) - 1);

    // The end of the pages mapped so far, for a loader segment that shares a page.
    VAddr mapped_end = 0;
    for (u16 i = 0; i < elf_header.e_phnum; ++i) {
        const auto& phdr = elf_pheader[i];
        if ((phdr.p_type != PT_LOAD && phdr.p_type != PT_SCE_RELRO) || phdr.p_memsz == 0) {
            continue;
        }
        const VAddr addr = obj.relocbase + phdr.p_vaddr;
        if (IsLoaderSegment(phdr)) {
            if (const KernelError error = SelfLoadLoaderSegment(obj.elf, vm_map, object, i, addr,
                                                                mapped_end, phdr, obj.name);
                error != KernelError::Ok) {
                unmap_image();
                return error;
            }
            mapped_end =
                std::max<VAddr>(mapped_end, Common::AlignUp(addr + phdr.p_memsz, GUEST_PAGE_SIZE));
            continue;
        }
        mapped_end = std::max<VAddr>(mapped_end, addr + GetAlignedSize(phdr));
        const KernelError error =
            phdr.p_type == PT_SCE_RELRO && process_budget == BudgetPtype::BigApp
                ? SelfLoadSectionRelro(obj.elf, vm_map, *obj.memory, *object, addr, phdr, obj.name)
                : SelfLoadSection(obj.elf, vm_map, *obj.memory, object, i, addr, phdr, obj.name);
        if (error != KernelError::Ok) {
            unmap_image();
            return error;
        }
        if (wire && vm_map.Wire(addr, addr + GetAlignedSize(phdr), VmMapWireFlags::User) !=
                        KernelError::Ok) {
            unmap_image();
            return KernelError::NoMem;
        }
    }

#ifdef ARCH_X86_64
    std::vector<std::pair<VAddr, u64>> executable_segments;
    std::vector<std::span<const u8>> loaded_segments;
#endif
    for (u16 i = 0; i < elf_header.e_phnum; i++) {
        const auto header_type = obj.elf.ElfPheaderTypeStr(elf_pheader[i].p_type);
        switch (elf_pheader[i].p_type) {
        case PT_LOAD:
        case PT_SCE_RELRO: {
            if (elf_pheader[i].p_memsz == 0) {
                LOG_ERROR(Core_Linker, "p_memsz==0 in type {}", header_type);
                continue;
            }
            const u64 segment_addr = elf_pheader[i].p_vaddr + obj.relocbase;
            const u64 segment_file_size = elf_pheader[i].p_filesz;
            const u64 segment_memory_size = GetAlignedSize(elf_pheader[i]);
            if (elf_pheader[i].p_type == PT_SCE_RELRO) {
                obj.relro_addr = segment_addr;
                obj.relro_size = segment_memory_size;
            }
#ifdef ARCH_X86_64
            loaded_segments.emplace_back(reinterpret_cast<const u8*>(segment_addr),
                                         segment_file_size);
            if (elf_pheader[i].p_flags & PF_EXEC) {
                SelfPatches::TrackExecutableSegment(segment_addr, segment_file_size,
                                                    executable_segments);
            }
#endif
            break;
        }
        case PT_DYNAMIC:
        case PT_SCE_DYNLIBDATA:
        case PT_SCE_COMMENT:
            break;
        case PT_TLS:
            obj.tls.init_image_size = elf_pheader[i].p_filesz;
            obj.tls.align = elf_pheader[i].p_align;
            obj.tls.image_virtual_addr = elf_pheader[i].p_vaddr + obj.relocbase;
            obj.tls.image_size = elf_pheader[i].p_memsz;
            break;
        case PT_SCE_PROCPARAM:
            obj.proc_param_virtual_addr = elf_pheader[i].p_vaddr + obj.relocbase;
            obj.proc_param_size = elf_pheader[i].p_filesz;
            break;
        case PT_SCE_MODULE_PARAM:
            obj.module_param_virtual_addr = elf_pheader[i].p_vaddr + obj.relocbase;
            obj.module_param_size = elf_pheader[i].p_filesz;
            break;
        case PT_INTERP: {
            if (elf_pheader[i].p_filesz != 0) {
                obj.interpreter_path.resize(elf_pheader[i].p_filesz);
                if (!obj.elf.TryLoadSegment(std::bit_cast<VAddr>(obj.interpreter_path.data()),
                                            elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                    LOG_WARNING(Core_Linker, "Unable to read {} segment of module {}", header_type,
                                obj.name);
                    obj.interpreter_path.clear();
                    break;
                }
                while (!obj.interpreter_path.empty() && obj.interpreter_path.back() == '\0') {
                    obj.interpreter_path.pop_back();
                }
                LOG_INFO(Core_Linker, "Module interpreter: '{}'", obj.interpreter_path);
            }
            break;
        }
        case PT_SCE_LIBVERSION: {
            // PS5 SELFs leave the library version data out.
            if (elf_pheader[i].p_filesz != 0 && obj.elf.IsSelfFile() &&
                !obj.elf.HoldsFileRange(elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                LOG_DEBUG(Core_Linker, "The SELF of module {} has no {} data", obj.name,
                          header_type);
                break;
            }
            if (elf_pheader[i].p_filesz != 0) {
                std::vector<u8> libver_data(elf_pheader[i].p_filesz);
                if (!obj.elf.TryLoadSegment(std::bit_cast<VAddr>(libver_data.data()),
                                            elf_pheader[i].p_offset, elf_pheader[i].p_filesz)) {
                    LOG_WARNING(Core_Linker, "Unable to read {} segment of module {}", header_type,
                                obj.name);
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
        case PT_GNU_RELRO:
            // A PS5 module's RELRO is PT_GNU_RELRO, read-only once it's relocated.
            if (obj.relro_addr == 0 && elf_pheader[i].p_memsz != 0) {
                obj.relro_addr = obj.relocbase + elf_pheader[i].p_vaddr;
                obj.relro_size = GetAlignedSize(elf_pheader[i]);
            }
            break;
        case PT_GNU_STACK:
        case PT_NOTE:
        case PT_PHDR:
            break;
        case PT_GNU_EH_FRAME: {
            obj.eh_frame_hdr_addr = obj.relocbase + elf_pheader[i].p_vaddr;
            obj.eh_frame_hdr_size = elf_pheader[i].p_memsz;
            const VAddr eh_hdr_start = obj.eh_frame_hdr_addr;
            if constexpr (requires { obj.eh_frame_addr; }) {
                if (shared) {
                    Elf64GetEhFrameInfo(eh_hdr_start, obj.eh_frame_hdr_size, obj.relocbase,
                                        elf_pheader, obj.eh_frame_addr, obj.eh_frame_size);
                }
            }
            break;
        }
        default:
            LOG_ERROR(Core_Linker, "Unimplemented type {}", header_type);
        }
    }

    if constexpr (std::is_same_v<Image, ExecImageParams>) {
        std::vector<MemoryPatcher::Segment> segments;
        // The RELRO is a part of a segment, or one of its own: it's before that one, as it's
        // read-only once it's relocated.
        if (obj.relro_addr != 0) {
            segments.push_back(
                {.address = obj.relro_addr, .size = obj.relro_size, .is_relro = true});
        }
        for (const auto& phdr : elf_pheader) {
            if (phdr.p_type != PT_LOAD || phdr.p_memsz == 0) {
                continue;
            }
            // To the end of its last page, which patches have their own code in.
            const u64 size = GetAlignedSize(phdr);
            segments.push_back({
                .address = obj.relocbase + phdr.p_vaddr,
                .size = size,
                .file_size = std::min<u64>(Common::AlignUp(phdr.p_filesz, GUEST_PAGE_SIZE), size),
                .is_executable = (phdr.p_flags & PF_EXEC) != 0,
                .is_writable = (phdr.p_flags & PF_WRITE) != 0,
            });
        }
        SelfPatches::SetMainImage(obj.name, obj.image_base, obj.mapsize, segments);
    }
#ifdef ARCH_X86_64
    if (const KernelError error =
            SelfPatches::RegisterPatchModule(obj.image_base, obj.mapsize, address_space);
        error != KernelError::Ok) {
        unmap_image();
        return error;
    }
    SelfPatches::ApplyPatches(obj.name, executable_segments, loaded_segments, obj.eh_frame_hdr_addr,
                              obj.eh_frame_hdr_size);
#endif
    if (const KernelError error = ProtectFinalSegments(*obj.memory, obj.elf, obj.relocbase);
        error != KernelError::Ok) {
        unmap_image();
        return error;
    }
    return KernelError::Ok;
}

KernelError SelfLoadSharedObject(LibraryInfo& obj, bool wire) {
    if (const KernelError error = LoadSelfImage(obj, SelfImageKind::SharedObject, wire);
        error != KernelError::Ok) {
        return error;
    }
    return AcquirePerFileInfoObj(obj);
}

KernelError ExecSelfImgact(Proc& process, const std::filesystem::path& path, ExecveImage& image) {
    image = {};
    ExecImageParams image_params{};
    image_params.lib_path = path.generic_string();
    image_params.name = path.filename().string();
    image_params.memory = process.p_dynlib.p_vmspace;
    if (const KernelError error =
            LoadSelfImage(image_params, SelfImageKind::Executable, false, &image.stack);
        error != KernelError::Ok) {
        return error;
    }

    const auto unmap_all = [&] {
        SelfUnloadImage(*image_params.memory, std::exchange(image_params.image_base, 0),
                        image_params.mapsize);
        if (image.stack.stack_size != 0) {
            image_params.memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
            image.stack = {};
        }
    };

    const auto elf_header = image_params.elf.GetElfHeader();
    constexpr u64 DefaultDataLimit = 0x800000000;
    constexpr u32 ProsperoOsRelDate = 0xdbbcc;
    image.entry_addr = image_params.relocbase + elf_header.e_entry;
    image.auxargs = {
        .phdr = 0,
        .phent = elf_header.e_phentsize,
        .phnum = elf_header.e_phnum,
        .pagesz = GUEST_PAGE_SIZE,
        .base = Common::AlignUp(image_params.data_addr + DefaultDataLimit, GUEST_PAGE_SIZE),
        .flags = 0,
        .entry = image.entry_addr,
        .osreldate = ProsperoOsRelDate,
    };

    if (const KernelError error =
            process.p_dynlib.ProcInitializeStep1(image_params, image.main_object);
        error != KernelError::Ok) {
        unmap_all();
        image = {};
        return error;
    }

    if (const KernelError error = process.p_dynlib.ProcInitializeStep2();
        error != KernelError::Ok) {
        process.p_dynlib.DiscardExecObject();
        unmap_all();
        image = {};
        return error;
    }

    process.p_dynlib.CopyExecutableSdkVersion();
    return KernelError::Ok;
}

} // namespace Core
