// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-15  From shadps5test's semaphore.cpp, from shadPS4's: the kernel semaphores
//               (sceKernel*Sema), without the POSIX ones yet. A semaphore is held by whoever
//               waits on it, so deleting it while a thread waits doesn't free it under that
//               thread (shadPS4 guards the same with a lock per slot), and handles start at 1.
//               As in PS5, a count below 1 or past the semaphore's maximum is EINVAL for waits
//               and polls, a cancel past the maximum is EINVAL, a null handle pointer or an
//               option parameter is EINVAL, and a wait's remaining time doesn't go below 0.
//               ResetSemaphores clears them between games.
//   2026-12-15  From shadPS4's fix for deleting a semaphore in use (04d96a9), which holding the
//               semaphore already covers here: a wait, signal or cancel that found the semaphore
//               just before it was deleted returns ESRCH, as its handle does, instead of waiting on
//               a semaphore nobody can signal (in shadPS4, that late waiter also keeps the delete
//               from returning).

#include <atomic>
#include <chrono>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

class ProsperoSem {
public:
    ProsperoSem(s32 init_count, s32 max_count, std::string_view name, bool is_fifo)
        : name{name}, token_count{init_count}, max_count{max_count}, init_count{init_count},
          is_fifo{is_fifo} {}
    ~ProsperoSem() = default;

