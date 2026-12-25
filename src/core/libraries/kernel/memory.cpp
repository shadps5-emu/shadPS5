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
//   2026-12-13  Registered as HLE exports, and the heap API goes to the new linker.
//   2026-12-22  The system's zone, 0x7f0000000 to 0xff0000000, as the PS5's kernel (13.60) keeps
//               it from a game: direct memory isn't mapped there but with DmemCompat (EINVAL when
//               fixed, looked for after it otherwise), and the virtual query doesn't show what is
//               there. System modules aren't kept from it. Direct memory's map flags and prot
//               bits are the kernel's: execute is EINVAL, not EACCES.
//   2026-12-22  Flexible and direct memory that a system module maps with no address goes to the
//               system's heap, as libkernel and the kernel have it.
//   2026-12-23  shadPS4's sceKernelIsAddressSanitizerEnabled, and what else the games' libc.prx
//               asks as it starts: no sanitizer replaces its allocators, and no module keeps a
//               segment for its heap's traces.
//   2026-12-24  What the firmware's libSceLibcInternal asks as it starts its heap:
//               sceKernelMapNamedSystemFlexibleMemory and the sanitizer's internal calls.
//   2026-12-25  shadPS4's sceKernelBatchMap and sceKernelBatchMap2, with a protection past 0x7F, as
//               the PS5's GPU bits are, and its PRT apertures. Unreal Engine 5 maps all of its
//               memory so.

#include <array>
#include <bit>
#include <cstring>
#include <mutex>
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
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/host_call.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"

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

// Whether the caller is the game, not a system module: the kernel goes by the return address.
bool IsCalledByGame() {
    const VAddr caller = Core::g_guest_caller_address;
    return caller < Core::SYSTEM_ZONE.start || caller >= Core::SYSTEM_ZONE.end;
}

// The same as libkernel asks it, which looks for the system modules' own area.
bool IsCalledBySystemModule() {
    const VAddr caller = Core::g_guest_caller_address;
    return caller >= Core::SYSTEM_DL_AREA.start && caller < Core::SYSTEM_DL_AREA.end;
}

VAddr SystemHeapStart() {
    return Core::Memory::Instance()->GetVmMap().GetAslr().SystemHeapStart();
}

void CheckUnhandledMapFlags(MemoryMapFlags flags) {
    UNIMPLEMENTED_IF_MSG(True(flags & ~HandledMapFlags), "Unhandled map flags {:#x}",
                         static_cast<u32>(flags & ~HandledMapFlags));
}

} // namespace

void PS5_SYSV_ABI _sceKernelRtldSetApplicationHeapAPI(void* func[]) {
    auto& dl = Core::CurProc().p_dynlib;
    dl.SetHeapApi(func);
}

