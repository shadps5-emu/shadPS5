// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's memory.cpp: _sceKernelRtldSetApplicationHeapAPI only.
//   2026-11-24  shadPS4's flexible memory mapping, unmapping, protection, mlock and virtual query.
//               Every PS5 game's SDK is past 1.70, so a fixed mapping at address 0 is refused.
//               No direct memory yet.
//   2026-11-24  shadPS4's direct memory functions, with PS5 checks: allocations need
//               search_start < search_end and take any memory type; mapping needs every page of
//               the range allocated but may alias mapped memory (the PS5 has no aliasing switch);
//               a fixed mapping must be 16 KB aligned, on the given alignment, and inside the
//               guest's address space (also for flexible memory); executable direct memory is
//               EACCES for MapDirectMemory2 too; DirectMemoryQuery checks its arguments and, past
//               the last allocation with flags 1, reports the end of direct memory.
//   2026-12-06  Checked against PS5's libkernel: flexible mapping refuses the flags and prot bits
//               libkernel refuses and drops execute; a direct mapping's alignment is 0 or a power
//               of two of 16 KB to 1 GB; MapDirectMemory with SDK 2.50 or before, or DmemCompat,
//               has libkernel's own prot, flags and address checks (execute is EINVAL there),
//               newer SDKs and MapDirectMemory2 refuse flags past 24 bits;
//               AvailableDirectMemorySize writes only the outputs given, and only on success.
//   2026-12-06  Mapping and mprotect stop with UNIMPLEMENTED on the AMPR and ACP prot bits, and
//               mapping on flags but Fixed, NoOverwrite and NoCoalesce, which aren't emulated.

#include <bit>
#include <cstring>
#include <fmt/format.h>
#include "common/alignment.h"
#include "common/assert.h"
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/linker.h"
#include "core/memory.h"

