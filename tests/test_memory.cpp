// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <set>
#include <string>

#include "core/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"

using namespace Core;
using Libraries::Kernel::ProsperoVirtualQueryInfo;

namespace {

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
        // Unmap everything, then free all direct memory.
        auto& map = memory->GetVmMap();
        EXPECT_EQ(memory->UnmapMemory(map.MinOffset(), map.MaxOffset() - map.MinOffset()),
                  KernelError::Ok);
        EXPECT_EQ(memory->GetDmemManager().Free(0, DmemManager::DMEM_MAX_ADDRESS, false),
                  KernelError::Ok);
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    PAddr Allocate(u64 size, s32 type = 3) {
        PAddr phys = -1;
        EXPECT_EQ(memory->GetDmemManager().Allocate(0, memory->GetTotalDirectSize(), size, 0, type,
                                                    &phys),
                  KernelError::Ok);
        return phys;
    }

    // Allocates direct memory and maps it anywhere; returns the address.
    VAddr MapDirect(u64 size, PAddr* phys_out = nullptr, MemoryProt prot = MemoryProt::CpuReadWrite,
                    s32 type = 3) {
        const PAddr phys = Allocate(size, type);
        VAddr addr = 0;
        EXPECT_EQ(memory->MapDirectMemory(&addr, size, DmemMemoryType::Invalid, prot,
                                          MemoryMapFlags::NoFlags, phys, 0),
                  KernelError::Ok);
        if (phys_out != nullptr) {
            *phys_out = phys;
        }
        return addr;
    }

    VAddr MapFlexible(u64 size, VAddr at = 0, MemoryMapFlags flags = MemoryMapFlags::NoFlags,
                      MemoryProt prot = MemoryProt::CpuReadWrite) {
        VAddr addr = at;
        EXPECT_EQ(
            memory->MapMemory(&addr, size, prot, flags | MemoryMapFlags::Anon, -1, 0, "flexible"),
            KernelError::Ok);
        return addr;
    }

    ProsperoVirtualQueryInfo Query(VAddr addr, s32 flags = 0) {
        ProsperoVirtualQueryInfo info{};
        EXPECT_EQ(memory->VirtualQuery(addr, flags, &info), KernelError::Ok) << std::hex << addr;
        return info;
    }

    u32 Prot(VAddr addr) {
        u32 prot = 0;
        EXPECT_EQ(memory->QueryProtection(addr, nullptr, nullptr, &prot), KernelError::Ok);
        return prot;
    }

    MemoryManager* memory = nullptr;
};

} // namespace

TEST_F(MemoryTest, Regions) {
    EXPECT_EQ(memory->GetTotalDirectSize(), DEFAULT_DIRECT);
    EXPECT_EQ(memory->GetTotalFlexibleSize(), DEFAULT_FLEXIBLE);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE);
    EXPECT_EQ(memory->GetDmemManager().GetTotalSize(), DEFAULT_DIRECT);
    // Flexible memory follows direct memory in the backing.
    EXPECT_EQ(memory->GetFlexiblePool().GetBaseOffset(), DEFAULT_DIRECT);
    EXPECT_EQ(memory->GetFlexiblePool().GetTotalSize(), DEFAULT_FLEXIBLE);
    auto& budget = memory->GetBudget();
    EXPECT_EQ(budget.GetMlockLimit(BudgetPtype::BigApp), DEFAULT_FLEXIBLE);
    EXPECT_EQ(budget.malloc_limit[static_cast<u8>(BudgetPtype::BigApp)], DEFAULT_FLEXIBLE);
    EXPECT_EQ(budget.dmem_limit[static_cast<u8>(BudgetPtype::BigApp)], DEFAULT_DIRECT);
    EXPECT_EQ(budget.GetMlockLimit(BudgetPtype::System), PROSPERO_SYSTEM_MLOCK_LIMIT);
    EXPECT_EQ(budget.malloc_limit[static_cast<u8>(BudgetPtype::System)],
              PROSPERO_SYSTEM_MALLOC_LIMIT);

    // param.json's sizes: 1 GiB flexible memory, a 128 MiB CPU page table.
    Param::MemoryParams params{};
    params.flexible_size = 1_GB;
    params.cpu_table_memory = 128_MB;
    ASSERT_TRUE(memory->SetupMemoryRegions(params));
    EXPECT_EQ(memory->GetTotalFlexibleSize(), 1_GB);
    EXPECT_EQ(memory->GetTotalDirectSize(), 12736_MB - 64_MB - 1_GB);
    EXPECT_EQ(memory->GetDmemManager().GetTotalSize(), 12736_MB - 64_MB - 1_GB);
    EXPECT_EQ(memory->GetFlexiblePool().GetBaseOffset(), 12736_MB - 64_MB - 1_GB);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), 1_GB);

    // Too much changes nothing.
    Param::MemoryParams too_much{};
    too_much.flexible_size = 13_GB;
    EXPECT_FALSE(memory->SetupMemoryRegions(too_much));
    EXPECT_EQ(memory->GetTotalFlexibleSize(), 1_GB);
}

