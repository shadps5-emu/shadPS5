// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  From shadPS4's address_space.h. New PS5 layout and memory budget.The backing size
//   is passed in abd there is an extended memory area.
//   2026-12-13  Moved to src/core/kernel/, as shadPS4 has it.
//   2026-12-14  MapFile, from shadPS4.
//   2026-12-22  The areas the PS5's kernel divides a process's addresses into, by its names.

#pragma once

#include <memory>
#include <utility>
#include <vector>
#include <boost/icl/separate_interval_set.hpp>
#include "common/arch.h"
#include "common/enum.h"
#include "common/multi_level_page_table.h"
#include "common/types.h"
#include "core/file_format/param.h"

namespace Core {

// The guest's address ranges, which are reserved at the same addresses on the host.
// Unlike the PS4, the PS5's system managed range starts at 256 KiB and the user range ends below
// 1 TiB.
constexpr VAddr SYSTEM_MANAGED_MIN = 0x40000ULL;
constexpr VAddr SYSTEM_MANAGED_MAX = 0x7FFFFBFFFULL;
constexpr VAddr SYSTEM_RESERVED_MIN = 0x7FFFFC000ULL;
#if defined(__APPLE__) && defined(ARCH_X86_64)
// Commpage ranges from 0xFC0000000 - 0xFFFFFFFFF, so decrease the system reserved maximum.
constexpr VAddr SYSTEM_RESERVED_MAX = 0xFBFFFFFFFULL;
// GPU-reserved memory ranges from 0x1000000000 - 0x6FFFFFFFFF, so increase the user minimum.
constexpr VAddr USER_MIN = 0x7000000000ULL;
#else
constexpr VAddr SYSTEM_RESERVED_MAX = 0xFFFFFFFFFULL;
constexpr VAddr USER_MIN = 0x1000000000ULL;
#endif
constexpr VAddr USER_MAX = 0xFBFFFFFFFFULL;
// Extended memory (AMM), separate from the other ranges.
constexpr VAddr EXTENDED_MIN = 0x80000000000ULL;
constexpr VAddr EXTENDED_MAX = EXTENDED_MIN + 512_GB - 1;

// The areas the PS5's kernel (13.60) divides a process's addresses into, by its names. It picks a
// random address in the hint's area where it randomizes, which this emulator doesn't.
struct GuestArea {
    VAddr start;
    VAddr end; // exclusive
};
constexpr GuestArea PROC_IMAGE_AREA{0x400000ULL, 0x80000000ULL};
constexpr GuestArea DL_AREA{0x80000000ULL, 0x200000000ULL};
constexpr GuestArea HEAP_AREA{0x200000000ULL, 0x700000000ULL};
constexpr GuestArea STACK_AREA{0x7E0000000ULL, 0x7F0000000ULL};
constexpr GuestArea GBASE_AREA{0x7FFFFC000ULL, 0x800000000ULL};
constexpr GuestArea SYSTEM_DL_AREA{0x800000000ULL, 0x840000000ULL};
constexpr GuestArea SYSTEM_HEAP_AREA{0x880000000ULL, 0x900000000ULL};
constexpr GuestArea JIT_SHM_AREA{0x900000000ULL, 0xA00000000ULL};
constexpr GuestArea JIT_SHM_AREA2{0xA00000000ULL, 0xB00000000ULL};
constexpr GuestArea RAZOR_GPU_AREA{0xF00000000ULL, 0xFC0000000ULL};
constexpr GuestArea GNMDRIVER_AREA{0xFE0000000ULL, 0xFF0000000ULL};
constexpr GuestArea GNM_TESS_AREA{0xFF0000000ULL, 0xFF0040000ULL};

// From the end of the stacks to the end of the GPU driver's area: the system's. A game can't map
// direct memory here, and the virtual query doesn't show it what is mapped here.
constexpr GuestArea SYSTEM_ZONE{STACK_AREA.end, GNMDRIVER_AREA.end};
// Where the kernel lets extended memory (AMM) be, of which EXTENDED_MIN on is reserved.
constexpr GuestArea AMM_ZONE{EXTENDED_MIN, 0xF0000000000ULL};

// What a PS5 game gets 12.5 GiB, shared by flexible and direct memory. A 64 MiB
// cache comes off the top, and so does page table memory beyond the 64 MiB included for each of
// the CPU, GPU and AMM tables.
constexpr u64 GUEST_MEMORY_BUDGET = 12800_MB;
constexpr u64 RESERVED_CACHE_SIZE = 64_MB;
constexpr u64 INCLUDED_TABLE_MEMORY = 64_MB;
constexpr u64 DEFAULT_FLEXIBLE_MEMORY_SIZE = 448_MB;

// param.json's flexible memory size, or the default when it gives none.
[[nodiscard]] u64 FlexibleMemorySize(const Param::MemoryParams& params);
// Flexible and direct memory together: the size of the backing file. 0 when the flexible memory
// and page tables param.json asks for leave nothing for direct memory.
// TODO: add 1216 MiB for games running in PS5 Pro mode.
[[nodiscard]] u64 GuestMemorySize(const Param::MemoryParams& params);

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||                         \
    __has_feature(memory_sanitizer)
#define SHADPS5_SANITIZER_SHADOW 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SHADPS5_SANITIZER_SHADOW 1
#endif
#ifdef SHADPS5_SANITIZER_SHADOW
constexpr bool CAN_RESERVE_GUEST_RANGES = false;
#else
constexpr bool CAN_RESERVE_GUEST_RANGES = true;
#endif

enum class MemoryMapFlags : u32;

enum class MemoryPermission : u32 {
    None = 0,
    Read = 1 << 0,
    Write = 1 << 1,
    ReadWrite = Read | Write,
    Execute = 1 << 2,
    ReadWriteExecute = Read | Write | Execute,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryPermission)

/**
 * Represents the user virtual address space backed by a dmem memory block
 */
class AddressSpace {
public:
    /**
     * Reserves the guest's ranges and creates the backing file.
     *
     * @param backing_size The size of the backing file: GuestMemorySize() for a game.
     * @throws std::runtime_error if the ranges can't be reserved or the backing can't be created.
     */
    explicit AddressSpace(u64 backing_size);
    ~AddressSpace();

