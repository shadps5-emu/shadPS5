// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  From shadPS4's time.cpp: sleeping, clock_gettime, clock_getres, gettimeofday,
//               the timezone and the process time. The process time counts on the steady clock
//               from the libraries' start, not on the TSC; the sleeps are shadPS4's
//               AccurateSleep, here. An unknown clock for clock_getres is EINVAL, where shadPS4
//               asserts. No TSC, time setting or local time conversion yet.
//   2026-12-06  As libkernel: the process time reads the process clock, which counts in
//               nanoseconds; sceKernelSleep sleeps the seconds themselves, not their microseconds;
//               sceKernelGettimeofday with no timeval is EFAULT; sleep sleeps at most INT_MAX
//               seconds and returns the rest; and _nanosleep is libkernel's only.
//   2026-12-07  The boot time clock, counted as the monotonic clock, and the process CPU time
//               clock; sceKernelSleep returns unsigned.
//   2026-12-08  the conversions between UTC and local time. They use the host's offsets at the
//               time converted, not at the current time, and a daylight saving offset of an hour.
//   2026-12-11  The TSC, as libkernel: sceKernelReadTsc, sceKernelGetTscFrequency and the process
//               time counter, which counts from the TSC at the libraries' start, and its
//               frequency. The host's TSC is scaled to the PS5's frequency, 1,594,023,850 Hz,
//               which both frequencies are, so games that time with it don't run at the host's
//               speed. The host's frequency is measured once, on first use.
//   2026-12-13  Registered as HLE exports, for the new linker.
//   2026-12-23  getrusage's times, by which the games' libc.prx has clock().
//   2026-12-26  The TSC's ratio is for the guest's own rdtsc too.
//   2026-12-28  sceKernelConvertLocaltimeToUtc as libc's mktime calls it, after shadPS4's #5848: it
//               takes tm_isdst and fills in a ProsperoKernelTimesec. The daylight saving time that
//               both conversions return is the timezone's, also while it isn't in effect.
//   2026-12-28  The time zone and its daylight saving time are settings, for everything that reads
//               them.
//   2026-12-29  The process time and its counter don't count while the game is paused, and a pause
//               doesn't interrupt a sleep.
//   2027-01-01  Only a raised exception interrupts a sleep, and one that can't return early goes on
//               after the handler.

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/interrupt.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

#ifdef _WIN64
#include <windows.h>
#else
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace Libraries::Kernel {

static std::chrono::system_clock::time_point network_boottime;
static std::chrono::steady_clock::time_point initial_uptime;
static u64 initial_tsc;

static u64 UptimeNs() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - initial_uptime)
                                .count());
}

static u64 HostTsc() {
    return __rdtsc();
}

// A clock without the time that the game was paused. It stands still meanwhile, for the emulator's
// own threads, and never goes back.
template <u64 (*Now)()>
class PausableClock {
public:
    u64 Get() const {
        for (;;) {
            const u64 current = state.load();
            if ((current & Stopped) != 0) {
                return current & ~Stopped;
            }
            const u64 time = Now() - current;
            // Read again if it was paused or resumed between the two.
            if (state.load() == current) {
                return time;
            }
        }
    }
    void Pause() {
        state = Get() | Stopped;
    }
    void Resume() {
        state = Now() - (state.load() & ~Stopped);
    }
    void Reset() {
        state = 0;
    }

private:
    static constexpr u64 Stopped = 1ULL << 63;
    // How long it was paused, or, while it is, Stopped and its time.
    std::atomic<u64> state;
};

static PausableClock<UptimeNs> process_uptime;
static PausableClock<HostTsc> process_tsc;

namespace {

#ifdef _WIN64
/// One waitable timer per thread, created on first use, closed on exit
/// Uses High-Res Timer so sleeps aren't rounded up
struct ThreadTimer {
    HANDLE handle{};

    HANDLE Get() {
        if (!handle) {
            handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_ALL_ACCESS);
            if (!handle) {
                handle = CreateWaitableTimerW(nullptr, FALSE, nullptr);
            }
        }
        return handle;
    }

    void Reset() {
        if (handle) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }

    ~ThreadTimer() {
        Reset();
    }
};
thread_local ThreadTimer thread_timer;
// For a sleep in an exception handler, which may have interrupted one.
thread_local ThreadTimer handler_timer;

