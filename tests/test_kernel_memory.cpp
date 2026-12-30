// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>

#include "core/devtools/widget/memory_map.h"
#include "core/devtools/widget/memory_viewer.h"
#include "core/kernel/kernel.h"
#include "core/libraries/host_call.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/prospero_error.h"
#include "imgui_text.h"

using namespace Libraries::Kernel;
using Core::MemoryProt;

namespace {

constexpr u64 DEFAULT_FLEXIBLE = 448_MB;
constexpr u64 DEFAULT_DIRECT = 12736_MB - DEFAULT_FLEXIBLE;
constexpr s32 FIXED = 0x10;
constexpr s32 NO_OVERWRITE = 0x80;
constexpr s32 DMEM_COMPAT = 0x400;
constexpr s32 STACK = 0x400;
constexpr s32 ANON = 0x1000;
constexpr s32 RW = 3;

u8* Ptr(void* addr) {
    return static_cast<u8*>(addr);
}

class KernelMemoryTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Core::Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        auto& map = memory->GetVmMap();
        EXPECT_EQ(memory->UnmapMemory(map.MinOffset(), map.MaxOffset() - map.MinOffset()),
                  Core::KernelError::Ok);
        EXPECT_EQ(memory->GetDmemManager().Free(0, Core::DmemManager::DMEM_MAX_ADDRESS, false),
                  Core::KernelError::Ok);
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    s64 Allocate(u64 len, s32 type = 3) {
        s64 phys = -1;
        EXPECT_EQ(sceKernelAllocateMainDirectMemory(len, 0, type, &phys), PROSPERO_OK);
        return phys;
    }

    ProsperoVirtualQueryInfo Query(void* addr) {
        ProsperoVirtualQueryInfo info{};
        EXPECT_EQ(sceKernelVirtualQuery(addr, 0, &info, sizeof(info)), PROSPERO_OK);
        return info;
    }

    Core::MemoryManager* memory = nullptr;
};

} // namespace

TEST_F(KernelMemoryTest, MapFlexibleMemory) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 64_KB, RW, 0, "mine"), PROSPERO_OK);
    ASSERT_NE(addr, nullptr);
    Ptr(addr)[0] = 1;
    auto info = Query(addr);
    EXPECT_EQ(std::string(info.name), "mine");
    EXPECT_TRUE(info.is_flexible);
    EXPECT_EQ(info.end - info.start, 64_KB);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE - 64_KB);

    // Unnamed: libkernel doesn't name it.
    void* anon = Ptr(addr) + 1_MB;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&anon, 16_KB, RW, FIXED), PROSPERO_OK);
    EXPECT_EQ(std::string(Query(anon).name), "");

    // Execute is dropped.
    void* code = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&code, 16_KB, 7, 0), PROSPERO_OK);
    EXPECT_EQ(Query(code).protection, RW);

    // The PS5's AMPR and ACP bits.
    void* ampr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&ampr, 16_KB, 0x3C0, 0), PROSPERO_OK);
    EXPECT_EQ(Query(ampr).protection, 0x3C0);
    Ptr(ampr)[0] = 2;

    // Fixed over it, unless asked not to.
    void* again = anon;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&again, 16_KB, RW, FIXED | NO_OVERWRITE),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(again, anon) << "unchanged on failure";
}

TEST_F(KernelMemoryTest, FlexibleMemoryArguments) {
    void* addr = nullptr;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 0, RW, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 8_KB, RW, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 24_KB, RW, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    // libkernel's flag and prot checks.
    for (const s32 flags : {0x1, 0x8000, 0x80000, 0x1000, 0x2000, 0x100}) {
        EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 16_KB, RW, flags), PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << flags;
    }
    for (const s32 prot : {0x8, 0x400}) {
        EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 16_KB, prot, 0), PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << prot;
    }
    EXPECT_EQ(addr, nullptr);

    // Fixed: not at 0, and the kernel's own checks.
    void* fixed = nullptr;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = reinterpret_cast<void*>(Core::DEFAULT_MAPPING_BASE + 4_KB);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = reinterpret_cast<void*>(Core::EXTENDED_MAX + 1);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_KERNEL_ERROR_EINVAL);

    // No more than there is.
    void* big = nullptr;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&big, DEFAULT_FLEXIBLE + 16_KB, RW, 0),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(big, nullptr);
}

// libSceLibcInternal's heap, with the flag that only this call takes.
TEST_F(KernelMemoryTest, SystemFlexibleMemory) {
    void* addr = nullptr;
    EXPECT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 16_KB, RW, 0x8000, "heap"),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(addr, nullptr);
    ASSERT_EQ(sceKernelMapNamedSystemFlexibleMemory(&addr, 16_KB, RW, 0x8000, "heap"), PROSPERO_OK);
    ASSERT_NE(addr, nullptr);
    Ptr(addr)[0] = 1;
    EXPECT_EQ(std::string(Query(addr).name), "heap");
    EXPECT_TRUE(Query(addr).is_flexible);
}