namespace Libraries::Kernel {

void PS5_SYSV_ABI _sceKernelRtldSetApplicationHeapAPI(void* func[]) {
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    linker->SetHeapAPI(func);
}

s32 PS5_SYSV_ABI sceKernelVirtualQuery(const void* addr, s32 flags, ProsperoVirtualQueryInfo* info,
                                       u64 infoSize) {
    LOG_INFO(Kernel_Vmm, "called addr = {}, flags = {:#x}, size = {:#x}", fmt::ptr(addr), flags,
             infoSize);
    auto* memory = Core::Memory::Instance();
    return memory->VirtualQuery(std::bit_cast<VAddr>(addr), flags, info);
}

namespace {

// A fixed mapping's address: 16 KB aligned, on the alignment asked for, and with the whole range
// in the guest's address space.
s32 CheckFixedAddress(VAddr in_addr, u64 len, u64 alignment) {
    if (in_addr == 0 || !Common::Is16KBAligned(in_addr) ||
        (alignment != 0 && in_addr % alignment != 0)) {
        LOG_ERROR(Kernel_Vmm, "Fixed address {:#x} is invalid!", in_addr);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (!Core::Memory::Instance()->IsValidMapping(in_addr, len)) {
        LOG_ERROR(Kernel_Vmm, "Fixed range {:#x}, {:#x} is outside the address space", in_addr,
                  len);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return PROSPERO_OK;
}

// The PS5 SDK the game was built with, 0 without a game.
u32 CompiledSdkVersion() {
    const auto& info = Common::ElfInfo::Instance();
    return info.IsInitialized() ? info.CompiledSdkVer() : 0;
}

// The memory manager doesn't emulate the PS5's AMPR and ACP access, nor map flags but Fixed,
// NoOverwrite and NoCoalesce: stop rather than map the memory without them.
constexpr auto UnhandledProt = Core::MemoryProt::AmprReadWrite | Core::MemoryProt::AcpReadWrite;
constexpr auto HandledMapFlags = Core::MemoryMapFlags::Fixed | Core::MemoryMapFlags::NoOverwrite |
                                 Core::MemoryMapFlags::NoCoalesce;

void CheckUnhandledProt(Core::MemoryProt prot) {
    UNIMPLEMENTED_IF_MSG(True(prot & UnhandledProt), "Unhandled prot bits {:#x}",
                         static_cast<u32>(prot & UnhandledProt));
}

void CheckUnhandledMapFlags(Core::MemoryMapFlags flags) {
    UNIMPLEMENTED_IF_MSG(True(flags & ~HandledMapFlags), "Unhandled map flags {:#x}",
                         static_cast<u32>(flags & ~HandledMapFlags));
}

} // namespace

s32 PS5_SYSV_ABI sceKernelMapNamedFlexibleMemory(void** addr_in_out, u64 len, s32 prot, s32 flags,
                                                 const char* name) {
    LOG_INFO(Kernel_Vmm, "in_addr = {}, len = {:#x}, prot = {:#x}, flags = {:#x}, name = '{}'",
             fmt::ptr(*addr_in_out), len, prot, flags, name ? name : "(null)");
    if (len == 0 || !Common::Is16KBAligned(len)) {
        LOG_ERROR(Kernel_Vmm, "len is 0 or not 16kb multiple");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    // libkernel's checks: only the Fixed, NoOverwrite and NoCoalesce flags, and no prot bit
    // past 0x3FF but execute, which flexible memory drops.
    if ((flags & 0x88000) != 0 || (flags & 0xFFB77F6F) != 0 || (prot & 0xFFFFFC08) != 0) {
        LOG_ERROR(Kernel_Vmm, "prot {:#x} or flags {:#x} is invalid!", prot, flags);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    prot &= ~static_cast<s32>(Core::MemoryProt::CpuExec);

    if (name == nullptr) {
        LOG_ERROR(Kernel_Vmm, "name is invalid!");
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }

    if (std::strlen(name) >= PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH) {
        LOG_ERROR(Kernel_Vmm, "name exceeds 32 bytes!");
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }

    const VAddr in_addr = reinterpret_cast<VAddr>(*addr_in_out);
    const auto mem_prot = static_cast<Core::MemoryProt>(prot);
    auto map_flags = static_cast<Core::MemoryMapFlags>(flags);
    auto* memory = Core::Memory::Instance();

    if (True(map_flags & Core::MemoryMapFlags::Fixed)) {
        // shadPS4 allows address 0 below SDK 1.70, which no PS5 game is.
        if (const s32 result = CheckFixedAddress(in_addr, len, 0); result != PROSPERO_OK) {
            return result;
        }
    }

    CheckUnhandledProt(mem_prot);
    CheckUnhandledMapFlags(map_flags);
    const auto ret = memory->MapMemory(addr_in_out, in_addr, len, mem_prot, map_flags,
                                       Core::VMAType::Flexible, name);
    LOG_INFO(Kernel_Vmm, "out_addr = {}", fmt::ptr(*addr_in_out));
    return ret;
}

s32 PS5_SYSV_ABI sceKernelMapFlexibleMemory(void** addr_in_out, u64 len, s32 prot, s32 flags) {
    return sceKernelMapNamedFlexibleMemory(addr_in_out, len, prot, flags, "anon");
}

s32 PS5_SYSV_ABI sceKernelMprotect(const void* addr, u64 size, s32 prot) {
    LOG_INFO(Kernel_Vmm, "called addr = {}, size = {:#x}, prot = {:#x}", fmt::ptr(addr), size,
             prot);
    // Align addr and size to the nearest page boundary.
    const VAddr in_addr = reinterpret_cast<VAddr>(addr);
    auto aligned_addr = Common::AlignDown(in_addr, 16_KB);
    auto aligned_size = Common::AlignUp(size + in_addr - aligned_addr, 16_KB);

    if (aligned_size == 0) {
        // Nothing to do.
        return PROSPERO_OK;
    }

    Core::MemoryManager* memory_manager = Core::Memory::Instance();
    Core::MemoryProt protection_flags = static_cast<Core::MemoryProt>(prot);
    CheckUnhandledProt(protection_flags);

    // TODO: invalidate the GPU's caches of the range, with the GPU.
    return memory_manager->Protect(aligned_addr, aligned_size, protection_flags);
}

s32 PS5_SYSV_ABI posix_mprotect(const void* addr, u64 size, s32 prot) {
    s32 result = sceKernelMprotect(addr, size, prot);
    if (result < 0) {
        ErrSceToPosix(result);
        return -1;
    }
    return result;
}

s32 PS5_SYSV_ABI sceKernelMunmap(void* addr, u64 len) {
    LOG_INFO(Kernel_Vmm, "addr = {}, len = {:#x}", fmt::ptr(addr), len);
    if (len == 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    auto* memory = Core::Memory::Instance();
    return memory->UnmapMemory(std::bit_cast<VAddr>(addr), len);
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
    if (!addr || len == 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    const VAddr raw_addr = reinterpret_cast<VAddr>(addr);
    if (raw_addr + len < raw_addr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    LOG_DEBUG(Kernel_Vmm, "(STUBBED) addr = {}, len = {:#x}", fmt::ptr(addr), len);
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

u64 PS5_SYSV_ABI sceKernelGetDirectMemorySize() {
    LOG_TRACE(Kernel_Vmm, "called");
    return Core::Memory::Instance()->GetTotalDirectSize();
}

s32 PS5_SYSV_ABI sceKernelAllocateDirectMemory(s64 search_start, s64 search_end, u64 len,
                                               u64 alignment, s32 memory_type, s64* phys_addr_out) {
    if (search_start < 0 || search_end <= search_start) {
        LOG_ERROR(Kernel_Vmm, "Search range {:#x} - {:#x} is invalid!", search_start, search_end);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (len == 0 || !Common::Is16KBAligned(len)) {
        LOG_ERROR(Kernel_Vmm, "Length {:#x} is invalid!", len);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (alignment != 0 && !Common::Is16KBAligned(alignment)) {
        LOG_ERROR(Kernel_Vmm, "Alignment {:#x} is invalid!", alignment);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (phys_addr_out == nullptr) {
        LOG_ERROR(Kernel_Vmm, "Result physical address pointer is null!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    auto* memory = Core::Memory::Instance();
    const PAddr phys_addr = memory->Allocate(search_start, search_end, len, alignment, memory_type);
    if (phys_addr == PAddr(-1)) {
        return PROSPERO_KERNEL_ERROR_EAGAIN;
    }
    *phys_addr_out = static_cast<s64>(phys_addr);

    LOG_INFO(Kernel_Vmm,
             "search_start = {:#x}, search_end = {:#x}, len = {:#x}, alignment = {:#x}, "
             "memory_type = {}, phys_addr = {:#x}",
             search_start, search_end, len, alignment, memory_type, phys_addr);
    return PROSPERO_OK;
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
    if (search_start < 0 || search_end < 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    // ENOMEM for an empty search range too.
    PAddr phys_addr{};
    u64 size{};
    Core::Memory::Instance()->DirectQueryAvailable(search_start, search_end, alignment, &phys_addr,
                                                   &size);
    if (size == 0) {
        return PROSPERO_KERNEL_ERROR_ENOMEM;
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

namespace {

s32 CheckReleaseRange(s64 start, u64 len) {
    if (start < 0 || !Common::Is16KBAligned(start) || !Common::Is16KBAligned(len)) {
        LOG_ERROR(Kernel_Vmm, "Release range {:#x}, {:#x} is invalid!", start, len);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return PROSPERO_OK;
}

} // namespace

s32 PS5_SYSV_ABI sceKernelCheckedReleaseDirectMemory(s64 start, u64 len) {
    LOG_INFO(Kernel_Vmm, "called start = {:#x}, len = {:#x}", start, len);
    if (const s32 result = CheckReleaseRange(start, len); result != PROSPERO_OK || len == 0) {
        return result;
    }
    // ENOENT when any of the range isn't allocated.
    return Core::Memory::Instance()->Free(start, len, true);
}

s32 PS5_SYSV_ABI sceKernelReleaseDirectMemory(s64 start, u64 len) {
    LOG_INFO(Kernel_Vmm, "called start = {:#x}, len = {:#x}", start, len);
    if (const s32 result = CheckReleaseRange(start, len); result != PROSPERO_OK || len == 0) {
        return result;
    }
    // Frees the allocated parts of the range, and skips the rest.
    Core::Memory::Instance()->Free(start, len, false);
    return PROSPERO_OK;
}

namespace {

// libkernel checks MapDirectMemory's arguments itself for games built with SDK 2.50 or before, or
// asking for DmemCompat. It leaves them to the kernel for newer games, and for MapDirectMemory2.
bool HasLibkernelMapChecks(s32 flags) {
    return CompiledSdkVersion() < 0x2500000 ||
           True(static_cast<Core::MemoryMapFlags>(flags) & Core::MemoryMapFlags::DmemCompat);
}

// MapDirectMemory: type -1 keeps the memory type of the allocation.
s32 MapDirect(void** addr, u64 len, s32 prot, s32 flags, s64 phys_addr, u64 alignment,
              const char* name, bool libkernel_checks, s32 type = -1) {
    if (addr == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    LOG_INFO(Kernel_Vmm,
             "in_addr = {}, len = {:#x}, prot = {:#x}, flags = {:#x}, phys_addr = {:#x}, "
             "alignment = {:#x}, name = '{}', type = {}",
             fmt::ptr(*addr), len, prot, flags, phys_addr, alignment, name, type);

    if (len == 0 || !Common::Is16KBAligned(len)) {
        LOG_ERROR(Kernel_Vmm, "Map size is either zero or not 16KB aligned!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (phys_addr < 0 || !Common::Is16KBAligned(phys_addr)) {
        LOG_ERROR(Kernel_Vmm, "Physical address {:#x} is invalid!", phys_addr);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    // 0, or a power of two of 16 KB to 1 GB.
    if ((alignment & ((alignment - 1) | 0x3FFF)) != 0 || alignment >= (1ULL << 31)) {
        LOG_ERROR(Kernel_Vmm, "Alignment {:#x} is invalid!", alignment);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const VAddr in_addr = reinterpret_cast<VAddr>(*addr);
    auto map_flags = static_cast<Core::MemoryMapFlags>(flags);
    if (libkernel_checks) {
        // No prot bit past 0x3FF, nor execute; only the Fixed, 0x40, NoOverwrite, DmemCompat,
        // System, 0x200000 and NoCoalesce flags; and a 16 KB aligned address, fixed or not.
        if ((prot & 0xFFFFFC0C) != 0 || (flags & 0xFF9FDB2F) != 0 ||
            !Common::Is16KBAligned(in_addr)) {
            LOG_ERROR(Kernel_Vmm, "prot {:#x}, flags {:#x} or address {:#x} is invalid!", prot,
                      flags, in_addr);
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        map_flags &= ~Core::MemoryMapFlags::DmemCompat;
    } else if (static_cast<u32>(flags) > 0xFFFFFF) {
        LOG_ERROR(Kernel_Vmm, "Flags {:#x} are invalid!", flags);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const auto mem_prot = static_cast<Core::MemoryProt>(prot);
    if (True(mem_prot & Core::MemoryProt::CpuExec)) {
        LOG_ERROR(Kernel_Vmm, "Executable permissions are not allowed.");
        return PROSPERO_KERNEL_ERROR_EACCES;
    }

    auto* memory = Core::Memory::Instance();
    // The memory manager checks the end of the physical range, which mustn't wrap round.
    if (len > memory->GetTotalDirectSize()) {
        LOG_ERROR(Kernel_Vmm, "Length {:#x} is more than direct memory", len);
        return PROSPERO_KERNEL_ERROR_ENOMEM;
    }

    if (True(map_flags & Core::MemoryMapFlags::Fixed)) {
        if (const s32 result = CheckFixedAddress(in_addr, len, alignment); result != PROSPERO_OK) {
            return result;
        }
    }

    CheckUnhandledProt(mem_prot);
    CheckUnhandledMapFlags(map_flags);
    // ENOMEM when any page of the physical range isn't allocated. Mapped pages may be mapped
    // again.
    const s32 result = memory->MapMemory(addr, in_addr, len, mem_prot, map_flags,
                                         Core::VMAType::Direct, name, false, phys_addr, alignment);
    if (result == PROSPERO_OK && type != -1) {
        memory->SetDirectMemoryType(reinterpret_cast<VAddr>(*addr), len, type);
    }
    LOG_INFO(Kernel_Vmm, "out_addr = {}", fmt::ptr(*addr));
    return result;
}

} // namespace

s32 PS5_SYSV_ABI sceKernelMapNamedDirectMemory(void** addr, u64 len, s32 prot, s32 flags,
                                               s64 phys_addr, u64 alignment, const char* name) {
    if (name == nullptr) {
        LOG_ERROR(Kernel_Vmm, "name is invalid!");
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (std::strlen(name) >= PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH) {
        LOG_ERROR(Kernel_Vmm, "name exceeds 32 bytes!");
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }
    return MapDirect(addr, len, prot, flags, phys_addr, alignment, name,
                     HasLibkernelMapChecks(flags));
}

s32 PS5_SYSV_ABI sceKernelMapDirectMemory(void** addr, u64 len, s32 prot, s32 flags, s64 phys_addr,
                                          u64 alignment) {
    return MapDirect(addr, len, prot, flags, phys_addr, alignment, "anon",
                     HasLibkernelMapChecks(flags));
}

s32 PS5_SYSV_ABI sceKernelMapDirectMemory2(void** addr, u64 len, s32 type, s32 prot, s32 flags,
                                           s64 phys_addr, u64 alignment) {
    return MapDirect(addr, len, prot, flags, phys_addr, alignment, "anon", false, type);
}

s32 PS5_SYSV_ABI sceKernelDirectMemoryQuery(s64 offset, s32 flags, ProsperoQueryInfo* query_info,
                                            u64 info_size) {
    LOG_INFO(Kernel_Vmm, "called offset = {:#x}, flags = {:#x}", offset, flags);
    if (offset < 0 || (flags != 0 && flags != 1) || info_size != sizeof(ProsperoQueryInfo) ||
        query_info == nullptr) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    auto* memory = Core::Memory::Instance();
    const s32 result = memory->DirectMemoryQuery(offset, flags == 1, query_info);
    const u64 total = memory->GetTotalDirectSize();
    if (result == PROSPERO_KERNEL_ERROR_EACCES && flags == 1 && static_cast<u64>(offset) < total) {
        // Nothing allocated from offset on: the end of direct memory.
        query_info->start = total;
        query_info->end = total;
        query_info->memoryType = 0;
        return PROSPERO_OK;
    }
    return result;
}

void RegisterMemory(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("p5EcQeEeJAE", "libkernel", 1, "libkernel", _sceKernelRtldSetApplicationHeapAPI);
    LIB_FUNCTION("rVjRvHJ0X6c", "libkernel", 1, "libkernel", sceKernelVirtualQuery);
    LIB_FUNCTION("cQke9UuBQOk", "libkernel", 1, "libkernel", sceKernelMunmap);
    LIB_FUNCTION("mL8NDH86iQI", "libkernel", 1, "libkernel", sceKernelMapNamedFlexibleMemory);
    LIB_FUNCTION("IWIBBdTHit4", "libkernel", 1, "libkernel", sceKernelMapFlexibleMemory);
    LIB_FUNCTION("vSMAm3cxYTY", "libkernel", 1, "libkernel", sceKernelMprotect);
    LIB_FUNCTION("YQOfxL4QfeU", "libkernel", 1, "libkernel", posix_mprotect);
    LIB_FUNCTION("YQOfxL4QfeU", "libScePosix", 1, "libkernel", posix_mprotect);
    LIB_FUNCTION("UqDGjXA5yUM", "libkernel", 1, "libkernel", posix_munmap);
    LIB_FUNCTION("UqDGjXA5yUM", "libScePosix", 1, "libkernel", posix_munmap);
    LIB_FUNCTION("3k6kx-zOOSQ", "libkernel", 1, "libkernel", sceKernelMlock);
    LIB_FUNCTION("pO96TwzOm5E", "libkernel", 1, "libkernel", sceKernelGetDirectMemorySize);
    LIB_FUNCTION("rTXw65xmLIA", "libkernel", 1, "libkernel", sceKernelAllocateDirectMemory);
    LIB_FUNCTION("B+vc2AO2Zrc", "libkernel", 1, "libkernel", sceKernelAllocateMainDirectMemory);
    LIB_FUNCTION("C0f7TJcbfac", "libkernel", 1, "libkernel", sceKernelAvailableDirectMemorySize);
    LIB_FUNCTION("hwVSPCmp5tM", "libkernel", 1, "libkernel", sceKernelCheckedReleaseDirectMemory);
    LIB_FUNCTION("MBuItvba6z8", "libkernel", 1, "libkernel", sceKernelReleaseDirectMemory);
    LIB_FUNCTION("L-Q3LEjIbgA", "libkernel", 1, "libkernel", sceKernelMapDirectMemory);
    LIB_FUNCTION("BQQniolj9tQ", "libkernel", 1, "libkernel", sceKernelMapDirectMemory2);
    LIB_FUNCTION("NcaWUxfMNIQ", "libkernel", 1, "libkernel", sceKernelMapNamedDirectMemory);
    LIB_FUNCTION("BHouLQzh0X0", "libkernel", 1, "libkernel", sceKernelDirectMemoryQuery);
}

} // namespace Libraries::Kernel
