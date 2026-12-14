// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  From shadPS4's address_space.cpp. PS5 layout and memory budget added
//               Failures to reserve throw instead of asserting, and everything is released
//               on destruction. Linux reserves with MAP_FIXED_NOREPLACE. No FreeBSD, no MapFile.
//               The Windows backing is reserved and committed per mapping. Windows logs its
//               ranges too.
//   2026-12-13  Moved to src/core/kernel/, as shadPS4 has it.
//   2026-12-14  MapFile, from shadPS4. Windows regions keep the file's size; a file view is mapped
//               with full access, or read-write when the file allows no more, then protected. The
//               POSIX Map takes the mmap flags.

#include <algorithm>
#include <bit>
#include <map>
#include <mutex>
#include <span>
#include <stdexcept>
#include <vector>
#include <fmt/format.h>
#include "common/alignment.h"
#include "common/arch.h"
#include "common/assert.h"
#include "common/error.h"
#include "common/logging/log.h"
#include "core/kernel/address_space.h"
#include "core/kernel/vm_map.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#if defined(__APPLE__) && defined(ARCH_X86_64)
// Reserve space for the system address space using a zerofill section.
// The sizes run from each range's start to the next range
asm(".zerofill SYSTEM_MANAGED,SYSTEM_MANAGED,__SYSTEM_MANAGED,0x7FFFBC000");
asm(".zerofill SYSTEM_RESERVED,SYSTEM_RESERVED,__SYSTEM_RESERVED,0x7C0004000");
asm(".zerofill USER_AREA,USER_AREA,__USER_AREA,0x8C00000000");
#endif

namespace Core {

// Constants for the sizes of the ranges in address space.
static constexpr u64 SystemManagedSize = SYSTEM_MANAGED_MAX - SYSTEM_MANAGED_MIN + 1;
static constexpr u64 SystemReservedSize = SYSTEM_RESERVED_MAX - SYSTEM_RESERVED_MIN + 1;
static constexpr u64 UserSize = USER_MAX - USER_MIN + 1;
[[maybe_unused]] static constexpr u64 ExtendedSize = EXTENDED_MAX - EXTENDED_MIN + 1;

u64 FlexibleMemorySize(const Param::MemoryParams& params) {
    return params.flexible_size != 0 ? params.flexible_size : DEFAULT_FLEXIBLE_MEMORY_SIZE;
}

u64 GuestMemorySize(const Param::MemoryParams& params) {
    constexpr u64 available = GUEST_MEMORY_BUDGET - RESERVED_CACHE_SIZE;
    const u64 flexible = FlexibleMemorySize(params);
    // Each value is checked alone first, so the sum below can't overflow.
    if (flexible >= available || params.cpu_table_memory >= available ||
        params.gpu_table_memory >= available || params.amm_table_memory >= available) {
        return 0;
    }
    const u64 table_overhead = std::max(params.cpu_table_memory, INCLUDED_TABLE_MEMORY) +
                               std::max(params.gpu_table_memory, INCLUDED_TABLE_MEMORY) +
                               std::max(params.amm_table_memory, INCLUDED_TABLE_MEMORY) -
                               3 * INCLUDED_TABLE_MEMORY;
    if (flexible + table_overhead >= available) {
        return 0;
    }
    return available - table_overhead;
}

#ifdef _WIN32

[[nodiscard]] constexpr u64 ToWindowsProt(Core::MemoryProt prot) {
    const bool read =
        True(prot & Core::MemoryProt::CpuRead) || True(prot & Core::MemoryProt::GpuRead);
    const bool write =
        True(prot & Core::MemoryProt::CpuWrite) || True(prot & Core::MemoryProt::GpuWrite);
    const bool execute = True(prot & Core::MemoryProt::CpuExec);

    if (write && !read) {
        // While write-only CPU mappings aren't possible, write-only GPU mappings are.
        LOG_WARNING(Core, "Converting write-only mapping to read-write");
    }

    // All cases involving execute permissions have separate permissions.
    if (execute) {
        if (write) {
            return PAGE_EXECUTE_READWRITE;
        } else if (read && !write) {
            return PAGE_EXECUTE_READ;
        } else {
            return PAGE_EXECUTE;
        }
    } else {
        if (write) {
            return PAGE_READWRITE;
        } else if (read && !write) {
            return PAGE_READONLY;
        } else {
            return PAGE_NOACCESS;
        }
    }
}

struct MemoryRegion {
    VAddr base;
    PAddr phys_base;
    u64 size;
    u32 prot;
    s32 fd;
    u64 file_size;
    bool is_mapped;
};

struct AddressSpace::Impl {
    explicit Impl(u64 backing_size_) : process{GetCurrentProcess()}, backing_size{backing_size_} {
        try {
            Reserve();
        } catch (...) {
            Release();
            throw;
        }
    }

    ~Impl() {
        Release();
    }

