// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "core/kernel/address_space.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <cstdio>
#endif

using namespace Core;

namespace {

// A small backing file is enough for these tests, a game gets GuestMemorySize().
constexpr u64 TEST_BACKING_SIZE = 64_MB;
// Windows maps and splits placeholders at 64 KiB boundaries.
constexpr u64 CHUNK = 64_KB;

// Inside the user and system managed ranges, away from their edges.
constexpr VAddr USER_ADDR = USER_MIN + 0x40000000;
constexpr VAddr SYSTEM_ADDR = 0x200000000;

struct HostState {
    bool reserved;          // Owned by the process: reserved or mapped
    std::string protection; // "r", "rw", "rx", "rwx", or "" for no access
};

// What the host OS says about addr, or nullopt where the tests can't ask (macOS).
std::optional<HostState> QueryHost(VAddr addr) {
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &info, sizeof(info)) == 0) {
        return HostState{false, ""};
    }
    std::string prot;
    switch (info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS) {
    case PAGE_READONLY:
        prot = "r";
        break;
    case PAGE_READWRITE:
        prot = "rw";
        break;
    case PAGE_EXECUTE_READ:
        prot = "rx";
        break;
    case PAGE_EXECUTE_READWRITE:
        prot = "rwx";
        break;
    default:
        break;
    }
    return HostState{info.State != MEM_FREE, prot};
#elif defined(__linux__)
    FILE* maps = std::fopen("/proc/self/maps", "r");
    if (maps == nullptr) {
        return std::nullopt;
    }
    char line[512];
    HostState state{false, ""};
    while (std::fgets(line, sizeof(line), maps) != nullptr) {
        unsigned long long start = 0;
        unsigned long long end = 0;
        char perms[5] = {};
        if (std::sscanf(line, "%llx-%llx %4s", &start, &end, perms) == 3 && addr >= start &&
            addr < end) {
            state.reserved = true;
            for (const char c : std::string_view(perms, 3)) {
                if (c != '-') {
                    state.protection += c;
                }
            }
            break;
        }
    }
    std::fclose(maps);
    return state;
#else
    (void)addr;
    return std::nullopt;
#endif
}

bool InGuestRanges(VAddr addr) {
    return (addr >= SYSTEM_MANAGED_MIN && addr <= USER_MAX) ||
           (addr >= EXTENDED_MIN && addr <= EXTENDED_MAX);
}

int g_host_global = 0;
void HostFunction() {}

class AddressSpaceTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        space = std::make_unique<AddressSpace>(TEST_BACKING_SIZE);
    }

    u8* Ptr(VAddr addr) {
        return reinterpret_cast<u8*>(addr);
    }

    std::unique_ptr<AddressSpace> space;
};

} // namespace

TEST(GuestMemorySizeTest, Defaults) {
    const Param::MemoryParams none{};
    EXPECT_EQ(FlexibleMemorySize(none), 448_MB);
    // 12.5 GiB less the 64 MiB cache.
    EXPECT_EQ(GuestMemorySize(none), 12736_MB);
}

TEST(GuestMemorySizeTest, FromParamJson) {
    Param::MemoryParams params{};
    params.flexible_size = 1_GB;
    EXPECT_EQ(FlexibleMemorySize(params), 1_GB);
    EXPECT_EQ(GuestMemorySize(params), 12736_MB);

    // Only page table memory beyond the included 64 MiB per table comes off.
    params.cpu_table_memory = 32_MB;
    params.gpu_table_memory = 64_MB;
    EXPECT_EQ(GuestMemorySize(params), 12736_MB);
    params.cpu_table_memory = 128_MB;
    params.amm_table_memory = 96_MB;
    EXPECT_EQ(GuestMemorySize(params), 12736_MB - 64_MB - 32_MB);
}

TEST(GuestMemorySizeTest, TooMuch) {
    Param::MemoryParams params{};
    // Flexible memory and the tables must leave some direct memory.
    params.flexible_size = 12736_MB;
    EXPECT_EQ(GuestMemorySize(params), 0u);
    params.flexible_size = 12736_MB - 1;
    EXPECT_NE(GuestMemorySize(params), 0u);
    params.cpu_table_memory = 64_MB + 1;
    EXPECT_EQ(GuestMemorySize(params), 0u);

    // Values that would overflow when added up.
    params = {};
    params.gpu_table_memory = ~u64{0};
    EXPECT_EQ(GuestMemorySize(params), 0u);
    params = {};
    params.flexible_size = ~u64{0};
    EXPECT_EQ(GuestMemorySize(params), 0u);
}

