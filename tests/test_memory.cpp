// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "core/libraries/kernel/prospero_error.h"
#include "core/memory.h"

using namespace Core;
using Libraries::Kernel::ProsperoKernelMemoryPoolBlockStats;
using Libraries::Kernel::ProsperoQueryInfo;
using Libraries::Kernel::ProsperoVirtualQueryInfo;

namespace {

constexpr PAddr NO_MEMORY = PAddr(-1);

// The default split of the PS5 budget.
constexpr u64 DEFAULT_FLEXIBLE = 448_MB;
constexpr u64 DEFAULT_DIRECT = 12736_MB - DEFAULT_FLEXIBLE;

u8* Ptr(VAddr addr) {
    return reinterpret_cast<u8*>(addr);
}

// The singleton keeps its address space for the whole process, so every test starts from the
// default split and gives back everything it took.
class MemoryTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        // Unmap everything, committed pool memory first.
        VAddr addr = memory->GetAddressSpace().SystemManagedVirtualBase();
        ProsperoVirtualQueryInfo info{};
        for (int i = 0; i < 1000 && memory->VirtualQuery(addr, 1, &info) == PROSPERO_OK; ++i) {
            const u64 size = info.end - info.start;
            if (info.is_pooled && info.is_committed) {
                memory->PoolDecommit(info.start, size);
            }
            memory->UnmapMemory(info.start, size);
            addr = info.end;
        }
        // Then free all direct memory.
        ProsperoQueryInfo query{};
        for (int i = 0; i < 1000 && memory->DirectMemoryQuery(0, true, &query) == PROSPERO_OK;
             ++i) {
            memory->Free(query.start, query.end - query.start, false);
        }
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    // Allocates direct memory and maps it anywhere; returns the address.
    VAddr MapDirect(u64 size, PAddr* phys_out = nullptr, MemoryProt prot = MemoryProt::CpuReadWrite,
                    s32 type = 3) {
        const PAddr phys = memory->Allocate(0, memory->GetTotalDirectSize(), size, 0, type);
        EXPECT_NE(phys, NO_MEMORY);
        void* addr = nullptr;
        EXPECT_EQ(memory->MapMemory(&addr, 0, size, prot, MemoryMapFlags::NoFlags, VMAType::Direct,
                                    "direct", false, phys),
                  PROSPERO_OK);
        if (phys_out != nullptr) {
            *phys_out = phys;
        }
        return reinterpret_cast<VAddr>(addr);
    }

    VAddr MapFlexible(u64 size, VAddr at = 0, MemoryMapFlags flags = MemoryMapFlags::NoFlags) {
        void* addr = nullptr;
        EXPECT_EQ(memory->MapMemory(&addr, at, size, MemoryProt::CpuReadWrite, flags,
                                    VMAType::Flexible, "flexible"),
                  PROSPERO_OK);
        return reinterpret_cast<VAddr>(addr);
    }

    ProsperoVirtualQueryInfo Query(VAddr addr) {
        ProsperoVirtualQueryInfo info{};
        EXPECT_EQ(memory->VirtualQuery(addr, 0, &info), PROSPERO_OK) << std::hex << addr;
        return info;
    }

    MemoryManager* memory = nullptr;
};

} // namespace

TEST_F(MemoryTest, Regions) {
    EXPECT_EQ(memory->GetTotalDirectSize(), DEFAULT_DIRECT);
    EXPECT_EQ(memory->GetTotalFlexibleSize(), DEFAULT_FLEXIBLE);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE);

    // param.json's sizes: 1 GiB flexible memory, a 128 MiB CPU page table.
    Param::MemoryParams params{};
    params.flexible_size = 1_GB;
    params.cpu_table_memory = 128_MB;
    ASSERT_TRUE(memory->SetupMemoryRegions(params));
    EXPECT_EQ(memory->GetTotalFlexibleSize(), 1_GB);
    EXPECT_EQ(memory->GetTotalDirectSize(), 12736_MB - 64_MB - 1_GB);

    // Too much changes nothing.
    Param::MemoryParams too_much{};
    too_much.flexible_size = 13_GB;
    EXPECT_FALSE(memory->SetupMemoryRegions(too_much));
    EXPECT_EQ(memory->GetTotalFlexibleSize(), 1_GB);
}