    void Reserve() {
        // Determine the system's page alignment
        SYSTEM_INFO sys_info{};
        GetSystemInfo(&sys_info);
        const u64 alignment = sys_info.dwAllocationGranularity;

        // Older Windows builds have a severe performance issue with VirtualAlloc2.
        // We need to get the host's Windows version, then determine if it needs a workaround.
        auto ntdll_handle = GetModuleHandleW(L"ntdll.dll");
        ASSERT_MSG(ntdll_handle, "Failed to retrieve ntdll handle");

        // Get the RtlGetVersion function
        s64(WINAPI * RtlGetVersion)(LPOSVERSIONINFOW);
        *(FARPROC*)&RtlGetVersion = GetProcAddress(ntdll_handle, "RtlGetVersion");
        ASSERT_MSG(RtlGetVersion, "failed to retrieve function pointer for RtlGetVersion");

        // Call RtlGetVersion
        RTL_OSVERSIONINFOW os_version_info{};
        RtlGetVersion(&os_version_info);

        // This is the build number for Windows 11 22H2
        static constexpr s32 AffectedBuildNumber = 22621;
        // shadPS4 keeps these builds below 1 TiB. The PS5's user range already ends there, so
        // only the extended area is left out.
        const bool reserve_extended =
            static_cast<s32>(os_version_info.dwBuildNumber) > AffectedBuildNumber;
        if (!reserve_extended) {
            LOG_WARNING(Kernel_Vmm,
                        "Older Windows version detected, extended memory at {:#x} is not "
                        "reserved to avoid problems",
                        EXTENDED_MIN);
        }

        // Determine the free address ranges we can access.
        std::vector<MemoryRegion> free_regions;
        FindFreeRegions(SYSTEM_MANAGED_MIN, USER_MAX, alignment, free_regions);
        if (reserve_extended) {
            FindFreeRegions(EXTENDED_MIN, EXTENDED_MAX, alignment, free_regions);
        }
        if (free_regions.empty() || free_regions.front().base >= SYSTEM_RESERVED_MIN) {
            throw std::runtime_error("No free memory in the guest's system managed range");
        }

        // Reserve all detected free regions.
        for (const auto& region : free_regions) {
            auto addr = static_cast<u8*>(
                VirtualAlloc2(process, reinterpret_cast<PVOID>(region.base), region.size,
                              MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0));
            if (addr == nullptr) {
                throw std::runtime_error(fmt::format("Unable to reserve {:#x} - {:#x}: {}",
                                                     region.base, region.base + region.size - 1,
                                                     Common::GetLastErrorMsg()));
            }
            regions.emplace(region.base, region);
        }

        // Set these constants to ensure code relying on them works.
        // These do not fully encapsulate the state of the address space.
        system_managed_base = reinterpret_cast<u8*>(regions.begin()->first);
        system_managed_size = SystemManagedSize - (regions.begin()->first - SYSTEM_MANAGED_MIN);
        system_reserved_base = reinterpret_cast<u8*>(SYSTEM_RESERVED_MIN);
        system_reserved_size = SystemReservedSize;
        user_base = reinterpret_cast<u8*>(USER_MIN);
        user_size = UserSize;
        if (const auto it = regions.lower_bound(EXTENDED_MIN); it != regions.end()) {
            extended_base = reinterpret_cast<u8*>(it->first);
            extended_size = EXTENDED_MAX + 1 - it->first;
        }
        // As on Linux and macOS. Blocks already in use are left out, so list what was reserved.
        LOG_INFO(Kernel_Vmm, "System managed virtual memory region: {} - {}",
                 fmt::ptr(system_managed_base),
                 fmt::ptr(system_managed_base + system_managed_size - 1));
        LOG_INFO(Kernel_Vmm, "System reserved virtual memory region: {} - {}",
                 fmt::ptr(system_reserved_base),
                 fmt::ptr(system_reserved_base + system_reserved_size - 1));
        LOG_INFO(Kernel_Vmm, "User virtual memory region: {} - {}", fmt::ptr(user_base),
                 fmt::ptr(user_base + user_size - 1));
        if (extended_size != 0) {
            LOG_INFO(Kernel_Vmm, "Extended virtual memory region: {} - {}", fmt::ptr(extended_base),
                     fmt::ptr(extended_base + extended_size - 1));
        }
        LOG_INFO(Kernel_Vmm, "Reserved {} free blocks:", regions.size());
        for (const auto& [base, region] : regions) {
            LOG_INFO(Kernel_Vmm, "{:#x} - {:#x}", base, base + region.size - 1);
        }

        // Allocate backing file that represents the total physical memory.
        // Only reserved: committing all of it up front (SEC_COMMIT, as shadPS4 does) needs RAM
        // plus paging file for the whole PS5 budget. Map commits what each mapping uses.
        backing_handle = CreateFileMapping2(INVALID_HANDLE_VALUE, nullptr, FILE_MAP_ALL_ACCESS,
                                            PAGE_EXECUTE_READWRITE, SEC_RESERVE, backing_size,
                                            nullptr, nullptr, 0);
        if (backing_handle == nullptr) {
            throw std::runtime_error(fmt::format("Unable to create {} MiB of guest memory: {}",
                                                 backing_size / 1_MB, Common::GetLastErrorMsg()));
        }
        // Allocate a virtual memory for the backing file map as placeholder
        backing_base = static_cast<u8*>(VirtualAlloc2(process, nullptr, backing_size,
                                                      MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                                      PAGE_NOACCESS, nullptr, 0));
        if (backing_base == nullptr) {
            throw std::runtime_error(Common::GetLastErrorMsg());
        }

        // Map backing placeholder. This will commit the pages
        void* const ret =
            MapViewOfFile3(backing_handle, process, backing_base, 0, backing_size,
                           MEM_REPLACE_PLACEHOLDER, PAGE_EXECUTE_READWRITE, nullptr, 0);
        if (ret != backing_base) {
            throw std::runtime_error(Common::GetLastErrorMsg());
        }
        backing_mapped = true;
    }

