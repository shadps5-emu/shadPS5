// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's memory.cpp: _sceKernelRtldSetApplicationHeapAPI only.
//   2026-12-13  shadPS4's memory functions, on its rewritten memory manager, as the PS5's
//               libkernel has them. Only PS5 behaviour: no PS4 SDK version checks, so a fixed
//               mapping at address 0 is EINVAL and MapDirectMemory has libkernel's own checks only
//               with DmemCompat. Flexible mapping refuses the flags and prot bits libkernel
//               refuses and drops execute. Named mappings are mapped first, then named, and a
//               naming error is returned with the memory mapped; unnamed ones get no name. The
//               direct memory calls and the queries leave every check to the memory manager. mlock
//               wires memory. AvailableFlexibleMemorySize keeps 1 MiB back and rounds down to
//               MiB, as libkernel does. There is no dmem device yet, so direct mappings go through
//               the memory manager's MapDirectMemory, which checks the length, physical address,
//               memory type and execute (EACCES), and map flags but Fixed, NoOverwrite and
//               NoCoalesce stop with UNIMPLEMENTED.

#include <bit>
#include <cstring>
#include <fmt/format.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "common/alignment.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/linker.h"

namespace Libraries::Kernel {

using Core::KernelError;
using Core::MemoryMapFlags;
using Core::MemoryProt;

namespace {

// A naming call's result, as the kernel's errno.
s32 NameRange(VAddr addr, u64 len, const char* name) {
    if (name == nullptr) {
        LOG_ERROR(Kernel_Vmm, "name is invalid!");
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (std::strlen(name) >= PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH) {
        LOG_ERROR(Kernel_Vmm, "name exceeds 32 bytes!");
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }
    Core::Memory::Instance()->NameVirtualRange(addr, len, name);
    return PROSPERO_OK;
}

// log2 of a mapping's alignment, at least 16 KB, or -1 when it's past 1 GB.
s32 AlignmentShift(u64 alignment) {
    const u32 shift = std::bit_width(std::max<u64>(alignment, 16_KB)) - 1;
    return shift > 30 ? -1 : static_cast<s32>(shift);
}

// Map flags but Fixed, NoOverwrite and NoCoalesce aren't handled: stop rather than map the memory
// without them.
constexpr auto HandledMapFlags =
    MemoryMapFlags::Fixed | MemoryMapFlags::NoOverwrite | MemoryMapFlags::NoCoalesce;

void CheckUnhandledMapFlags(MemoryMapFlags flags) {
    UNIMPLEMENTED_IF_MSG(True(flags & ~HandledMapFlags), "Unhandled map flags {:#x}",
                         static_cast<u32>(flags & ~HandledMapFlags));
}

} // namespace

void PS5_SYSV_ABI _sceKernelRtldSetApplicationHeapAPI(void* func[]) {
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    linker->SetHeapAPI(func);
}

s32 PS5_SYSV_ABI sceKernelVirtualQuery(const void* addr, s32 flags, ProsperoVirtualQueryInfo* info,
                                       u64 infoSize) {
    const s32 ret = ToProsperoError(
        Core::Memory::Instance()->VirtualQuery(std::bit_cast<VAddr>(addr), flags, info));
    LOG_INFO(Kernel_Vmm, "called addr = {}, flags = {:#x}, size = {:#x}, ret = {:#x}",
             fmt::ptr(addr), flags, infoSize, ret);
    return ret;
}

s32 PS5_SYSV_ABI sceKernelQueryMemoryProtection(void* addr, void** start, void** end, s32* prot) {
    LOG_INFO(Kernel_Vmm, "called addr = {}", fmt::ptr(addr));
    VAddr start_addr{};
    VAddr end_addr{};
    u32 protection{};
    const KernelError ret = Core::Memory::Instance()->QueryProtection(
        std::bit_cast<VAddr>(addr), &start_addr, &end_addr, &protection);
    if (ret != KernelError::Ok) {
        return ToProsperoError(ret);
    }
    if (start != nullptr) {
        *start = reinterpret_cast<void*>(start_addr);
    }
    if (end != nullptr) {
        *end = reinterpret_cast<void*>(end_addr);
    }
    if (prot != nullptr) {
        *prot = static_cast<s32>(protection & static_cast<u32>(MemoryProt::All));
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelIsStack(void* addr, void** start, void** end) {
    LOG_DEBUG(Kernel_Vmm, "called, addr = {}", fmt::ptr(addr));
    VAddr start_addr{};
    VAddr end_addr{};
    Core::VmEntryFlags eflags{};
    if (const KernelError ret = Core::Memory::Instance()->QueryProtection(
            std::bit_cast<VAddr>(addr), &start_addr, &end_addr, nullptr, &eflags);
        ret != KernelError::Ok) {
        return ToProsperoError(ret);
    }
    if (False(eflags & (Core::VmEntryFlags::GrowsDown | Core::VmEntryFlags::GrowsUp))) {
        start_addr = 0;
        end_addr = 0;
    }
    if (start != nullptr) {
        *start = reinterpret_cast<void*>(start_addr);
    }
    if (end != nullptr) {
        *end = reinterpret_cast<void*>(end_addr);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelSetVirtualRangeName(const void* addr, u64 len, const char* name) {
    return NameRange(std::bit_cast<VAddr>(addr), len, name);
}

s32 PS5_SYSV_ABI sceKernelClearVirtualRangeName(const void* addr, u64 len) {
    return NameRange(std::bit_cast<VAddr>(addr), len, "");
}

s32 PS5_SYSV_ABI sceKernelMapNamedFlexibleMemory(void** addr_in_out, u64 len, s32 prot, s32 flags,
                                                 const char* name) {
    LOG_INFO(Kernel_Vmm, "in_addr = {}, len = {:#x}, prot = {:#x}, flags = {:#x}, name = '{}'",
             fmt::ptr(*addr_in_out), len, prot, flags, name ? name : "(null)");
    const s32 ret = sceKernelMapFlexibleMemory(addr_in_out, len, prot, flags);
    if (ret != PROSPERO_OK) {
        return ret;
    }
    // Named once mapped: the memory stays mapped when the name is refused.
    return NameRange(reinterpret_cast<VAddr>(*addr_in_out), len, name);
}

s32 PS5_SYSV_ABI sceKernelMapFlexibleMemory(void** addr_in_out, u64 len, s32 prot, s32 flags) {
    // libkernel's checks: a whole number of pages, only the Fixed, NoOverwrite and NoCoalesce
    // flags, no prot bit past 0x3FF but execute, which flexible memory drops, and no fixed
    // mapping at address 0.
    VAddr addr = reinterpret_cast<VAddr>(*addr_in_out);
    if (len < 16_KB || !Common::Is16KBAligned(len) || (flags & 0x88000) != 0 ||
        (flags & 0xFFB77F6F) != 0 || (prot & 0xFFFFFC08) != 0) {
        LOG_ERROR(Kernel_Vmm, "len {:#x}, prot {:#x} or flags {:#x} is invalid!", len, prot, flags);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const auto map_flags = static_cast<MemoryMapFlags>(flags);
    if (True(map_flags & MemoryMapFlags::Fixed) && addr == 0) {
        LOG_ERROR(Kernel_Vmm, "Fixed mapping at address 0");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    prot &= ~static_cast<s32>(MemoryProt::CpuExec);

    const s32 ret = ToProsperoError(Core::Memory::Instance()->MapMemory(
        &addr, len, static_cast<MemoryProt>(prot), map_flags | MemoryMapFlags::Anon, -1, 0, ""));
    if (ret == PROSPERO_OK) {
        *addr_in_out = reinterpret_cast<void*>(addr);
    }
    LOG_INFO(Kernel_Vmm, "out_addr = {}, ret = {:#x}", fmt::ptr(*addr_in_out), ret);
    return ret;
}

s32 PS5_SYSV_ABI sceKernelReserveVirtualRange(void** addr_in_out, u64 len, s32 flags,
                                              u64 alignment) {
    LOG_INFO(Kernel_Vmm, "addr = {}, len = {:#x}, flags = {:#x}, alignment = {:#x}",
             fmt::ptr(*addr_in_out), len, flags, alignment);
    // libkernel's checks: alignment a power of two of 16 KB to 1 GB, whole pages, only the
    // Fixed, NoOverwrite and NoCoalesce flags, and no fixed mapping at address 0.
    VAddr addr = reinterpret_cast<VAddr>(*addr_in_out);
    const s32 shift = AlignmentShift(alignment);
    if ((alignment & (alignment - 1)) != 0 || !Common::Is16KBAligned(alignment | len | addr) ||
        (flags & 0xFFBFFF6F) != 0 || shift < 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const auto map_flags = static_cast<MemoryMapFlags>(flags);
    if (True(map_flags & MemoryMapFlags::Fixed) && addr == 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const s32 ret = ToProsperoError(Core::Memory::Instance()->MapMemory(
        &addr, len, MemoryProt::NoAccess,
        map_flags | MemoryMapFlags::Shared | MemoryMapFlags::Void | Core::MapAlignment(shift), -1,
        0, ""));
    if (ret == PROSPERO_OK) {
        *addr_in_out = reinterpret_cast<void*>(addr);
    }
    return ret;
}

void* PS5_SYSV_ABI posix_mmap(void* addr, u64 len, s32 prot, s32 flags, s32 fd, s64 offset) {
    LOG_INFO(Kernel_Vmm,
             "called addr = {}, len = {:#x}, prot = {:#x}, flags = {:#x}, fd = {}, offset = {:#x}",
             fmt::ptr(addr), len, prot, flags, fd, offset);
    if (len == 0) {
        *__Error() = Core::ToErrno(KernelError::Inval);
        return reinterpret_cast<void*>(-1);
    }
    VAddr out = reinterpret_cast<VAddr>(addr);
    const KernelError ret =
        Core::Memory::Instance()->MapMemory(&out, len, static_cast<MemoryProt>(prot),
                                            static_cast<MemoryMapFlags>(flags), fd, offset, "");
    if (ret != KernelError::Ok) {
        *__Error() = Core::ToErrno(ret);
        return reinterpret_cast<void*>(-1);
    }
    return reinterpret_cast<void*>(out);
}

s32 PS5_SYSV_ABI sceKernelMmap(void* addr, u64 len, s32 prot, s32 flags, s32 fd, s64 offset,
                               void** res) {
    void* out = posix_mmap(addr, len, prot, flags, fd, offset);
    if (out == reinterpret_cast<void*>(-1)) {
        return ErrnoToSceKernelError(*__Error());
    }
    *res = out;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelMprotect(const void* addr, u64 size, s32 prot) {
    LOG_INFO(Kernel_Vmm, "called addr = {}, size = {:#x}, prot = {:#x}", fmt::ptr(addr), size,
             prot);
    // TODO: invalidate the GPU's caches of the range, with the GPU.
    return ToProsperoError(Core::Memory::Instance()->Protect(reinterpret_cast<VAddr>(addr), size,
                                                             static_cast<MemoryProt>(prot)));
}

s32 PS5_SYSV_ABI posix_mprotect(const void* addr, u64 size, s32 prot) {
    s32 result = sceKernelMprotect(addr, size, prot);
    if (result < 0) {
        ErrSceToPosix(result);
        return -1;
    }
    return result;
}

s32 PS5_SYSV_ABI sceKernelMtypeprotect(const void* addr, u64 size, s32 type, s32 prot) {
    LOG_INFO(Kernel_Vmm, "called addr = {}, size = {:#x}, type = {}, prot = {:#x}", fmt::ptr(addr),
             size, type, prot);
    return ToProsperoError(Core::Memory::Instance()->ProtectType(
        reinterpret_cast<VAddr>(addr), size, static_cast<Core::DmemMemoryType>(type),
        static_cast<MemoryProt>(prot)));
}

s32 PS5_SYSV_ABI sceKernelMunmap(void* addr, u64 len) {
    LOG_INFO(Kernel_Vmm, "addr = {}, len = {:#x}", fmt::ptr(addr), len);
    if (len == 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return ToProsperoError(Core::Memory::Instance()->UnmapMemory(std::bit_cast<VAddr>(addr), len));
}

s32 PS5_SYSV_ABI posix_munmap(void* addr, u64 len) {
    s32 result = sceKernelMunmap(addr, len);
    if (result < 0) {
        LOG_ERROR(Lib_Kernel, "posix_munmap: error = {}", result);
        ErrSceToPosix(result);
        return -1;
    }
    return result;
}

s32 PS5_SYSV_ABI posix_mlock(const void* addr, u64 len) {
    LOG_DEBUG(Kernel_Vmm, "addr = {}, len = {:#x}", fmt::ptr(addr), len);
    const VAddr raw_addr = reinterpret_cast<VAddr>(addr);
    if (raw_addr + len < raw_addr) {
        *__Error() = Core::ToErrno(KernelError::Inval);
        return -1;
    }
    // Wires the pages, which counts them in the game's budget. Pages that aren't mapped are
    // ENOMEM, as FreeBSD's mlock has it.
    const VAddr start = Common::AlignDown(raw_addr, 16_KB);
    const VAddr end = Common::AlignUp(raw_addr + len, 16_KB);
    if (Core::Memory::Instance()->GetVmMap().Wire(start, end, Core::VmMapWireFlags::User) !=
        KernelError::Ok) {
        *__Error() = Core::ToErrno(KernelError::NoMem);
        return -1;
    }
    return 0;
}

s32 PS5_SYSV_ABI sceKernelMlock(void* addr, u64 len) {
    s32 result = posix_mlock(addr, len);
    if (result < 0) {
        LOG_ERROR(Kernel_Vmm, "addr = {}, len = {:#x}, error = {:#x}", fmt::ptr(addr), len,
                  *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelReleaseFlexibleMemory(void* addr, u64 len) {
    LOG_DEBUG(Kernel_Vmm, "addr = {}, len = {:#x}", fmt::ptr(addr), len);
    if (!Common::Is16KBAligned(reinterpret_cast<VAddr>(addr) | len)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    // libkernel's madvise(MADV_FREE): the pages' contents may be dropped.
#if defined(_WIN32)
    if (len != 0 && !VirtualAlloc(addr, len, MEM_RESET, PAGE_READWRITE)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
#elif defined(__APPLE__)
    if (madvise(addr, len, MADV_FREE) != 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
#else
    if (madvise(addr, len, MADV_DONTNEED) != 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
#endif
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelAvailableFlexibleMemorySize(u64* size_out) {
    // libkernel keeps 1 MiB back, and rounds down to MiB.
    const u64 available = Core::Memory::Instance()->GetAvailableFlexibleSize();
    *size_out = available >= 1_MB ? Common::AlignDown(available - 1_MB, 1_MB) : 0;
    LOG_INFO(Kernel_Vmm, "called size = {:#x}", *size_out);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelConfiguredFlexibleMemorySize(u64* size_out) {
    *size_out = Core::Memory::Instance()->GetTotalFlexibleSize();
    return PROSPERO_OK;
}

u64 PS5_SYSV_ABI sceKernelGetDirectMemorySize() {
    LOG_TRACE(Kernel_Vmm, "called");
    return Core::Memory::Instance()->GetTotalDirectSize();
}

s32 PS5_SYSV_ABI sceKernelAllocateDirectMemory(s64 search_start, s64 search_end, u64 len,
                                               u64 alignment, s32 memory_type, s64* phys_addr_out) {
    PAddr phys_addr{};
    const s32 ret = ToProsperoError(Core::Memory::Instance()->GetDmemManager().Allocate(
        search_start, search_end, len, alignment, memory_type, &phys_addr));
    LOG_INFO(Kernel_Vmm,
             "search_start = {:#x}, search_end = {:#x}, len = {:#x}, alignment = {:#x}, "
             "memory_type = {}, phys_addr = {:#x}, ret = {:#x}",
             search_start, search_end, len, alignment, memory_type, phys_addr, ret);
    if (ret == PROSPERO_OK) {
        *phys_addr_out = static_cast<s64>(phys_addr);
    }
    return ret;
}

s32 PS5_SYSV_ABI sceKernelAllocateMainDirectMemory(u64 len, u64 alignment, s32 memory_type,
                                                   s64* phys_addr_out) {
    const auto search_end = static_cast<s64>(sceKernelGetDirectMemorySize());
    return sceKernelAllocateDirectMemory(0, search_end, len, alignment, memory_type, phys_addr_out);
}

s32 PS5_SYSV_ABI sceKernelAvailableDirectMemorySize(s64 search_start, s64 search_end, u64 alignment,
                                                    s64* phys_addr_out, u64* size_out) {
    LOG_INFO(Kernel_Vmm, "called search_start = {:#x}, search_end = {:#x}, alignment = {:#x}",
             search_start, search_end, alignment);
    PAddr phys_addr{};
    u64 size{};
    const s32 ret = ToProsperoError(Core::Memory::Instance()->GetDmemManager().QueryAvailable(
        search_start, search_end, alignment, &phys_addr, &size));
    if (ret != PROSPERO_OK) {
        return ret;
    }
    // libkernel writes only the outputs it's given.
    if (phys_addr_out != nullptr) {
        *phys_addr_out = static_cast<s64>(phys_addr);
    }
    if (size_out != nullptr) {
        *size_out = size;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelCheckedReleaseDirectMemory(s64 start, u64 len) {
    LOG_INFO(Kernel_Vmm, "called start = {:#x}, len = {:#x}", start, len);
    return ToProsperoError(Core::Memory::Instance()->GetDmemManager().Free(start, len, true));
}

s32 PS5_SYSV_ABI sceKernelReleaseDirectMemory(s64 start, u64 len) {
    LOG_INFO(Kernel_Vmm, "called start = {:#x}, len = {:#x}", start, len);
    return ToProsperoError(Core::Memory::Instance()->GetDmemManager().Free(start, len, false));
}

s32 PS5_SYSV_ABI sceKernelGetDirectMemoryType(s64 start, s32* memory_type, s64* region_start,
                                              s64* region_end) {
    LOG_INFO(Kernel_Vmm, "called start = {:#x}", start);
    PAddr out_start{};
    PAddr out_end{};
    const KernelError ret = Core::Memory::Instance()->GetDmemManager().GetDirectMemoryType(
        start, memory_type, &out_start, &out_end);
    // EINVAL or ENOENT, the only errors libkernel passes on.
    if (ret != KernelError::Ok) {
        return ToProsperoError(ret);
    }
    *region_start = static_cast<s64>(out_start);
    *region_end = static_cast<s64>(out_end);
    return PROSPERO_OK;
}

namespace {

// MapDirectMemory: type -1 keeps the memory type of the allocation.
s32 MapDirect(void** addr, u64 len, s32 prot, s32 flags, s64 phys_addr, u64 alignment,
              bool libkernel_checks, s32 type = -1) {
    LOG_INFO(Kernel_Vmm,
             "in_addr = {}, len = {:#x}, prot = {:#x}, flags = {:#x}, phys_addr = {:#x}, "
             "alignment = {:#x}, type = {}",
             fmt::ptr(*addr), len, prot, flags, phys_addr, alignment, type);

    VAddr in_addr = reinterpret_cast<VAddr>(*addr);
    auto map_flags = static_cast<MemoryMapFlags>(flags);
    if (libkernel_checks) {
        // DmemCompat: alignment a power of two; address, length, physical address and alignment
        // in whole pages; no prot bit past 0x3FF, nor execute; only the Fixed, 0x40,
        // NoOverwrite, DmemCompat, System, 0x200000 and NoCoalesce flags; and no fixed mapping
        // at address 0. DmemCompat is libkernel's alone.
        if ((alignment & (alignment - 1)) != 0 ||
            !Common::Is16KBAligned(alignment | static_cast<u64>(phys_addr) | len | in_addr) ||
            (prot & 0xFFFFFC0C) != 0 || (flags & 0xFF9FDB2F) != 0) {
            LOG_ERROR(Kernel_Vmm, "Arguments are invalid!");
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        if (True(map_flags & MemoryMapFlags::Fixed) && in_addr == 0) {
            LOG_ERROR(Kernel_Vmm, "Fixed mapping at address 0");
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        map_flags &= ~MemoryMapFlags::DmemCompat;
    } else if ((alignment & ((alignment - 1) | 0x3FFF)) != 0 ||
               static_cast<u32>(flags) > 0xFFFFFF) {
        // Alignment 0 or a power of two of 16 KB on, and flags in 24 bits.
        LOG_ERROR(Kernel_Vmm, "Alignment {:#x} or flags {:#x} is invalid!", alignment, flags);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const s32 shift = AlignmentShift(alignment);
    if (shift < 0) {
        LOG_ERROR(Kernel_Vmm, "Alignment {:#x} is past 1 GB!", alignment);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    // The kernel's checks.
    if (len == 0 || !Common::Is16KBAligned(len)) {
        LOG_ERROR(Kernel_Vmm, "Map size is either zero or not 16KB aligned!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (phys_addr < 0 || !Common::Is16KBAligned(phys_addr)) {
        LOG_ERROR(Kernel_Vmm, "Physical address {:#x} is invalid!", phys_addr);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    // The memory types of the PS5, and -1 for the allocation's own.
    if (type < -1 || type >= static_cast<s32>(Core::DmemManager::MTYPE_END)) {
        LOG_ERROR(Kernel_Vmm, "Invalid memory type {}", type);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const auto mem_prot = static_cast<MemoryProt>(prot);
    if (True(mem_prot & MemoryProt::CpuExec)) {
        LOG_ERROR(Kernel_Vmm, "Executable permissions are not allowed.");
        return PROSPERO_KERNEL_ERROR_EACCES;
    }

    CheckUnhandledMapFlags(map_flags);
    // EACCES when any page of the physical range isn't allocated. Mapped pages may be mapped
    // again.
    const s32 result = ToProsperoError(Core::Memory::Instance()->MapDirectMemory(
        &in_addr, len, static_cast<Core::DmemMemoryType>(type), mem_prot, map_flags, phys_addr,
        static_cast<u32>(shift)));
    if (result == PROSPERO_OK) {
        *addr = reinterpret_cast<void*>(in_addr);
    }
    LOG_INFO(Kernel_Vmm, "out_addr = {}, ret = {:#x}", fmt::ptr(*addr), result);
    return result;
}

// libkernel checks MapDirectMemory's arguments itself with DmemCompat, and leaves them to the
// kernel otherwise.
bool HasLibkernelMapChecks(s32 flags) {
    return True(static_cast<MemoryMapFlags>(flags) & MemoryMapFlags::DmemCompat);
}

} // namespace

s32 PS5_SYSV_ABI sceKernelMapNamedDirectMemory(void** addr, u64 len, s32 prot, s32 flags,
                                               s64 phys_addr, u64 alignment, const char* name) {
    const s32 ret =
        MapDirect(addr, len, prot, flags, phys_addr, alignment, HasLibkernelMapChecks(flags));
    if (ret != PROSPERO_OK) {
        return ret;
    }
    // Named once mapped: the memory stays mapped when the name is refused.
    return NameRange(reinterpret_cast<VAddr>(*addr), len, name);
}

s32 PS5_SYSV_ABI sceKernelMapDirectMemory(void** addr, u64 len, s32 prot, s32 flags, s64 phys_addr,
                                          u64 alignment) {
    return MapDirect(addr, len, prot, flags, phys_addr, alignment, HasLibkernelMapChecks(flags));
}

s32 PS5_SYSV_ABI sceKernelMapDirectMemory2(void** addr, u64 len, s32 type, s32 prot, s32 flags,
                                           s64 phys_addr, u64 alignment) {
    return MapDirect(addr, len, prot, flags, phys_addr, alignment, false, type);
}

s32 PS5_SYSV_ABI sceKernelDirectMemoryQuery(s64 offset, s32 flags, ProsperoQueryInfo* query_info,
                                            u64 info_size) {
    LOG_INFO(Kernel_Vmm, "called offset = {:#x}, flags = {:#x}, info_size = {:#x}", offset, flags,
             info_size);
    PAddr start{};
    PAddr end{};
    s32 memory_type{};
    const s32 ret = ToProsperoError(Core::Memory::Instance()->GetDmemManager().Query(
        offset, (flags & PROSPERO_KERNEL_DMQ_FIND_NEXT) != 0, &start, &end, &memory_type));
    if (ret == PROSPERO_OK) {
        query_info->start = start;
        query_info->end = end;
        query_info->memoryType = memory_type;
    }
    return ret;
}

void RegisterMemory(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("p5EcQeEeJAE", "libkernel", 1, "libkernel", _sceKernelRtldSetApplicationHeapAPI);
    LIB_FUNCTION("rVjRvHJ0X6c", "libkernel", 1, "libkernel", sceKernelVirtualQuery);
    LIB_FUNCTION("WFcfL2lzido", "libkernel", 1, "libkernel", sceKernelQueryMemoryProtection);
    LIB_FUNCTION("yDBwVAolDgg", "libkernel", 1, "libkernel", sceKernelIsStack);
    LIB_FUNCTION("DGMG3JshrZU", "libkernel", 1, "libkernel", sceKernelSetVirtualRangeName);
    LIB_FUNCTION("mkgXxsoxWHg", "libkernel", 1, "libkernel", sceKernelClearVirtualRangeName);
    LIB_FUNCTION("mL8NDH86iQI", "libkernel", 1, "libkernel", sceKernelMapNamedFlexibleMemory);
    LIB_FUNCTION("IWIBBdTHit4", "libkernel", 1, "libkernel", sceKernelMapFlexibleMemory);
    LIB_FUNCTION("7oxv3PPCumo", "libkernel", 1, "libkernel", sceKernelReserveVirtualRange);
    LIB_FUNCTION("BPE9s9vQQXo", "libkernel", 1, "libkernel", posix_mmap);
    LIB_FUNCTION("BPE9s9vQQXo", "libScePosix", 1, "libkernel", posix_mmap);
    LIB_FUNCTION("PGhQHd-dzv8", "libkernel", 1, "libkernel", sceKernelMmap);
    LIB_FUNCTION("vSMAm3cxYTY", "libkernel", 1, "libkernel", sceKernelMprotect);
    LIB_FUNCTION("YQOfxL4QfeU", "libkernel", 1, "libkernel", posix_mprotect);
    LIB_FUNCTION("YQOfxL4QfeU", "libScePosix", 1, "libkernel", posix_mprotect);
    LIB_FUNCTION("9bfdLIyuwCY", "libkernel", 1, "libkernel", sceKernelMtypeprotect);
    LIB_FUNCTION("cQke9UuBQOk", "libkernel", 1, "libkernel", sceKernelMunmap);
    LIB_FUNCTION("UqDGjXA5yUM", "libkernel", 1, "libkernel", posix_munmap);
    LIB_FUNCTION("UqDGjXA5yUM", "libScePosix", 1, "libkernel", posix_munmap);
    LIB_FUNCTION("3k6kx-zOOSQ", "libkernel", 1, "libkernel", sceKernelMlock);
    LIB_FUNCTION("mTBZfEal2Bw", "libkernel", 1, "libkernel", posix_mlock);
    LIB_FUNCTION("mTBZfEal2Bw", "libScePosix", 1, "libkernel", posix_mlock);
    LIB_FUNCTION("teiItL2boFw", "libkernel", 1, "libkernel", sceKernelReleaseFlexibleMemory);
    LIB_FUNCTION("aNz11fnnzi4", "libkernel", 1, "libkernel", sceKernelAvailableFlexibleMemorySize);
    LIB_FUNCTION("n1-v6FgU7MQ", "libkernel", 1, "libkernel", sceKernelConfiguredFlexibleMemorySize);
    LIB_FUNCTION("pO96TwzOm5E", "libkernel", 1, "libkernel", sceKernelGetDirectMemorySize);
    LIB_FUNCTION("rTXw65xmLIA", "libkernel", 1, "libkernel", sceKernelAllocateDirectMemory);
    LIB_FUNCTION("B+vc2AO2Zrc", "libkernel", 1, "libkernel", sceKernelAllocateMainDirectMemory);
    LIB_FUNCTION("C0f7TJcbfac", "libkernel", 1, "libkernel", sceKernelAvailableDirectMemorySize);
    LIB_FUNCTION("hwVSPCmp5tM", "libkernel", 1, "libkernel", sceKernelCheckedReleaseDirectMemory);
    LIB_FUNCTION("MBuItvba6z8", "libkernel", 1, "libkernel", sceKernelReleaseDirectMemory);
    LIB_FUNCTION("BC+OG5m9+bw", "libkernel", 1, "libkernel", sceKernelGetDirectMemoryType);
    LIB_FUNCTION("L-Q3LEjIbgA", "libkernel", 1, "libkernel", sceKernelMapDirectMemory);
    LIB_FUNCTION("BQQniolj9tQ", "libkernel", 1, "libkernel", sceKernelMapDirectMemory2);
    LIB_FUNCTION("NcaWUxfMNIQ", "libkernel", 1, "libkernel", sceKernelMapNamedDirectMemory);
    LIB_FUNCTION("BHouLQzh0X0", "libkernel", 1, "libkernel", sceKernelDirectMemoryQuery);
}

} // namespace Libraries::Kernel