    s32 Wait(bool can_block, s32 need_count, u32* timeout) {
        std::unique_lock lk{mutex};
        // Found just before it was deleted: gone, as its handle is.
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        if (need_count < 1 || need_count > max_count) {
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        if (token_count >= need_count) {
            token_count -= need_count;
            return PROSPERO_OK;
        }
        if (!can_block) {
            return PROSPERO_KERNEL_ERROR_EBUSY;
        }

        if (timeout && *timeout == 0) {
            return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
        }

        // Create waiting thread object and add it into the list of waiters.
        WaitingThread waiter{need_count, is_fifo};
        const auto it = AddWaiter(&waiter);

        // Perform the wait.
        const s32 result = waiter.Wait(lk, timeout);
        if (result == PROSPERO_KERNEL_ERROR_ETIMEDOUT) {
            wait_list.erase(it);
        }
        return result;
    }

    s32 Signal(s32 signal_count) {
        std::scoped_lock lk{mutex};
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        if (token_count + signal_count > max_count) {
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        token_count += signal_count;

        // Wake up threads in order of priority.
        for (auto it = wait_list.begin(); it != wait_list.end();) {
            auto* waiter = *it;
            if (waiter->need_count > token_count) {
                ++it;
                continue;
            }
            it = wait_list.erase(it);
            token_count -= waiter->need_count;
            waiter->was_signaled = true;
            waiter->sem.release();
        }

        return PROSPERO_OK;
    }

    s32 Cancel(s32 set_count, s32* num_waiters) {
        std::scoped_lock lk{mutex};
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        if (set_count > max_count) {
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        if (num_waiters) {
            *num_waiters = static_cast<s32>(wait_list.size());
        }
        for (auto* waiter : wait_list) {
            waiter->was_canceled = true;
            waiter->sem.release();
        }
        wait_list.clear();
        token_count = set_count < 0 ? init_count : set_count;
        return PROSPERO_OK;
    }

    void Delete() {
        std::scoped_lock lk{mutex};
        is_deleted = true;
        for (auto* waiter : wait_list) {
            waiter->was_deleted = true;
            waiter->sem.release();
        }
        wait_list.clear();
    }

public:
    struct WaitingThread {
        BinarySemaphore sem;
        u32 priority;
        s32 need_count;
        std::string thr_name;
        bool was_signaled{};
        bool was_deleted{};
        bool was_canceled{};

        explicit WaitingThread(s32 need_count, bool is_fifo)
            : sem{0}, priority{0}, need_count{need_count} {
            // Retrieve calling thread priority for sorting into waiting threads list.
            if (!is_fifo) {
                priority = g_curthread->attr.prio;
            }

            thr_name = g_curthread->name;
        }

        [[nodiscard]] s32 GetResult() const {
            if (was_signaled) {
                return PROSPERO_OK;
            }
            if (was_deleted) {
                return PROSPERO_KERNEL_ERROR_EACCES;
            }
            if (was_canceled) {
                return PROSPERO_KERNEL_ERROR_ECANCELED;
            }
            return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
        }

        s32 Wait(std::unique_lock<std::mutex>& lk, u32* timeout) {
            lk.unlock();
            if (!timeout) {
                // Wait indefinitely until we are woken up.
                sem.acquire();
                lk.lock();
            } else {
                // Wait until timeout runs out, recording how much remaining time there was.
                const auto start = std::chrono::high_resolution_clock::now();
                sem.try_acquire_for(std::chrono::microseconds(*timeout));
                const auto end = std::chrono::high_resolution_clock::now();
                const auto time =
                    std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
                lk.lock();
                if (was_signaled && static_cast<u64>(time) < *timeout) {
                    *timeout -= static_cast<u32>(time);
                } else {
                    *timeout = 0;
                }
            }
            return GetResult();
        }
    };

    using WaitList = std::list<WaitingThread*>;

    WaitList::iterator AddWaiter(WaitingThread* waiter) {
        // Insert at the end of the list for FIFO order.
        if (is_fifo) {
            wait_list.push_back(waiter);
            return --wait_list.end();
        }
        // Find the first with lower priority (greater number) than us and insert right before it.
        auto it = wait_list.begin();
        while (it != wait_list.end() && (*it)->priority <= waiter->priority) {
            ++it;
        }
        return wait_list.insert(it, waiter);
    }

    WaitList wait_list;
    std::string name;
    std::atomic<s32> token_count;
    std::mutex mutex;
    s32 max_count;
    s32 init_count;
    bool is_fifo;
    bool is_deleted{};
};

static constexpr u32 MAX_PROSPERO_SEMAPHORES = std::numeric_limits<u16>::max();

namespace {

// The semaphores by handle: slot handle - 1. Callers take a reference, so a semaphore lives
// until its last waiter leaves.
std::mutex g_sems_mutex;
std::vector<std::shared_ptr<ProsperoSem>> g_sems;

std::shared_ptr<ProsperoSem> FindSem(ProsperoKernelSema sem) {
    std::scoped_lock lk{g_sems_mutex};
    if (sem == 0 || sem > g_sems.size()) {
        return nullptr;
    }
    return g_sems[sem - 1];
}

} // namespace

s32 PS5_SYSV_ABI sceKernelCreateSema(ProsperoKernelSema* sem, const char* pName, u32 attr,
                                     s32 initCount, s32 maxCount, const void* pOptParam) {
    if (pOptParam || !sem || !pName || attr > 2 || initCount < 0 || maxCount <= 0 ||
        initCount > maxCount) {
        LOG_ERROR(Lib_Kernel, "Semaphore creation parameters are invalid!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    auto created = std::make_shared<ProsperoSem>(initCount, maxCount, pName, attr == 1);
    std::scoped_lock lk{g_sems_mutex};
    for (size_t i = 0; i < g_sems.size(); i++) {
        if (!g_sems[i]) {
            g_sems[i] = std::move(created);
            *sem = static_cast<ProsperoKernelSema>(i + 1);
            return PROSPERO_OK;
        }
    }
    if (g_sems.size() >= MAX_PROSPERO_SEMAPHORES) {
        LOG_ERROR(Lib_Kernel, "No room for semaphore {}", pName);
        return PROSPERO_KERNEL_ERROR_EAGAIN;
    }
    g_sems.push_back(std::move(created));
    *sem = static_cast<ProsperoKernelSema>(g_sems.size());
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelWaitSema(ProsperoKernelSema sem, s32 needCount, u32* pTimeout) {
    const auto found = FindSem(sem);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    return found->Wait(true, needCount, pTimeout);
}

s32 PS5_SYSV_ABI sceKernelSignalSema(ProsperoKernelSema sem, s32 signalCount) {
    const auto found = FindSem(sem);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    return found->Signal(signalCount);
}

s32 PS5_SYSV_ABI sceKernelPollSema(ProsperoKernelSema sem, s32 needCount) {
    const auto found = FindSem(sem);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    return found->Wait(false, needCount, nullptr);
}

s32 PS5_SYSV_ABI sceKernelCancelSema(ProsperoKernelSema sem, s32 setCount, s32* pNumWaitThreads) {
    const auto found = FindSem(sem);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    return found->Cancel(setCount, pNumWaitThreads);
}

s32 PS5_SYSV_ABI sceKernelDeleteSema(ProsperoKernelSema sem) {
    std::shared_ptr<ProsperoSem> found;
    {
        std::scoped_lock lk{g_sems_mutex};
        if (sem == 0 || sem > g_sems.size() || !g_sems[sem - 1]) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        found = std::move(g_sems[sem - 1]);
    }
    found->Delete();
    return PROSPERO_OK;
}

void ResetSemaphores() {
    std::scoped_lock lk{g_sems_mutex};
    for (auto& sem : g_sems) {
        if (sem) {
            sem->Delete();
        }
    }
    g_sems.clear();
}

void RegisterSemaphore(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&sceKernelCreateSema>("188x57JYp0g");
    lib.Export<&sceKernelWaitSema>("Zxa0VhQVTsk");
    lib.Export<&sceKernelSignalSema>("4czppHBiriw");
    lib.Export<&sceKernelPollSema>("12wOHk8ywb0");
    lib.Export<&sceKernelCancelSema>("4DM06U2BNEY");
    lib.Export<&sceKernelDeleteSema>("R1Jvn8bSCW8");
}

} // namespace Libraries::Kernel