    // Adds the free blocks over 16 MiB between first and last (inclusive) to out.
    void FindFreeRegions(VAddr first, VAddr last, u64 alignment, std::vector<MemoryRegion>& out) {
        VAddr next_addr = first;
        MEMORY_BASIC_INFORMATION info{};
        while (next_addr <= last) {
            if (!VirtualQuery(reinterpret_cast<PVOID>(next_addr), &info, sizeof(info))) {
                throw std::runtime_error(
                    fmt::format("Failed to query memory information for address {:#x}: {}",
                                next_addr, Common::GetLastErrorMsg()));
            }
            const VAddr info_base = reinterpret_cast<VAddr>(info.BaseAddress);
            next_addr = info_base + info.RegionSize;

            // Check for free memory areas
            // Restrict region size to avoid overly fragmenting the virtual memory space.
            if (info.State == MEM_FREE && info.RegionSize > 0x1000000) {
                const VAddr addr = Common::AlignUp(std::max(info_base, first), alignment);
                const VAddr end =
                    Common::AlignDown(std::min<VAddr>(next_addr, last + 1), alignment);
                if (end > addr) {
                    out.push_back(
                        MemoryRegion{addr, PAddr(-1), end - addr, PAGE_NOACCESS, -1, 0, false});
                }
            }
            next_addr = Common::AlignUp(next_addr, alignment);
        }
    }

    void Release() {
        for (auto& [base, region] : regions) {
            if (region.is_mapped) {
                UnmapRegion(&region);
            }
            if (!VirtualFreeEx(process, reinterpret_cast<PVOID>(base), 0, MEM_RELEASE)) {
                LOG_CRITICAL(Kernel_Vmm, "Failed to free virtual memory at {:#x}: {}", base,
                             Common::GetLastErrorMsg());
            }
        }
        regions.clear();
        if (backing_base) {
            if (backing_mapped &&
                !UnmapViewOfFile2(process, backing_base, MEM_PRESERVE_PLACEHOLDER)) {
                LOG_CRITICAL(Kernel_Vmm, "Failed to unmap backing memory placeholder");
            }
            if (!VirtualFreeEx(process, backing_base, 0, MEM_RELEASE)) {
                LOG_CRITICAL(Kernel_Vmm, "Failed to free backing memory");
            }
            backing_base = nullptr;
        }
        if (backing_handle && !CloseHandle(backing_handle)) {
            LOG_CRITICAL(Kernel_Vmm, "Failed to free backing memory file handle");
        }
        backing_handle = nullptr;
    }

    void* MapRegion(MemoryRegion* region,
                    std::span<const MEMORY_BASIC_INFORMATION> protections = {}) {
        VAddr virtual_addr = region->base;
        PAddr phys_addr = region->phys_base;
        u64 size = region->size;
        ULONG prot = region->prot;
        s32 fd = region->fd;

        void* ptr = nullptr;
        if (phys_addr != PAddr(-1)) {
            HANDLE backing = fd != -1 ? reinterpret_cast<HANDLE>(fd) : backing_handle;
            if (fd != -1) {
                // File views cannot extend past the end of the file section.
                const u64 view_size = std::min(size, region->file_size - phys_addr);
                // Map backing memory with full access so later protection changes are allowed.
                ptr = MapViewOfFile3(backing, process, reinterpret_cast<PVOID>(virtual_addr),
                                     phys_addr, view_size, MEM_REPLACE_PLACEHOLDER,
                                     PAGE_EXECUTE_READWRITE, nullptr, 0);
                ULONG view_prot = PAGE_EXECUTE_READWRITE;
                if (!ptr) {
                    // Fall back on read-write if full access is not allowed for the file.
                    ptr = MapViewOfFile3(backing, process, reinterpret_cast<PVOID>(virtual_addr),
                                         phys_addr, view_size, MEM_REPLACE_PLACEHOLDER,
                                         PAGE_READWRITE, nullptr, 0);
                    view_prot = PAGE_READWRITE;
                }
                ASSERT_MSG(ptr, "MapViewOfFile3 failed. {}", Common::GetLastErrorMsg());
                if (prot != view_prot) {
                    DWORD resultvar;
                    const bool ret = VirtualProtect(ptr, size, prot, &resultvar);
                    ASSERT_MSG(ret, "VirtualProtect failed. {}", Common::GetLastErrorMsg());
                }
            } else {
                if (prot == PAGE_NOACCESS) {
                    DWORD resultvar;
                    ptr = MapViewOfFile3(backing, process, reinterpret_cast<PVOID>(virtual_addr),
                                         phys_addr, size, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE,
                                         nullptr, 0);
                    ASSERT_MSG(ptr, "MapViewOfFile3 failed. {}", Common::GetLastErrorMsg());
                    bool ret = VirtualProtect(ptr, size, prot, &resultvar);
                    ASSERT_MSG(ret, "VirtualProtect failed. {}", Common::GetLastErrorMsg());
                } else {
                    ptr =
                        MapViewOfFile3(backing, process, reinterpret_cast<PVOID>(virtual_addr),
                                       phys_addr, size, MEM_REPLACE_PLACEHOLDER, prot, nullptr, 0);
                    ASSERT_MSG(ptr, "MapViewOfFile3 failed. {}", Common::GetLastErrorMsg());
                }
            }
        } else {
            ptr =
                VirtualAlloc2(process, reinterpret_cast<PVOID>(virtual_addr), size,
                              MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, prot, nullptr, 0);
        }
        ASSERT_MSG(ptr, "{}", Common::GetLastErrorMsg());

        for (const auto& info : protections) {
            const VAddr info_base = reinterpret_cast<VAddr>(info.BaseAddress);
            const VAddr begin = std::max(info_base, virtual_addr);
            const VAddr end = std::min(info_base + info.RegionSize, virtual_addr + size);
            if (begin >= end) {
                continue;
            }
            DWORD old_flags{};
            const bool ret =
                VirtualProtectEx(process, LPVOID(begin), end - begin, info.Protect, &old_flags);
            ASSERT_MSG(ret, "VirtualProtectEx failed. {}", Common::GetLastErrorMsg());
        }
        return ptr;
    }