TEST_F(MemoryTest, RegionsCantChangeWhileInUse) {
    PAddr phys = Allocate(64_KB);
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    ASSERT_EQ(memory->GetDmemManager().Free(phys, 64_KB, true), KernelError::Ok);

    const VAddr addr = MapFlexible(64_KB);
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    ASSERT_EQ(memory->UnmapMemory(addr, 64_KB), KernelError::Ok);

    VAddr reserved = 0;
    ASSERT_EQ(memory->MapMemory(&reserved, 64_KB, MemoryProt::NoAccess, MemoryMapFlags::Void, -1, 0,
                                "reserved"),
              KernelError::Ok);
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    ASSERT_EQ(memory->UnmapMemory(reserved, 64_KB), KernelError::Ok);

    // Flexible memory taken without a mapping.
    std::vector<PhysRange> ranges;
    ASSERT_TRUE(memory->GetFlexiblePool().Allocate(64_KB, ranges));
    EXPECT_FALSE(memory->SetupMemoryRegions({}));
    memory->GetFlexiblePool().Free(ranges);

    EXPECT_TRUE(memory->SetupMemoryRegions({}));
}

TEST_F(MemoryTest, FlexiblePoolOfAnySize) {
    // param.json's flexible memory needn't be a multiple of 1 MiB.
    Param::MemoryParams params{};
    params.flexible_size = 1_MB + 48_KB;
    ASSERT_TRUE(memory->SetupMemoryRegions(params));
    auto& pool = memory->GetFlexiblePool();
    EXPECT_EQ(pool.GetAvailableSize(), 1_MB + 48_KB);
    std::vector<PhysRange> ranges;
    ASSERT_TRUE(pool.Allocate(1_MB + 48_KB, ranges));
    EXPECT_EQ(pool.GetAvailableSize(), 0u);
    std::vector<PhysRange> more;
    EXPECT_FALSE(pool.Allocate(16_KB, more));
    pool.Free(ranges);

    // Rebuilt, with all of it free again.
    params.flexible_size = 2_MB;
    ASSERT_TRUE(memory->SetupMemoryRegions(params));
    EXPECT_EQ(pool.GetAvailableSize(), 2_MB);
    ASSERT_TRUE(pool.Allocate(2_MB, ranges = {}));
    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].phys_offset, memory->GetTotalDirectSize());
    pool.Free(ranges);
}

