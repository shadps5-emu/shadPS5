// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  From shadPS4's time.h: ProsperoKernelTimespec only. No clocks or time functions
//               yet.
//   2026-11-25  The timeval and timezone, the clocks, and the sleep and clock functions. No TSC,
//               time setting or local time conversion yet.
//   2026-12-07  The boot time and process CPU time clocks.
//   2026-12-08  The local time conversions.
//   2026-12-11  The TSC and the process time counter, at the PS5's TSC frequency.
//   2026-12-13  RegisterTime takes the HLE module definition, for the new linker.
//   2026-12-23  getrusage and its result.
//   2026-12-26  TscMultiplier.

#pragma once

#include <chrono>
#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

struct ProsperoKernelTimeval {
    s64 tv_sec;
    s64 tv_usec;
};

struct ProsperoKernelTimezone {
    s32 tz_minuteswest;
    s32 tz_dsttime;
};

struct ProsperoKernelTimesec {
    s64 t;
    u32 west_sec;
    u32 dst_sec;
};

struct ProsperoKernelTimespec {
    s64 tv_sec;
    s64 tv_nsec;

    std::chrono::system_clock::time_point TimePoint() const noexcept {
        using namespace std::chrono;
        const auto duration =
            duration_cast<system_clock::duration>(seconds{tv_sec} + nanoseconds{tv_nsec});
        return system_clock::time_point{duration};
    }
};

// getrusage's result. Only the times are counted.
struct ProsperoKernelRusage {
    ProsperoKernelTimeval ru_utime;
    ProsperoKernelTimeval ru_stime;
    s64 ru_others[14];
};
static_assert(sizeof(ProsperoKernelRusage) == 0x90);

constexpr s32 PROSPERO_RUSAGE_CHILDREN = -1;
constexpr s32 PROSPERO_RUSAGE_SELF = 0;
constexpr s32 PROSPERO_RUSAGE_THREAD = 1;

constexpr int PROSPERO_CLOCK_REALTIME = 0;
constexpr int PROSPERO_CLOCK_VIRTUAL = 1;
constexpr int PROSPERO_CLOCK_PROF = 2;
constexpr int PROSPERO_CLOCK_MONOTONIC = 4;
constexpr int PROSPERO_CLOCK_UPTIME = 5;
constexpr int PROSPERO_CLOCK_UPTIME_PRECISE = 7;
constexpr int PROSPERO_CLOCK_UPTIME_FAST = 8;
constexpr int PROSPERO_CLOCK_REALTIME_PRECISE = 9;
constexpr int PROSPERO_CLOCK_REALTIME_FAST = 10;
constexpr int PROSPERO_CLOCK_MONOTONIC_PRECISE = 11;
constexpr int PROSPERO_CLOCK_MONOTONIC_FAST = 12;
constexpr int PROSPERO_CLOCK_SECOND = 13;
constexpr int PROSPERO_CLOCK_THREAD_CPUTIME_ID = 14;
constexpr int PROSPERO_CLOCK_PROCTIME = 15;
constexpr int PROSPERO_CLOCK_EXT_NETWORK = 16;
constexpr int PROSPERO_CLOCK_EXT_DEBUG_NETWORK = 17;
constexpr int PROSPERO_CLOCK_EXT_AD_NETWORK = 18;
constexpr int PROSPERO_CLOCK_EXT_RAW_NETWORK = 19;
constexpr int PROSPERO_CLOCK_BOOTTIME = 20;
constexpr int PROSPERO_CLOCK_PROCESS_CPUTIME_ID = 21;

// The PS5's TSC frequency, which the TSC and the process time counter count at.
constexpr u64 PROSPERO_TSC_FREQUENCY = 1'594'023'850;
// The ratio of that to the host's, as 32.32 fixed point. Measured on first use.
u64 TscMultiplier();

/// How far local time is from UTC, in seconds, in the console's time zone.
struct LocalOffsets {
    s64 standard; // East of UTC, without daylight saving time
    s64 dst;      // Daylight saving time, if it's in effect
};

/// The offsets at a UTC time.
LocalOffsets GetLocalOffsets(s64 utc);

/// Stops the process time and its counter while the emulator has the game paused. The other clocks
/// go on.
void PauseProcessTime();
void ResumeProcessTime();

u64 PS5_SYSV_ABI sceKernelGetProcessTime();
u64 PS5_SYSV_ABI sceKernelReadTsc();
u64 PS5_SYSV_ABI sceKernelGetTscFrequency();
u64 PS5_SYSV_ABI sceKernelGetProcessTimeCounter();
u64 PS5_SYSV_ABI sceKernelGetProcessTimeCounterFrequency();
s32 PS5_SYSV_ABI sceKernelClockGettime(u32 clock_id, ProsperoKernelTimespec* tp);
s32 PS5_SYSV_ABI sceKernelGettimezone(ProsperoKernelTimezone* tz);
s32 PS5_SYSV_ABI sceKernelUsleep(u32 microseconds);
s32 PS5_SYSV_ABI sceKernelConvertUtcToLocaltime(s64 time, s64* local_time,
                                                ProsperoKernelTimesec* st, s32* dst_sec);
s32 PS5_SYSV_ABI sceKernelConvertLocaltimeToUtc(s64 local_time, s32 is_dst, s64* utc_time,
                                                ProsperoKernelTimesec* st, s32* dst_seconds);
s32 PS5_SYSV_ABI posix_clock_gettime(u32 clock_id, ProsperoKernelTimespec* ts);
s32 PS5_SYSV_ABI posix_getrusage(s32 who, ProsperoKernelRusage* usage);

void RegisterTime(HleModuleDefinition& module);

} // namespace Libraries::Kernel