TEST_F(MemoryTest, RegionsCantChangeWhileInUse) {
    const PAddr phys = memory->Allocate(0, DEFAULT_DIRECT, 64_KB, 0, 0);
    ASSERT_NE(phys, NO_MEMORY);
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    ASSERT_EQ(memory->Free(phys, 64_KB, true), PROSPERO_OK);

    const VAddr addr = MapFlexible(64_KB);
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    ASSERT_EQ(memory->UnmapMemory(addr, 64_KB), PROSPERO_OK);

    void* reserved = nullptr;
    ASSERT_EQ(memory->MapMemory(&reserved, 0, 64_KB, MemoryProt::NoAccess, MemoryMapFlags::NoFlags,
                                VMAType::Reserved),
              PROSPERO_OK);
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    ASSERT_EQ(memory->UnmapMemory(reinterpret_cast<VAddr>(reserved), 64_KB), PROSPERO_OK);

    EXPECT_TRUE(memory->SetupMemoryRegions({}));
}

TEST_F(MemoryTest, AllocateDirectMemory) {
    EXPECT_EQ(memory->Allocate(0, DEFAULT_DIRECT, 64_KB, 0, 1), 0u);
    EXPECT_EQ(memory->Allocate(0, DEFAULT_DIRECT, 64_KB, 0, 2), 64_KB);
    // Alignment, and the search range.
    EXPECT_EQ(memory->Allocate(0, DEFAULT_DIRECT, 16_KB, 2_MB, 1), 2_MB);
    EXPECT_EQ(memory->Allocate(100_MB, DEFAULT_DIRECT, 16_KB, 0, 1), 100_MB);
    EXPECT_EQ(memory->Allocate(0, 1_MB, 2_MB, 0, 1), NO_MEMORY);
    EXPECT_EQ(memory->Allocate(0, DEFAULT_DIRECT, DEFAULT_DIRECT, 0, 1), NO_MEMORY);

    // The two neighbours have different types, so they are reported apart.
    ProsperoQueryInfo query{};
    ASSERT_EQ(memory->DirectMemoryQuery(0, false, &query), PROSPERO_OK);
    EXPECT_EQ(query.start, 0u);
    EXPECT_EQ(query.end, 64_KB);
    EXPECT_EQ(query.memoryType, 1);
    ASSERT_EQ(memory->DirectMemoryQuery(64_KB, false, &query), PROSPERO_OK);
    EXPECT_EQ(query.memoryType, 2);
    // Find the next allocation after free memory.
    ASSERT_EQ(memory->DirectMemoryQuery(1_MB, true, &query), PROSPERO_OK);
    EXPECT_EQ(query.start, 2_MB);
    EXPECT_EQ(memory->DirectMemoryQuery(1_MB, false, &query), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(memory->DirectMemoryQuery(DEFAULT_DIRECT, false, &query),
              PROSPERO_KERNEL_ERROR_EACCES);

    s32 type = 0;
    void* start = nullptr;
    void* end = nullptr;
    ASSERT_EQ(memory->GetDirectMemoryType(64_KB + 100, &type, &start, &end), PROSPERO_OK);
    EXPECT_EQ(type, 2);
    EXPECT_EQ(reinterpret_cast<PAddr>(start), 64_KB);
    EXPECT_EQ(memory->GetDirectMemoryType(1_MB, &type, &start, &end), PROSPERO_KERNEL_ERROR_ENOENT);

    // The largest free block left in a range.
    PAddr free_start = 0;
    u64 free_size = 0;
    ASSERT_EQ(memory->DirectQueryAvailable(0, 2_MB, 0, &free_start, &free_size), PROSPERO_OK);
    EXPECT_EQ(free_start, 128_KB);
    EXPECT_EQ(free_size, 2_MB - 128_KB);
}

TEST_F(MemoryTest, FreeDirectMemory) {
    const PAddr phys = memory->Allocate(0, DEFAULT_DIRECT, 128_KB, 0, 0);
    ASSERT_NE(phys, NO_MEMORY);
    // A checked free fails on memory that isn't allocated; an unchecked one skips it.
    EXPECT_EQ(memory->Free(phys, 256_KB, true), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(memory->Free(DEFAULT_DIRECT + 1, 16_KB, true), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(memory->Free(phys, 64_KB, true), PROSPERO_OK);
    EXPECT_EQ(memory->Free(phys, 256_KB, false), PROSPERO_OK);
    ProsperoQueryInfo query{};
    EXPECT_EQ(memory->DirectMemoryQuery(phys, false, &query), PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(MemoryTest, MapDirectMemory) {
    PAddr phys = 0;
    const VAddr addr = MapDirect(64_KB, &phys);
    // Mappings without an address start at the PS5's default base.
    EXPECT_GE(addr, DEFAULT_MAPPING_BASE);
    EXPECT_EQ(addr % GUEST_PAGE_SIZE, 0u);

    // It is the direct memory: the backing and a second mapping see the same bytes.
    Ptr(addr)[10] = 0x5A;
    EXPECT_EQ(memory->GetAddressSpace().BackingBase()[phys + 10], 0x5A);
    void* alias = nullptr;
    ASSERT_EQ(memory->MapMemory(&alias, 0, 64_KB, MemoryProt::CpuRead, MemoryMapFlags::NoFlags,
                                VMAType::Direct, "alias", false, phys),
              PROSPERO_OK);
    EXPECT_NE(alias, reinterpret_cast<void*>(addr));
    EXPECT_EQ(static_cast<u8*>(alias)[10], 0x5A);

    const auto info = Query(addr);
    EXPECT_EQ(info.start, addr);
    EXPECT_EQ(info.end, addr + 64_KB);
    EXPECT_EQ(info.offset, phys);
    EXPECT_EQ(info.memory_type, 3);
    EXPECT_EQ(info.protection, static_cast<s32>(MemoryProt::CpuReadWrite));
    EXPECT_TRUE(info.is_direct);
    EXPECT_TRUE(info.is_committed);
    EXPECT_FALSE(info.is_flexible);
    EXPECT_EQ(std::string(info.name), "direct");

    // Mapping the same memory again with validation, or memory that isn't allocated, fails.
    void* other = nullptr;
    EXPECT_EQ(memory->MapMemory(&other, 0, 64_KB, MemoryProt::CpuRead, MemoryMapFlags::NoFlags,
                                VMAType::Direct, "again", true, phys),
              PROSPERO_KERNEL_ERROR_EBUSY);
    EXPECT_EQ(memory->MapMemory(&other, 0, 64_KB, MemoryProt::CpuRead, MemoryMapFlags::NoFlags,
                                VMAType::Direct, "free", false, phys + 1_MB),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(memory->MapMemory(&other, 0, 64_KB, MemoryProt::CpuRead, MemoryMapFlags::NoFlags,
                                VMAType::Direct, "outside", false, DEFAULT_DIRECT),
              PROSPERO_KERNEL_ERROR_ENOMEM);
}

TEST_F(MemoryTest, FreeingDirectMemoryUnmapsIt) {
    PAddr phys = 0;
    const VAddr addr = MapDirect(64_KB, &phys);
    ASSERT_EQ(memory->Free(phys, 64_KB, true), PROSPERO_OK);
    ProsperoVirtualQueryInfo info{};
    EXPECT_EQ(memory->VirtualQuery(addr, 0, &info), PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(MemoryTest, FlexibleMemory) {
    const VAddr addr = MapFlexible(1_MB);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE - 1_MB);
    Ptr(addr)[1_MB - 1] = 7;
    const auto info = Query(addr);
    EXPECT_TRUE(info.is_flexible);
    EXPECT_FALSE(info.is_direct);

    ASSERT_EQ(memory->UnmapMemory(addr, 1_MB), PROSPERO_OK);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE);
    // Freed flexible memory is cleared.
    const VAddr again = MapFlexible(1_MB);
    EXPECT_EQ(Ptr(again)[1_MB - 1], 0);

    // Not more than the budget.
    void* too_much = nullptr;
    EXPECT_EQ(memory->MapMemory(&too_much, 0, DEFAULT_FLEXIBLE, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::NoFlags, VMAType::Flexible),
              PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(MemoryTest, FixedMappings) {
    constexpr VAddr AT = 0x300000000;
    EXPECT_EQ(MapFlexible(64_KB, AT, MemoryMapFlags::Fixed), AT);
    Ptr(AT)[0] = 1;

    // NoOverwrite refuses to replace it, a plain fixed mapping replaces it.
    void* addr = nullptr;
    EXPECT_EQ(memory->MapMemory(&addr, AT, 16_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Fixed | MemoryMapFlags::NoOverwrite,
                                VMAType::Flexible),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    Ptr(AT + 32_KB)[0] = 3;
    void* replaced = nullptr;
    ASSERT_EQ(memory->MapMemory(&replaced, AT, 16_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Fixed, VMAType::Flexible, "replacement"),
              PROSPERO_OK);
    EXPECT_EQ(replaced, Ptr(AT));
    EXPECT_EQ(Ptr(AT)[0], 0) << "new memory";
    EXPECT_EQ(Ptr(AT + 32_KB)[0], 3) << "the rest of the old mapping stays";
    EXPECT_EQ(Query(AT).end, AT + 16_KB);
    EXPECT_EQ(Query(AT + 16_KB).start, AT + 16_KB);
    EXPECT_EQ(std::string(Query(AT + 16_KB).name), "flexible");

    // A fixed mapping outside the guest's memory.
    EXPECT_EQ(memory->MapMemory(&addr, 0x10000, 16_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Fixed | MemoryMapFlags::NoOverwrite,
                                VMAType::Flexible),
              PROSPERO_KERNEL_ERROR_ENOMEM);
}

TEST_F(MemoryTest, AlignmentFromFlags) {
    EXPECT_EQ(MapFlagsAlignmentLog2(MemoryMapFlags::Aligned16KB), 14u);
    EXPECT_EQ(MapFlagsAlignmentLog2(MemoryMapFlags::Aligned64KB), 16u);
    EXPECT_EQ(MapFlagsAlignmentLog2(MemoryMapFlags::Aligned2MB), 21u);
    EXPECT_EQ(MapFlagsAlignmentLog2(MemoryMapFlags::Fixed | MemoryMapFlags::NoCoalesce), 0u);

    void* addr = nullptr;
    ASSERT_EQ(memory->MapMemory(&addr, 0, 64_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Aligned2MB, VMAType::Flexible),
              PROSPERO_OK);
    EXPECT_EQ(reinterpret_cast<VAddr>(addr) % 2_MB, 0u);
    EXPECT_EQ(memory->UnmapMemory(reinterpret_cast<VAddr>(addr), 64_KB), PROSPERO_OK);

    // Above the maximum alignment.
    EXPECT_EQ(memory->MapMemory(&addr, 0, 64_KB, MemoryProt::CpuReadWrite,
                                static_cast<MemoryMapFlags>(32u << MAP_ALIGNMENT_SHIFT),
                                VMAType::Flexible),
              PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(MemoryTest, ReservedRanges) {
    void* addr = nullptr;
    ASSERT_EQ(memory->MapMemory(&addr, 0, 1_MB, MemoryProt::CpuReadWrite, MemoryMapFlags::NoFlags,
                                VMAType::Reserved, "reserved"),
              PROSPERO_OK);
    const VAddr base = reinterpret_cast<VAddr>(addr);
    auto info = Query(base);
    EXPECT_EQ(info.protection, 0) << "hidden for reserved ranges";
    EXPECT_FALSE(info.is_committed);

    // Memory can be mapped into a reservation.
    EXPECT_EQ(MapFlexible(64_KB, base + 64_KB, MemoryMapFlags::Fixed), base + 64_KB);
    Ptr(base + 64_KB)[0] = 2;
    EXPECT_TRUE(Query(base + 64_KB).is_committed);
    EXPECT_FALSE(Query(base).is_committed);
}

TEST_F(MemoryTest, PartialUnmap) {
    PAddr phys = 0;
    const VAddr addr = MapDirect(3 * 64_KB, &phys);
    for (u64 i = 0; i < 3; ++i) {
        Ptr(addr + i * 64_KB)[0] = static_cast<u8>(20 + i);
    }
    ASSERT_EQ(memory->UnmapMemory(addr + 64_KB, 64_KB), PROSPERO_OK);

    EXPECT_EQ(Query(addr).end, addr + 64_KB);
    ProsperoVirtualQueryInfo info{};
    EXPECT_EQ(memory->VirtualQuery(addr + 64_KB, 0, &info), PROSPERO_KERNEL_ERROR_EACCES);
    const auto last = Query(addr + 2 * 64_KB);
    EXPECT_EQ(last.offset, phys + 2 * 64_KB);
    EXPECT_EQ(Ptr(addr)[0], 20);
    EXPECT_EQ(Ptr(addr + 2 * 64_KB)[0], 22);

    // The middle is still allocated direct memory, and can be mapped back.
    ProsperoQueryInfo query{};
    ASSERT_EQ(memory->DirectMemoryQuery(phys + 64_KB, false, &query), PROSPERO_OK);
    void* back = nullptr;
    ASSERT_EQ(memory->MapMemory(&back, addr + 64_KB, 64_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Fixed, VMAType::Direct, "direct", false,
                                phys + 64_KB),
              PROSPERO_OK);
    EXPECT_EQ(Ptr(addr + 64_KB)[0], 21);
    // Same memory, protection and name in order: the three parts are one area again.
    EXPECT_EQ(Query(addr).end, addr + 3 * 64_KB);
}

TEST_F(MemoryTest, Protect) {
    const VAddr addr = MapDirect(2 * 64_KB);
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::CpuRead), PROSPERO_OK);

    void* start = nullptr;
    void* end = nullptr;
    u32 prot = 0;
    ASSERT_EQ(memory->QueryProtection(addr, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(prot, static_cast<u32>(MemoryProt::CpuRead));
    EXPECT_EQ(end, reinterpret_cast<void*>(addr + 64_KB));
    ASSERT_EQ(memory->QueryProtection(addr + 64_KB, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(prot, static_cast<u32>(MemoryProt::CpuReadWrite));

    // Write gets read added, as on the console.
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::CpuWrite), PROSPERO_OK);
    ASSERT_EQ(memory->QueryProtection(addr, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(prot, static_cast<u32>(MemoryProt::CpuReadWrite));
    Ptr(addr)[0] = 1;

    // Free memory is skipped, and so are addresses below the guest's memory.
    EXPECT_EQ(memory->Protect(0x10000, 64_KB, MemoryProt::CpuRead), PROSPERO_OK);
    EXPECT_EQ(memory->Protect(addr, 0, MemoryProt::CpuRead), PROSPERO_OK);
    EXPECT_EQ(memory->QueryProtection(0x10000, &start, &end, &prot), PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(MemoryTest, ReadOnlyMemoryCrashesOnWrite) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    const VAddr addr = MapDirect(64_KB);
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::CpuRead), PROSPERO_OK);
    EXPECT_DEATH({ *reinterpret_cast<volatile u8*>(addr) = 1; }, "");
}

// The PS5's AMPR and ACP access is done by the host CPU,their prot bits give the
// host read and write, as GPU access does.
TEST_F(MemoryTest, AmprAndAcpAccess) {
    // A game's direct mapping: CPU and GPU read/write and AMPR read/write.
    constexpr auto GAME_PROT =
        MemoryProt::CpuReadWrite | MemoryProt::GpuReadWrite | MemoryProt::AmprReadWrite;
    const VAddr addr = MapDirect(3 * 64_KB, nullptr, GAME_PROT);
    void* start = nullptr;
    void* end = nullptr;
    u32 prot = 0;
    ASSERT_EQ(memory->QueryProtection(addr, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(prot, 0xF3u) << "kept as the game gave it";
    Ptr(addr)[0] = 1;

    // With only AMPR or ACP access, the host can still read and write.
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::AmprReadWrite), PROSPERO_OK);
    ASSERT_EQ(memory->Protect(addr + 64_KB, 64_KB, MemoryProt::AcpReadWrite), PROSPERO_OK);
    ASSERT_EQ(memory->QueryProtection(addr, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(prot, static_cast<u32>(MemoryProt::AmprReadWrite));
    ASSERT_EQ(memory->QueryProtection(addr + 64_KB, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(prot, static_cast<u32>(MemoryProt::AcpReadWrite));
    Ptr(addr)[1] = 2;
    Ptr(addr + 64_KB)[0] = 3;
    EXPECT_EQ(Ptr(addr)[0], 1);
    EXPECT_EQ(Ptr(addr)[1], 2);
    EXPECT_EQ(Ptr(addr + 64_KB)[0], 3);

    // Read alone reads.
    Ptr(addr + 2 * 64_KB)[0] = 4;
    ASSERT_EQ(memory->Protect(addr + 2 * 64_KB, 64_KB, MemoryProt::AcpRead), PROSPERO_OK);
    EXPECT_EQ(*reinterpret_cast<volatile u8*>(addr + 2 * 64_KB), 4);
}

TEST_F(MemoryTest, AmprReadOnlyCrashesOnWrite) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    const VAddr addr = MapDirect(64_KB);
    Ptr(addr)[0] = 5;
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::AmprRead), PROSPERO_OK);
    EXPECT_EQ(*reinterpret_cast<volatile u8*>(addr), 5) << "readable";
    EXPECT_DEATH({ *reinterpret_cast<volatile u8*>(addr) = 1; }, "");
}

TEST_F(MemoryTest, TryWriteBacking) {
    // Writes reach memory through the backing even where the guest can't write.
    PAddr phys = 0;
    const VAddr addr = MapDirect(64_KB, &phys, MemoryProt::CpuRead);
    const char data[] = "backing";
    ASSERT_TRUE(memory->TryWriteBacking(Ptr(addr + 100), data, sizeof(data)));
    EXPECT_EQ(std::memcmp(Ptr(addr + 100), data, sizeof(data)), 0);

    void* reserved = nullptr;
    ASSERT_EQ(memory->MapMemory(&reserved, 0, 64_KB, MemoryProt::NoAccess, MemoryMapFlags::NoFlags,
                                VMAType::Reserved),
              PROSPERO_OK);
    EXPECT_FALSE(memory->TryWriteBacking(reserved, data, sizeof(data)));
}

TEST_F(MemoryTest, NamesTypesAndStacks) {
    PAddr phys = 0;
    const VAddr addr = MapDirect(2 * 64_KB, &phys);
    memory->NameVirtualRange(addr, 64_KB, "first half");
    EXPECT_EQ(std::string(Query(addr).name), "first half");
    EXPECT_EQ(std::string(Query(addr + 64_KB).name), "direct");

    ASSERT_EQ(memory->SetDirectMemoryType(addr, 2 * 64_KB, 5), PROSPERO_OK);
    EXPECT_EQ(Query(addr).memory_type, 5);
    ProsperoQueryInfo query{};
    ASSERT_EQ(memory->DirectMemoryQuery(phys, false, &query), PROSPERO_OK);
    EXPECT_EQ(query.memoryType, 5);

    void* stack = nullptr;
    ASSERT_EQ(memory->MapMemory(&stack, 0, 64_KB, MemoryProt::CpuReadWrite, MemoryMapFlags::NoFlags,
                                VMAType::Stack, "stack"),
              PROSPERO_OK);
    void* start = nullptr;
    void* end = nullptr;
    ASSERT_EQ(memory->IsStack(reinterpret_cast<VAddr>(stack) + 100, &start, &end), PROSPERO_OK);
    EXPECT_EQ(start, stack);
    EXPECT_EQ(end, static_cast<u8*>(stack) + 64_KB);
    EXPECT_TRUE(Query(reinterpret_cast<VAddr>(stack)).is_stack);
    ASSERT_EQ(memory->IsStack(addr, &start, &end), PROSPERO_OK);
    EXPECT_EQ(start, nullptr);
}

TEST_F(MemoryTest, MemoryPools) {
    const PAddr pool = memory->PoolExpand(0, DEFAULT_DIRECT, 1_MB, 64_KB);
    ASSERT_NE(pool, NO_MEMORY);
    void* addr = nullptr;
    ASSERT_EQ(memory->MapMemory(&addr, 0, 1_MB, MemoryProt::NoAccess, MemoryMapFlags::NoFlags,
                                VMAType::PoolReserved),
              PROSPERO_OK);
    const VAddr base = reinterpret_cast<VAddr>(addr);
    EXPECT_TRUE(Query(base).is_pooled);
    EXPECT_FALSE(Query(base).is_committed);

    ASSERT_EQ(memory->PoolCommit(base, 128_KB, MemoryProt::CpuReadWrite, 3), PROSPERO_OK);
    EXPECT_TRUE(Query(base).is_committed);
    Ptr(base)[0] = 9;
    ProsperoKernelMemoryPoolBlockStats stats{};
    ASSERT_EQ(memory->GetMemoryPoolStats(&stats), PROSPERO_OK);
    EXPECT_EQ(stats.allocated_flushed_blocks, 2);

    // Not outside the reservation, nor more than the pool has.
    EXPECT_EQ(memory->PoolCommit(base + 1_MB - 64_KB, 128_KB, MemoryProt::CpuReadWrite, 3),
              PROSPERO_KERNEL_ERROR_EINVAL);
    const VAddr flexible = MapFlexible(64_KB);
    EXPECT_EQ(memory->PoolCommit(flexible, 64_KB, MemoryProt::CpuReadWrite, 3),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(memory->PoolCommit(base + 128_KB, 1_MB - 128_KB, MemoryProt::CpuReadWrite, 3),
              PROSPERO_KERNEL_ERROR_ENOMEM);

    ASSERT_EQ(memory->PoolDecommit(base, 128_KB), PROSPERO_OK);
    EXPECT_FALSE(Query(base).is_committed);
    ASSERT_EQ(memory->GetMemoryPoolStats(&stats), PROSPERO_OK);
    EXPECT_EQ(stats.allocated_flushed_blocks, 0);

    // Pool memory isn't freed through the direct memory calls.
    EXPECT_EQ(memory->Free(pool, 1_MB, true), PROSPERO_KERNEL_ERROR_ENOENT);
}

TEST_F(MemoryTest, ValidMappings) {
    auto& space = memory->GetAddressSpace();
    EXPECT_TRUE(memory->IsValidMapping(space.SystemManagedVirtualBase()));
    EXPECT_TRUE(memory->IsValidMapping(USER_MIN, 1_GB));
    EXPECT_FALSE(memory->IsValidMapping(0x10000));
    EXPECT_FALSE(memory->IsValidMapping(EXTENDED_MAX + 1));
}

// A thread's stack is mapped with its guard page below it. The guard is then protected and the
// thread's name put on the stack, which split the mapping into areas. Before the stack is
// unmapped, the whole mapping gets back the protection and name it was mapped with: then it is
// one area again, and is unmapped in one piece. On Windows a part of an anonymous mapping can't
// be unmapped on its own.
TEST_F(MemoryTest, StackMappingIsOneAreaAgainBeforeUnmap) {
    constexpr u64 GUARD = 16_KB;
    constexpr u64 STACK = 1_MB;
    constexpr u64 SIZE = STACK + GUARD;
    void* out = nullptr;
    ASSERT_EQ(memory->MapMemory(&out, 0, SIZE, MemoryProt::CpuReadWrite, MemoryMapFlags::NoFlags,
                                VMAType::Stack),
              PROSPERO_OK);
    const VAddr addr = reinterpret_cast<VAddr>(out);

    ASSERT_EQ(memory->Protect(addr, GUARD, MemoryProt::NoAccess), PROSPERO_OK);
    memory->NameVirtualRange(addr + GUARD, STACK, "Renamed");
    EXPECT_EQ(Query(addr).end, addr + GUARD) << "the guard is an area of its own";
    EXPECT_STREQ(Query(addr + GUARD).name, "Renamed");

    ASSERT_EQ(memory->Protect(addr, SIZE, MemoryProt::CpuReadWrite), PROSPERO_OK);
    memory->NameVirtualRange(addr, SIZE, "anon");
    const auto joined = Query(addr);
    EXPECT_LE(joined.start, addr);
    EXPECT_GE(joined.end, addr + SIZE) << "guard and stack are one area again";

    EXPECT_EQ(memory->UnmapMemory(addr, SIZE), PROSPERO_OK);
    ProsperoVirtualQueryInfo info{};
    EXPECT_NE(memory->VirtualQuery(addr, 0, &info), PROSPERO_OK) << "nothing is left mapped";
}