TEST_F(KernelMemoryTest, NamedMappings) {
    // The memory is mapped first, then named: a refused name leaves it mapped.
    void* addr = nullptr;
    EXPECT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 16_KB, RW, 0, nullptr),
              PROSPERO_KERNEL_ERROR_EFAULT);
    ASSERT_NE(addr, nullptr);
    EXPECT_TRUE(Query(addr).is_flexible);
    const std::string long_name(32, 'n');
    void* other = nullptr;
    EXPECT_EQ(sceKernelMapNamedFlexibleMemory(&other, 16_KB, RW, 0, long_name.c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    ASSERT_NE(other, nullptr);
    EXPECT_EQ(std::string(Query(other).name), "");
    const std::string longest(31, 'n');
    void* named = nullptr;
    ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&named, 16_KB, RW, 0, longest.c_str()), PROSPERO_OK);
    EXPECT_EQ(std::string(Query(named).name), longest);
    // Nothing named when the mapping fails.
    void* none = nullptr;
    EXPECT_EQ(sceKernelMapNamedFlexibleMemory(&none, 8_KB, RW, 0, nullptr),
              PROSPERO_KERNEL_ERROR_EINVAL);

    const s64 phys = Allocate(32_KB);
    void* direct = nullptr;
    EXPECT_EQ(sceKernelMapNamedDirectMemory(&direct, 16_KB, RW, 0, phys, 0, long_name.c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    ASSERT_NE(direct, nullptr);
    EXPECT_TRUE(Query(direct).is_direct);
    void* direct_named = nullptr;
    ASSERT_EQ(sceKernelMapNamedDirectMemory(&direct_named, 16_KB, RW, 0, phys + 16_KB, 0, "dm"),
              PROSPERO_OK);
    EXPECT_EQ(std::string(Query(direct_named).name), "dm");
    void* direct_none = nullptr;
    EXPECT_EQ(sceKernelMapNamedDirectMemory(&direct_none, 0, RW, 0, phys, 0, nullptr),
              PROSPERO_KERNEL_ERROR_EINVAL);

    // Naming and clearing names.
    ASSERT_EQ(sceKernelSetVirtualRangeName(addr, 16_KB, "set"), PROSPERO_OK);
    EXPECT_EQ(std::string(Query(addr).name), "set");
    EXPECT_EQ(sceKernelSetVirtualRangeName(addr, 16_KB, nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(sceKernelSetVirtualRangeName(addr, 16_KB, long_name.c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(std::string(Query(addr).name), "set");
    ASSERT_EQ(sceKernelClearVirtualRangeName(addr, 16_KB), PROSPERO_OK);
    EXPECT_EQ(std::string(Query(addr).name), "");
}

TEST_F(KernelMemoryTest, DevtoolsMemoryMap) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 64_KB, RW, 0, "mine"), PROSPERO_OK);
    Core::Devtools::Widget::MemoryMapViewer map;
    map.open = true;
    const std::string text = TestImGui::DrawnText([&] { map.Draw(); });
    const std::string row =
        fmt::format("| {:X} | 10000 | Anonymous | rw- -- | mine |", reinterpret_cast<u64>(addr));
    EXPECT_NE(text.find(row), std::string::npos) << text;
}

TEST_F(KernelMemoryTest, ReadMapped) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 64_KB, RW, 0, "mine"), PROSPERO_OK);
    const u32 value = 0xDEADBEEF;
    std::memcpy(addr, &value, sizeof(value));

    u8 buffer[8]{};
    EXPECT_EQ(memory->ReadMapped(reinterpret_cast<u64>(addr), buffer, sizeof(buffer)), 8u);
    u32 read = 0;
    std::memcpy(&read, buffer, sizeof(read));
    EXPECT_EQ(read, value);

    // It stops at the end of the mapping, and reads nothing past it.
    const u64 last = reinterpret_cast<u64>(addr) + 64_KB - 4;
    EXPECT_EQ(memory->ReadMapped(last, buffer, sizeof(buffer)), 4u);
    EXPECT_EQ(memory->ReadMapped(last + 4, buffer, sizeof(buffer)), 0u);

    // No access, no read.
    ASSERT_EQ(sceKernelMprotect(addr, 64_KB, 0), PROSPERO_OK);
    EXPECT_EQ(memory->ReadMapped(reinterpret_cast<u64>(addr), buffer, sizeof(buffer)), 0u);
}

TEST_F(KernelMemoryTest, DevtoolsMemoryViewer) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 64_KB, RW, 0, "mine"), PROSPERO_OK);
    const u8 bytes[] = {0xDE, 0xAD, 0xBE, 0xEF};
    std::memcpy(addr, bytes, sizeof(bytes));

    Core::Devtools::Widget::MemoryViewer viewer;
    viewer.GoTo(reinterpret_cast<u64>(addr), 4);
    const std::string text = TestImGui::DrawnText([&] { viewer.Draw(); });
    EXPECT_NE(text.find("DE  AD  BE  EF"), std::string::npos) << text;
    EXPECT_EQ(text.find("not readable"), std::string::npos) << text;

    // Past the mapping, the pages can't be read.
    Core::Devtools::Widget::MemoryViewer past;
    past.GoTo(reinterpret_cast<u64>(addr) + 64_KB);
    const std::string unreadable = TestImGui::DrawnText([&] { past.Draw(); });
    EXPECT_NE(unreadable.find("nothing readable"), std::string::npos) << unreadable;
}

