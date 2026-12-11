// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>
#include <thread>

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

TEST(TimeTest, ProcessTimeCounterCountsLikeTheTsc) {
    const u64 counter = sceKernelGetProcessTimeCounter();
    const u64 tsc = sceKernelReadTsc();
    EXPECT_LE(counter, tsc);
    EXPECT_GE(sceKernelGetProcessTimeCounter(), counter);
}

TEST(TimeTest, CurrentCpuIsOneOfTheGamesCpus) {
    for (int i = 0; i < 100; ++i) {
        const s32 cpu = sceKernelGetCurrentCpu();
        EXPECT_GE(cpu, 0);
        EXPECT_LE(cpu, 6);
    }
}
