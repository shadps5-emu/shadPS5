// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <xbyak/xbyak.h>

#include "core/cpu_patches.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/time.h"

using namespace Libraries::Kernel;

namespace {

// Times away from daylight saving changes: winter, summer and 1971. Windows has no local time
// before 1970.
constexpr s64 TIMES[] = {1700000000, 1690000000, 86400 * 400};

std::tm Utc(s64 time) {
    const auto t = static_cast<std::time_t>(time);
    std::tm tm{};
#ifdef _WIN64
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    return tm;
}

std::tm Local(s64 time) {
    const auto t = static_cast<std::time_t>(time);
    std::tm tm{};
#ifdef _WIN64
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

// The local time read as if it were UTC is the host's local time.
void ExpectLocalTime(s64 utc, s64 local) {
    const auto expected = Local(utc);
    const auto got = Utc(local);
    EXPECT_EQ(got.tm_year, expected.tm_year) << utc;
    EXPECT_EQ(got.tm_yday, expected.tm_yday) << utc;
    EXPECT_EQ(got.tm_hour, expected.tm_hour) << utc;
    EXPECT_EQ(got.tm_min, expected.tm_min) << utc;
    EXPECT_EQ(got.tm_sec, expected.tm_sec) << utc;
}

void ExpectConversions() {
    for (const s64 utc : TIMES) {
        s64 local = 0;
        ProsperoKernelTimesec st{};
        u64 dst = 99;
        ASSERT_EQ(sceKernelConvertUtcToLocaltime(utc, &local, &st, &dst), PROSPERO_OK);
        ExpectLocalTime(utc, local);
        EXPECT_EQ(st.t, utc);
        EXPECT_EQ(local - utc, static_cast<s32>(st.west_sec) + static_cast<s64>(st.dst_sec));
        EXPECT_EQ(dst, st.dst_sec);
        EXPECT_EQ(dst, Local(utc).tm_isdst > 0 ? 3600u : 0u) << utc;

        s64 back = 0;
        ProsperoKernelTimezone tz{};
        s32 dst_seconds = 99;
        ASSERT_EQ(sceKernelConvertLocaltimeToUtc(local, 0, &back, &tz, &dst_seconds), PROSPERO_OK);
        EXPECT_EQ(back, utc);
        EXPECT_EQ(tz.tz_minuteswest * 60, static_cast<s32>(st.west_sec));
        EXPECT_EQ(tz.tz_dsttime * 60, static_cast<s32>(st.dst_sec));
        EXPECT_EQ(dst_seconds, static_cast<s32>(st.dst_sec));
    }
}

} // namespace

TEST(TimeTest, ConvertsWithTheHostsTimezone) {
    ExpectConversions();
}

#ifndef _WIN64
// A timezone with daylight saving time, where the summer and winter offsets differ.
TEST(TimeTest, ConvertsWithDaylightSavingTime) {
    const char* old = std::getenv("TZ");
    const std::optional<std::string> saved = old ? std::optional<std::string>(old) : std::nullopt;
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();

    s64 winter = 0;
    s64 summer = 0;
    u64 dst = 0;
    ProsperoKernelTimesec st{};
    EXPECT_EQ(sceKernelConvertUtcToLocaltime(1700000000, &winter, &st, &dst), PROSPERO_OK);
    EXPECT_EQ(winter, 1700000000 - 5 * 3600);
    EXPECT_EQ(static_cast<s32>(st.west_sec), -5 * 3600);
    EXPECT_EQ(dst, 0u);
    EXPECT_EQ(sceKernelConvertUtcToLocaltime(1690000000, &summer, &st, &dst), PROSPERO_OK);
    EXPECT_EQ(summer, 1690000000 - 4 * 3600);
    EXPECT_EQ(static_cast<s32>(st.west_sec), -5 * 3600);
    EXPECT_EQ(dst, 3600u);
    ExpectConversions();

    if (saved) {
        setenv("TZ", saved->c_str(), 1);
    } else {
        unsetenv("TZ");
    }
    tzset();
}
#endif

TEST(TimeTest, LocaltimeToUtcNeedsTheTimezone) {
    s64 utc = 7;
    EXPECT_EQ(sceKernelConvertLocaltimeToUtc(1700000000, 0, &utc, nullptr, nullptr),
              PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(utc, 7);
}

TEST(TimeTest, OutputsAreOptional) {
    EXPECT_EQ(sceKernelConvertUtcToLocaltime(1700000000, nullptr, nullptr, nullptr), PROSPERO_OK);
    ProsperoKernelTimezone tz{};
    EXPECT_EQ(sceKernelConvertLocaltimeToUtc(1700000000, 0, nullptr, &tz, nullptr), PROSPERO_OK);
}

TEST(TimeTest, TscCountsAtThePs5sFrequency) {
    EXPECT_EQ(sceKernelGetTscFrequency(), 1'594'023'850u);
    EXPECT_EQ(sceKernelGetProcessTimeCounterFrequency(), sceKernelGetTscFrequency());

    const auto start = std::chrono::steady_clock::now();
    const u64 start_tsc = sceKernelReadTsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const u64 end_tsc = sceKernelReadTsc();
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    ASSERT_GT(end_tsc, start_tsc);
    const double counted =
        static_cast<double>(end_tsc - start_tsc) / static_cast<double>(sceKernelGetTscFrequency());
    EXPECT_NEAR(counted, elapsed, elapsed * 0.05);
}

// A game's own rdtsc, which Quake may time itself with, reads what sceKernelReadTsc does.
TEST(TimeTest, TheGamesRdtscCountsLikeTheTsc) {
    using namespace Xbyak::util;
    constexpr size_t ModuleSize = 0x1000;
    Xbyak::CodeGenerator c{ModuleSize * 2}; // a module, and its trampolines after it
    const auto add = [&] {
        c.align(16);
        return c.getCurr();
    };
    // As compilers put it, with the shift right after.
    const auto* const plain = add();
    c.rdtsc();
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.ret();
    const auto* const with_cpu = add();
    c.rdtscp();
    c.mov(r8d, ecx);
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.ret();
    // With another instruction in between, and the flags kept: the carry is the lowest bit.
    const auto* const with_flags = add();
    c.stc();
    c.rdtsc();
    c.mov(r8, rax);
    c.setc(r9b);
    c.shl(rdx, 32);
    c.or_(rdx, r8);
    c.mov(rax, rdx);
    c.or_(al, 1);
    c.and_(al, r9b);
    c.ret();
    // With something at an offset from the instruction pointer, which is moved along.
    Xbyak::Label data;
    const auto* const relative = add();
    c.rdtsc();
    c.mov(r8, ptr[rip + data]);
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.cmp(r8d, 0x1234);
    c.mov(ecx, 0);
    c.cmovne(rax, rcx);
    c.ret();
    // The same bytes in a constant: they're left alone.
    const auto* const constant = add();
    c.mov(eax, 0x310F);
    c.ret();
    // The bytes before code that shifts a register of its own, as in one game's data.
    const auto* const other_shift = add();
    c.rdtsc();
    c.mov(edx, 3);
    c.shl(rdx, 32);
    c.mov(rax, rdx);
    c.ret();
    c.align(16);
    c.L(data);
    c.dq(0x1234);
    c.nop(ModuleSize - c.getSize());

    auto* const module = const_cast<u8*>(c.getCode());
    Core::RegisterPatchModule(module, ModuleSize, module + ModuleSize, ModuleSize);
    EXPECT_EQ(Core::PatchTscReads(reinterpret_cast<u64>(module), ModuleSize, TscMultiplier()), 4u);
    EXPECT_EQ(Core::PatchTscReads(reinterpret_cast<u64>(module), ModuleSize, TscMultiplier()), 0u)
        << "once";

    const auto call = [](const u8* code) {
        return reinterpret_cast<u64(PS5_SYSV_ABI*)()>(reinterpret_cast<uintptr_t>(code))();
    };
    for (const u8* read : {plain, with_cpu, relative}) {
        for (int i = 0; i < 1000; ++i) {
            const u64 before = sceKernelReadTsc();
            const u64 tsc = call(read);
            ASSERT_GE(tsc, before);
            ASSERT_LE(tsc, sceKernelReadTsc());
        }
    }
    EXPECT_EQ(call(with_flags) & 0xFF, 1u);
    EXPECT_EQ(call(constant), 0x310Fu);
    EXPECT_EQ(call(other_shift), 0x3'0000'0000u);
    Core::UnregisterPatchModule(module);
}

// Where there's no room for a jump's trampoline, the read traps and counts the same.
TEST(TimeTest, ATrappedRdtscCountsLikeTheTsc) {
    using namespace Xbyak::util;
    constexpr size_t ModuleSize = 0x1000;
    Xbyak::CodeGenerator c{ModuleSize * 2};
    const auto add = [&] {
        c.align(16);
        return c.getCurr();
    };
    const auto* const plain = add();
    c.rdtsc();
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.ret();
    const auto* const with_cpu = add();
    c.mov(ecx, -1);
    c.rdtscp();
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.cmp(ecx, -1);
    c.mov(ecx, 0);
    c.cmove(rax, rcx);
    c.ret();
    c.nop(ModuleSize - c.getSize());
    auto* const module = const_cast<u8*>(c.getCode());
    Core::RegisterPatchModule(module, ModuleSize, module + ModuleSize, 8);
    EXPECT_EQ(Core::PatchTscReads(reinterpret_cast<u64>(module), ModuleSize, TscMultiplier()), 2u);
    for (const u8* read : {plain, with_cpu}) {
        for (int i = 0; i < 100; ++i) {
            const u64 before = sceKernelReadTsc();
            const u64 tsc =
                reinterpret_cast<u64(PS5_SYSV_ABI*)()>(reinterpret_cast<uintptr_t>(read))();
            ASSERT_GE(tsc, before);
            ASSERT_LE(tsc, sceKernelReadTsc());
        }
    }
    Core::UnregisterPatchModule(module);
}

TEST(TimeTest, ProcessTimeCounterCountsLikeTheTsc) {
    const u64 counter = sceKernelGetProcessTimeCounter();
    const u64 tsc = sceKernelReadTsc();
    EXPECT_LE(counter, tsc);
    EXPECT_GE(sceKernelGetProcessTimeCounter(), counter);
}

// The fs accesses in libSceFiber's code and libc's, and what looks like one.
TEST(CpuPatchesTest, FindsTcbAccesses) {
    const std::vector<u8> code{
        0x90,                                                 // nop
        0x64, 0x48, 0x8B, 0x04, 0x25, 0x38, 0x00, 0x00, 0x00, // mov rax, fs:[0x38]
        0x64, 0x4C, 0x8B, 0x3C, 0x25, 0x00, 0x00, 0x00, 0x00, // mov r15, fs:[0]
        0x64, 0xC7, 0x04, 0x25, 0x28, 0,    0,    0,    0x07, 0,
        0x02, 0xA0,                                              // mov dword fs:[0x28], ...
        0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x10, 0x00,    // past the TCB
        0x66, 0x64, 0x48, 0x8B, 0x04, 0x25, 0,    0,    0,    0, // with a prefix before it
        0x64, 0x48, 0x8B, 0x04, 0x24,                            // mov rax, fs:[rsp]
        0x64, 0x48, 0x8B, 0x04, 0x25, 0x00,                      // cut
    };
    EXPECT_EQ(Core::FindTcbAccesses(code), (std::vector<u64>{1, 10, 19}));
    EXPECT_TRUE(Core::FindTcbAccesses({}).empty());
}