TEST_F(AddressSpaceTest, RangesAreReserved) {
    EXPECT_EQ(space->BackingSize(), TEST_BACKING_SIZE);
    EXPECT_NE(space->BackingBase(), nullptr);

    // Windows leaves out what's already in use low down, so the system managed range may start
    // later there.
    EXPECT_GE(space->SystemManagedVirtualBase(), SYSTEM_MANAGED_MIN);
    EXPECT_LT(space->SystemManagedVirtualBase(), SYSTEM_RESERVED_MIN);
    EXPECT_EQ(space->SystemManagedVirtualBase() + space->SystemManagedVirtualSize(),
              SYSTEM_RESERVED_MIN);
    EXPECT_EQ(space->SystemReservedVirtualBase(), SYSTEM_RESERVED_MIN);
    EXPECT_EQ(space->UserVirtualBase(), USER_MIN);
    EXPECT_EQ(space->UserVirtualSize(), USER_MAX - USER_MIN + 1);
    if (space->ExtendedVirtualSize() != 0) {
        EXPECT_EQ(space->ExtendedVirtualBase() + space->ExtendedVirtualSize(), EXTENDED_MAX + 1);
    }

    const auto regions = space->GetUsableRegions();
    ASSERT_FALSE(regions.empty());
    VAddr previous_end = 0;
    for (const auto& region : regions) {
        const VAddr start = region.lower();
        const VAddr end = region.upper();
        EXPECT_LT(start, end);
        EXPECT_GT(start, previous_end) << "regions are sorted and not touching";
        EXPECT_TRUE(InGuestRanges(start) && InGuestRanges(end - 1));
        previous_end = end;
    }
#ifndef _WIN32
    // The whole of each range is reserved: one region up to the user maximum, and the
    // extended area (except on macOS, where the system ranges are separate).
    EXPECT_EQ(std::prev(regions.end())->lower(), EXTENDED_MIN);
    EXPECT_EQ(std::prev(regions.end())->upper(), EXTENDED_MAX + 1);
#endif

    for (const VAddr addr : {USER_ADDR, SYSTEM_ADDR, USER_MAX}) {
        if (const auto host = QueryHost(addr)) {
            EXPECT_TRUE(host->reserved) << std::hex << addr;
        }
    }
}

TEST_F(AddressSpaceTest, HostProgramIsOutside) {
    // The executable is linked above the guest's ranges.
    EXPECT_FALSE(InGuestRanges(reinterpret_cast<VAddr>(&g_host_global)));
    EXPECT_FALSE(InGuestRanges(reinterpret_cast<VAddr>(&HostFunction)));
    // So is the backing memory, which the host maps wherever it likes.
    EXPECT_FALSE(InGuestRanges(reinterpret_cast<VAddr>(space->BackingBase())));
}

TEST_F(AddressSpaceTest, PrivateMappingAtExactAddress) {
    EXPECT_EQ(space->Map(USER_ADDR, CHUNK), Ptr(USER_ADDR));
    std::memset(Ptr(USER_ADDR), 0x5A, CHUNK);
    EXPECT_EQ(Ptr(USER_ADDR)[CHUNK - 1], 0x5A);
    if (const auto host = QueryHost(USER_ADDR)) {
        EXPECT_EQ(host->protection, "rw");
    }

    // Private memory is not in the backing.
    EXPECT_EQ(space->BackingPages().find(USER_ADDR >> AddressSpace::Traits::PAGE_BITS), nullptr);

    u64 size = CHUNK;
    EXPECT_EQ(space->Unmap(USER_ADDR, &size), USER_ADDR);
    if (const auto host = QueryHost(USER_ADDR)) {
        EXPECT_TRUE(host->reserved);
        EXPECT_EQ(host->protection, "");
    }
}

