// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  sceKernelSyncOnAddressWait*, a wait for a value in the game's memory to change, and
//               sceKernelSyncOnAddressWake. Unity's locks are made of them. The results are:
//               EAGAIN when the value isn't the  expected one, a timeout in microseconds that gets
//               the time left, and a wake that returns how many threads it woke.

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <list>
#include <mutex>

#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/threads/pthread.h"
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

// Sleeps while the value at address is the expected one, until a wake or the timeout.
template <typename T>
s32 WaitOnAddress(const void* ptr, T expected, u32* timeout) {
    const auto address = reinterpret_cast<VAddr>(ptr);
    if (address < FIRST_ADDRESS) {
        LOG_ERROR(Lib_Kernel, "No value at {:#x}", address);
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (timeout != nullptr && *timeout == 0) {
        return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    }

    auto& bucket = BucketOf(address);
    AddressWaiter waiter{.address = address};
    std::unique_lock lock{bucket.mutex};
    // With the lock held: a thread that changes the value from here on wakes this one, as its wake
    // waits for the lock.
    if (Load<T>(address) != expected) {
        return PROSPERO_KERNEL_ERROR_EAGAIN;
    }
    const auto it = bucket.waiters.insert(bucket.waiters.end(), &waiter);
    lock.unlock();

    if (timeout == nullptr) {
        waiter.sem.acquire();
        lock.lock();
        return PROSPERO_OK;
    }

    using namespace std::chrono;
    const auto start = steady_clock::now();
    waiter.sem.try_acquire_for(microseconds{*timeout});
    const auto elapsed = duration_cast<microseconds>(steady_clock::now() - start).count();
    lock.lock();
    if (!waiter.woken) {
        bucket.waiters.erase(it);
        *timeout = 0;
        return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    }
    *timeout = elapsed < *timeout ? *timeout - static_cast<u32>(elapsed) : 0;
    return PROSPERO_OK;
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
    const auto address = reinterpret_cast<VAddr>(ptr);
    // A count of 0 or less wakes one, as on the PS5.
    const s32 limit = count > 0 ? count : 1;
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
}

} // namespace Libraries::Kernel