TEST_F(KernelMemoryTest, ProtectAndUnmap) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&addr, 64_KB, RW, 0), PROSPERO_OK);
    ASSERT_EQ(sceKernelMprotect(Ptr(addr) + 100, 16_KB, 1), PROSPERO_OK);
    EXPECT_EQ(Query(addr).protection, 1);
    EXPECT_EQ(Query(addr).end, reinterpret_cast<uintptr_t>(addr) + 32_KB)
        << "rounded out to whole pages";
    EXPECT_EQ(sceKernelMprotect(addr, 0, 0), PROSPERO_OK);
    EXPECT_EQ(Query(addr).protection, 1) << "nothing to do";
    ASSERT_EQ(posix_mprotect(addr, 64_KB, RW), 0);
    EXPECT_EQ(Query(addr).protection, RW);
    // The CPU doesn't write write-back Garlic memory.
    void* garlic = nullptr;
    ASSERT_EQ(sceKernelMapDirectMemory(&garlic, 16_KB, 1, 0, Allocate(16_KB, 10), 0), PROSPERO_OK);
    EXPECT_EQ(sceKernelMprotect(garlic, 16_KB, RW), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(posix_mprotect(garlic, 16_KB, RW), -1);
    EXPECT_EQ(*__Error(), 13);

    EXPECT_EQ(sceKernelMunmap(addr, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(posix_munmap(addr, 0), -1);
    EXPECT_EQ(*__Error(), 22);
    ASSERT_EQ(sceKernelMunmap(addr, 32_KB), PROSPERO_OK);
    ProsperoVirtualQueryInfo info{};
    EXPECT_EQ(sceKernelVirtualQuery(addr, 0, &info, sizeof(info)), PROSPERO_KERNEL_ERROR_EACCES);
    ASSERT_EQ(posix_munmap(Ptr(addr) + 32_KB, 32_KB), 0);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE);
}

TEST_F(KernelMemoryTest, Mtypeprotect) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0, Allocate(16_KB), 0), PROSPERO_OK);
    ASSERT_EQ(sceKernelMtypeprotect(addr, 16_KB, 12, 1), PROSPERO_OK);
    EXPECT_EQ(Query(addr).memory_type, 12) << "a PS5 memory type";
    EXPECT_EQ(Query(addr).protection, 1);
    ASSERT_EQ(sceKernelMtypeprotect(addr, 16_KB, 20, RW), PROSPERO_OK);
    EXPECT_EQ(Query(addr).memory_type, 20);
    EXPECT_EQ(sceKernelMtypeprotect(addr, 16_KB, 21, RW), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMtypeprotect(addr, 16_KB, -1, RW), PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(KernelMemoryTest, Mlock) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&addr, 32_KB, RW, 0), PROSPERO_OK);
    EXPECT_EQ(sceKernelMlock(Ptr(addr) + 100, 16_KB), PROSPERO_OK);
    EXPECT_EQ(posix_mlock(addr, 32_KB), 0);
    EXPECT_EQ(sceKernelMlock(nullptr, 0), PROSPERO_OK) << "nothing to lock";
    EXPECT_EQ(sceKernelMlock(addr, ~u64{0}), PROSPERO_KERNEL_ERROR_EINVAL) << "wraps round";
    // Not memory that isn't mapped.
    EXPECT_EQ(sceKernelMlock(Ptr(addr) + 16_KB, 32_KB), PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(posix_mlock(Ptr(addr) + 1_MB, 16_KB), -1);
    EXPECT_EQ(*__Error(), 12);

    // A reservation's pages have no access: wiring them counts nothing.
    void* reserved = nullptr;
    ASSERT_EQ(sceKernelReserveVirtualRange(&reserved, 32_KB, 0, 0), PROSPERO_OK);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), DEFAULT_FLEXIBLE - 32_KB);
}