TEST_F(MemoryTest, FlexibleMemory) {
    const VAddr addr = MapFlexible(64_KB);
    EXPECT_GE(addr, DEFAULT_MAPPING_BASE);
    EXPECT_EQ(memory->GetFlexiblePool().GetUsedSize(), 64_KB);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE - 64_KB);
    // Zeroed, and backed by flexible memory after direct memory.
    EXPECT_EQ(Ptr(addr)[100], 0);
    Ptr(addr)[100] = 0x5A;
    auto* backing = memory->GetAddressSpace().BackingBase();
    EXPECT_EQ(backing[DEFAULT_DIRECT + 100], 0x5A);

    const auto info = Query(addr);
    EXPECT_EQ(info.start, addr);
    EXPECT_EQ(info.end, addr + 64_KB);
    EXPECT_TRUE(info.is_flexible);
    EXPECT_TRUE(info.is_committed);
    EXPECT_FALSE(info.is_direct);
    EXPECT_EQ(info.protection, 3);
    EXPECT_EQ(info.memory_type, 0) << "write-back Onion";
    EXPECT_EQ(std::string(info.name), "flexible");

    ASSERT_EQ(memory->UnmapMemory(addr, 64_KB), KernelError::Ok);
    EXPECT_EQ(memory->GetFlexiblePool().GetUsedSize(), 0u);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE);

    // No more than there is.
    VAddr big = 0;
    EXPECT_EQ(memory->MapMemory(&big, DEFAULT_FLEXIBLE + 16_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Anon, -1, 0, ""),
              KernelError::NoMem);
}

TEST_F(MemoryTest, MappingArguments) {
    VAddr addr = 0;
    EXPECT_EQ(
        memory->MapMemory(&addr, 0, MemoryProt::CpuReadWrite, MemoryMapFlags::Anon, -1, 0, ""),
        KernelError::Inval);
    // Only dev kits have the address sanitizer.
    EXPECT_EQ(memory->MapMemory(&addr, 64_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Anon | MemoryMapFlags::Sanitizer, -1, 0, ""),
              KernelError::Inval);
    // No files yet.
    EXPECT_EQ(
        memory->MapMemory(&addr, 64_KB, MemoryProt::CpuReadWrite, MemoryMapFlags::Shared, 3, 0, ""),
        KernelError::BadF);
    // The newest PS4 kernel's limit for fixed mappings, whatever the SDK.
    addr = 0xfc00000000ULL - 16_KB;
    EXPECT_EQ(memory->MapMemory(&addr, 32_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Fixed | MemoryMapFlags::Anon, -1, 0, ""),
              KernelError::Inval);
    // And for mappings placed after a hint, and stacks.
    addr = 0xfc00000000ULL - 16_KB;
    EXPECT_EQ(
        memory->MapMemory(&addr, 32_KB, MemoryProt::CpuReadWrite, MemoryMapFlags::Anon, -1, 0, ""),
        KernelError::NoMem);
    addr = 0xfc00000000ULL + 32_KB;
    EXPECT_EQ(
        memory->MapMemory(&addr, 32_KB, MemoryProt::CpuReadWrite, MemoryMapFlags::Stack, -1, 0, ""),
        KernelError::NoMem);
    PAddr phys = 0;
    ASSERT_EQ(memory->GetDmemManager().Allocate(0, DEFAULT_DIRECT, 32_KB, 0, 3, &phys),
              KernelError::Ok);
    addr = 0xfc00000000ULL - 16_KB;
    EXPECT_EQ(memory->MapDirectMemory(&addr, 32_KB, DmemMemoryType::Invalid,
                                      MemoryProt::CpuReadWrite, MemoryMapFlags::Fixed, phys, 0),
              KernelError::Inval);
    // A System mapping isn't held to that limit, but there is nothing past it here, and it can't
    // have extended memory's addresses.
    constexpr auto system = MemoryMapFlags::Anon | MemoryMapFlags::System;
    addr = 0xfc00000000ULL;
    EXPECT_EQ(memory->MapMemory(&addr, 16_KB, MemoryProt::CpuReadWrite,
                                system | MemoryMapFlags::Fixed, -1, 0, ""),
              KernelError::NoMem)
        << "not EINVAL";
    EXPECT_EQ(memory->MapMemory(&addr, 16_KB, MemoryProt::CpuReadWrite, system, -1, 0, ""),
              KernelError::NoMem);
    addr = EXTENDED_MIN;
    EXPECT_EQ(memory->MapMemory(&addr, 16_KB, MemoryProt::CpuReadWrite,
                                system | MemoryMapFlags::Fixed, -1, 0, ""),
              KernelError::Inval);
    EXPECT_EQ(memory->GetFlexiblePool().GetUsedSize(), 0u) << "its flexible memory came back";

    // A stack below the limit.
    VAddr stack = DEFAULT_MAPPING_BASE + 64_MB;
    ASSERT_EQ(memory->MapMemory(&stack, 64_KB, MemoryProt::CpuReadWrite, MemoryMapFlags::Stack, -1,
                                0, "stack"),
              KernelError::Ok);
    EXPECT_TRUE(Query(stack).is_stack);
}