TEST_F(AddressSpaceTest, BackedMappingsShareMemory) {
    // The same backing offset at two addresses, as direct memory mapped twice.
    EXPECT_EQ(space->Map(USER_ADDR, CHUNK, 3 * CHUNK), Ptr(USER_ADDR));
    EXPECT_EQ(space->Map(SYSTEM_ADDR, CHUNK, 3 * CHUNK), Ptr(SYSTEM_ADDR));

    Ptr(USER_ADDR)[100] = 0x42;
    EXPECT_EQ(Ptr(SYSTEM_ADDR)[100], 0x42);
    EXPECT_EQ(space->BackingBase()[3 * CHUNK + 100], 0x42);
    space->BackingBase()[3 * CHUNK + 200] = 0x24;
    EXPECT_EQ(Ptr(USER_ADDR)[200], 0x24);

    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
    // The other mapping and the backing keep the data.
    EXPECT_EQ(Ptr(SYSTEM_ADDR)[100], 0x42);
    space->Unmap(SYSTEM_ADDR, &size);
    EXPECT_EQ(space->BackingBase()[3 * CHUNK + 100], 0x42);
}

TEST_F(AddressSpaceTest, BackingPagesFollowMappings) {
    constexpr auto PAGE_BITS = AddressSpace::Traits::PAGE_BITS;
    space->Map(USER_ADDR, CHUNK, CHUNK);
    for (u64 offset = 0; offset < CHUNK; offset += 16_KB) {
        const auto* entry = space->BackingPages().find((USER_ADDR + offset) >> PAGE_BITS);
        ASSERT_NE(entry, nullptr);
        EXPECT_EQ(*entry, space->BackingBase() + CHUNK + offset);
    }

    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
    const auto* entry = space->BackingPages().find(USER_ADDR >> PAGE_BITS);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(*entry, nullptr);
}

TEST_F(AddressSpaceTest, ProtectChangesAccess) {
    space->Map(USER_ADDR, CHUNK, 0);
    Ptr(USER_ADDR)[0] = 1;

    space->Protect(USER_ADDR, CHUNK, MemoryPermission::Read);
    if (const auto host = QueryHost(USER_ADDR)) {
        EXPECT_EQ(host->protection, "r");
    }
    EXPECT_EQ(Ptr(USER_ADDR)[0], 1);

    space->Protect(USER_ADDR, CHUNK, MemoryPermission::None);
    if (const auto host = QueryHost(USER_ADDR)) {
        EXPECT_EQ(host->protection, "");
    }

    space->Protect(USER_ADDR, CHUNK, MemoryPermission::ReadWrite);
    Ptr(USER_ADDR)[0] = 2;
    EXPECT_EQ(space->BackingBase()[0], 2);

    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
}

TEST_F(AddressSpaceTest, WriteToReadOnlyMemoryCrashes) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    space->Map(USER_ADDR, CHUNK, 0);
    space->Protect(USER_ADDR, CHUNK, MemoryPermission::Read);
    EXPECT_DEATH({ *reinterpret_cast<volatile u8*>(USER_ADDR) = 1; }, "");
    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
}

TEST_F(AddressSpaceTest, PartialUnmapKeepsTheRest) {
    // One mapping of three chunks; unmapping the middle one splits it.
    space->Map(USER_ADDR, 3 * CHUNK, 0);
    for (u64 i = 0; i < 3; ++i) {
        Ptr(USER_ADDR + i * CHUNK)[0] = static_cast<u8>(10 + i);
    }
    space->Protect(USER_ADDR + 2 * CHUNK, CHUNK, MemoryPermission::Read);

    u64 size = CHUNK;
    space->Unmap(USER_ADDR + CHUNK, &size);
    EXPECT_EQ(Ptr(USER_ADDR)[0], 10);
    EXPECT_EQ(Ptr(USER_ADDR + 2 * CHUNK)[0], 12);
    if (const auto host = QueryHost(USER_ADDR + CHUNK)) {
        EXPECT_EQ(host->protection, "");
    }
    if (const auto host = QueryHost(USER_ADDR + 2 * CHUNK)) {
        EXPECT_EQ(host->protection, "r") << "the split keeps the protection";
    }
    // The data stays in the backing, and can be mapped back.
    EXPECT_EQ(space->BackingBase()[CHUNK], 11);
    space->Map(USER_ADDR + CHUNK, CHUNK, CHUNK);
    EXPECT_EQ(Ptr(USER_ADDR + CHUNK)[0], 11);

    size = 3 * CHUNK;
    space->Unmap(USER_ADDR, &size);
}