TEST_F(KernelMemoryTest, ReserveVirtualRange) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelReserveVirtualRange(&addr, 64_KB, 0, 2_MB), PROSPERO_OK);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(addr) % 2_MB, 0u);
    auto info = Query(addr);
    EXPECT_EQ(info.protection, 0);
    EXPECT_FALSE(info.is_flexible);
    EXPECT_EQ(info.end - info.start, 64_KB);
    EXPECT_EQ(memory->GetFlexiblePool().GetUsedSize(), 0u);

    // A fixed reservation over flexible memory replaces it, unless asked not to.
    void* flexible = Ptr(addr) + 1_MB;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&flexible, 16_KB, RW, FIXED), PROSPERO_OK);
    void* over = flexible;
    EXPECT_EQ(sceKernelReserveVirtualRange(&over, 16_KB, FIXED | NO_OVERWRITE, 0),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    ASSERT_EQ(sceKernelReserveVirtualRange(&over, 16_KB, FIXED, 0), PROSPERO_OK);
    EXPECT_EQ(over, flexible);
    EXPECT_FALSE(Query(over).is_flexible);

    // libkernel's checks.
    void* bad = nullptr;
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 16_KB, 0, 48_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 16_KB, 0, 8_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 16_KB, 0, 2_GB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 8_KB, 0, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 16_KB, 0x1000, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 16_KB, FIXED, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    bad = reinterpret_cast<void*>(Core::DEFAULT_MAPPING_BASE + 4_KB);
    EXPECT_EQ(sceKernelReserveVirtualRange(&bad, 16_KB, 0, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    ASSERT_EQ(sceKernelReserveVirtualRange(&addr, 16_KB, 0, 1_GB), PROSPERO_OK) << "up to 1 GB";
    EXPECT_EQ(reinterpret_cast<uintptr_t>(addr) % 1_GB, 0u);
}

TEST_F(KernelMemoryTest, Mmap) {
    void* addr = posix_mmap(nullptr, 32_KB, RW, ANON, -1, 0);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1));
    Ptr(addr)[0] = 1;
    EXPECT_TRUE(Query(addr).is_flexible);
    EXPECT_EQ(posix_mmap(nullptr, 0, RW, ANON, -1, 0), reinterpret_cast<void*>(-1));
    EXPECT_EQ(*__Error(), 22);
    EXPECT_EQ(posix_mmap(nullptr, 16_KB, RW, 0, 3, 0), reinterpret_cast<void*>(-1))
        << "no files yet";
    EXPECT_EQ(*__Error(), 9);

    void* res = nullptr;
    ASSERT_EQ(sceKernelMmap(nullptr, 16_KB, RW, ANON, -1, 0, &res), PROSPERO_OK);
    EXPECT_TRUE(Query(res).is_flexible);
    void* unchanged = &res;
    EXPECT_EQ(sceKernelMmap(nullptr, 0, RW, ANON, -1, 0, &unchanged), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(unchanged, &res);
}

TEST_F(KernelMemoryTest, QueriesAndStacks) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&addr, 32_KB, 0x3C3, 0), PROSPERO_OK);
    void* start = nullptr;
    void* end = nullptr;
    s32 prot = 0;
    ASSERT_EQ(sceKernelQueryMemoryProtection(Ptr(addr) + 16_KB, &start, &end, &prot), PROSPERO_OK);
    EXPECT_EQ(start, addr);
    EXPECT_EQ(end, Ptr(addr) + 32_KB);
    EXPECT_EQ(prot, 0x3C3);
    EXPECT_EQ(sceKernelQueryMemoryProtection(addr, nullptr, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelQueryMemoryProtection(Ptr(addr) + 1_MB, &start, &end, &prot),
              PROSPERO_KERNEL_ERROR_EACCES);

    // Not a stack: no range.
    start = addr;
    end = addr;
    ASSERT_EQ(sceKernelIsStack(addr, &start, &end), PROSPERO_OK);
    EXPECT_EQ(start, nullptr);
    EXPECT_EQ(end, nullptr);
    void* stack = posix_mmap(Ptr(addr) + 2_MB, 64_KB, RW, STACK, -1, 0);
    ASSERT_NE(stack, reinterpret_cast<void*>(-1));
    ASSERT_EQ(sceKernelIsStack(Ptr(stack) + 100, &start, &end), PROSPERO_OK);
    EXPECT_EQ(start, stack);
    EXPECT_EQ(end, Ptr(stack) + 64_KB);
    EXPECT_EQ(sceKernelIsStack(stack, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelIsStack(Ptr(addr) + 1_MB, &start, &end), PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(KernelMemoryTest, FlexibleMemorySizes) {
    u64 size = 0;
    ASSERT_EQ(sceKernelConfiguredFlexibleMemorySize(&size), PROSPERO_OK);
    EXPECT_EQ(size, DEFAULT_FLEXIBLE);
    // libkernel keeps 1 MiB back, and rounds down to MiB.
    ASSERT_EQ(sceKernelAvailableFlexibleMemorySize(&size), PROSPERO_OK);
    EXPECT_EQ(size, DEFAULT_FLEXIBLE - 1_MB);
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&addr, 64_KB, RW, 0), PROSPERO_OK);
    ASSERT_EQ(sceKernelAvailableFlexibleMemorySize(&size), PROSPERO_OK);
    EXPECT_EQ(size, DEFAULT_FLEXIBLE - 2_MB);
    // Less than 1 MiB left: none.
    void* rest = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&rest, DEFAULT_FLEXIBLE - 64_KB - 512_KB, RW, 0),
              PROSPERO_OK);
    ASSERT_EQ(sceKernelAvailableFlexibleMemorySize(&size), PROSPERO_OK);
    EXPECT_EQ(size, 0u);

    // Released memory stays mapped.
    EXPECT_EQ(sceKernelReleaseFlexibleMemory(addr, 32_KB), PROSPERO_OK);
    EXPECT_TRUE(Query(addr).is_flexible);
    EXPECT_EQ(sceKernelReleaseFlexibleMemory(Ptr(addr) + 4_KB, 16_KB),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReleaseFlexibleMemory(addr, 8_KB), PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(KernelMemoryTest, AllocateDirectMemory) {
    EXPECT_EQ(sceKernelGetDirectMemorySize(), DEFAULT_DIRECT);
    s64 phys = -1;
    ASSERT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 64_KB, 0, 11, &phys), PROSPERO_OK);
    EXPECT_EQ(phys, 0);
    ASSERT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 64_KB, 1_MB, 3, &phys), PROSPERO_OK);
    EXPECT_EQ(phys, s64(1_MB)) << "aligned";
    ASSERT_EQ(sceKernelAllocateMainDirectMemory(16_KB, 0, 3, &phys), PROSPERO_OK);
    EXPECT_EQ(phys, s64(64_KB));

    // The kernel's answers.
    phys = 7;
    EXPECT_EQ(sceKernelAllocateDirectMemory(1_MB, 1_MB, 64_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EAGAIN)
        << "an empty search range";
    EXPECT_EQ(sceKernelAllocateDirectMemory(-1, DEFAULT_DIRECT, 64_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 0, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 8_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 16_KB, 48_KB, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 16_KB, 0, 21, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, 128_KB, 128_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(phys, 7) << "unchanged on failure";
}

TEST_F(KernelMemoryTest, AvailableDirectMemory) {
    s64 phys = 7;
    u64 size = 7;
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, DEFAULT_DIRECT, 48_KB, &phys, &size),
              PROSPERO_KERNEL_ERROR_EINVAL);

    EXPECT_EQ(sceKernelAvailableDirectMemorySize(1_MB, 1_MB, 0, &phys, &size),
              PROSPERO_KERNEL_ERROR_ENOMEM)
        << "an empty search range";
    ASSERT_EQ(sceKernelAvailableDirectMemorySize(0, DEFAULT_DIRECT, 0, &phys, &size), PROSPERO_OK);
    EXPECT_EQ(phys, 0);
    EXPECT_EQ(size, DEFAULT_DIRECT);
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, 1_MB, 0, &phys, &size), PROSPERO_OK);
    ASSERT_EQ(sceKernelAvailableDirectMemorySize(-1_MB, 1_MB, 0, &phys, &size), PROSPERO_OK)
        << "a negative start is 0";
    EXPECT_EQ(phys, 0);
    EXPECT_EQ(size, 1_MB);

    Allocate(64_KB);
    ASSERT_EQ(sceKernelAvailableDirectMemorySize(0, 128_KB, 0, &phys, &size), PROSPERO_OK);
    EXPECT_EQ(phys, s64(64_KB));
    EXPECT_EQ(size, 64_KB);

    // ENOMEM when nothing is free, and only the outputs given are written, on success.
    phys = 7;
    size = 7;
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, 64_KB, 0, &phys, &size),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(phys, 7);
    EXPECT_EQ(size, 7u);
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, 128_KB, 0, nullptr, &size), PROSPERO_OK);
    EXPECT_EQ(size, 64_KB);
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, 128_KB, 0, &phys, nullptr), PROSPERO_OK);
    EXPECT_EQ(phys, s64(64_KB));
}