// A device's mapping goes right at its hint, not at the next 2 MiB, unless its flags align it.
TEST_F(MemoryTest, DeviceMappingsAreNotAligned) {
    auto device = std::make_shared<VmObject>();
    device->type = VmObjectType::Device;
    device->size = 16_KB;
    const PAddr phys = Allocate(16_KB);
    const VAddr hint = DEFAULT_MAPPING_BASE + 48_KB;
    const auto map = [&](MemoryMapFlags flags) {
        VAddr addr = hint;
        EXPECT_EQ(memory->GetVmMap().MapMemory(&addr, 16_KB, MemoryProt::CpuReadWrite,
                                               MemoryProt::All, flags | MemoryMapFlags::Shared,
                                               device, phys, "device"),
                  KernelError::Ok);
        return addr;
    };
    EXPECT_EQ(map(MemoryMapFlags::NoFlags), hint);
    EXPECT_EQ(map(MemoryMapFlags::NoFlags), hint + 16_KB) << "the next free page";
    EXPECT_EQ(map(MapAlignment(21)), DEFAULT_MAPPING_BASE + 2_MB);
    EXPECT_EQ(map(MapAlignment(21)), DEFAULT_MAPPING_BASE + 4_MB) << "that one is taken";
}

// Off, every address is the default one. On, each is a page in its area, the same ones for the
// same seed.
TEST_F(MemoryTest, AslrPicksAddresses) {
    Aslr aslr;
    EXPECT_FALSE(aslr.IsEnabled());
    for (const u32 seed : {0u, 5u}) {
        EXPECT_EQ(aslr.HeapStart(), 0x200000000u);
        EXPECT_EQ(aslr.SystemHeapStart(), 0x880000000u);
        EXPECT_EQ(aslr.StackTop(), 0x7eeffc000u);
        EXPECT_EQ(aslr.PickAddress(DL_AREA, 1_MB), 0x80000000u);
        aslr.SetUp(false, seed);
    }

    std::set<VAddr> heaps, system_heaps, stacks, images;
    for (u32 seed = 1; seed <= 200; seed++) {
        aslr.SetUp(true, seed);
        ASSERT_TRUE(aslr.IsEnabled());
        const VAddr heap = aslr.HeapStart();
        const VAddr system_heap = aslr.SystemHeapStart();
        const VAddr stack = aslr.StackTop();
        const VAddr image = aslr.PickAddress(PROC_IMAGE_AREA, 1_GB);
        EXPECT_GE(heap, 0x200000000u);
        EXPECT_LT(heap, 0x200000000u + 16_MB);
        EXPECT_GE(system_heap, 0x880000000u);
        EXPECT_LT(system_heap, 0x880000000u + 16_MB);
        EXPECT_GE(stack, 0x7eeffc000u);
        EXPECT_LT(stack, STACK_AREA.end) << "still in the stacks' area";
        EXPECT_GE(image, PROC_IMAGE_AREA.start);
        EXPECT_LE(image + 1_GB, PROC_IMAGE_AREA.end);
        EXPECT_EQ((heap | system_heap | stack | image) % 16_KB, 0u);
        heaps.insert(heap);
        system_heaps.insert(system_heap);
        stacks.insert(stack);
        images.insert(image);

        Aslr again;
        again.SetUp(true, seed);
        EXPECT_EQ(again.HeapStart(), heap);
        EXPECT_EQ(again.SystemHeapStart(), system_heap);
        EXPECT_EQ(again.StackTop(), stack);
        EXPECT_EQ(again.PickAddress(PROC_IMAGE_AREA, 1_GB), image);
    }
    for (const auto* seen : {&heaps, &system_heaps, &stacks, &images}) {
        EXPECT_GT(seen->size(), 100u) << "spread out";
    }
    // Nothing to pick from: too big, or just fitting.
    EXPECT_EQ(aslr.PickAddress(SYSTEM_DL_AREA, 2_GB), SYSTEM_DL_AREA.start);
    EXPECT_EQ(aslr.PickAddress(SYSTEM_DL_AREA, 1_GB - 16_KB), SYSTEM_DL_AREA.start);
}

