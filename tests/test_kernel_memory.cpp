// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "common/elf_info.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/prospero_error.h"

using namespace Libraries::Kernel;
using Core::MemoryProt;

// This target has no emulator, so this stands in for it to set the game's SDK version, as only
// the emulator may.
namespace Core {
class Emulator {
public:
    static void SetSdkVersion(u32 version) {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = version != 0;
        info.sdk_ver = version;
    }
};
} // namespace Core

namespace {

constexpr u64 DEFAULT_FLEXIBLE = 448_MB;
constexpr u64 DEFAULT_DIRECT = 12736_MB - DEFAULT_FLEXIBLE;
constexpr s32 FIXED = 0x10;
constexpr s32 NO_OVERWRITE = 0x80;
constexpr s32 DMEM_COMPAT = 0x400;
constexpr s32 RW = 3;
// The first PS5 SDK whose MapDirectMemory leaves its checks to the kernel.
constexpr u32 NEW_SDK = 0x2500000;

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
        Core::Emulator::SetSdkVersion(NEW_SDK);
    }

    void TearDown() override {
        Core::Emulator::SetSdkVersion(0);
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

    void* anon = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&anon, 16_KB, RW, 0), PROSPERO_OK);
    EXPECT_EQ(std::string(Query(anon).name), "anon");

    // Execute is dropped.
    void* code = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&code, 16_KB, 7, 0), PROSPERO_OK);
    EXPECT_EQ(Query(code).protection, RW);

    // The PS5's AMPR and ACP bits.
    void* ampr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&ampr, 16_KB, 0x3C0, 0), PROSPERO_OK);
    EXPECT_EQ(Query(ampr).protection, 0x3C0);
    Ptr(ampr)[0] = 2;

    // Fixed, and fixed over it unless asked not to.
    void* fixed = Ptr(addr) + 1_MB;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_OK);
    EXPECT_EQ(fixed, Ptr(addr) + 1_MB);
    void* again = fixed;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&again, 16_KB, RW, FIXED | NO_OVERWRITE),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(again, fixed) << "unchanged on failure";
}

TEST_F(KernelMemoryTest, FlexibleMemoryArguments) {
    void* addr = nullptr;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 0, RW, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 8_KB, RW, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    // libkernel's flag and prot checks.
    for (const s32 flags : {0x1, 0x8000, 0x80000, 0x1000, 0x2000, 0x100}) {
        EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 16_KB, RW, flags), PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << flags;
    }
    for (const s32 prot : {0x8, 0x400}) {
        EXPECT_EQ(sceKernelMapFlexibleMemory(&addr, 16_KB, prot, 0), PROSPERO_KERNEL_ERROR_EINVAL)
            << std::hex << prot;
    }
    EXPECT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 16_KB, RW, 0, nullptr),
              PROSPERO_KERNEL_ERROR_EFAULT);
    const std::string long_name(32, 'n');
    EXPECT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 16_KB, RW, 0, long_name.c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    const std::string longest(31, 'n');
    ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&addr, 16_KB, RW, 0, longest.c_str()), PROSPERO_OK);
    EXPECT_EQ(std::string(Query(addr).name), longest);

    // Fixed: not at 0, 16 KB aligned, and inside the address space.
    void* fixed = nullptr;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = Ptr(addr) + 1_MB + 4_KB;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = reinterpret_cast<void*>(Core::EXTENDED_MAX + 1);
    EXPECT_EQ(sceKernelMapFlexibleMemory(&fixed, 16_KB, RW, FIXED), PROSPERO_KERNEL_ERROR_EINVAL);

    // No more than there is.
    void* big = nullptr;
    EXPECT_EQ(sceKernelMapFlexibleMemory(&big, DEFAULT_FLEXIBLE + 16_KB, RW, 0),
              PROSPERO_KERNEL_ERROR_ENOMEM);
    EXPECT_EQ(big, nullptr);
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