TEST_F(KernelMemoryTest, ReleaseDirectMemory) {
    const s64 phys = Allocate(64_KB);
    EXPECT_EQ(sceKernelCheckedReleaseDirectMemory(4_KB, 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCheckedReleaseDirectMemory(phys, 4_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelReleaseDirectMemory(4_KB, 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelCheckedReleaseDirectMemory(phys, 0), PROSPERO_OK);
    EXPECT_EQ(sceKernelCheckedReleaseDirectMemory(phys, 128_KB), PROSPERO_KERNEL_ERROR_ENOENT)
        << "not all of it is allocated";

    ASSERT_EQ(sceKernelCheckedReleaseDirectMemory(phys, 32_KB), PROSPERO_OK);
    EXPECT_EQ(sceKernelCheckedReleaseDirectMemory(phys, 16_KB), PROSPERO_KERNEL_ERROR_ENOENT);
    // The unchecked release skips what isn't allocated.
    ASSERT_EQ(sceKernelReleaseDirectMemory(phys, 128_KB), PROSPERO_OK);
    ProsperoQueryInfo query{};
    EXPECT_EQ(sceKernelDirectMemoryQuery(phys, 0, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EACCES);
}

TEST_F(KernelMemoryTest, DirectMemoryType) {
    const s64 phys = Allocate(64_KB, 6);
    s32 type = 0;
    s64 start = 7;
    s64 end = 7;
    ASSERT_EQ(sceKernelGetDirectMemoryType(phys + 16_KB, &type, &start, &end), PROSPERO_OK);
    EXPECT_EQ(type, 6);
    EXPECT_EQ(start, phys);
    EXPECT_EQ(end, phys + s64(64_KB));
    start = 7;
    EXPECT_EQ(sceKernelGetDirectMemoryType(phys + 64_KB, &type, &start, &end),
              PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(start, 7) << "unchanged on failure";
    EXPECT_EQ(sceKernelGetDirectMemoryType(-16_KB, &type, &start, &end),
              PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(KernelMemoryTest, MapDirectMemory) {
    const s64 phys = Allocate(128_KB, 5);
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapDirectMemory(&addr, 64_KB, RW | 0x30, 0, phys, 0), PROSPERO_OK);
    ASSERT_NE(addr, nullptr);
    Ptr(addr)[0] = 0x5A;
    EXPECT_EQ(memory->GetAddressSpace().BackingBase()[phys], 0x5A);
    auto info = Query(addr);
    EXPECT_TRUE(info.is_direct);
    EXPECT_EQ(info.memory_type, 5);
    EXPECT_EQ(info.protection, RW | 0x30);
    EXPECT_EQ(std::string(info.name), "") << "libkernel doesn't name it";

    // Fixed and aligned.
    void* fixed = Ptr(addr) + 2_MB;
    ASSERT_EQ(sceKernelMapDirectMemory(&fixed, 64_KB, RW, FIXED, phys + 64_KB, 0), PROSPERO_OK);
    EXPECT_EQ(fixed, Ptr(addr) + 2_MB);
    void* aligned = nullptr;
    ASSERT_EQ(sceKernelMapDirectMemory(&aligned, 64_KB, RW, 0, phys, 4_MB), PROSPERO_OK);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(aligned) % 4_MB, 0u);
    EXPECT_EQ(Ptr(aligned)[0], 0x5A) << "mapped again, as the PS5 allows";

    // A memory type for the mapping.
    void* typed = nullptr;
    ASSERT_EQ(sceKernelMapDirectMemory2(&typed, 64_KB, 11, RW, 0, phys, 0), PROSPERO_OK);
    EXPECT_EQ(Query(typed).memory_type, 11);

    // Memory that isn't allocated.
    void* none = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory(&none, 64_KB, RW, 0, phys + 128_KB, 0),
              PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(none, nullptr);
}

TEST_F(KernelMemoryTest, DirectMemoryArguments) {
    const s64 phys = Allocate(64_KB);
    void* addr = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 0, RW, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 8_KB, RW, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0, -16_KB, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0, phys + 4_KB, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    // Alignment: 0, or a power of two of 16 KB to 1 GB.
    for (const u64 alignment : {8_KB, 48_KB, 2_GB}) {
        EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0, phys, alignment),
                  PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << alignment;
    }
    ASSERT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0, phys, 1_GB), PROSPERO_OK);
    // Memory types.
    void* typed = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory2(&typed, 16_KB, -2, RW, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory2(&typed, 16_KB, 21, RW, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    ASSERT_EQ(sceKernelMapDirectMemory2(&typed, 16_KB, 20, RW, 0, phys, 0), PROSPERO_OK);
    EXPECT_EQ(Query(typed).memory_type, 20);
    // Executable memory, bits that aren't a protection, flags past 24 bits.
    void* other = nullptr;
    for (const s32 prot : {7, 0x8 | RW, 0x400 | RW}) {
        EXPECT_EQ(sceKernelMapDirectMemory(&other, 16_KB, prot, 0, phys, 0),
                  PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << prot;
        EXPECT_EQ(sceKernelMapDirectMemory2(&other, 16_KB, -1, prot, 0, phys, 0),
                  PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << prot;
    }
    EXPECT_EQ(sceKernelMapDirectMemory(&other, 16_KB, RW, 0x1000000, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    // Fixed: the kernel's checks.
    void* fixed = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 16_KB, RW, FIXED, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = reinterpret_cast<void*>(Core::EXTENDED_MAX + 1);
    EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 16_KB, RW, FIXED, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(other, nullptr);
}

TEST_F(KernelMemoryTest, DmemCompatChecks) {
    // With DmemCompat, libkernel checks MapDirectMemory itself.
    const s64 phys = Allocate(64_KB);
    void* addr = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 7, DMEM_COMPAT, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "execute";
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 0x400, DMEM_COMPAT, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT | 0x1, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT, phys, 48_KB),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT, phys, 8_KB),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT, phys, 2_GB),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT | FIXED, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "fixed at 0";
    void* unaligned = reinterpret_cast<void*>(Core::DEFAULT_MAPPING_BASE + 4_KB);
    EXPECT_EQ(sceKernelMapDirectMemory(&unaligned, 16_KB, RW, DMEM_COMPAT, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "even an address that isn't fixed";
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT, phys + 4_KB, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(addr, nullptr);
    // DmemCompat is libkernel's alone.
    ASSERT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT, phys, 0), PROSPERO_OK);
    EXPECT_TRUE(Query(addr).is_direct);
}

TEST_F(KernelMemoryTest, DirectMemoryQuery) {
    const s64 phys = Allocate(64_KB, 4);
    ProsperoQueryInfo query{};
    ASSERT_EQ(sceKernelDirectMemoryQuery(phys + 16_KB, 0, &query, sizeof(query)), PROSPERO_OK);
    EXPECT_EQ(query.start, uintptr_t(phys));
    EXPECT_EQ(query.end, uintptr_t(phys + 64_KB));
    EXPECT_EQ(query.memoryType, 4);

    // The next allocation with flags 1, and nothing past the last one.
    EXPECT_EQ(sceKernelDirectMemoryQuery(phys + 64_KB, 0, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EACCES);
    const s64 next = Allocate(16_KB, 6);
    ASSERT_EQ(next, phys + 64_KB);
    ASSERT_EQ(sceKernelReleaseDirectMemory(phys, 64_KB), PROSPERO_OK);
    ASSERT_EQ(sceKernelDirectMemoryQuery(0, 1, &query, sizeof(query)), PROSPERO_OK);
    EXPECT_EQ(query.start, uintptr_t(next));
    EXPECT_EQ(query.memoryType, 6);
    query.start = 7;
    EXPECT_EQ(sceKernelDirectMemoryQuery(next + 16_KB, 1, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(query.start, 7u) << "unchanged on failure";
}

// ---- The PS5's areas ----

namespace {

constexpr VAddr ZONE_START = 0x7f0000000;
constexpr VAddr ZONE_END = 0xff0000000;

// macOS has its commpage and the GPU's memory at the end of the zone and after it: what can be
// mapped there ends before the zone does, and goes on at the user range.
constexpr bool HAS_ZONE_END = Core::SYSTEM_RESERVED_MAX >= ZONE_END;
constexpr VAddr LAST_IN_ZONE = (HAS_ZONE_END ? ZONE_END : Core::SYSTEM_RESERVED_MAX + 1) - 16_KB;
constexpr VAddr FIRST_AFTER_ZONE = HAS_ZONE_END ? ZONE_END : Core::USER_MIN;

void* At(VAddr addr) {
    return reinterpret_cast<void*>(addr);
}

// Calls as if from a system module.
struct FromSystemModule {
    explicit FromSystemModule(VAddr caller = 0x800001000) {
        Core::g_guest_caller_address = caller;
    }
    ~FromSystemModule() {
        Core::g_guest_caller_address = 0;
    }
};

} // namespace

// An address looked for from the heap can be up to 0x700000000, for flexible and direct memory.
TEST_F(KernelMemoryTest, TheHeapsEnd) {
    void* last = At(0x700000000 - 16_KB);
    ASSERT_EQ(sceKernelMapFlexibleMemory(&last, 16_KB, RW, 0), PROSPERO_OK);
    EXPECT_EQ(last, At(0x700000000 - 16_KB));
    void* past = last;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&past, 16_KB, RW, 0), PROSPERO_KERNEL_ERROR_ENOMEM);

    const s64 phys = Allocate(16_KB);
    void* direct = At(0x700000000 - 32_KB);
    ASSERT_EQ(sceKernelMapDirectMemory(&direct, 16_KB, RW, 0, phys, 0), PROSPERO_OK);
    EXPECT_EQ(direct, At(0x700000000 - 32_KB));
    past = direct;
    EXPECT_EQ(sceKernelMapDirectMemory(&past, 16_KB, RW, 0, phys, 0), PROSPERO_KERNEL_ERROR_ENOMEM);
}

// A game can't map direct memory in the system's zone: fixed is an error, and a hint there is
// looked for after it.
TEST_F(KernelMemoryTest, DirectMemoryKeepsOutOfTheSystemsZone) {
    const s64 phys = Allocate(32_KB);
    for (const VAddr at : std::initializer_list<VAddr>{ZONE_START - 32_KB, ZONE_START, 0x880000000,
                                                       ZONE_END - 16_KB}) {
        void* fixed = At(at);
        EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 32_KB, RW, FIXED, phys, 0),
                  PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << at;
        EXPECT_EQ(sceKernelMapDirectMemory2(&fixed, 32_KB, 3, RW, FIXED, phys, 0),
                  PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << at;
        void* hint = At(at);
        ASSERT_EQ(sceKernelMapDirectMemory(&hint, 32_KB, RW, 0, phys, 0), PROSPERO_OK);
        EXPECT_GE(hint, At(ZONE_END)) << std::hex << at;
    }

    // Before and after it are the game's.
    void* before = At(ZONE_START - 48_KB);
    EXPECT_EQ(sceKernelMapDirectMemory(&before, 32_KB, RW, FIXED, phys, 0), PROSPERO_OK);
    void* after = At(ZONE_END);
    EXPECT_EQ(sceKernelMapDirectMemory(&after, 32_KB, RW, FIXED, phys, 0),
              HAS_ZONE_END ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ENOMEM);
    after = At(FIRST_AFTER_ZONE);
    EXPECT_EQ(sceKernelMapDirectMemory(&after, 32_KB, RW, FIXED, phys, 0), PROSPERO_OK);

    // DmemCompat's way has no such check, and neither has flexible memory.
    void* compat = At(0x880000000);
    ASSERT_EQ(sceKernelMapDirectMemory(&compat, 32_KB, RW, FIXED | DMEM_COMPAT, phys, 0),
              PROSPERO_OK);
    void* flexible = At(0x890000000);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&flexible, 16_KB, RW, FIXED), PROSPERO_OK);

    // A system module can.
    const FromSystemModule system;
    void* fixed = At(0x8a0000000);
    EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 32_KB, RW, FIXED, phys, 0), PROSPERO_OK);
    void* hint = At(0x8b0000000);
    ASSERT_EQ(sceKernelMapDirectMemory(&hint, 32_KB, RW, 0, phys, 0), PROSPERO_OK);
    EXPECT_EQ(hint, At(0x8b0000000));
}

// The kernel's flags for direct memory: not 0x100000, nor the ones libkernel keeps to itself.
TEST_F(KernelMemoryTest, DirectMemoryFlags) {
    const s64 phys = Allocate(16_KB);
    void* addr = nullptr;
    for (const s32 flags : {0x1, 0x100, 0x1000, 0x100000, 0x800000}) {
        EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, flags, phys, 0),
                  PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << flags;
    }
    EXPECT_EQ(sceKernelMapDirectMemory2(&addr, 16_KB, 3, RW, DMEM_COMPAT, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0x400000, phys, 0), PROSPERO_OK);

    // mmap drops 0x100000.
    void* mapped = posix_mmap(nullptr, 16_KB, RW, ANON | 0x100002, -1, 0);
    EXPECT_NE(mapped, reinterpret_cast<void*>(-1));
}

// The query shows a game nothing of the system's zone; the next mapping is the one after it.
TEST_F(KernelMemoryTest, TheQueryHidesTheSystemsZone) {
    void* before = At(ZONE_START - 16_KB);
    void* first = At(ZONE_START);
    void* last = At(LAST_IN_ZONE);
    void* after = At(FIRST_AFTER_ZONE);
    for (void* addr : {before, first, last, after}) {
        ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 16_KB, RW, FIXED, "area"), PROSPERO_OK);
    }
    // Apart, so that each is a mapping of its own.
    ASSERT_EQ(sceKernelSetVirtualRangeName(before, 16_KB, "before"), PROSPERO_OK);
    ASSERT_EQ(sceKernelSetVirtualRangeName(after, 16_KB, "after"), PROSPERO_OK);

    ProsperoVirtualQueryInfo info{};
    const auto query = [&](void* addr, s32 flags) {
        return sceKernelVirtualQuery(addr, flags, &info, sizeof(info));
    };
    EXPECT_EQ(query(before, 0), PROSPERO_OK);
    EXPECT_EQ(query(after, 0), PROSPERO_OK);
    EXPECT_EQ(query(first, 0), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(query(last, 0), PROSPERO_KERNEL_ERROR_EACCES);
    ASSERT_EQ(query(first, PROSPERO_KERNEL_VQ_FIND_NEXT), PROSPERO_OK);
    EXPECT_EQ(info.start, FIRST_AFTER_ZONE) << "a hidden mapping's next";
    ASSERT_EQ(query(Ptr(first) + 16_KB, PROSPERO_KERNEL_VQ_FIND_NEXT), PROSPERO_OK);
    EXPECT_EQ(info.start, FIRST_AFTER_ZONE) << "a gap's next";
    ASSERT_EQ(sceKernelMunmap(after, 16_KB), PROSPERO_OK);
    EXPECT_EQ(query(first, PROSPERO_KERNEL_VQ_FIND_NEXT), PROSPERO_KERNEL_ERROR_EACCES);

    // One that reaches out of the zone, at either end, is shown.
    void* over_start = before;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&over_start, 32_KB, RW, FIXED), PROSPERO_OK);
    ASSERT_EQ(query(first, 0), PROSPERO_OK);
    EXPECT_EQ(info.start, ZONE_START - 16_KB);
    if constexpr (HAS_ZONE_END) {
        void* over_end = last;
        ASSERT_EQ(sceKernelMapFlexibleMemory(&over_end, 32_KB, RW, FIXED), PROSPERO_OK);
        ASSERT_EQ(query(last, 0), PROSPERO_OK);
        EXPECT_EQ(info.end, ZONE_END + 16_KB);
    }
    ASSERT_EQ(sceKernelMapFlexibleMemory(&first, 16_KB, RW, FIXED), PROSPERO_OK);
    ASSERT_EQ(sceKernelMunmap(before, 16_KB), PROSPERO_OK);

    // With the flag for it, and to a system module, all of it.
    EXPECT_EQ(query(first, PROSPERO_KERNEL_VQ_SHOW_SYSTEM), PROSPERO_OK);
    EXPECT_EQ(query(first, 0), PROSPERO_KERNEL_ERROR_EACCES);
    const FromSystemModule system;
    EXPECT_EQ(query(first, 0), PROSPERO_OK);
}