// Mappings with no address, or with their heap area's start, go to the process's heaps. Another
// address is the one asked for.
TEST_F(MemoryTest, AslrMovesTheHeaps) {
    auto& aslr = memory->GetVmMap().GetAslr();
    aslr.SetUp(true, 7);
    ASSERT_NE(aslr.HeapStart(), HEAP_AREA.start);
    ASSERT_NE(aslr.SystemHeapStart(), SYSTEM_HEAP_AREA.start);
    EXPECT_EQ(MapFlexible(16_KB), aslr.HeapStart());
    EXPECT_EQ(MapFlexible(16_KB, HEAP_AREA.start), aslr.HeapStart() + 16_KB);
    EXPECT_EQ(MapDirect(16_KB), aslr.HeapStart() + 32_KB);
    EXPECT_EQ(MapFlexible(16_KB, SYSTEM_HEAP_AREA.start), aslr.SystemHeapStart());
    EXPECT_EQ(MapFlexible(16_KB, HEAP_AREA.start + 32_MB), HEAP_AREA.start + 32_MB);
    EXPECT_EQ(MapFlexible(16_KB, HEAP_AREA.start, MemoryMapFlags::Fixed), HEAP_AREA.start)
        << "a fixed address stays";
    aslr.SetUp(false, 0);
    EXPECT_EQ(MapFlexible(16_KB), HEAP_AREA.start + 16_KB);
}

TEST_F(MemoryTest, FixedAndReservedMappings) {
    // Not fixed: the address is a hint.
    VAddr reserved = DEFAULT_MAPPING_BASE + 1_MB;
    ASSERT_EQ(memory->MapMemory(&reserved, 256_KB, MemoryProt::NoAccess, MemoryMapFlags::Void, -1,
                                0, "reserved"),
              KernelError::Ok);
    EXPECT_EQ(Query(reserved).protection, 0);
    EXPECT_FALSE(Query(reserved).is_flexible);

    // A fixed mapping replaces part of it, unless asked not to.
    const VAddr inside = MapFlexible(64_KB, reserved + 64_KB, MemoryMapFlags::Fixed);
    EXPECT_EQ(inside, reserved + 64_KB);
    EXPECT_TRUE(Query(inside).is_flexible);
    VAddr again = inside;
    EXPECT_EQ(memory->MapMemory(&again, 64_KB, MemoryProt::CpuReadWrite,
                                MemoryMapFlags::Fixed | MemoryMapFlags::NoOverwrite |
                                    MemoryMapFlags::Anon,
                                -1, 0, ""),
              KernelError::NoMem);

    // The next mapping after an address.
    EXPECT_EQ(reserved, DEFAULT_MAPPING_BASE + 1_MB);
    EXPECT_EQ(Query(reserved - 16_KB, 1).start, reserved);
    ProsperoVirtualQueryInfo info{};
    EXPECT_EQ(memory->VirtualQuery(reserved - 16_KB, 0, &info), KernelError::Acces);
    EXPECT_EQ(memory->VirtualQuery(reserved + 256_KB, 1, &info), KernelError::Acces);
}

