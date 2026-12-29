// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  sceKernelSyncOnAddressWait*, a wait for a value in the game's memory to change, and
//               sceKernelSyncOnAddressWake. Unity's locks are made of them. The results are:
//               EAGAIN when the value isn't the  expected one, a timeout in microseconds that gets
//               the time left, and a wake that returns how many threads it woke.
//   2026-12-29  _umtx_op's waits and wakes, which Unity's PS5Util calls directly.

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <list>
#include <mutex>
#include <optional>

#include "common/logging/log.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

namespace {

struct AddressWaiter {
    VAddr address;
    BinarySemaphore sem{0};
    bool woken = false;
};

// The waiters by address, oldest first in each bucket. Addresses that share a bucket only share
// its lock. A waiter is on its thread's stack: it's touched with the lock held only, which its
// thread takes once more before it returns.
struct Bucket {
    std::mutex mutex;
    std::list<AddressWaiter*> waiters;
};

constexpr size_t NUM_BUCKETS = 256;
std::array<Bucket, NUM_BUCKETS> g_buckets;

// Nothing of a game's is in the first page: null, or a member of a null object.
constexpr VAddr FIRST_ADDRESS = 0x4000;

Bucket& BucketOf(VAddr address) {
    return g_buckets[((address >> 2) ^ (address >> 10) ^ (address >> 18)) % NUM_BUCKETS];
}

template <typename T>
T Load(VAddr address) {
    if (address % std::atomic_ref<T>::required_alignment == 0) {
        return std::atomic_ref<T>{*reinterpret_cast<T*>(address)}.load();
    }
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return value;
}

enum class WaitResult { Woken, Changed, TimedOut };

// Sleeps while the value at address is the expected one, until a wake or the timeout.
template <typename T>
WaitResult Sleep(VAddr address, T expected, std::optional<std::chrono::nanoseconds> timeout) {
    auto& bucket = BucketOf(address);
    AddressWaiter waiter{.address = address};
    std::unique_lock lock{bucket.mutex};
    // With the lock held: a thread that changes the value from here on wakes this one, as its wake
    // waits for the lock.
    if (Load<T>(address) != expected) {
        return WaitResult::Changed;
    }
    const auto it = bucket.waiters.insert(bucket.waiters.end(), &waiter);
    lock.unlock();

    if (!timeout) {
        waiter.sem.acquire();
        lock.lock();
        return WaitResult::Woken;
    }
    waiter.sem.try_acquire_for(*timeout);
    lock.lock();
    if (!waiter.woken) {
        bucket.waiters.erase(it);
        return WaitResult::TimedOut;
    }
    return WaitResult::Woken;
}

// Wakes up to limit of the threads waiting on address, oldest first.
s32 Wake(VAddr address, s32 limit) {
    auto& bucket = BucketOf(address);
    std::scoped_lock lock{bucket.mutex};
    s32 woken = 0;
    for (auto it = bucket.waiters.begin(); it != bucket.waiters.end() && woken < limit;) {
        auto* waiter = *it;
        if (waiter->address != address) {
            ++it;
            continue;
        }
        it = bucket.waiters.erase(it);
        waiter->woken = true;
        waiter->sem.release();
        woken++;
    }
    return woken;
}

template <typename T>
s32 WaitOnAddress(const void* ptr, T expected, u32* timeout) {
    using namespace std::chrono;
    const auto address = reinterpret_cast<VAddr>(ptr);
    if (address < FIRST_ADDRESS) {
        LOG_ERROR(Lib_Kernel, "No value at {:#x}", address);
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (timeout != nullptr && *timeout == 0) {
        return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    }

    const auto start = steady_clock::now();
    const auto result =
        Sleep<T>(address, expected,
                 timeout ? std::optional<nanoseconds>{microseconds{*timeout}} : std::nullopt);
    if (result == WaitResult::Changed) {
        return PROSPERO_KERNEL_ERROR_EAGAIN;
    }
    if (timeout == nullptr) {
        return PROSPERO_OK;
    }
    if (result == WaitResult::TimedOut) {
        *timeout = 0;
        return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    }
    const auto elapsed = duration_cast<microseconds>(steady_clock::now() - start).count();
    *timeout = elapsed < *timeout ? *timeout - static_cast<u32>(elapsed) : 0;
    return PROSPERO_OK;
}

// FreeBSD's sys/umtx.h.
enum class UmtxOp : s32 {
    Wait = 2,
    Wake = 3,
    WaitUint = 11,
    WaitUintPrivate = 15,
    WakePrivate = 16,
    NwakePrivate = 21,
};

struct UmtxTime {
    ProsperoKernelTimespec timeout;
    u32 flags;
    u32 clock_id;
};

constexpr u32 UMTX_ABSTIME = 1;

s32 UmtxError(s32 error) {
    SetPosixErrno(error);
    return -1;
}

template <typename T>
s32 UmtxWait(VAddr address, u64 value, u64 time_size, const void* time) {
    using namespace std::chrono;
    std::optional<nanoseconds> timeout;
    if (time != nullptr) {
        // A timespec, or with a bigger size one with its flags and clock.
        UmtxTime wait{};
        std::memcpy(&wait, time,
                    time_size > sizeof(ProsperoKernelTimespec) ? sizeof(UmtxTime)
                                                               : sizeof(ProsperoKernelTimespec));
        if (wait.timeout.tv_sec < 0 || wait.timeout.tv_nsec < 0 ||
            wait.timeout.tv_nsec >= 1'000'000'000) {
            return UmtxError(EINVAL);
        }
        if ((wait.flags & UMTX_ABSTIME) != 0) {
            ProsperoKernelTimespec now{};
            if (posix_clock_gettime(wait.clock_id, &now) != 0) {
                return -1;
            }
            wait.timeout.tv_sec -= now.tv_sec;
            wait.timeout.tv_nsec -= now.tv_nsec;
        }
        constexpr s64 LONGEST = 365 * 24 * 60 * 60;
        timeout =
            seconds{std::min(wait.timeout.tv_sec, LONGEST)} + nanoseconds{wait.timeout.tv_nsec};
        if (*timeout < nanoseconds::zero()) {
            timeout = nanoseconds::zero();
        }
    }
    // A value that isn't the expected one is no error here.
    if (Sleep<T>(address, static_cast<T>(value), timeout) == WaitResult::TimedOut) {
        return UmtxError(ETIMEDOUT);
    }
    return 0;
}

s32 UmtxWakeLimit(u64 count) {
    // As in the kernel's loop, at least one.
    return std::max(static_cast<s32>(count), 1);
}

} // namespace

s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait(const void* address, u32 expected, u32* timeout,
                                            [[maybe_unused]] const char* name) {
    return WaitOnAddress<u32>(address, expected, timeout);
}

s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait8(const void* address, u8 expected, u32* timeout,
                                             [[maybe_unused]] const char* name) {
    return WaitOnAddress<u8>(address, expected, timeout);
}

s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait16(const void* address, u16 expected, u32* timeout,
                                              [[maybe_unused]] const char* name) {
    return WaitOnAddress<u16>(address, expected, timeout);
}

s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait32(const void* address, u32 expected, u32* timeout,
                                              [[maybe_unused]] const char* name) {
    return WaitOnAddress<u32>(address, expected, timeout);
}

s32 PS5_SYSV_ABI sceKernelSyncOnAddressWait64(const void* address, u64 expected, u32* timeout,
                                              [[maybe_unused]] const char* name) {
    return WaitOnAddress<u64>(address, expected, timeout);
}

s32 PS5_SYSV_ABI sceKernelSyncOnAddressWake(const void* ptr, s32 count) {
    // A count of 0 or less wakes one, as on the PS5.
    return Wake(reinterpret_cast<VAddr>(ptr), count > 0 ? count : 1);
}

s32 PS5_SYSV_ABI _umtx_op(void* obj, s32 op, u64 value, void* uaddr, void* uaddr2) {
    const auto address = reinterpret_cast<VAddr>(obj);
    if (address < FIRST_ADDRESS) {
        LOG_ERROR(Lib_Kernel, "No value at {:#x}, op = {}", address, op);
        return UmtxError(EFAULT);
    }
    switch (static_cast<UmtxOp>(op)) {
    case UmtxOp::Wait:
        return UmtxWait<u64>(address, value, reinterpret_cast<u64>(uaddr), uaddr2);
    case UmtxOp::WaitUint:
    case UmtxOp::WaitUintPrivate:
        return UmtxWait<u32>(address, value, reinterpret_cast<u64>(uaddr), uaddr2);
    case UmtxOp::Wake:
    case UmtxOp::WakePrivate:
        Wake(address, UmtxWakeLimit(value));
        return 0;
    case UmtxOp::NwakePrivate: {
        // An array of value addresses, whose waiters all wake.
        const auto* addresses = static_cast<const VAddr*>(obj);
        for (u64 i = 0; i < value; i++) {
            Wake(addresses[i], std::numeric_limits<s32>::max());
        }
        return 0;
    }
    default:
        // TODO: the kernel's mutexes, condition variables, locks and semaphores.
        LOG_ERROR(Lib_Kernel, "Unsupported op = {}, obj = {}, value = {:#x}", op, obj, value);
        return UmtxError(EINVAL);
    }
}

void ResetSyncOnAddress() {
    for (auto& bucket : g_buckets) {
        std::scoped_lock lock{bucket.mutex};
        for (auto* waiter : bucket.waiters) {
            waiter->woken = true;
            waiter->sem.release();
        }
        bucket.waiters.clear();
    }
}

void RegisterSyncOnAddress(HleModuleDefinition& module) {
    // Games import them from a library of their own, which is part of the symbol looked up.
    for (const char* name : {"libkernel_sync_on_address", "libkernel"}) {
        auto& lib = module.AddLibrary(name, 1, "libkernel");
        lib.Export<&sceKernelSyncOnAddressWait>("Hc4CaR6JBL0");
        lib.Export<&sceKernelSyncOnAddressWait8>("dFym5b41JLU");
        lib.Export<&sceKernelSyncOnAddressWait16>("XgVs4jRehcY");
        lib.Export<&sceKernelSyncOnAddressWait32>("B2n8aDorSH4");
        lib.Export<&sceKernelSyncOnAddressWait64>("PZQhiiLXRFs");
        lib.Export<&sceKernelSyncOnAddressWake>("q2y-wDIVWZA");
    }
    module.AddLibrary("libkernel", 1, "libkernel").Export<&_umtx_op>("04AjkP0jO9U");
}

} // namespace Libraries::Kernel