// What a system module maps with no address goes to the system's heap, a game's to its own.
TEST_F(KernelMemoryTest, SystemModulesHaveTheirOwnHeap) {
    constexpr VAddr GAME_HEAP = 0x200000000;
    constexpr VAddr SYSTEM_HEAP = 0x880000000;
    const s64 phys = Allocate(16_KB);
    const auto flexible = [] {
        void* addr = nullptr;
        EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 16_KB, RW, 0), PROSPERO_OK);
        return reinterpret_cast<VAddr>(addr);
    };
    const auto direct = [&](s32 flags) {
        void* addr = nullptr;
        EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, flags, phys, 0), PROSPERO_OK);
        return reinterpret_cast<VAddr>(addr);
    };
    const auto reserve = [] {
        void* addr = nullptr;
        EXPECT_EQ(sceKernelReserveVirtualRange(&addr, 16_KB, 0, 0), PROSPERO_OK);
        return reinterpret_cast<VAddr>(addr);
    };
    EXPECT_EQ(flexible(), GAME_HEAP);
    EXPECT_EQ(direct(0), GAME_HEAP + 16_KB);
    EXPECT_EQ(direct(DMEM_COMPAT), GAME_HEAP + 32_KB);
    {
        const FromSystemModule system;
        EXPECT_EQ(flexible(), SYSTEM_HEAP);
        EXPECT_EQ(direct(0), SYSTEM_HEAP + 16_KB);
        EXPECT_EQ(direct(DMEM_COMPAT), SYSTEM_HEAP + 32_KB);
        EXPECT_EQ(reserve(), GAME_HEAP + 48_KB) << "libkernel and mmap have no such rule for it";
        void* fixed = nullptr;
        EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 16_KB, RW, FIXED, phys, 0),
                  PROSPERO_KERNEL_ERROR_EINVAL);
        void* asked = At(GAME_HEAP + 1_MB);
        ASSERT_EQ(sceKernelMapFlexibleMemory(&asked, 16_KB, RW, 0), PROSPERO_OK);
        EXPECT_EQ(asked, At(GAME_HEAP + 1_MB)) << "an address is still a hint";
    }
    {
        // Elsewhere in the system's zone: the kernel's rule alone.
        const FromSystemModule system{0x850000000};
        EXPECT_EQ(direct(0), SYSTEM_HEAP + 48_KB);
        EXPECT_EQ(flexible(), GAME_HEAP + 64_KB);
        EXPECT_EQ(direct(DMEM_COMPAT), GAME_HEAP + 80_KB);
    }
    // Randomized, the system's heap is where the process has it.
    auto& aslr = memory->GetVmMap().GetAslr();
    aslr.SetUp(true, 7);
    {
        const FromSystemModule system;
        EXPECT_EQ(flexible(), aslr.SystemHeapStart());
        EXPECT_EQ(direct(0), aslr.SystemHeapStart() + 16_KB);
    }
    aslr.SetUp(false, 0);
}