TEST_F(MemoryTest, DirectMemory) {
    auto& dmem = memory->GetDmemManager();
    PAddr phys = 0;
    const VAddr addr = MapDirect(64_KB, &phys, MemoryProt::CpuReadWrite, 5);
    Ptr(addr)[10] = 0x5A;
    EXPECT_EQ(memory->GetAddressSpace().BackingBase()[phys + 10], 0x5A);

    const auto info = Query(addr);
    EXPECT_TRUE(info.is_direct);
    EXPECT_TRUE(info.is_committed);
    EXPECT_FALSE(info.is_flexible);
    EXPECT_EQ(info.memory_type, 5);
    EXPECT_EQ(info.offset, phys);
    EXPECT_EQ(info.gpu_mask_id, 0);

    // The PS5 has no aliasing switch: direct memory may be mapped again.
    VAddr alias = 0;
    ASSERT_EQ(memory->MapDirectMemory(&alias, 64_KB, DmemMemoryType::Invalid,
                                      MemoryProt::CpuReadWrite | MemoryProt::GpuReadWrite,
                                      MemoryMapFlags::NoFlags, phys, 0),
              KernelError::Ok);
    EXPECT_EQ(Ptr(alias)[10], 0x5A);

    // Not memory that isn't allocated.
    VAddr unallocated = 0;
    EXPECT_EQ(memory->MapDirectMemory(&unallocated, 64_KB, DmemMemoryType::Invalid,
                                      MemoryProt::CpuReadWrite, MemoryMapFlags::NoFlags,
                                      phys + 64_KB, 0),
              KernelError::Acces);

    // Freeing direct memory unmaps it.
    ASSERT_EQ(dmem.Free(phys, 64_KB, true), KernelError::Ok);
    ProsperoVirtualQueryInfo gone{};
    EXPECT_EQ(memory->VirtualQuery(addr, 0, &gone), KernelError::Acces);
    EXPECT_EQ(dmem.Free(phys, 64_KB, true), KernelError::NoEnt);
}

TEST_F(MemoryTest, DirectMemoryTypes) {
    auto& dmem = memory->GetDmemManager();
    // The PS5's memory types end at 21.
    PAddr phys = 0;
    EXPECT_EQ(dmem.Allocate(0, DEFAULT_DIRECT, 64_KB, 0, 20, &phys), KernelError::Ok);
    EXPECT_EQ(dmem.Allocate(0, DEFAULT_DIRECT, 64_KB, 0, 21, &phys), KernelError::Inval);
    EXPECT_EQ(dmem.Allocate(0, DEFAULT_DIRECT, 64_KB, 0, u32(-1), &phys), KernelError::Inval);
    PAddr start = 0;
    PAddr end = 0;
    s32 mtype = 0;
    ASSERT_EQ(dmem.Query(0, false, &start, &end, &mtype), KernelError::Ok);
    EXPECT_EQ(mtype, 20);
    EXPECT_EQ(end, 64_KB);
}

