// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// libkernel's functions that only the games' libc.prx and libSceLibcInternal call.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string_view>
#include <gtest/gtest.h>

#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

using namespace Libraries::Kernel;

namespace {

void PS5_SYSV_ABI Handler(s32) {}

s64 Microseconds(const ProsperoKernelTimeval& time) {
    return time.tv_sec * 1'000'000 + time.tv_usec;
}

// Uses the CPU for at least that long.
void Work(s64 microseconds) {
    const auto now = [] {
        ProsperoKernelTimespec time{};
        EXPECT_EQ(posix_clock_gettime(PROSPERO_CLOCK_THREAD_CPUTIME_ID, &time), 0);
        return time.tv_sec * 1'000'000 + time.tv_nsec / 1000;
    };
    for (const s64 until = now() + microseconds; now() < until;) {
    }
}

} // namespace

TEST(LibcKernelTest, GetrusageCountsTime) {
    // Where libc's clock() reads them.
    EXPECT_EQ(offsetof(ProsperoKernelRusage, ru_stime), 0x10u);
    for (const s32 who : {PROSPERO_RUSAGE_SELF, PROSPERO_RUSAGE_THREAD}) {
        ProsperoKernelRusage before{};
        ProsperoKernelRusage after{};
        // As it's on the game's stack.
        std::memset(&before, 0x55, sizeof(before));
        std::memset(&after, 0x55, sizeof(after));
        ASSERT_EQ(posix_getrusage(who, &before), 0);
        Work(100'000);
        ASSERT_EQ(posix_getrusage(who, &after), 0);
        const s64 used = Microseconds(after.ru_utime) + Microseconds(after.ru_stime) -
                         Microseconds(before.ru_utime) - Microseconds(before.ru_stime);
        // The host may count by ticks of 16 ms.
        EXPECT_GE(used, 60'000) << who;
        EXPECT_LT(used, 10'000'000) << who;
        for (const auto* usage : {&before, &after}) {
            EXPECT_LT(usage->ru_utime.tv_usec, 1'000'000);
            EXPECT_LT(usage->ru_stime.tv_usec, 1'000'000);
            for (const s64 other : usage->ru_others) {
                EXPECT_EQ(other, 0);
            }
        }
    }
    ProsperoKernelRusage children{};
    std::memset(&children, 0x55, sizeof(children));
    ASSERT_EQ(posix_getrusage(PROSPERO_RUSAGE_CHILDREN, &children), 0);
    EXPECT_EQ(Microseconds(children.ru_utime), 0);
    EXPECT_EQ(Microseconds(children.ru_stime), 0);
}

// The two times are the clocks' of the same.
TEST(LibcKernelTest, GetrusageTellsUserFromSystem) {
    const auto clock = [](u32 id) {
        ProsperoKernelTimespec time{};
        EXPECT_EQ(posix_clock_gettime(id, &time), 0);
        return time.tv_sec * 1'000'000 + time.tv_nsec / 1000;
    };
    // By now the program has used more of the first than of the second.
    Work(300'000);
    ProsperoKernelRusage usage{};
    const s64 user = clock(PROSPERO_CLOCK_VIRTUAL);
    const s64 system = clock(PROSPERO_CLOCK_PROF);
    ASSERT_EQ(posix_getrusage(PROSPERO_RUSAGE_SELF, &usage), 0);
    EXPECT_GE(Microseconds(usage.ru_utime), user);
    EXPECT_LE(Microseconds(usage.ru_utime), clock(PROSPERO_CLOCK_VIRTUAL));
    EXPECT_GE(Microseconds(usage.ru_stime), system);
    EXPECT_LE(Microseconds(usage.ru_stime), clock(PROSPERO_CLOCK_PROF));
}

TEST(LibcKernelTest, GetrusageErrors) {
    ProsperoKernelRusage usage{};
    for (const s32 who : {-2, 2}) {
        *__Error() = 0;
        EXPECT_EQ(posix_getrusage(who, &usage), -1);
        EXPECT_EQ(*__Error(), POSIX_EINVAL);
    }
    EXPECT_EQ(posix_getrusage(PROSPERO_RUSAGE_SELF, nullptr), -1);
    EXPECT_EQ(*__Error(), POSIX_EFAULT);
}

// setjmp keeps the mask, and longjmp puts it back.
TEST(LibcKernelTest, NoSignalIsBlocked) {
    Sigset mask;
    std::memset(&mask, 0x55, sizeof(mask));
    EXPECT_EQ(_sigprocmask(POSIX_SIG_BLOCK, nullptr, &mask), 0);
    for (const u32 bits : mask.bits) {
        EXPECT_EQ(bits, 0u);
    }
    EXPECT_EQ(_sigprocmask(POSIX_SIG_SETMASK, &mask, nullptr), 0);
    // How isn't read without a set.
    EXPECT_EQ(_sigprocmask(0, nullptr, &mask), 0);
    for (const s32 how : {0, 4}) {
        *__Error() = 0;
        EXPECT_EQ(_sigprocmask(how, &mask, nullptr), -1);
        EXPECT_EQ(*__Error(), POSIX_EINVAL);
    }
    EXPECT_EQ(_is_signal_return(0x880000000), 0);
}

TEST(LibcKernelTest, SignalHandlers) {
    const auto failed = reinterpret_cast<SigHandler>(-1);
    for (const s32 sig : {0, 9, 17, 129}) {
        *__Error() = 0;
        EXPECT_EQ(posix_signal(sig, nullptr), failed) << sig;
        EXPECT_EQ(*__Error(), POSIX_EINVAL) << sig;
    }
    for (const s32 sig : {1, 30, 128}) {
        EXPECT_EQ(posix_signal(sig, Handler), nullptr) << sig;
    }
}

TEST(LibcKernelTest, NoSanitizerAndNoTraces) {
    EXPECT_EQ(sceKernelIsAddressSanitizerEnabled(), 0u);
    EXPECT_EQ(sceKernelGetSanitizerMallocReplaceExternal(), nullptr);
    EXPECT_EQ(sceKernelGetSanitizerNewReplaceExternal(), nullptr);
    EXPECT_EQ(sceKernelGetSanitizerMallocReplace(), nullptr);
    EXPECT_EQ(sceKernelGetSanitizerNewReplace(), nullptr);
    ProsperoKernelModuleSegmentInfo info{1, 2};
    EXPECT_EQ(sceKernelInternalMemoryGetModuleSegmentInfo(&info), PROSPERO_OK);
    EXPECT_EQ(info.address, 0u);
    EXPECT_EQ(info.size, 0u);
    EXPECT_EQ(sceKernelInternalMemoryGetModuleSegmentInfo(nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
}

// What libSceLibcInternal asks before it maps its heap.
TEST(LibcKernelTest, WhatTheProcessIs) {
    s32 category = 0x55;
    EXPECT_EQ(sceKernelGetAppCategoryType(0xBAD1, &category), PROSPERO_OK);
    EXPECT_EQ(category, 0);
    EXPECT_EQ(sceKernelGetAppCategoryType(0xBAD1, nullptr), PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(sceKernelIsPs4Process(), 0);
    EXPECT_EQ(posix_getpagesize(), 0x4000);
    EXPECT_EQ(sceKernelError(0), PROSPERO_OK);
    EXPECT_EQ(sceKernelError(POSIX_EINVAL), PROSPERO_KERNEL_ERROR_EINVAL);
}

// libc goes on after exit()'s, to end as it should.
TEST(LibcKernelTest, ExceptionsAGameGoesOnAfter) {
    for (const u32 error : {0xA0020003u, 0xA0020007u, 0u}) {
        EXPECT_EQ(sceKernelDebugRaiseExceptionOnReleaseMode(error, 0), PROSPERO_OK);
    }
    EXPECT_EQ(sceKernelDebugRaiseExceptionOnReleaseMode(0xA0020003, 1),
              PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST(LibcKernelDeathTest, ExceptionsThatEndTheGame) {
    EXPECT_EQ(sceKernelDebugRaiseException(0xA0020007, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_DEATH(sceKernelDebugRaiseException(0xA0020007, 0), "");
}

// By the NIDs libc.prx asks for them by.
TEST(LibcKernelTest, Exports) {
    Libraries::HleModuleRegistry registry;
    Libraries::InitHLELibs(registry);
    const auto* module = registry.FindModule("libkernel.sprx");
    ASSERT_NE(module, nullptr);
    const auto find = [&](std::string_view nid) -> u64 {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == "libkernel" && entry.nid == nid) {
                    return entry.address;
                }
            }
        }
        return 0;
    };
    EXPECT_EQ(find("crb5j7mkk1c"), HleFunctionAddress<&_is_signal_return>());
    EXPECT_EQ(find("6xVpy0Fdq+I"), HleFunctionAddress<&_sigprocmask>());
    EXPECT_EQ(find("VADc3MNQ3cM"), HleFunctionAddress<&posix_signal>());
    EXPECT_EQ(find("OMDRKKAZ8I4"), HleFunctionAddress<&sceKernelDebugRaiseException>());
    EXPECT_EQ(find("zE-wXIZjLoM"),
              HleFunctionAddress<&sceKernelDebugRaiseExceptionOnReleaseMode>());
    EXPECT_EQ(find("hHlZQUnlxSM"), HleFunctionAddress<&posix_getrusage>());
    EXPECT_EQ(find("py6L8jiVAN8"),
              HleFunctionAddress<&sceKernelGetSanitizerMallocReplaceExternal>());
    EXPECT_EQ(find("bnZxYgAFeA0"), HleFunctionAddress<&sceKernelGetSanitizerNewReplaceExternal>());
    EXPECT_EQ(find("-YTW+qXc3CQ"),
              HleFunctionAddress<&sceKernelInternalMemoryGetModuleSegmentInfo>());
    EXPECT_EQ(find("jh+8XiK4LeE"), HleFunctionAddress<&sceKernelIsAddressSanitizerEnabled>());
    EXPECT_EQ(find("kc+LEEIYakc"), HleFunctionAddress<&sceKernelMapNamedSystemFlexibleMemory>());
    EXPECT_EQ(find("4h6F1LLbTiw"), HleFunctionAddress<&sceKernelMapNamedSystemFlexibleMemory>());
    EXPECT_EQ(find("bt0POEUZddE"), HleFunctionAddress<&sceKernelGetSanitizerMallocReplace>());
    EXPECT_EQ(find("F4Kib3Mb0wI"), HleFunctionAddress<&sceKernelGetSanitizerNewReplace>());
    EXPECT_EQ(find("+xy9ORMbd8U"), HleFunctionAddress<&sceKernelGetAppCategoryType>());
    EXPECT_EQ(find("Yrwoq3bti3c"), HleFunctionAddress<&sceKernelIsPs4Process>());
    EXPECT_EQ(find("D4yla3vx4tY"), HleFunctionAddress<&sceKernelError>());
    EXPECT_EQ(find("k+AXqu2-eBc"), HleFunctionAddress<&posix_getpagesize>());
    EXPECT_EQ(find("7NwggrWJ5cA"), HleFunctionAddress<&__sys_regmgr_call>());
}

// The firmware's libSceRandom, which loads as LLE, gets its random numbers with this.
TEST(LibcKernelTest, SysctlbynameHasRandomNumbers) {
    EXPECT_TRUE(Libraries::IsSystemModuleLleAllowed("libSceRandom.sprx"));
    std::array<u8, 64> buf{};
    u64 length = buf.size();
    EXPECT_EQ(posix_sysctlbyname("kern.rng_pseudo", buf.data(), &length, nullptr, 0), 0);
    EXPECT_EQ(length, buf.size());
    EXPECT_GT(std::ranges::count_if(buf, [](u8 value) { return value != 0; }), 32);
    // Nothing past the size asked for.
    buf = {};
    length = 5;
    EXPECT_EQ(posix_sysctlbyname("kern.rng_pseudo", buf.data(), &length, nullptr, 0), 0);
    EXPECT_TRUE(
        std::ranges::all_of(buf.begin() + 5, buf.end(), [](u8 value) { return value == 0; }));
    EXPECT_EQ(posix_sysctlbyname("kern.rng_pseudo", nullptr, nullptr, nullptr, 0), -1);
    EXPECT_EQ(*__Error(), POSIX_EFAULT);
    EXPECT_EQ(posix_sysctlbyname("kern.nothing", buf.data(), &length, nullptr, 0), -1);
    EXPECT_EQ(*__Error(), POSIX_ENOENT);
}