// As Unreal Engine 5 maps its memory: into a range it reserved, with the GPU's protection bits.
TEST_F(KernelMemoryTest, BatchMap) {
    using Op = ProsperoKernelMapEntryOperation;
    constexpr s8 GPU_RW = static_cast<s8>(0xC2);
    // 768 GiB of the user range, or all of macOS' smaller one.
    constexpr u64 RESERVED_SIZE = std::min<u64>(0xc000000000, Core::USER_MAX + 1 - Core::USER_MIN);
    void* reserved = At(Core::USER_MIN);
    ASSERT_EQ(sceKernelReserveVirtualRange(&reserved, RESERVED_SIZE, 0, 2_MB), PROSPERO_OK);
    const uintptr_t base = reinterpret_cast<uintptr_t>(reserved);
    const s64 phys = Allocate(128_KB, 12);
    const auto entry = [&](Op op, u64 at, u64 len, s8 prot, s64 offset = 0, s8 type = 0) {
        return ProsperoKernelBatchMapEntry{
            .start = base + at,
            .offset = offset,
            .length = len,
            .protection = prot,
            .type = type,
            .operation = static_cast<s32>(op),
        };
    };
    ProsperoKernelBatchMapEntry entries[] = {
        entry(Op::MapDirect, 0, 64_KB, GPU_RW, phys),
        entry(Op::MapDirect, 1_MB, 64_KB, RW, phys + 64_KB),
        entry(Op::MapFlexible, 2_MB, 64_KB, RW),
        entry(Op::Protect, 2_MB, 16_KB, 1),
        entry(Op::TypeProtect, 1_MB, 16_KB, 1, 0, 11),
        entry(Op::Unmap, 64_KB - 16_KB, 16_KB, 0),
    };
    s32 done = -1;
    ASSERT_EQ(sceKernelBatchMap(entries, 6, &done), PROSPERO_OK);
    EXPECT_EQ(done, 6);
    auto info = Query(reserved);
    EXPECT_TRUE(info.is_direct);
    EXPECT_EQ(info.protection, 0xC2);
    EXPECT_EQ(info.end - info.start, 48_KB);
    Ptr(reserved)[0] = 0x5A;
    EXPECT_EQ(memory->GetAddressSpace().BackingBase()[phys], 0x5A);
    EXPECT_EQ(Query(Ptr(reserved) + 1_MB).protection, 1);
    EXPECT_EQ(Query(Ptr(reserved) + 1_MB).memory_type, 11);
    EXPECT_EQ(Query(Ptr(reserved) + 2_MB).protection, 1);
    EXPECT_TRUE(Query(Ptr(reserved) + 2_MB + 16_KB).is_flexible);
    EXPECT_EQ(sceKernelBatchMap(entries, 6, nullptr), PROSPERO_OK) << "again, over itself";

    // It stops at the first error, and says how many were done.
    entries[1] = entry(Op::MapDirect, 4_MB, 64_KB, RW, phys + 128_KB);
    entries[2] = entry(Op::MapFlexible, 8_MB, 64_KB, RW);
    EXPECT_EQ(sceKernelBatchMap(entries, 3, &done), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(done, 1);
    EXPECT_FALSE(Query(Ptr(reserved) + 8_MB).is_flexible);
    entries[0] = entry(Op::MapDirect, 0, 0, RW, phys);
    EXPECT_EQ(sceKernelBatchMap(entries, 1, &done), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(done, 0);
    entries[0] = entry(static_cast<Op>(5), 0, 64_KB, RW, phys);
    EXPECT_EQ(sceKernelBatchMap(entries, 1, &done), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelBatchMap(entries, -1, &done), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelBatchMap(nullptr, 1, &done), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(sceKernelBatchMap(nullptr, 0, &done), PROSPERO_OK);

    // With the caller's flags, the entry gets the address that was found.
    entries[0] = entry(Op::MapFlexible, 0, 64_KB, RW);
    entries[0].start = 0;
    ASSERT_EQ(sceKernelBatchMap2(entries, 1, &done, 0), PROSPERO_OK);
    ASSERT_NE(entries[0].start, 0u);
    EXPECT_TRUE(Query(reinterpret_cast<void*>(entries[0].start)).is_flexible);
}

TEST_F(KernelMemoryTest, PrtApertures) {
    void* addr = nullptr;
    u64 len = 0;
    // A Game About Digging A Hole's.
    ASSERT_EQ(sceKernelSetPrtAperture(1, At(0x8fc0000000), 0x4000000000), PROSPERO_OK);
    ASSERT_EQ(sceKernelGetPrtAperture(1, &addr, &len), PROSPERO_OK);
    EXPECT_EQ(addr, At(0x8fc0000000));
    EXPECT_EQ(len, 0x4000000000u);
    for (const s32 index : {-1, 3}) {
        EXPECT_EQ(sceKernelSetPrtAperture(index, addr, len), PROSPERO_KERNEL_ERROR_EINVAL);
        EXPECT_EQ(sceKernelGetPrtAperture(index, &addr, &len), PROSPERO_KERNEL_ERROR_EINVAL);
    }
    EXPECT_EQ(sceKernelSetPrtAperture(1, At(0x8fc0001000), len), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelSetPrtAperture(1, addr, 0x8000000000), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelSetPrtAperture(1, nullptr, 0), PROSPERO_OK) << "none";
}