TEST_F(MemoryTest, DirectMappingsMerge) {
    // Mappings of the same direct memory, one after the other, become one entry, for every SDK.
    const PAddr phys = Allocate(128_KB);
    VAddr first = 0;
    ASSERT_EQ(memory->MapDirectMemory(&first, 64_KB, DmemMemoryType::Invalid,
                                      MemoryProt::CpuReadWrite, MemoryMapFlags::NoFlags, phys, 0),
              KernelError::Ok);
    VAddr second = first + 64_KB;
    ASSERT_EQ(memory->MapDirectMemory(&second, 64_KB, DmemMemoryType::Invalid,
                                      MemoryProt::CpuReadWrite, MemoryMapFlags::Fixed, phys + 64_KB,
                                      0),
              KernelError::Ok);
    const auto count = memory->GetVmMap().Count();
    VAddr start = 0;
    VAddr end = 0;
    ASSERT_EQ(memory->QueryProtection(first, &start, &end, nullptr), KernelError::Ok);
    EXPECT_EQ(start, first);
    EXPECT_EQ(end, first + 128_KB);

    // A name on part of it splits it, and the same name on the rest merges it again.
    memory->NameVirtualRange(first, 64_KB, "half");
    EXPECT_EQ(memory->GetVmMap().Count(), count + 1);
    memory->NameVirtualRange(first + 64_KB, 64_KB, "half");
    EXPECT_EQ(memory->GetVmMap().Count(), count);
    EXPECT_EQ(std::string(Query(first + 64_KB).name), "half");
}

TEST_F(MemoryTest, ProsperoProtections) {
    // AMPR and ACP access is done by the host CPU.
    const VAddr addr = MapFlexible(64_KB, 0, MemoryMapFlags::NoFlags, MemoryProt::AmprReadWrite);
    EXPECT_EQ(Prot(addr), u32(MemoryProt::AmprReadWrite));
    Ptr(addr)[1] = 7;
    EXPECT_EQ(Ptr(addr)[1], 7);
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::AcpReadWrite), KernelError::Ok);
    EXPECT_EQ(Prot(addr), u32(MemoryProt::AcpReadWrite));
    Ptr(addr)[2] = 8;
    EXPECT_EQ(Ptr(addr)[2], 8);
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::AcpRead), KernelError::Ok);
    EXPECT_EQ(Ptr(addr)[2], 8);

    EXPECT_EQ(ToHostPerm(MemoryProt::AmprRead), MemoryPermission::Read);
    EXPECT_EQ(ToHostPerm(MemoryProt::AmprWrite), MemoryPermission::Write);
    EXPECT_EQ(ToHostPerm(MemoryProt::AcpRead), MemoryPermission::Read);
    EXPECT_EQ(ToHostPerm(MemoryProt::AcpWrite), MemoryPermission::Write);
    EXPECT_EQ(ToHostPerm(MemoryProt::GpuRead), MemoryPermission::Read);
    EXPECT_EQ(ToHostPerm(MemoryProt::GpuWrite), MemoryPermission::Write);
    EXPECT_EQ(ToHostPerm(MemoryProt::CpuExec), MemoryPermission::Execute);
    EXPECT_EQ(ToHostPerm(MemoryProt::NoAccess), MemoryPermission::None);
}

TEST_F(MemoryTest, ReadOnlyMemoryCrashesOnWrite) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    const VAddr addr = MapDirect(64_KB);
    ASSERT_EQ(memory->Protect(addr, 64_KB, MemoryProt::CpuRead), KernelError::Ok);
    EXPECT_EQ(Prot(addr), 1u);
    EXPECT_DEATH({ *reinterpret_cast<volatile u8*>(addr) = 1; }, "");
}

TEST_F(MemoryTest, WritingAndCopyingTheBacking) {
    // Writes reach memory through the backing even where the guest can't write.
    PAddr phys = 0;
    const VAddr addr = MapDirect(64_KB, &phys, MemoryProt::CpuRead);
    const char data[] = "backing";
    ASSERT_TRUE(memory->TryWriteBacking(Ptr(addr + 100), data, sizeof(data)));
    EXPECT_EQ(std::memcmp(Ptr(addr + 100), data, sizeof(data)), 0);

    char copy[sizeof(data)]{};
    memory->CopySparseMemory(addr + 100, reinterpret_cast<u8*>(copy), sizeof(copy));
    EXPECT_EQ(std::memcmp(copy, data, sizeof(data)), 0);

    VAddr reserved = 0;
    ASSERT_EQ(
        memory->MapMemory(&reserved, 64_KB, MemoryProt::NoAccess, MemoryMapFlags::Void, -1, 0, ""),
        KernelError::Ok);
    EXPECT_FALSE(memory->TryWriteBacking(Ptr(reserved), data, sizeof(data)));
    std::memset(copy, 1, sizeof(copy));
    memory->CopySparseMemory(reserved, reinterpret_cast<u8*>(copy), sizeof(copy));
    EXPECT_EQ(copy[0], 0) << "unbacked memory reads as zero";
}