TEST_F(AddressSpaceTest, FreedNeighboursJoin) {
    // Two mappings next to each other, freed, then one mapping over both.
    space->Map(USER_ADDR, CHUNK);
    space->Map(USER_ADDR + CHUNK, CHUNK);
    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
    space->Unmap(USER_ADDR + CHUNK, &size);

    EXPECT_EQ(space->Map(USER_ADDR, 2 * CHUNK, 0), Ptr(USER_ADDR));
    Ptr(USER_ADDR)[2 * CHUNK - 1] = 7;
    EXPECT_EQ(space->BackingBase()[2 * CHUNK - 1], 7);
    size = 2 * CHUNK;
    space->Unmap(USER_ADDR, &size);
}

TEST_F(AddressSpaceTest, ExtendedArea) {
    if (space->ExtendedVirtualSize() == 0) {
        GTEST_SKIP() << "not reserved on this Windows version";
    }
    const VAddr addr = space->ExtendedVirtualBase();
    EXPECT_EQ(space->Map(addr, CHUNK, 0), Ptr(addr));
    Ptr(addr)[5] = 9;
    EXPECT_EQ(space->BackingBase()[5], 9);
    u64 size = CHUNK;
    space->Unmap(addr, &size);
}

TEST_F(AddressSpaceTest, ReleasedWhenDestroyed) {
    space->Map(USER_ADDR, CHUNK, 0);
    space->Map(SYSTEM_ADDR, CHUNK);
    space.reset();
    for (const VAddr addr : {USER_ADDR, SYSTEM_ADDR}) {
        if (const auto host = QueryHost(addr)) {
            EXPECT_FALSE(host->reserved) << std::hex << addr;
        }
    }

    // Everything can be reserved again.
    space = std::make_unique<AddressSpace>(TEST_BACKING_SIZE);
    EXPECT_EQ(space->UserVirtualBase(), USER_MIN);
    EXPECT_EQ(space->Map(USER_ADDR, CHUNK, 0), Ptr(USER_ADDR));
    EXPECT_EQ(Ptr(USER_ADDR)[0], 0) << "a new backing starts zeroed";
}

TEST_F(AddressSpaceTest, FullBudgetNeedsNoMemoryUpFront) {
    // A game's whole budget, more than many machines' RAM and paging file together. Only what is
    // mapped uses memory.
    space.reset();
    space = std::make_unique<AddressSpace>(GUEST_MEMORY_BUDGET);
    const PAddr last_chunk = GUEST_MEMORY_BUDGET - CHUNK;
    EXPECT_EQ(space->Map(USER_ADDR, CHUNK, last_chunk), Ptr(USER_ADDR));
    Ptr(USER_ADDR)[CHUNK - 1] = 0x77;
    EXPECT_EQ(space->BackingBase()[GUEST_MEMORY_BUDGET - 1], 0x77);
    // A second view of the same memory sees it too.
    EXPECT_EQ(space->Map(SYSTEM_ADDR, CHUNK, last_chunk), Ptr(SYSTEM_ADDR));
    EXPECT_EQ(Ptr(SYSTEM_ADDR)[CHUNK - 1], 0x77);
    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
    space->Unmap(SYSTEM_ADDR, &size);
}

TEST_F(AddressSpaceTest, OnlyOneAtATime) {
#if defined(__APPLE__)
    GTEST_SKIP() << "macOS maps over its zerofill sections, so a second one can't be detected";
#endif
    space->Map(USER_ADDR, CHUNK, 0);
    Ptr(USER_ADDR)[0] = 3;
    EXPECT_THROW(AddressSpace{TEST_BACKING_SIZE}, std::runtime_error);
    // The failed attempt left the first one alone.
    EXPECT_EQ(Ptr(USER_ADDR)[0], 3);
    u64 size = CHUNK;
    space->Unmap(USER_ADDR, &size);
}