    AddressSpace(const AddressSpace&) = delete;
    AddressSpace& operator=(const AddressSpace&) = delete;

    struct Traits {
        using Entry = u8*;
        static constexpr size_t ADDRESS_SPACE_BITS = 40;
        static constexpr size_t L1_BITS = 16;
        static constexpr size_t PAGE_BITS = 14;
        static constexpr bool NULL_CHECK = true;
    };
    using BackingPageTable = Common::MultiLevelPageTable<Traits>;

    [[nodiscard]] u8* BackingBase() const noexcept {
        return backing_base;
    }
    [[nodiscard]] u64 BackingSize() const noexcept {
        return backing_size;
    }
    // Backing memory for each mapped 16 KiB page below 1 TiB (so not the extended area).
    [[nodiscard]] const BackingPageTable& BackingPages() const noexcept {
        return backing_pages;
    }

    [[nodiscard]] VAddr SystemManagedVirtualBase() noexcept {
        return reinterpret_cast<VAddr>(system_managed_base);
    }
    [[nodiscard]] const u8* SystemManagedVirtualBase() const noexcept {
        return system_managed_base;
    }
    [[nodiscard]] u64 SystemManagedVirtualSize() const noexcept {
        return system_managed_size;
    }

    [[nodiscard]] VAddr SystemReservedVirtualBase() noexcept {
        return reinterpret_cast<VAddr>(system_reserved_base);
    }
    [[nodiscard]] const u8* SystemReservedVirtualBase() const noexcept {
        return system_reserved_base;
    }
    [[nodiscard]] u64 SystemReservedVirtualSize() const noexcept {
        return system_reserved_size;
    }

    [[nodiscard]] VAddr UserVirtualBase() noexcept {
        return reinterpret_cast<VAddr>(user_base);
    }
    [[nodiscard]] const u8* UserVirtualBase() const noexcept {
        return user_base;
    }
    [[nodiscard]] u64 UserVirtualSize() const noexcept {
        return user_size;
    }

    // Size 0 when the extended area couldn't be reserved (older Windows versions).
    [[nodiscard]] VAddr ExtendedVirtualBase() noexcept {
        return reinterpret_cast<VAddr>(extended_base);
    }
    [[nodiscard]] u64 ExtendedVirtualSize() const noexcept {
        return extended_size;
    }

    /**
     * @brief Maps memory to the specified virtual address.
     * @param virtual_addr The base address to place the mapping.
     * @param size The size of the area to map.
     * @param phys_addr The offset of the backing file handle to map.
     *                  The same backing region may be aliased into different virtual regions.
     *                  If -1 is provided the mapping is considered as private.
     * @return A pointer to the mapped memory.
     */
    void* Map(VAddr virtual_addr, u64 size, PAddr phys_addr = -1, bool exec = false);

    /// Memory maps a specified file descriptor.
    void* MapFile(VAddr virtual_addr, u64 size, u64 offset, MemoryMapFlags flags, u32 prot,
                  uintptr_t fd, u64 file_size);

    /// Unmaps specified virtual memory area and marks it free in the address space.
    VAddr Unmap(VAddr virtual_addr, u64* size);

    /// Protects requested region.
    void Protect(VAddr virtual_addr, u64 size, MemoryPermission perms);

    // Returns all usable regions.
    boost::icl::interval_set<VAddr> GetUsableRegions();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    u8* backing_base{};
    u64 backing_size{};
    u8* system_managed_base{};
    u64 system_managed_size{};
    u8* system_reserved_base{};
    u64 system_reserved_size{};
    u8* user_base{};
    u64 user_size{};
    u8* extended_base{};
    u64 extended_size{};
    BackingPageTable backing_pages;
};

} // namespace Core