// shadPS4's Common::AccurateSleep.
bool AccurateSleep(const std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   const bool interruptible) {
    const InterruptibleWait wait;
    const u32 interrupts = g_num_interrupts;
    const auto interrupted = [&] { return interruptible && g_num_interrupts != interrupts; };

    // Zero or negative sleeps is a yield, no timer.
    if (duration.count() <= 0) {
        SleepEx(0, true);
        if (remaining) {
            *remaining = std::chrono::nanoseconds(0);
        }
        return !interrupted();
    }

    const auto begin_sleep = std::chrono::high_resolution_clock::now();

    // Timer interval is in 100 ns units, sleep shorter than that becomes one unit instead of 0
    LARGE_INTEGER interval{
        .QuadPart = -1 * std::max<s64>(duration.count() / 100, 1),
    };
    auto& owned_timer = g_in_exception_handler ? handler_timer : thread_timer;
    HANDLE timer = owned_timer.Get();
    SetWaitableTimer(timer, &interval, 0, NULL, NULL, 0);
    DWORD ret;
    do {
        ret = WaitForSingleObjectEx(timer, INFINITE, true);
    } while (ret == WAIT_IO_COMPLETION && !interrupted());

    // After interrupted wait, timer is still armed, if fired later ends next sleep early.
    // Ends timer early so it can be recreated safely.
    if (ret != WAIT_OBJECT_0) {
        owned_timer.Reset();
    }

    if (remaining) {
        const auto end_sleep = std::chrono::high_resolution_clock::now();
        const auto sleep_time = end_sleep - begin_sleep;
        *remaining = duration > sleep_time ? duration - sleep_time : std::chrono::nanoseconds(0);
    }
    return ret == WAIT_OBJECT_0;
}
#else
// shadPS4's Common::AccurateSleep.
bool AccurateSleep(const std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   const bool interruptible) {
    const InterruptibleWait wait;
    const u32 interrupts = g_num_interrupts;
    timespec request = {
        .tv_sec = duration.count() / 1'000'000'000,
        .tv_nsec = duration.count() % 1'000'000'000,
    };
    timespec remain{};
    int ret;
    while ((ret = nanosleep(&request, &remain)) < 0 && errno == EINTR) {
        // Not for the emulator's pause, which isn't one of the game's signals.
        if (interruptible && g_num_interrupts != interrupts) {
            break;
        }
        request = remain;
        remain = {};
    }
    if (remaining) {
        *remaining = std::chrono::nanoseconds(remain.tv_sec * 1'000'000'000 + remain.tv_nsec);
    }
    return ret == 0 || errno != EINTR;
}
#endif

} // namespace

void PauseProcessTime() {
    process_uptime.Pause();
    process_tsc.Pause();
}

void ResumeProcessTime() {
    process_uptime.Resume();
    process_tsc.Resume();
}

// The process clock's nanoseconds.
// TODO: the TSC, as shadPS4 counts it.
static u64 ProcessTimeNs() {
    return process_uptime.Get();
}

// The host's TSC frequency: the median of three measurements against the steady clock.
static u64 MeasureHostTscFrequency() {
    using namespace std::chrono;
    std::array<u64, 3> samples{};
    for (auto& sample : samples) {
        const auto start = steady_clock::now();
        const u64 start_tsc = __rdtsc();
        std::this_thread::sleep_for(50ms);
        const u64 end_tsc = __rdtsc();
        const auto ns = duration_cast<nanoseconds>(steady_clock::now() - start).count();
        sample = static_cast<u64>(static_cast<double>(end_tsc - start_tsc) * 1e9 /
                                  static_cast<double>(ns));
    }
    std::ranges::sort(samples);
    return samples[1];
}

// The host's TSC to the PS5's, as a 32.32 fixed point ratio.
u64 TscMultiplier() {
    static const u64 multiplier = [] {
        const u64 host = MeasureHostTscFrequency();
        return ((PROSPERO_TSC_FREQUENCY << 32) + host / 2) / host;
    }();
    return multiplier;
}

static u64 ScaleTsc(u64 tsc) {
    const u64 multiplier = TscMultiplier();
#ifdef _MSC_VER
    u64 high;
    const u64 low = _umul128(tsc, multiplier, &high);
    return (high << 32) | (low >> 32);
#else
    return static_cast<u64>((static_cast<unsigned __int128>(tsc) * multiplier) >> 32);
#endif
}