s32 PS5_SYSV_ABI sceKernelVirtualQuery(const void* addr, s32 flags, ProsperoVirtualQueryInfo* info,
                                       u64 infoSize) {
    const bool hide_system = IsCalledByGame() && (flags & PROSPERO_KERNEL_VQ_SHOW_SYSTEM) == 0;
    const s32 ret = ToProsperoError(Core::Memory::Instance()->VirtualQuery(
        std::bit_cast<VAddr>(addr), flags, info, hide_system));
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
    if (addr == 0 && IsCalledBySystemModule()) {
        addr = SystemHeapStart();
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

s32 PS5_SYSV_ABI sceKernelMapNamedSystemFlexibleMemory(void** addr_in_out, u64 len, s32 prot,
                                                       s32 flags, const char* name) {
    // libSceLibcInternal passes flag 0x8000, which the games' call refuses. It is dropped: there is
    // no system budget of flexible memory, so this is the game's.
    constexpr s32 SYSTEM_FLEXIBLE_FLAG = 0x8000;
    return sceKernelMapNamedFlexibleMemory(addr_in_out, len, prot, flags & ~SYSTEM_FLEXIBLE_FLAG,
                                           name);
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
        if (in_addr == 0 && IsCalledBySystemModule()) {
            in_addr = SystemHeapStart();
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
    if (!libkernel_checks) {
        // mmap_dmem's. DmemCompat goes through mmap, which has neither check.
        if ((flags & 0x9FDF2F) != 0) {
            LOG_ERROR(Kernel_Vmm, "Flags {:#x} are invalid!", flags);
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        // The system's zone isn't the game's. Ending right where it starts counts as in it.
        const bool in_zone = in_addr != 0 && in_addr < Core::SYSTEM_ZONE.end &&
                             in_addr + len >= Core::SYSTEM_ZONE.start;
        if (in_zone && IsCalledByGame()) {
            if (True(map_flags & MemoryMapFlags::Fixed)) {
                LOG_ERROR(Kernel_Vmm, "Fixed mapping at {:#x} is in the system's addresses",
                          in_addr);
                return PROSPERO_KERNEL_ERROR_EINVAL;
            }
            in_addr = Core::SYSTEM_ZONE.end;
        }
        // Not when fixed, which is an error at 0.
        if (in_addr == 0 && !IsCalledByGame() && False(map_flags & MemoryMapFlags::Fixed)) {
            in_addr = SystemHeapStart();
        }
    }
    // The memory types of the PS5, and -1 for the allocation's own.
    if (type < -1 || type >= static_cast<s32>(Core::DmemManager::MTYPE_END)) {
        LOG_ERROR(Kernel_Vmm, "Invalid memory type {}", type);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    // Execute, and the bits that aren't a protection.
    if ((prot & 0xFFFFFC0C) != 0) {
        LOG_ERROR(Kernel_Vmm, "Protection {:#x} is invalid!", prot);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const auto mem_prot = static_cast<MemoryProt>(prot);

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

namespace {

// One of a batch map's entries.
s32 MapEntry(ProsperoKernelBatchMapEntry& entry, s32 flags) {
    if (entry.length == 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    void* addr = reinterpret_cast<void*>(entry.start);
    // A byte of bits, with no sign: 0xC2 is a common one.
    const s32 prot = static_cast<u8>(entry.protection);
    s32 result = PROSPERO_KERNEL_ERROR_EINVAL;
    switch (static_cast<ProsperoKernelMapEntryOperation>(entry.operation)) {
    case ProsperoKernelMapEntryOperation::MapDirect:
        result = sceKernelMapDirectMemory(&addr, entry.length, prot, flags, entry.offset, 0);
        break;
    case ProsperoKernelMapEntryOperation::Unmap:
        return sceKernelMunmap(addr, entry.length);
    case ProsperoKernelMapEntryOperation::Protect:
        return sceKernelMprotect(addr, entry.length, prot);
    case ProsperoKernelMapEntryOperation::MapFlexible:
        result = sceKernelMapFlexibleMemory(&addr, entry.length, prot, flags);
        break;
    case ProsperoKernelMapEntryOperation::TypeProtect:
        return sceKernelMtypeprotect(addr, entry.length, entry.type, prot);
    default:
        break;
    }
    if (result == PROSPERO_OK) {
        entry.start = reinterpret_cast<uintptr_t>(addr);
    }
    return result;
}

struct PrtAperture {
    u64 addr;
    u64 len;
};

// Where a game may have its partially resident textures.
constexpr u64 PRT_AREA_START = 0x1000000000;
constexpr u64 PRT_AREA_END = 0xfc00000000;
std::mutex g_prt_mutex;
std::array<PrtAperture, PROSPERO_KERNEL_MAX_PRT_APERTURE_INDEX + 1> g_prt_apertures{};

} // namespace

s32 PS5_SYSV_ABI sceKernelBatchMap(ProsperoKernelBatchMapEntry* entries, s32 num_entries,
                                   s32* num_entries_out) {
    return sceKernelBatchMap2(entries, num_entries, num_entries_out,
                              static_cast<s32>(MemoryMapFlags::Fixed));
}

s32 PS5_SYSV_ABI sceKernelBatchMap2(ProsperoKernelBatchMapEntry* entries, s32 num_entries,
                                    s32* num_entries_out, s32 flags) {
    s32 result = PROSPERO_OK;
    s32 done = 0;
    if (num_entries < 0) {
        result = PROSPERO_KERNEL_ERROR_EINVAL;
    } else if (entries == nullptr && num_entries != 0) {
        result = PROSPERO_KERNEL_ERROR_EFAULT;
    }
    while (result == PROSPERO_OK && done < num_entries) {
        auto& entry = entries[done];
        result = MapEntry(entry, flags);
        if (result != PROSPERO_OK) {
            LOG_ERROR(Kernel_Vmm,
                      "Entry {} of {}: operation = {}, start = {:#x}, len = {:#x}, offset = {:#x}, "
                      "prot = {:#x}, type = {}, flags = {:#x}: {:#x}",
                      done, num_entries, entry.operation, entry.start, entry.length, entry.offset,
                      static_cast<u8>(entry.protection), entry.type, flags,
                      static_cast<u32>(result));
            break;
        }
        ++done;
    }
    if (num_entries_out != nullptr) {
        *num_entries_out = done;
    }
    return result;
}

s32 PS5_SYSV_ABI sceKernelSetPrtAperture(s32 index, void* addr, u64 len) {
    const u64 start = reinterpret_cast<u64>(addr);
    LOG_INFO(Kernel_Vmm, "index = {}, addr = {:#x}, len = {:#x}", index, start, len);
    if (index < 0 || index > PROSPERO_KERNEL_MAX_PRT_APERTURE_INDEX ||
        !Common::Is16KBAligned(start | len) ||
        (len != 0 &&
         (start < PRT_AREA_START || start >= PRT_AREA_END || len > PRT_AREA_END - start))) {
        LOG_ERROR(Kernel_Vmm, "Arguments are invalid!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    // TODO: the GPU reads 0 from the pages of an aperture that aren't mapped.
    std::scoped_lock lock{g_prt_mutex};
    g_prt_apertures[index] = {start, len};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelGetPrtAperture(s32 index, void** addr, u64* len) {
    if (index < 0 || index > PROSPERO_KERNEL_MAX_PRT_APERTURE_INDEX) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    std::scoped_lock lock{g_prt_mutex};
    *addr = reinterpret_cast<void*>(g_prt_apertures[index].addr);
    *len = g_prt_apertures[index].len;
    return PROSPERO_OK;
}

u32 PS5_SYSV_ABI sceKernelIsAddressSanitizerEnabled() {
    return 0;
}

const void* PS5_SYSV_ABI sceKernelGetSanitizerMallocReplaceExternal() {
    return nullptr;
}

const void* PS5_SYSV_ABI sceKernelGetSanitizerNewReplaceExternal() {
    return nullptr;
}

const void* PS5_SYSV_ABI sceKernelGetSanitizerMallocReplace() {
    return nullptr;
}

const void* PS5_SYSV_ABI sceKernelGetSanitizerNewReplace() {
    return nullptr;
}

s32 PS5_SYSV_ABI
sceKernelInternalMemoryGetModuleSegmentInfo(ProsperoKernelModuleSegmentInfo* info) {
    if (info == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    *info = {};
    return PROSPERO_OK;
}

void RegisterMemory(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    auto& posix = module.AddLibrary("libScePosix", 1, "libkernel");
    lib.Export<&_sceKernelRtldSetApplicationHeapAPI>("p5EcQeEeJAE");
    lib.Export<&sceKernelGetSanitizerMallocReplaceExternal>("py6L8jiVAN8");
    lib.Export<&sceKernelGetSanitizerNewReplaceExternal>("bnZxYgAFeA0");
    lib.Export<&sceKernelGetSanitizerMallocReplace>("bt0POEUZddE");
    lib.Export<&sceKernelGetSanitizerNewReplace>("F4Kib3Mb0wI");
    lib.Export<&sceKernelInternalMemoryGetModuleSegmentInfo>("-YTW+qXc3CQ");
    lib.Export<&sceKernelIsAddressSanitizerEnabled>("jh+8XiK4LeE");
    lib.Export<&sceKernelVirtualQuery>("rVjRvHJ0X6c");
    lib.Export<&sceKernelQueryMemoryProtection>("WFcfL2lzido");
    lib.Export<&sceKernelIsStack>("yDBwVAolDgg");
    lib.Export<&sceKernelSetVirtualRangeName>("DGMG3JshrZU");
    lib.Export<&sceKernelClearVirtualRangeName>("mkgXxsoxWHg");
    lib.Export<&sceKernelMapNamedFlexibleMemory>("mL8NDH86iQI");
    lib.Export<&sceKernelMapNamedSystemFlexibleMemory>("kc+LEEIYakc");
    // No known name: libSceLibcInternal calls it with the same arguments, for an mspace without
    // memory of its own.
    lib.Export<&sceKernelMapNamedSystemFlexibleMemory>("4h6F1LLbTiw");
    lib.Export<&sceKernelMapFlexibleMemory>("IWIBBdTHit4");
    lib.Export<&sceKernelReserveVirtualRange>("7oxv3PPCumo");
    lib.Export<&posix_mmap>("BPE9s9vQQXo");
    posix.Export<&posix_mmap>("BPE9s9vQQXo");
    lib.Export<&sceKernelMmap>("PGhQHd-dzv8");
    lib.Export<&sceKernelMprotect>("vSMAm3cxYTY");
    lib.Export<&posix_mprotect>("YQOfxL4QfeU");
    posix.Export<&posix_mprotect>("YQOfxL4QfeU");
    lib.Export<&sceKernelMtypeprotect>("9bfdLIyuwCY");
    lib.Export<&sceKernelMunmap>("cQke9UuBQOk");
    lib.Export<&posix_munmap>("UqDGjXA5yUM");
    posix.Export<&posix_munmap>("UqDGjXA5yUM");
    lib.Export<&sceKernelMlock>("3k6kx-zOOSQ");
    lib.Export<&posix_mlock>("mTBZfEal2Bw");
    posix.Export<&posix_mlock>("mTBZfEal2Bw");
    lib.Export<&sceKernelReleaseFlexibleMemory>("teiItL2boFw");
    lib.Export<&sceKernelAvailableFlexibleMemorySize>("aNz11fnnzi4");
    lib.Export<&sceKernelConfiguredFlexibleMemorySize>("n1-v6FgU7MQ");
    lib.Export<&sceKernelGetDirectMemorySize>("pO96TwzOm5E");
    lib.Export<&sceKernelAllocateDirectMemory>("rTXw65xmLIA");
    lib.Export<&sceKernelAllocateMainDirectMemory>("B+vc2AO2Zrc");
    lib.Export<&sceKernelAvailableDirectMemorySize>("C0f7TJcbfac");
    lib.Export<&sceKernelCheckedReleaseDirectMemory>("hwVSPCmp5tM");
    lib.Export<&sceKernelReleaseDirectMemory>("MBuItvba6z8");
    lib.Export<&sceKernelGetDirectMemoryType>("BC+OG5m9+bw");
    lib.Export<&sceKernelMapDirectMemory>("L-Q3LEjIbgA");
    lib.Export<&sceKernelMapDirectMemory2>("BQQniolj9tQ");
    lib.Export<&sceKernelMapNamedDirectMemory>("NcaWUxfMNIQ");
    lib.Export<&sceKernelDirectMemoryQuery>("BHouLQzh0X0");
    lib.Export<&sceKernelBatchMap>("2SKEx6bSq-4");
    lib.Export<&sceKernelBatchMap2>("kBJzF8x4SyE");
    lib.Export<&sceKernelSetPrtAperture>("BohYr-F7-is");
    lib.Export<&sceKernelGetPrtAperture>("L0v2Go5jOuM");
}

} // namespace Libraries::Kernel