TEST_F(MemoryTest, Blockpools) {
    // A blockpool reservation, as the blockpool device would map it, then committed blocks.
    auto& dmem = memory->GetDmemManager();
    const PAddr pool = Allocate(1_MB);
    memory->GetBlockpool().Expand(pool, 1_MB);

    auto object = std::make_shared<VmObject>();
    object->type = VmObjectType::Blockpool;
    object->size = 2_MB;
    object->blockpool.blocks.resize(Blockpool::ToBlocks(2_MB));
    VAddr base = 0;
    ASSERT_EQ(memory->GetVmMap().MapMemory(
                  &base, 2_MB, MemoryProt::CpuReadWrite | MemoryProt::GpuReadWrite, MemoryProt::All,
                  MemoryMapFlags::Shared | MapAlignment(21), object, 0, ""),
              KernelError::Ok);
    EXPECT_TRUE(Query(base).is_pooled);
    EXPECT_FALSE(Query(base).is_committed);

    ASSERT_EQ(memory->PoolMap(base, 128_KB, MemoryProt::CpuReadWrite, 3), KernelError::Ok);
    EXPECT_TRUE(Query(base).is_committed);
    // The committed blocks' protection, as the newest PS4 kernel reports it.
    VAddr start = 0;
    VAddr end = 0;
    u32 prot = 0;
    ASSERT_EQ(memory->QueryProtection(base + 16_KB, &start, &end, &prot), KernelError::Ok);
    EXPECT_EQ(start, base);
    EXPECT_EQ(end, base + 128_KB);
    EXPECT_EQ(prot, 3u);
    Ptr(base)[0] = 9;
    EXPECT_EQ(memory->GetBlockpool().GetBlockStats().allocated_flushed_blocks +
                  memory->GetBlockpool().GetBlockStats().allocated_cached_blocks,
              2u);
    EXPECT_EQ(memory->PoolMap(base, 64_KB, MemoryProt::CpuReadWrite, 3), KernelError::Busy);
    EXPECT_EQ(memory->PoolMap(base + 128_KB, 2_MB - 128_KB, MemoryProt::CpuReadWrite, 3),
              KernelError::NoMem);
    EXPECT_EQ(memory->PoolMap(base + 16_KB, 64_KB, MemoryProt::CpuReadWrite, 3),
              KernelError::Inval);

    // Not other memory.
    const VAddr flexible = MapFlexible(64_KB);
    EXPECT_EQ(memory->PoolMap(flexible, 64_KB, MemoryProt::CpuReadWrite, 3), KernelError::Inval);
    EXPECT_EQ(memory->PoolUnmap(flexible, 64_KB), KernelError::Inval);

    ASSERT_EQ(memory->PoolUnmap(base, 128_KB), KernelError::Ok);
    EXPECT_FALSE(Query(base).is_committed);
    ASSERT_EQ(memory->UnmapMemory(base, 2_MB), KernelError::Ok);
    ASSERT_EQ(dmem.Free(pool, 1_MB, false), KernelError::Ok);
}

TEST_F(MemoryTest, ValidMappings) {
    auto& space = memory->GetAddressSpace();
    EXPECT_TRUE(memory->IsValidMapping(space.SystemManagedVirtualBase()));
    EXPECT_TRUE(memory->IsValidMapping(USER_MIN, 1_GB));
    EXPECT_FALSE(memory->IsValidMapping(0x10000));
    EXPECT_FALSE(memory->IsValidMapping(EXTENDED_MAX + 1));
}