    std::vector<MEMORY_BASIC_INFORMATION> QueryProtections(const MemoryRegion& region,
                                                           VAddr skip_addr, u64 skip_size) {
        std::vector<MEMORY_BASIC_INFORMATION> protections;
        const VAddr end = region.base + region.size;
        for (VAddr addr = region.base; addr < end;) {
            if (addr >= skip_addr && addr < skip_addr + skip_size) {
                addr = skip_addr + skip_size;
                continue;
            }
            MEMORY_BASIC_INFORMATION info{};
            const bool ret = VirtualQueryEx(process, LPCVOID(addr), &info, sizeof(info));
            ASSERT_MSG(ret, "VirtualQueryEx failed. {}", Common::GetLastErrorMsg());
            if (info.Protect != region.prot) {
                protections.push_back(info);
            }
            addr = reinterpret_cast<VAddr>(info.BaseAddress) + info.RegionSize;
        }
        return protections;
    }

    void UnmapRegion(MemoryRegion* region) {
        VAddr virtual_addr = region->base;
        PAddr phys_base = region->phys_base;
        u64 size = region->size;
        ULONG prot = region->prot;
        s32 fd = region->fd;

        bool ret = false;
        if ((fd != -1 && prot != PAGE_READONLY) || (fd == -1 && phys_base != PAddr(-1))) {
            ret = UnmapViewOfFile2(process, reinterpret_cast<PVOID>(virtual_addr),
                                   MEM_PRESERVE_PLACEHOLDER);
        } else {
            ret = VirtualFreeEx(process, reinterpret_cast<PVOID>(virtual_addr), size,
                                MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
        }
        ASSERT_MSG(ret, "Unmap on virtual_addr {:#x}, size {:#x} failed: {}", virtual_addr, size,
                   Common::GetLastErrorMsg());
    }

    void SplitRegion(VAddr virtual_addr, u64 size) {
        // First, get the region this range covers
        auto it = std::prev(regions.upper_bound(virtual_addr));

        // All unmapped areas will coalesce, so there should be a region
        // containing the full requested range. If not, then something is mapped here.
        ASSERT_MSG(it->second.base + it->second.size >= virtual_addr + size,
                   "Cannot fit region into one placeholder");

        // If the region is mapped, we need to unmap first before we can modify the placeholders.
        std::vector<MEMORY_BASIC_INFORMATION> protections;
        if (it->second.is_mapped) {
            ASSERT_MSG(it->second.phys_base != PAddr(-1) || !it->second.is_mapped,
                       "Cannot split unbacked mapping");
            protections = QueryProtections(it->second, virtual_addr, size);
            UnmapRegion(&it->second);
        }

        // We need to split this region to create a matching placeholder.
        if (it->second.base != virtual_addr) {
            // Requested address is not the start of the containing region,
            // create a new region to represent the memory before the requested range.
            auto& region = it->second;
            u64 base_offset = virtual_addr - region.base;
            u64 next_region_size = region.size - base_offset;
            PAddr next_region_phys_base = -1;
            if (region.is_mapped) {
                next_region_phys_base = region.phys_base + base_offset;
            }
            region.size = base_offset;

            // Use VirtualFreeEx to create the split.
            if (!VirtualFreeEx(process, LPVOID(region.base), region.size,
                               MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                UNREACHABLE_MSG("Region splitting failed: {}", Common::GetLastErrorMsg());
            }

            // If the mapping was mapped, remap the region.
            if (region.is_mapped) {
                MapRegion(&region, protections);
            }

            // Store a new region matching the removed area.
            it = regions.emplace_hint(std::next(it), virtual_addr,
                                      MemoryRegion(virtual_addr, next_region_phys_base,
                                                   next_region_size, region.prot, region.fd,
                                                   region.file_size, region.is_mapped));
        }

        // At this point, the region's base will match virtual_addr.
        // Now check for a size difference.
        if (it->second.size != size) {
            // The requested size is smaller than the current region placeholder.
            // Update region to match the requested region,
            // then make a new region to represent the remaining space.
            auto& region = it->second;
            VAddr next_region_addr = region.base + size;
            u64 next_region_size = region.size - size;
            PAddr next_region_phys_base = -1;
            if (region.is_mapped) {
                next_region_phys_base = region.phys_base + size;
            }
            region.size = size;

            // Store the new region matching the remaining space
            regions.emplace_hint(std::next(it), next_region_addr,
                                 MemoryRegion(next_region_addr, next_region_phys_base,
                                              next_region_size, region.prot, region.fd,
                                              region.file_size, region.is_mapped));

            // Use VirtualFreeEx to create the split.
            if (!VirtualFreeEx(process, LPVOID(region.base), region.size,
                               MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                UNREACHABLE_MSG("Region splitting failed: {}", Common::GetLastErrorMsg());
            }

            // If these regions were mapped, then map the unmapped area beyond the requested range.
            if (region.is_mapped) {
                MapRegion(&std::next(it)->second, protections);
            }
        }

        // If the requested region was mapped, remap it.
        if (it->second.is_mapped) {
            MapRegion(&it->second);
        }
    }

    void* Map(VAddr virtual_addr, PAddr phys_addr, u64 size, ULONG prot, s32 fd = -1,
              u64 file_size = 0) {
        std::scoped_lock lk{mutex};
        if (phys_addr != PAddr(-1) && fd == -1) {
            // The backing is only reserved. Committing through the backing view commits the
            // section's pages, so every view of them can use them. Already committed pages
            // stay as they are.
            const void* committed =
                VirtualAlloc(backing_base + phys_addr, size, MEM_COMMIT, PAGE_READWRITE);
            ASSERT_MSG(committed,
                       "Unable to commit {:#x} bytes of guest memory at {:#x} (is the paging file "
                       "large enough?): {}",
                       size, phys_addr, Common::GetLastErrorMsg());
        }
        // Get a pointer to the region containing virtual_addr
        auto it = std::prev(regions.upper_bound(virtual_addr));

        // If needed, split surrounding regions to create a placeholder
        if (it->first != virtual_addr || it->second.size != size) {
            SplitRegion(virtual_addr, size);
            it = std::prev(regions.upper_bound(virtual_addr));
        }

        // Get the address and region for this range.
        auto& [base, region] = *it;
        ASSERT_MSG(!region.is_mapped, "Cannot overwrite mapped region");

        // Now we have a region matching the requested region, perform the actual mapping.
        region.is_mapped = true;
        region.phys_base = phys_addr;
        region.prot = prot;
        region.fd = fd;
        region.file_size = file_size;
        return MapRegion(&region);
    }

    void CoalesceFreeRegions(VAddr virtual_addr) {
        // First, get the region to update
        auto it = std::prev(regions.upper_bound(virtual_addr));
        ASSERT_MSG(!it->second.is_mapped, "Cannot coalesce mapped regions");

        // Check if there are adjacent free placeholders before this area.
        bool can_coalesce = false;
        auto it_prev = it != regions.begin() ? std::prev(it) : regions.end();
        while (it_prev != regions.end() && !it_prev->second.is_mapped &&
               it_prev->first + it_prev->second.size == it->first) {
            // If there is an earlier region, move our iterator to that and increase size.
            it_prev->second.size = it_prev->second.size + it->second.size;
            regions.erase(it);
            it = it_prev;

            // Mark this region as coalesce-able.
            can_coalesce = true;

            // Get the next previous region.
            it_prev = it != regions.begin() ? std::prev(it) : regions.end();
        }

        // Check if there are adjacent free placeholders after this area.
        auto it_next = std::next(it);
        while (it_next != regions.end() && !it_next->second.is_mapped &&
               it->first + it->second.size == it_next->first) {
            // If there is a later region, increase our current region's size
            it->second.size = it->second.size + it_next->second.size;
            regions.erase(it_next);

            // Mark this region as coalesce-able.
            can_coalesce = true;

            // Get the next region
            it_next = std::next(it);
        }

        // If there are placeholders to coalesce, then coalesce them.
        if (can_coalesce) {
            if (!VirtualFreeEx(process, LPVOID(it->first), it->second.size,
                               MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
                UNREACHABLE_MSG("Region coalescing failed: {}", Common::GetLastErrorMsg());
            }
        }
    }

    VAddr Unmap(VAddr virtual_addr, u64* size) {
        std::scoped_lock lk{mutex};
        // Loop through all regions in the requested range
        u64 remaining_size = *size;
        VAddr current_addr = virtual_addr;
        while (remaining_size > 0) {
            // Get a pointer to the region containing virtual_addr
            auto it = std::prev(regions.upper_bound(current_addr));

            // If necessary, split regions to ensure a valid unmap.
            // To prevent complication, ensure size is within the bounds of the current region.
            u64 base_offset = current_addr - it->second.base;
            u64 size_to_unmap = std::min<u64>(it->second.size - base_offset, remaining_size);
            if (current_addr != it->second.base || size_to_unmap != it->second.size) {
                SplitRegion(current_addr, size_to_unmap);
                it = std::prev(regions.upper_bound(current_addr));
            }

            // Get the address and region corresponding to this range.
            auto& [base, region] = *it;

            // Unmap the region if it was previously mapped
            if (region.is_mapped) {
                UnmapRegion(&region);
            }

            // Update region data
            region.is_mapped = false;
            region.fd = -1;
            region.phys_base = -1;
            region.prot = PAGE_NOACCESS;

            // Update loop variables
            remaining_size -= size_to_unmap;
            current_addr += size_to_unmap;
        }

        // Coalesce any free space produced from these unmaps.
        CoalesceFreeRegions(virtual_addr);

        return virtual_addr;
    }

    void Protect(VAddr virtual_addr, u64 size, bool read, bool write, bool execute) {
        std::scoped_lock lk{mutex};
        DWORD new_flags{};

        if (write && !read) {
            // While write-only CPU protection isn't possible, write-only GPU protection is.
            LOG_WARNING(Kernel_Vmm, "Converting write-only protection to read-write");
        }

        // All cases involving execute permissions have separate permissions.
        if (execute) {
            // If there's some form of write protection requested, provide read-write permissions.
            if (write) {
                new_flags = PAGE_EXECUTE_READWRITE;
            } else if (read && !write) {
                new_flags = PAGE_EXECUTE_READ;
            } else {
                new_flags = PAGE_EXECUTE;
            }
        } else {
            if (write) {
                new_flags = PAGE_READWRITE;
            } else if (read && !write) {
                new_flags = PAGE_READONLY;
            } else {
                new_flags = PAGE_NOACCESS;
            }
        }

        // If no flags are assigned, then something's gone wrong.
        if (new_flags == 0) {
            LOG_CRITICAL(Kernel_Vmm,
                         "Unsupported protection flag combination for address {:#x}, size {}, "
                         "read={}, write={}, execute={}",
                         virtual_addr, size, read, write, execute);
            return;
        }

        const VAddr virtual_end = virtual_addr + size;
        auto it = --regions.upper_bound(virtual_addr);
        ASSERT_MSG(it != regions.end(), "addr {:#x} out of bounds", virtual_addr);
        for (; it != regions.end() && it->first < virtual_end; it++) {
            if (!it->second.is_mapped) {
                continue;
            }
            const auto& region = it->second;
            const u64 range_addr = std::max(region.base, virtual_addr);
            const u64 range_size = std::min(region.base + region.size, virtual_end) - range_addr;
            DWORD old_flags{};
            if (!VirtualProtectEx(process, LPVOID(range_addr), range_size, new_flags, &old_flags)) {
                UNREACHABLE_MSG(
                    "Failed to change virtual memory protection for address {:#x}, size "
                    "{:#x}, error {}",
                    virtual_addr, size, Common::GetLastErrorMsg());
            }
        }
    }

    boost::icl::interval_set<VAddr> GetUsableRegions() {
        boost::icl::interval_set<VAddr> reserved_regions;
        for (const auto& [base, region] : regions) {
            reserved_regions.insert({base, base + region.size});
        }
        return reserved_regions;
    }

    std::mutex mutex;
    HANDLE process{};
    HANDLE backing_handle{};
    u64 backing_size{};
    u8* backing_base{};
    bool backing_mapped{};
    u8* system_managed_base{};
    u64 system_managed_size{};
    u8* system_reserved_base{};
    u64 system_reserved_size{};
    u8* user_base{};
    u64 user_size{};
    u8* extended_base{};
    u64 extended_size{};
    std::map<VAddr, MemoryRegion> regions;
};
#else

enum PosixPageProtection {
    PAGE_NOACCESS = 0,
    PAGE_READONLY = PROT_READ,
    PAGE_READWRITE = PROT_READ | PROT_WRITE,
    PAGE_EXECUTE = PROT_EXEC,
    PAGE_EXECUTE_READ = PROT_EXEC | PROT_READ,
    PAGE_EXECUTE_READWRITE = PROT_EXEC | PROT_READ | PROT_WRITE
};

[[nodiscard]] constexpr PosixPageProtection ToPosixProt(Core::MemoryProt prot) {
    const bool read =
        True(prot & Core::MemoryProt::CpuRead) || True(prot & Core::MemoryProt::GpuRead);
    const bool write =
        True(prot & Core::MemoryProt::CpuWrite) || True(prot & Core::MemoryProt::GpuWrite);
    const bool execute = True(prot & Core::MemoryProt::CpuExec);

    if (write && !read) {
        // While write-only CPU mappings aren't possible, write-only GPU mappings are.
        LOG_WARNING(Core, "Converting write-only mapping to read-write");
    }

    // All cases involving execute permissions have separate permissions.
    if (execute) {
        if (write) {
            return PAGE_EXECUTE_READWRITE;
        } else if (read && !write) {
            return PAGE_EXECUTE_READ;
        } else {
            return PAGE_EXECUTE;
        }
    } else {
        if (write) {
            return PAGE_READWRITE;
        } else if (read && !write) {
            return PAGE_READONLY;
        } else {
            return PAGE_NOACCESS;
        }
    }
}

[[nodiscard]] constexpr int ToPosixFlags(MemoryMapFlags flags) {
    int posix_flags{};
    if (False(flags & (MemoryMapFlags::Shared | MemoryMapFlags::Private))) {
        posix_flags = MAP_PRIVATE;
    }
    if (True(flags & MemoryMapFlags::Private)) {
        posix_flags |= MAP_PRIVATE;
    }
    if (True(flags & MemoryMapFlags::Anon)) {
        posix_flags |= MAP_ANONYMOUS;
    }
    if (True(flags & MemoryMapFlags::Shared)) {
        posix_flags |= MAP_SHARED;
    }
    return posix_flags;
}

struct AddressSpace::Impl {
    explicit Impl(u64 backing_size_) : backing_size{backing_size_} {
        try {
            Reserve();
        } catch (...) {
            Release();
            throw;
        }
    }

    ~Impl() {
        Release();
    }

    static std::runtime_error Error(std::string_view what) {
        return std::runtime_error(fmt::format("{} failed: {}", what, std::strerror(errno)));
    }

    // Maps [addr, addr + size) for the guest. Throws if it can't be had at exactly addr.
    u8* ReserveRange(VAddr addr, u64 size) {
        constexpr int protection_flags = PROT_READ | PROT_WRITE;
        int map_flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#if defined(__APPLE__) && defined(ARCH_X86_64)
        // The zerofill sections own these ranges, so they are mapped over.
        if (addr < EXTENDED_MIN) {
            map_flags |= MAP_FIXED;
        }
#elif defined(MAP_FIXED_NOREPLACE)
        // Unlike MAP_FIXED, this fails instead of replacing whatever is already there.
        map_flags |= MAP_FIXED_NOREPLACE;
#endif
        void* ret = mmap(reinterpret_cast<void*>(addr), size, protection_flags, map_flags, -1, 0);
        if (ret == MAP_FAILED) {
            throw Error(fmt::format("Reserving {:#x} - {:#x}", addr, addr + size - 1));
        }
        if (reinterpret_cast<VAddr>(ret) != addr) {
            // Without MAP_FIXED_NOREPLACE, an address that is taken is only a hint.
            munmap(ret, size);
            throw std::runtime_error(
                fmt::format("{:#x} - {:#x} is already in use", addr, addr + size - 1));
        }
        reserved.emplace_back(addr, size);
        return static_cast<u8*>(ret);
    }

    void Reserve() {
        // Allocate virtual address placeholder for our address space.
        system_managed_size = SystemManagedSize;
        system_reserved_size = SystemReservedSize;
        user_size = UserSize;

#if defined(__APPLE__) && defined(ARCH_X86_64)
        // On ARM64 Macs, we run into limitations due to the commpage from 0xFC0000000 - 0xFFFFFFFFF
        // and the GPU carveout region from 0x1000000000 - 0x6FFFFFFFFF. Because this creates gaps
        // in the available virtual memory region, we map memory space using three distinct parts.
        system_managed_base = ReserveRange(SYSTEM_MANAGED_MIN, system_managed_size);
        system_reserved_base = ReserveRange(SYSTEM_RESERVED_MIN, system_reserved_size);
        user_base = ReserveRange(USER_MIN, user_size);
#else
        const auto virtual_size = system_managed_size + system_reserved_size + user_size;
        const auto virtual_base = ReserveRange(SYSTEM_MANAGED_MIN, virtual_size);
        system_managed_base = virtual_base;
        system_reserved_base = reinterpret_cast<u8*>(SYSTEM_RESERVED_MIN);
        user_base = reinterpret_cast<u8*>(USER_MIN);
#ifdef __linux__
        madvise(virtual_base, virtual_size, MADV_HUGEPAGE);
#endif
#endif
        extended_base = ReserveRange(EXTENDED_MIN, ExtendedSize);
        extended_size = ExtendedSize;

        LOG_INFO(Kernel_Vmm, "System managed virtual memory region: {} - {}",
                 fmt::ptr(system_managed_base),
                 fmt::ptr(system_managed_base + system_managed_size - 1));
        LOG_INFO(Kernel_Vmm, "System reserved virtual memory region: {} - {}",
                 fmt::ptr(system_reserved_base),
                 fmt::ptr(system_reserved_base + system_reserved_size - 1));
        LOG_INFO(Kernel_Vmm, "User virtual memory region: {} - {}", fmt::ptr(user_base),
                 fmt::ptr(user_base + user_size - 1));
        LOG_INFO(Kernel_Vmm, "Extended virtual memory region: {} - {}", fmt::ptr(extended_base),
                 fmt::ptr(extended_base + extended_size - 1));

#ifdef __APPLE__
        const auto shm_path = fmt::format("/BackingDmem{}", getpid());
        backing_fd = shm_open(shm_path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
        if (backing_fd < 0) {
            throw Error("shm_open");
        }
        shm_unlink(shm_path.c_str());
#else
        backing_fd = memfd_create("BackingDmem", 0);
        if (backing_fd < 0) {
            throw Error("memfd_create");
        }
#endif

        // Defined to extend the file with zeros
        int ret = ftruncate(backing_fd, backing_size);
        if (ret != 0) {
            throw Error(
                fmt::format("ftruncate to {} MiB (are you out of memory?)", backing_size / 1_MB));
        }

        // Map backing dmem handle.
        void* const backing =
            mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_SHARED, backing_fd, 0);
        if (backing == MAP_FAILED) {
            throw Error("Mapping the backing memory");
        }
        backing_base = static_cast<u8*>(backing);
    }

    void Release() {
        for (const auto& [addr, size] : reserved) {
#if defined(__APPLE__) && defined(ARCH_X86_64)
            if (addr < EXTENDED_MIN) {
                // Give the range back to the zerofill section instead of unmapping it.
                mmap(reinterpret_cast<void*>(addr), size, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
                continue;
            }
#endif
            if (munmap(reinterpret_cast<void*>(addr), size) != 0) {
                LOG_CRITICAL(Kernel_Vmm, "Failed to free virtual memory at {:#x}: {}", addr,
                             std::strerror(errno));
            }
        }
        reserved.clear();
        if (backing_base) {
            munmap(backing_base, backing_size);
            backing_base = nullptr;
        }
        if (backing_fd >= 0) {
            close(backing_fd);
            backing_fd = -1;
        }
    }

    void* Map(VAddr virtual_addr, PAddr phys_addr, u64 size, PosixPageProtection prot, int flag,
              int fd = -1) {
#ifdef __APPLE__
        if ((prot & PROT_EXEC) != 0) {
            ASSERT_MSG(fd == -1, "Requested execute permissions for file mapping");
            phys_addr = -1;
        }
#endif
        const int handle = fd != -1 ? fd : (phys_addr != PAddr(-1) ? backing_fd : -1);
        const off_t host_offset = phys_addr != PAddr(-1) ? phys_addr : 0;
        void* ret = mmap(reinterpret_cast<void*>(virtual_addr), size, prot, MAP_FIXED | flag,
                         handle, host_offset);
        ASSERT_MSG(ret != MAP_FAILED, "mmap failed: {}", strerror(errno));
        return ret;
    }

    VAddr Unmap(VAddr virtual_addr, u64* size) {
        ASSERT_MSG(size != nullptr && *size > 0, "Invalid unmap size");

        int map_flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE;
        void* ret = mmap(reinterpret_cast<void*>(virtual_addr), *size, PROT_NONE, map_flags, -1, 0);
        ASSERT_MSG(ret != MAP_FAILED, "mmap failed: {}", strerror(errno));

        return virtual_addr;
    }

    void Protect(VAddr virtual_addr, u64 size, bool read, bool write, bool execute) {
        int flags = PROT_NONE;
        if (read) {
            flags |= PROT_READ;
        }
        if (write) {
            flags |= PROT_WRITE;
        }
#ifdef ARCH_X86_64
        if (execute) {
            flags |= PROT_EXEC;
        }
#endif
        int ret = mprotect(reinterpret_cast<void*>(virtual_addr), size, flags);
        ASSERT_MSG(ret == 0, "mprotect failed: {}", strerror(errno));
    }

    int backing_fd = -1;
    u64 backing_size{};
    u8* backing_base{};
    u8* system_managed_base{};
    u64 system_managed_size{};
    u8* system_reserved_base{};
    u64 system_reserved_size{};
    u8* user_base{};
    u64 user_size{};
    u8* extended_base{};
    u64 extended_size{};
    std::vector<std::pair<VAddr, u64>> reserved;
};
#endif

AddressSpace::AddressSpace(u64 backing_size_) : impl{std::make_unique<Impl>(backing_size_)} {
    backing_base = impl->backing_base;
    backing_size = backing_size_;
    system_managed_base = impl->system_managed_base;
    system_managed_size = impl->system_managed_size;
    system_reserved_base = impl->system_reserved_base;
    system_reserved_size = impl->system_reserved_size;
    user_base = impl->user_base;
    user_size = impl->user_size;
    extended_base = impl->extended_base;
    extended_size = impl->extended_size;
}

AddressSpace::~AddressSpace() = default;

void* AddressSpace::Map(VAddr virtual_addr, u64 size, PAddr phys_addr, bool is_exec) {
    ASSERT_MSG(phys_addr == PAddr(-1) ||
                   (phys_addr <= backing_size && size <= backing_size - phys_addr),
               "Mapping {:#x} bytes at backing offset {:#x} is past the {:#x} byte backing", size,
               phys_addr, backing_size);
    const VAddr end_addr = virtual_addr + size - 1;
    if (phys_addr != PAddr(-1) &&
        static_cast<size_t>(std::bit_width(end_addr)) <= Traits::ADDRESS_SPACE_BITS) {
        const u64 base_page = virtual_addr >> Traits::PAGE_BITS;
        for (u64 offset = 0; offset < size; offset += 16_KB) {
            backing_pages[base_page + (offset >> Traits::PAGE_BITS)] =
                backing_base + phys_addr + offset;
        }
    }
#if ARCH_X86_64
    const auto prot = is_exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
#else
    // On non-native architectures, we can simplify things by ignoring the execute flag for the
    // canonical copy of the memory and rely on the JIT to map translated code as executable.
    constexpr auto prot = PAGE_READWRITE;
#endif
#ifdef _WIN32
    return impl->Map(virtual_addr, phys_addr, size, prot);
#else
    const int flag = phys_addr != PAddr(-1) ? MAP_SHARED : (MAP_ANONYMOUS | MAP_PRIVATE);
    return impl->Map(virtual_addr, phys_addr, size, prot, flag);
#endif
}

void* AddressSpace::MapFile(VAddr virtual_addr, u64 size, u64 offset, MemoryMapFlags flags,
                            u32 prot, uintptr_t fd, u64 file_size) {
#ifdef _WIN32
    // Windows blocks attempts to map a file view larger than the actual file.
    // In these cases, map a file view of the file size, then map the rest as virtual memory.
    const ULONG win_prot = ToWindowsProt(Core::MemoryProt(prot));
    const u64 file_map_size =
        offset < file_size ? std::min(size, Common::AlignUp(file_size - offset, 4_KB)) : 0;
    if (file_map_size < size) {
        impl->Map(virtual_addr + file_map_size, -1, size - file_map_size, win_prot);
    }
    if (file_map_size == 0) {
        return reinterpret_cast<void*>(virtual_addr);
    }
    return impl->Map(virtual_addr, offset, file_map_size, win_prot, fd, file_size);
#else
    // POSIX platforms allow file mmaps larger than the file size,
    // however attempts to read past the file's length cause a SIGBUS exception.
    static const u64 host_page_size = sysconf(_SC_PAGESIZE);
    const auto posix_prot = ToPosixProt(Core::MemoryProt(prot));
    const u64 file_map_size =
        offset < file_size ? std::min(size, Common::AlignUp(file_size - offset, host_page_size))
                           : 0;
    if (file_map_size < size) {
        impl->Map(virtual_addr + file_map_size, -1, size - file_map_size, posix_prot,
                  MAP_ANONYMOUS | MAP_PRIVATE);
    }
    if (file_map_size == 0) {
        return reinterpret_cast<void*>(virtual_addr);
    }
    return impl->Map(virtual_addr, offset, file_map_size, posix_prot, ToPosixFlags(flags), fd);
#endif
}

VAddr AddressSpace::Unmap(VAddr virtual_addr, u64* size) {
    const VAddr end_addr = virtual_addr + *size - 1;
    if (static_cast<size_t>(std::bit_width(end_addr)) <= Traits::ADDRESS_SPACE_BITS) {
        const u64 base_page = virtual_addr >> Traits::PAGE_BITS;
        for (u64 offset = 0; offset < *size; offset += 16_KB) {
            backing_pages[base_page + (offset >> Traits::PAGE_BITS)] = nullptr;
        }
    }
    return impl->Unmap(virtual_addr, size);
}

void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermission perms) {
    const bool read = True(perms & MemoryPermission::Read);
    const bool write = True(perms & MemoryPermission::Write);
    const bool execute = True(perms & MemoryPermission::Execute);
    return impl->Protect(virtual_addr, size, read, write, execute);
}

boost::icl::interval_set<VAddr> AddressSpace::GetUsableRegions() {
#ifdef _WIN32
    // On Windows, we need to obtain the accessible intervals from the implementation's regions.
    return impl->GetUsableRegions();
#else
    // On Linux and Mac, the memory space is fully represented by the major regions
    boost::icl::interval_set<VAddr> reserved_regions;
    const auto add = [&](VAddr base, u64 size) {
        if (size != 0) {
            reserved_regions.insert({base, base + size});
        }
    };
    add(reinterpret_cast<VAddr>(system_managed_base), system_managed_size);
    add(reinterpret_cast<VAddr>(system_reserved_base), system_reserved_size);
    add(reinterpret_cast<VAddr>(user_base), user_size);
    add(reinterpret_cast<VAddr>(extended_base), extended_size);
    return reserved_regions;
#endif
}

} // namespace Core