u64 PS5_SYSV_ABI sceKernelReadTsc() {
    return ScaleTsc(__rdtsc());
}

u64 PS5_SYSV_ABI sceKernelGetTscFrequency() {
    return PROSPERO_TSC_FREQUENCY;
}

u64 PS5_SYSV_ABI sceKernelGetProcessTimeCounter() {
    return ScaleTsc(process_tsc.Get()) - ScaleTsc(initial_tsc);
}

u64 PS5_SYSV_ABI sceKernelGetProcessTimeCounterFrequency() {
    return PROSPERO_TSC_FREQUENCY;
}

u64 PS5_SYSV_ABI sceKernelGetProcessTime() {
    ProsperoKernelTimespec ts;
    posix_clock_gettime(PROSPERO_CLOCK_PROCTIME, &ts);
    return ts.tv_nsec / 1000 + ts.tv_sec * 1'000'000;
}

static s32 posix_nanosleep_impl(const ProsperoKernelTimespec* rqtp, ProsperoKernelTimespec* rmtp,
                                const bool interruptible) {
    if (!rqtp || rqtp->tv_sec < 0 || rqtp->tv_nsec < 0 || rqtp->tv_nsec >= 1'000'000'000) {
        SetPosixErrno(EINVAL);
        return -1;
    }
    const auto duration = std::chrono::nanoseconds(rqtp->tv_sec * 1'000'000'000 + rqtp->tv_nsec);
    std::chrono::nanoseconds remain;
    const auto uninterrupted = AccurateSleep(duration, &remain, interruptible);
    if (rmtp) {
        rmtp->tv_sec = remain.count() / 1'000'000'000;
        rmtp->tv_nsec = remain.count() % 1'000'000'000;
    }
    if (!uninterrupted) {
        SetPosixErrno(EINTR);
        return -1;
    }
    return 0;
}

s32 PS5_SYSV_ABI posix_nanosleep(const ProsperoKernelTimespec* rqtp, ProsperoKernelTimespec* rmtp) {
    return posix_nanosleep_impl(rqtp, rmtp, true);
}

s32 PS5_SYSV_ABI sceKernelNanosleep(const ProsperoKernelTimespec* rqtp,
                                    ProsperoKernelTimespec* rmtp) {
    if (const auto ret = posix_nanosleep_impl(rqtp, rmtp, false); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI posix_usleep(u32 microseconds) {
    const ProsperoKernelTimespec ts = {
        .tv_sec = microseconds / 1'000'000,
        .tv_nsec = (microseconds % 1'000'000) * 1'000,
    };
    return posix_nanosleep(&ts, nullptr);
}

s32 PS5_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    const ProsperoKernelTimespec ts = {
        .tv_sec = microseconds / 1'000'000,
        .tv_nsec = (microseconds % 1'000'000) * 1'000,
    };
    return sceKernelNanosleep(&ts, nullptr);
}

u32 PS5_SYSV_ABI posix_sleep(u32 seconds) {
    // As libc: at most INT_MAX seconds are slept, and the rest is returned as unslept.
    const u32 sleep_seconds = std::min<u32>(seconds, 0x7fffffff);
    const ProsperoKernelTimespec ts = {
        .tv_sec = sleep_seconds,
        .tv_nsec = 0,
    };
    ProsperoKernelTimespec rm;
    u32 unslept = 0;
    if (const auto ret = posix_nanosleep(&ts, &rm); ret < 0) {
        unslept = *__Error() == POSIX_EINTR
                      ? static_cast<u32>(rm.tv_sec) + (rm.tv_nsec == 0 ? 0 : 1)
                      : sleep_seconds;
    }
    return seconds - sleep_seconds + unslept;
}

u32 PS5_SYSV_ABI sceKernelSleep(u32 seconds) {
    const ProsperoKernelTimespec ts = {
        .tv_sec = seconds,
        .tv_nsec = 0,
    };
    return static_cast<u32>(sceKernelNanosleep(&ts, nullptr));
}

s32 PS5_SYSV_ABI posix_clock_gettime(u32 clock_id, ProsperoKernelTimespec* ts) {
    if (ts == nullptr) {
        SetPosixErrno(EFAULT);
        return -1;
    }

    if (clock_id == PROSPERO_CLOCK_PROCTIME) {
        const auto ns = ProcessTimeNs();
        ts->tv_sec = static_cast<s64>(ns / 1'000'000'000);
        ts->tv_nsec = static_cast<s64>(ns % 1'000'000'000);
        return 0;
    }
    if (clock_id == PROSPERO_CLOCK_EXT_NETWORK || clock_id == PROSPERO_CLOCK_EXT_DEBUG_NETWORK ||
        clock_id == PROSPERO_CLOCK_EXT_AD_NETWORK || clock_id == PROSPERO_CLOCK_EXT_RAW_NETWORK) {
        const auto current_time =
            network_boottime + (std::chrono::steady_clock::now() - initial_uptime);
        const auto epoch_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(current_time.time_since_epoch())
                .count();

        ts->tv_sec = epoch_ns / 1'000'000'000;
        ts->tv_nsec = epoch_ns % 1'000'000'000;
        return 0;
    }

#ifdef _WIN32
    static const auto FileTimeTo100Ns = [](FILETIME& ft) { return *reinterpret_cast<u64*>(&ft); };
    switch (clock_id) {
    case PROSPERO_CLOCK_REALTIME:
    case PROSPERO_CLOCK_REALTIME_PRECISE: {
        FILETIME ft;
        GetSystemTimePreciseAsFileTime(&ft);
        static constexpr u64 DeltaEpochIn100ns = 116444736000000000ULL;
        const u64 ns = FileTimeTo100Ns(ft) - DeltaEpochIn100ns;
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case PROSPERO_CLOCK_SECOND:
    case PROSPERO_CLOCK_REALTIME_FAST: {
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        static constexpr u64 DeltaEpochIn100ns = 116444736000000000ULL;
        const u64 ns = FileTimeTo100Ns(ft) - DeltaEpochIn100ns;
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case PROSPERO_CLOCK_UPTIME:
    case PROSPERO_CLOCK_UPTIME_PRECISE:
    case PROSPERO_CLOCK_MONOTONIC:
    case PROSPERO_CLOCK_MONOTONIC_PRECISE:
    case PROSPERO_CLOCK_UPTIME_FAST:
    case PROSPERO_CLOCK_MONOTONIC_FAST:
    case PROSPERO_CLOCK_BOOTTIME: {
        static LARGE_INTEGER pf = [] {
            LARGE_INTEGER res{};
            QueryPerformanceFrequency(&res);
            return res;
        }();

        LARGE_INTEGER pc{};
        if (!QueryPerformanceCounter(&pc)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        ts->tv_sec = pc.QuadPart / pf.QuadPart;
        ts->tv_nsec = ((pc.QuadPart % pf.QuadPart) * 1000'000'000) / pf.QuadPart;
        return 0;
    }
    case PROSPERO_CLOCK_THREAD_CPUTIME_ID: {
        FILETIME ct, et, kt, ut;
        if (!GetThreadTimes(GetCurrentThread(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(ut) + FileTimeTo100Ns(kt);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case PROSPERO_CLOCK_VIRTUAL: {
        FILETIME ct, et, kt, ut;
        if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(ut);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case PROSPERO_CLOCK_PROF: {
        FILETIME ct, et, kt, ut;
        if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(kt);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case PROSPERO_CLOCK_PROCESS_CPUTIME_ID: {
        FILETIME ct, et, kt, ut;
        if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(ut) + FileTimeTo100Ns(kt);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    default:
        SetPosixErrno(EFAULT);
        return -1;
    }
#else
    clockid_t pclock_id;
    switch (clock_id) {
    case PROSPERO_CLOCK_REALTIME:
    case PROSPERO_CLOCK_REALTIME_PRECISE:
        pclock_id = CLOCK_REALTIME;
        break;
    case PROSPERO_CLOCK_SECOND:
    case PROSPERO_CLOCK_REALTIME_FAST:
#ifdef CLOCK_REALTIME_COARSE
        pclock_id = CLOCK_REALTIME_COARSE;
#else
        pclock_id = CLOCK_REALTIME;
#endif
        break;
    case PROSPERO_CLOCK_UPTIME:
    case PROSPERO_CLOCK_UPTIME_PRECISE:
    case PROSPERO_CLOCK_MONOTONIC:
    case PROSPERO_CLOCK_MONOTONIC_PRECISE:
        pclock_id = CLOCK_MONOTONIC;
        break;
    case PROSPERO_CLOCK_UPTIME_FAST:
    case PROSPERO_CLOCK_MONOTONIC_FAST:
#ifdef CLOCK_MONOTONIC_COARSE
        pclock_id = CLOCK_MONOTONIC_COARSE;
#else
        pclock_id = CLOCK_MONOTONIC;
#endif
        break;
    case PROSPERO_CLOCK_THREAD_CPUTIME_ID:
        pclock_id = CLOCK_THREAD_CPUTIME_ID;
        break;
    case PROSPERO_CLOCK_PROCESS_CPUTIME_ID:
        pclock_id = CLOCK_PROCESS_CPUTIME_ID;
        break;
    case PROSPERO_CLOCK_BOOTTIME:
#ifdef CLOCK_BOOTTIME
        pclock_id = CLOCK_BOOTTIME;
#else
        pclock_id = CLOCK_MONOTONIC;
#endif
        break;
    case PROSPERO_CLOCK_VIRTUAL: {
        rusage ru;
        const auto res = getrusage(RUSAGE_SELF, &ru);
        if (res < 0) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        ts->tv_sec = ru.ru_utime.tv_sec;
        ts->tv_nsec = ru.ru_utime.tv_usec * 1000;
        return 0;
    }
    case PROSPERO_CLOCK_PROF: {
        rusage ru;
        const auto res = getrusage(RUSAGE_SELF, &ru);
        if (res < 0) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        ts->tv_sec = ru.ru_stime.tv_sec;
        ts->tv_nsec = ru.ru_stime.tv_usec * 1000;
        return 0;
    }
    default:
        SetPosixErrno(EFAULT);
        return -1;
    }

    timespec t{};
    const auto result = clock_gettime(pclock_id, &t);
    ts->tv_sec = t.tv_sec;
    ts->tv_nsec = t.tv_nsec;
    if (result < 0) {
        SetPosixErrno(errno);
        return -1;
    }
    return 0;
#endif
}

s32 PS5_SYSV_ABI sceKernelClockGettime(const u32 clock_id, ProsperoKernelTimespec* ts) {
    if (const auto ret = posix_clock_gettime(clock_id, ts); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI posix_getrusage(s32 who, ProsperoKernelRusage* usage) {
    if (who != PROSPERO_RUSAGE_CHILDREN && who != PROSPERO_RUSAGE_SELF &&
        who != PROSPERO_RUSAGE_THREAD) {
        SetPosixErrno(EINVAL);
        return -1;
    }
    if (usage == nullptr) {
        SetPosixErrno(EFAULT);
        return -1;
    }
    ProsperoKernelTimespec user{};
    ProsperoKernelTimespec system{};
    if (who == PROSPERO_RUSAGE_THREAD) {
        // All of a thread's time is as the user's.
        if (posix_clock_gettime(PROSPERO_CLOCK_THREAD_CPUTIME_ID, &user) != 0) {
            return -1;
        }
    } else if (who == PROSPERO_RUSAGE_SELF) {
        if (posix_clock_gettime(PROSPERO_CLOCK_VIRTUAL, &user) != 0 ||
            posix_clock_gettime(PROSPERO_CLOCK_PROF, &system) != 0) {
            return -1;
        }
    }
    // A game has no children.
    *usage = {.ru_utime = {user.tv_sec, user.tv_nsec / 1000},
              .ru_stime = {system.tv_sec, system.tv_nsec / 1000},
              .ru_others = {}};
    return 0;
}

s32 PS5_SYSV_ABI posix_clock_getres(u32 clock_id, ProsperoKernelTimespec* res) {
    if (res == nullptr) {
        SetPosixErrno(EFAULT);
        return -1;
    }

    if (clock_id == PROSPERO_CLOCK_EXT_NETWORK || clock_id == PROSPERO_CLOCK_EXT_DEBUG_NETWORK ||
        clock_id == PROSPERO_CLOCK_EXT_AD_NETWORK || clock_id == PROSPERO_CLOCK_EXT_RAW_NETWORK) {
        res->tv_sec = 0;
        res->tv_nsec = 1;
        return 0;
    }

#ifdef _WIN32
    switch (clock_id) {
    case PROSPERO_CLOCK_SECOND:
    case PROSPERO_CLOCK_REALTIME_FAST: {
        DWORD timeAdjustment;
        DWORD timeIncrement;
        BOOL isTimeAdjustmentDisabled;
        if (!GetSystemTimeAdjustment(&timeAdjustment, &timeIncrement, &isTimeAdjustmentDisabled)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        res->tv_sec = 0;
        res->tv_nsec = timeIncrement * 100;
        return 0;
    }
    case PROSPERO_CLOCK_REALTIME:
    case PROSPERO_CLOCK_REALTIME_PRECISE:
    case PROSPERO_CLOCK_UPTIME:
    case PROSPERO_CLOCK_UPTIME_PRECISE:
    case PROSPERO_CLOCK_MONOTONIC:
    case PROSPERO_CLOCK_MONOTONIC_PRECISE:
    case PROSPERO_CLOCK_UPTIME_FAST:
    case PROSPERO_CLOCK_MONOTONIC_FAST:
    case PROSPERO_CLOCK_BOOTTIME: {
        LARGE_INTEGER pf;
        if (!QueryPerformanceFrequency(&pf)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        res->tv_sec = 0;
        res->tv_nsec =
            std::max(static_cast<s32>((1000000000 + (pf.QuadPart >> 1)) / pf.QuadPart), 1);
        return 0;
    }
    default:
        LOG_ERROR(Lib_Kernel, "No resolution for clock {}", clock_id);
        SetPosixErrno(EINVAL);
        return -1;
    }
#else
    clockid_t pclock_id;
    switch (clock_id) {
    case PROSPERO_CLOCK_REALTIME:
    case PROSPERO_CLOCK_REALTIME_PRECISE:
        pclock_id = CLOCK_REALTIME;
        break;
    case PROSPERO_CLOCK_SECOND:
    case PROSPERO_CLOCK_REALTIME_FAST:
#ifdef CLOCK_REALTIME_COARSE
        pclock_id = CLOCK_REALTIME_COARSE;
#else
        pclock_id = CLOCK_REALTIME;
#endif
        break;
    case PROSPERO_CLOCK_UPTIME:
    case PROSPERO_CLOCK_UPTIME_PRECISE:
    case PROSPERO_CLOCK_MONOTONIC:
    case PROSPERO_CLOCK_MONOTONIC_PRECISE:
        pclock_id = CLOCK_MONOTONIC;
        break;
    case PROSPERO_CLOCK_UPTIME_FAST:
    case PROSPERO_CLOCK_MONOTONIC_FAST:
#ifdef CLOCK_MONOTONIC_COARSE
        pclock_id = CLOCK_MONOTONIC_COARSE;
#else
        pclock_id = CLOCK_MONOTONIC;
#endif
        break;
    case PROSPERO_CLOCK_BOOTTIME:
#ifdef CLOCK_BOOTTIME
        pclock_id = CLOCK_BOOTTIME;
#else
        pclock_id = CLOCK_MONOTONIC;
#endif
        break;
    default:
        LOG_ERROR(Lib_Kernel, "No resolution for clock {}", clock_id);
        SetPosixErrno(EINVAL);
        return -1;
    }

    timespec t{};
    const auto result = clock_getres(pclock_id, &t);
    res->tv_sec = t.tv_sec;
    res->tv_nsec = t.tv_nsec;
    if (result < 0) {
        SetPosixErrno(errno);
        return -1;
    }
    return 0;
#endif
}

s32 PS5_SYSV_ABI sceKernelClockGetres(const u32 clock_id, ProsperoKernelTimespec* res) {
    if (const auto ret = posix_clock_getres(clock_id, res); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return PROSPERO_OK;
}

namespace {

// The host's offsets at the UTC time.
LocalOffsets HostOffsets(s64 utc) {
    const auto t = static_cast<std::time_t>(utc);
    std::tm local{};
#ifdef _WIN64
    // One before 1970 has no local time here: it's standard time.
    if (localtime_s(&local, &t) != 0) {
        local.tm_isdst = 0;
    }
    _tzset();
    long west = 0;
    long dst_bias = 0;
    _get_timezone(&west);
    _get_dstbias(&dst_bias);
    const s64 dst = local.tm_isdst > 0 ? -static_cast<s64>(dst_bias) : 0;
    return {-static_cast<s64>(west), dst};
#else
    if (localtime_r(&t, &local) == nullptr) {
        return {};
    }
    const s64 dst = local.tm_isdst > 0 ? 3600 : 0;
    return {static_cast<s64>(local.tm_gmtoff) - dst, dst};
#endif
}

#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L
#define HAS_TIME_ZONES 1
// The time zone with the name, or null. The last one is kept, as games ask often.
const std::chrono::time_zone* FindTimeZone(const std::string& name) {
    static std::mutex mutex;
    static std::string last_name;
    static const std::chrono::time_zone* last_zone{};
    std::scoped_lock lock{mutex};
    if (name != last_name) {
        last_name = name;
        try {
            last_zone = std::chrono::locate_zone(name);
            LOG_INFO(Lib_Kernel, "The time zone is {}", name);
        } catch (const std::runtime_error& error) {
            last_zone = nullptr;
            LOG_ERROR(Lib_Kernel, "No time zone {}, the host's is used: {}", name, error.what());
        }
    }
    return last_zone;
}
#endif

// The offsets of the time zone in the settings.
LocalOffsets ZoneOffsets(s64 utc) {
    const std::string name = EmulatorSettings.GetTimeZone();
    if (name.empty()) {
        return HostOffsets(utc);
    }
#ifdef HAS_TIME_ZONES
    if (const auto* zone = FindTimeZone(name)) {
        const auto info = zone->get_info(std::chrono::sys_seconds{std::chrono::seconds{utc}});
        const s64 dst = std::chrono::seconds{info.save}.count();
        return {info.offset.count() - dst, dst};
    }
#else
    static std::once_flag once;
    std::call_once(once, [&] {
        LOG_ERROR(Lib_Kernel, "This build has no time zones, the host's is used and not {}", name);
    });
#endif
    return HostOffsets(utc);
}

} // namespace

LocalOffsets GetLocalOffsets(s64 utc) {
    LocalOffsets offsets = ZoneOffsets(utc);
    if (!EmulatorSettings.IsSummertimeAuto()) {
        offsets.dst = 0;
    }
    return offsets;
}

// The offsets now, in minutes.
static void FillTimezone(ProsperoKernelTimezone& tz) {
    const auto offsets = GetLocalOffsets(static_cast<s64>(std::time(nullptr)));
    tz.tz_minuteswest = static_cast<s32>(offsets.standard / 60);
    tz.tz_dsttime = static_cast<s32>(offsets.dst / 60);
}

s32 PS5_SYSV_ABI posix_gettimeofday(ProsperoKernelTimeval* tp, ProsperoKernelTimezone* tz) {
#ifdef _WIN64
    if (tp) {
        FILETIME filetime;
        GetSystemTimePreciseAsFileTime(&filetime);

        constexpr u64 UNIX_TIME_START = 0x295E9648864000;
        constexpr u64 TICKS_PER_SECOND = 1000000;

        u64 ticks = filetime.dwHighDateTime;
        ticks <<= 32;
        ticks |= filetime.dwLowDateTime;
        ticks /= 10;
        ticks -= UNIX_TIME_START;

        tp->tv_sec = ticks / TICKS_PER_SECOND;
        tp->tv_usec = ticks % TICKS_PER_SECOND;
    }
    if (tz) {
        FillTimezone(*tz);
    }
    return 0;
#else
    timeval tv;
    const auto ret = gettimeofday(&tv, nullptr);
    if (tp) {
        tp->tv_sec = tv.tv_sec;
        tp->tv_usec = tv.tv_usec;
    }
    if (tz) {
        FillTimezone(*tz);
    }
    if (ret < 0) {
        SetPosixErrno(errno);
        return -1;
    }
    return 0;
#endif
}

s32 PS5_SYSV_ABI sceKernelGettimeofday(ProsperoKernelTimeval* tp) {
    if (tp == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (const auto ret = posix_gettimeofday(tp, nullptr); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelGettimezone(ProsperoKernelTimezone* tz) {
    if (const auto ret = posix_gettimeofday(nullptr, tz); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return PROSPERO_OK;
}

namespace {

// The timezone's daylight saving time around the UTC time, also if it isn't in effect then.
s64 DaylightSaving(s64 utc) {
    constexpr s64 HalfYear = 182 * 86400;
    for (const s64 time : {utc, utc + HalfYear, utc - HalfYear}) {
        if (const s64 dst = GetLocalOffsets(time).dst; dst != 0) {
            return dst;
        }
    }
    return 0;
}

} // namespace

s32 PS5_SYSV_ABI sceKernelConvertUtcToLocaltime(s64 time, s64* local_time,
                                                ProsperoKernelTimesec* st, s32* dst_sec) {
    const auto offsets = GetLocalOffsets(time);
    if (local_time != nullptr) {
        *local_time = time + offsets.standard + offsets.dst;
    }
    if (st != nullptr) {
        st->t = time;
        st->west_sec = static_cast<u32>(offsets.standard);
        st->dst_sec = static_cast<u32>(offsets.dst);
    }
    if (dst_sec != nullptr) {
        *dst_sec = static_cast<s32>(DaylightSaving(time));
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelConvertLocaltimeToUtc(s64 local_time, s32 is_dst, s64* utc_time,
                                                ProsperoKernelTimesec* st, s32* dst_seconds) {
    const s64 standard_utc = local_time - GetLocalOffsets(local_time).standard;
    const s64 saving = DaylightSaving(standard_utc);
    const s64 dst_utc = standard_utc - saving;
    // When the clocks go back an hour is there twice, and is_dst says which it is. When they go
    // forward one is missing, which counts as standard time.
    const bool is_standard_valid = GetLocalOffsets(standard_utc).dst == 0;
    const bool is_dst_valid = saving != 0 && GetLocalOffsets(dst_utc).dst != 0;
    const bool use_dst = is_dst_valid && (!is_standard_valid || is_dst > 0);
    const s64 utc = use_dst ? dst_utc : standard_utc;
    if (utc_time != nullptr) {
        *utc_time = utc;
    }
    if (st != nullptr) {
        st->t = utc;
        st->west_sec = static_cast<u32>(GetLocalOffsets(utc).standard);
        st->dst_sec = static_cast<u32>(use_dst ? saving : 0);
    }
    // mktime takes this off for a time in winter that is_dst says is daylight saving time.
    if (dst_seconds != nullptr) {
        *dst_seconds = static_cast<s32>(saving);
    }
    return PROSPERO_OK;
}

void RegisterTime(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    auto& lib_posix = module.AddLibrary("libScePosix", 1, "libkernel");
    network_boottime = std::chrono::system_clock::now();
    initial_uptime = std::chrono::steady_clock::now();
    initial_tsc = __rdtsc();
    process_uptime.Reset();
    process_tsc.Reset();

    lib.Export<&posix_getrusage>("hHlZQUnlxSM");
    lib.Export<&posix_nanosleep>("NhpspxdjEKU");
    lib.Export<&posix_nanosleep>("yS8U2TGCe1A");
    lib_posix.Export<&posix_nanosleep>("yS8U2TGCe1A");
    lib.Export<&posix_usleep>("QcteRwbsnV0");
    lib_posix.Export<&posix_usleep>("QcteRwbsnV0");
    lib.Export<&posix_sleep>("0wu33hunNdE");
    lib_posix.Export<&posix_sleep>("0wu33hunNdE");
    lib.Export<&posix_clock_gettime>("lLMT9vJAck0");
    lib_posix.Export<&posix_clock_gettime>("lLMT9vJAck0");
    lib.Export<&posix_clock_getres>("smIj7eqzZE8");
    lib_posix.Export<&posix_clock_getres>("smIj7eqzZE8");
    lib.Export<&posix_gettimeofday>("n88vx3C5nW8");
    lib_posix.Export<&posix_gettimeofday>("n88vx3C5nW8");
    lib.Export<&sceKernelGetProcessTime>("4J2sUJmuHZQ");
    lib.Export<&sceKernelReadTsc>("-2IRUCO--PM");
    lib.Export<&sceKernelGetTscFrequency>("1j3S3n-tTW4");
    lib.Export<&sceKernelGetProcessTimeCounter>("fgxnMeTNUtY");
    lib.Export<&sceKernelGetProcessTimeCounterFrequency>("BNowx2l588E");
    lib.Export<&sceKernelNanosleep>("QvsZxomvUHs");
    lib.Export<&sceKernelUsleep>("1jfXLRVzisc");
    lib.Export<&sceKernelSleep>("-ZR+hG7aDHw");
    lib.Export<&sceKernelClockGettime>("QBi7HCK03hw");
    lib.Export<&sceKernelClockGetres>("wRYVA5Zolso");
    lib.Export<&sceKernelGettimeofday>("ejekcaNQNq0");
    lib.Export<&sceKernelGettimezone>("kOcnerypnQA");
    lib.Export<&sceKernelConvertUtcToLocaltime>("-o5uEDpN+oY");
    lib.Export<&sceKernelConvertLocaltimeToUtc>("0NTHN1NKONI");
}

} // namespace Libraries::Kernel