TEST_F(KernelMemoryTest, Mlock) {
    void* addr = nullptr;
    ASSERT_EQ(sceKernelMapFlexibleMemory(&addr, 16_KB, RW, 0), PROSPERO_OK);
    EXPECT_EQ(sceKernelMlock(addr, 16_KB), PROSPERO_OK);
    EXPECT_EQ(sceKernelMlock(nullptr, 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMlock(addr, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMlock(addr, ~u64{0}), PROSPERO_KERNEL_ERROR_EINVAL) << "wraps round";
    EXPECT_EQ(posix_mlock(addr, 0), -1);
    EXPECT_EQ(*__Error(), 22);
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

    // Arguments.
    EXPECT_EQ(sceKernelAllocateDirectMemory(-1, DEFAULT_DIRECT, 64_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(1_MB, 1_MB, 64_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 0, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 8_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 16_KB, 8_KB, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 16_KB, 0, 3, nullptr),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 16_KB, 48_KB, 3, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "alignment is a power of two";
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, DEFAULT_DIRECT, 16_KB, 0, 21, &phys),
              PROSPERO_KERNEL_ERROR_EINVAL);
    // Not more than there is.
    phys = 7;
    EXPECT_EQ(sceKernelAllocateDirectMemory(0, 128_KB, 128_KB, 0, 3, &phys),
              PROSPERO_KERNEL_ERROR_EAGAIN);
    EXPECT_EQ(phys, 7) << "unchanged on failure";
}

TEST_F(KernelMemoryTest, AvailableDirectMemory) {
    s64 phys = 7;
    u64 size = 7;
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(-1, DEFAULT_DIRECT, 0, &phys, &size),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, -1, 0, &phys, &size),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelAvailableDirectMemorySize(0, DEFAULT_DIRECT, 48_KB, &phys, &size),
              PROSPERO_KERNEL_ERROR_EINVAL);

    ASSERT_EQ(sceKernelAvailableDirectMemorySize(0, DEFAULT_DIRECT, 0, &phys, &size), PROSPERO_OK);
    EXPECT_EQ(phys, 0);
    EXPECT_EQ(size, DEFAULT_DIRECT);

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
    EXPECT_EQ(sceKernelCheckedReleaseDirectMemory(-16_KB, 16_KB), PROSPERO_KERNEL_ERROR_EINVAL);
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
    EXPECT_EQ(std::string(info.name), "anon");

    // Named, fixed and aligned.
    void* named = Ptr(addr) + 2_MB;
    ASSERT_EQ(sceKernelMapNamedDirectMemory(&named, 64_KB, RW, FIXED, phys + 64_KB, 2_MB, "dm"),
              PROSPERO_OK);
    EXPECT_EQ(named, Ptr(addr) + 2_MB);
    EXPECT_EQ(std::string(Query(named).name), "dm");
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
    EXPECT_EQ(sceKernelMapDirectMemory(nullptr, 16_KB, RW, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EFAULT);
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
    // Executable memory, flags past 24 bits.
    void* other = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory(&other, 16_KB, 7, 0, phys, 0), PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(sceKernelMapDirectMemory2(&other, 16_KB, -1, 7, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EACCES);
    EXPECT_EQ(sceKernelMapDirectMemory(&other, 16_KB, RW, 0x1000000, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    // Fixed: not at 0, on the alignment, inside the address space.
    void* fixed = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 16_KB, RW, FIXED, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = Ptr(addr) + 2_GB + 1_MB;
    EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 16_KB, RW, FIXED, phys, 2_MB),
              PROSPERO_KERNEL_ERROR_EINVAL);
    fixed = reinterpret_cast<void*>(Core::EXTENDED_MAX + 1);
    EXPECT_EQ(sceKernelMapDirectMemory(&fixed, 16_KB, RW, FIXED, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    // Names.
    EXPECT_EQ(sceKernelMapNamedDirectMemory(&other, 16_KB, RW, 0, phys, 0, nullptr),
              PROSPERO_KERNEL_ERROR_EFAULT);
    const std::string long_name(32, 'n');
    EXPECT_EQ(sceKernelMapNamedDirectMemory(&other, 16_KB, RW, 0, phys, 0, long_name.c_str()),
              PROSPERO_KERNEL_ERROR_ENAMETOOLONG);
    EXPECT_EQ(other, nullptr);
}

TEST_F(KernelMemoryTest, LibkernelChecksForOldSdks) {
    // SDK 2.50 and before, or DmemCompat: libkernel checks MapDirectMemory itself.
    const s64 phys = Allocate(64_KB);
    void* addr = nullptr;
    Core::Emulator::SetSdkVersion(NEW_SDK - 1);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 7, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL)
        << "execute";
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 0x400, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, 0x1, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    void* unaligned = reinterpret_cast<void*>(0x200001000ULL);
    EXPECT_EQ(sceKernelMapDirectMemory(&unaligned, 16_KB, RW, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "even an address that isn't fixed";
    // DmemCompat is libkernel's alone.
    ASSERT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, RW, DMEM_COMPAT, phys, 0), PROSPERO_OK);
    // MapDirectMemory2 has the kernel's checks.
    void* typed = nullptr;
    EXPECT_EQ(sceKernelMapDirectMemory2(&typed, 16_KB, -1, 7, 0, phys, 0),
              PROSPERO_KERNEL_ERROR_EACCES);

    // Newer SDKs ask for libkernel's checks with DmemCompat.
    Core::Emulator::SetSdkVersion(NEW_SDK);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 7, DMEM_COMPAT, phys, 0),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 7, 0, phys, 0), PROSPERO_KERNEL_ERROR_EACCES);
    // Without a game, libkernel's checks.
    Core::Emulator::SetSdkVersion(0);
    EXPECT_EQ(sceKernelMapDirectMemory(&addr, 16_KB, 7, 0, phys, 0), PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(KernelMemoryTest, DirectMemoryQuery) {
    const s64 phys = Allocate(64_KB, 4);
    ProsperoQueryInfo query{};
    ASSERT_EQ(sceKernelDirectMemoryQuery(phys + 16_KB, 0, &query, sizeof(query)), PROSPERO_OK);
    EXPECT_EQ(query.start, uintptr_t(phys));
    EXPECT_EQ(query.end, uintptr_t(phys + 64_KB));
    EXPECT_EQ(query.memoryType, 4);

    // The next allocation, then the end of direct memory.
    EXPECT_EQ(sceKernelDirectMemoryQuery(phys + 64_KB, 0, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EACCES);
    const s64 next = Allocate(16_KB, 6);
    ASSERT_EQ(next, phys + 64_KB);
    ASSERT_EQ(sceKernelReleaseDirectMemory(phys, 64_KB), PROSPERO_OK);
    ASSERT_EQ(sceKernelDirectMemoryQuery(0, 1, &query, sizeof(query)), PROSPERO_OK);
    EXPECT_EQ(query.start, uintptr_t(next));
    EXPECT_EQ(query.memoryType, 6);
    ASSERT_EQ(sceKernelDirectMemoryQuery(next + 16_KB, 1, &query, sizeof(query)), PROSPERO_OK);
    EXPECT_EQ(query.start, DEFAULT_DIRECT);
    EXPECT_EQ(query.end, DEFAULT_DIRECT);
    EXPECT_EQ(query.memoryType, 0);
    EXPECT_EQ(sceKernelDirectMemoryQuery(DEFAULT_DIRECT, 1, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EACCES);

    // Arguments.
    EXPECT_EQ(sceKernelDirectMemoryQuery(-1, 0, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelDirectMemoryQuery(next, 2, &query, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelDirectMemoryQuery(next, 0, &query, sizeof(query) - 1),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(sceKernelDirectMemoryQuery(next, 0, nullptr, sizeof(query)),
              PROSPERO_KERNEL_ERROR_EINVAL);
}
