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
//   2026-12-22  The pthread semaphores: scePthreadSem* and sem_*, with shadPS4's exports, but
//               laid out in the game's memory as in PS5's libkernel, where shadPS4 has a pointer to
//               a host object: one that was never made is EINVAL and not followed, and one made
//               again without being destroyed leaves nothing behind. Without cancellation yet.
//   2026-12-22  sceKernelCreateSema writes the handle as 64 bits, as PS5's libkernel does, and the
//               others take its lower 32.
//   2026-12-22  sceKernelOpenSema and sceKernelCloseSema, as the event flags have them, and
//               sem_open, sem_close and sem_unlink as PS5's libkernel has them, with the files it
//               keeps in /tmp kept here.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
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

    // Not once it is deleted, when only opened handles are left.
    bool IsNamed(std::string_view other) {
        std::scoped_lock lk{mutex};
        return !is_deleted && name == other;
    }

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
struct SemHandle {
    std::shared_ptr<ProsperoSem> sem;
    // From sceKernelOpenSema.
    bool is_opened{};
};
std::mutex g_sems_mutex;
std::vector<SemHandle> g_sems;

// With g_sems_mutex.
s32 AddSemHandle(SemHandle&& added, ProsperoKernelSema* sem) {
    auto slot = std::ranges::find(g_sems, nullptr, &SemHandle::sem);
    if (slot == g_sems.end()) {
        if (g_sems.size() >= MAX_PROSPERO_SEMAPHORES) {
            LOG_ERROR(Lib_Kernel, "No room for another semaphore");
            return PROSPERO_KERNEL_ERROR_EAGAIN;
        }
        slot = g_sems.emplace(g_sems.end());
    }
    *slot = std::move(added);
    *sem = static_cast<ProsperoKernelSema>(slot - g_sems.begin()) + 1;
    return PROSPERO_OK;
}

std::shared_ptr<ProsperoSem> FindSem(ProsperoKernelSema sem) {
    const u32 handle = static_cast<u32>(sem);
    std::scoped_lock lk{g_sems_mutex};
    if (handle == 0 || handle > g_sems.size()) {
        return nullptr;
    }
    return g_sems[handle - 1].sem;
}

} // namespace

static void ResetPthreadSemWaiters();
static void ResetNamedSems();

s32 PS5_SYSV_ABI sceKernelCreateSema(ProsperoKernelSema* sem, const char* pName, u32 attr,
                                     s32 initCount, s32 maxCount, const void* pOptParam) {
    if (pOptParam || !sem || !pName || attr > 2 || initCount < 0 || maxCount <= 0 ||
        initCount > maxCount) {
        LOG_ERROR(Lib_Kernel, "Semaphore creation parameters are invalid!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    auto created = std::make_shared<ProsperoSem>(initCount, maxCount, pName, attr == 1);
    std::scoped_lock lk{g_sems_mutex};
    return AddSemHandle({.sem = std::move(created)}, sem);
}

// Another handle for the game's semaphore with this name. As with the event flags, what the kernel
// looks for and answers isn't known.
s32 PS5_SYSV_ABI sceKernelOpenSema(ProsperoKernelSema* sem, const char* pName) {
    if (sem == nullptr || pName == nullptr) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    std::scoped_lock lk{g_sems_mutex};
    const auto found = std::ranges::find_if(
        g_sems, [&](const SemHandle& handle) { return handle.sem && handle.sem->IsNamed(pName); });
    if (found == g_sems.end()) {
        LOG_ERROR(Lib_Kernel, "No semaphore is named {}", pName);
        return PROSPERO_KERNEL_ERROR_ENOENT;
    }
    return AddSemHandle({.sem = found->sem, .is_opened = true}, sem);
}

s32 PS5_SYSV_ABI sceKernelCloseSema(ProsperoKernelSema sem) {
    const u32 handle = static_cast<u32>(sem);
    std::scoped_lock lk{g_sems_mutex};
    if (handle == 0 || handle > g_sems.size() || !g_sems[handle - 1].is_opened) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    g_sems[handle - 1] = {};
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
        const u32 handle = static_cast<u32>(sem);
        std::scoped_lock lk{g_sems_mutex};
        if (handle == 0 || handle > g_sems.size() || !g_sems[handle - 1].sem) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        found = std::move(g_sems[handle - 1].sem);
        g_sems[handle - 1] = {};
    }
    found->Delete();
    return PROSPERO_OK;
}

void ResetSemaphores() {
    std::scoped_lock lk{g_sems_mutex};
    for (auto& handle : g_sems) {
        if (handle.sem) {
            handle.sem->Delete();
        }
    }
    g_sems.clear();
    ResetNamedSems();
    ResetPthreadSemWaiters();
}

// The pthread semaphores: scePthreadSem* return POSIX errors, which their exports turn into
// PROSPERO ones, and sem_* return -1. Both set errno.

static constexpr u16 SEM_MAGIC = 0x736D;
static constexpr s16 SEM_UNNAMED = -1;
static constexpr u32 SEM_PSHARED = 1;
// Made by sem_open, and closed instead of destroyed.
static constexpr u32 SEM_NAMED = 2;

namespace {

// A thread waiting for a semaphore's count, as the kernel would hold it: by the semaphore's
// address alone, so the game may free a semaphore as soon as its last wait returns.
struct SemWaiter {
    const PthreadSem* key;
    BinarySemaphore wake{0};
    bool is_woken{};
};

// Taken by a waiter around its last look at the count, and by a post after raising it, so that
// no post falls between that look and the sleep.
std::mutex g_sem_waiters_mutex;
std::list<SemWaiter*> g_sem_waiters;

bool IsSem(const PthreadSem* sem) {
    return sem != nullptr && sem->magic == SEM_MAGIC;
}

s32 SemError(s32 error) {
    *__Error() = error;
    return error;
}

s32 PosixSemResult(s32 error) {
    return error != 0 ? -1 : 0;
}

bool SemTake(PthreadSem* sem) {
    s32 count = sem->count.load();
    while (count > 0) {
        if (sem->count.compare_exchange_weak(count, count - 1)) {
            return true;
        }
    }
    return false;
}

// Waits for the count, until deadline when there is one.
s32 SemWaitUntil(PthreadSem* sem, const std::chrono::steady_clock::time_point* deadline) {
    while (!SemTake(sem)) {
        SemWaiter waiter{.key = sem};
        std::unique_lock lk{g_sem_waiters_mutex};
        if (SemTake(sem)) {
            return 0;
        }
        const auto it = g_sem_waiters.insert(g_sem_waiters.end(), &waiter);
        lk.unlock();
        if (deadline == nullptr) {
            waiter.wake.acquire();
        } else {
            waiter.wake.try_acquire_until(*deadline);
        }
        lk.lock();
        if (!waiter.is_woken) {
            g_sem_waiters.erase(it);
            lk.unlock();
            // Timed out, unless a post came just now.
            return SemTake(sem) ? 0 : SemError(POSIX_ETIMEDOUT);
        }
    }
    return 0;
}

} // namespace

// The next game's semaphores may be where the last one's were: a thread still waiting for one is
// no longer woken by its address. It stays in the list, which it leaves itself.
static void ResetPthreadSemWaiters() {
    std::scoped_lock lk{g_sem_waiters_mutex};
    for (auto* waiter : g_sem_waiters) {
        waiter->key = nullptr;
    }
}

s32 PS5_SYSV_ABI scePthreadSemInit(PthreadSem* sem, s32 flag, u32 value, const char* name) {
    if (flag != 0) {
        return POSIX_EINVAL;
    }
    if (value > static_cast<u32>(std::numeric_limits<s32>::max())) {
        // libkernel makes its error from sem_init's -1 and not from errno: 0x8001FFFF.
        SemError(POSIX_EINVAL);
        return -1;
    }
    sem->magic = SEM_MAGIC;
    sem->name_id = SEM_UNNAMED;
    sem->has_waiters = 0;
    sem->count = static_cast<s32>(value);
    sem->flags = 0;
    if (name != nullptr) {
        // There are no named objects yet, only that it has a name.
        sem->name_id = 0;
    }
    return 0;
}

s32 PS5_SYSV_ABI scePthreadSemDestroy(PthreadSem* sem) {
    if (!IsSem(sem) || (sem->flags & SEM_NAMED) != 0) {
        return SemError(POSIX_EINVAL);
    }
    sem->magic = 0;
    return 0;
}

s32 PS5_SYSV_ABI scePthreadSemWait(PthreadSem* sem) {
    if (!IsSem(sem)) {
        return SemError(POSIX_EINVAL);
    }
    return SemWaitUntil(sem, nullptr);
}

s32 PS5_SYSV_ABI scePthreadSemTrywait(PthreadSem* sem) {
    if (!IsSem(sem)) {
        return SemError(POSIX_EINVAL);
    }
    return SemTake(sem) ? 0 : SemError(POSIX_EAGAIN);
}

s32 PS5_SYSV_ABI scePthreadSemTimedwait(PthreadSem* sem, u32 usec) {
    if (!IsSem(sem)) {
        return SemError(POSIX_EINVAL);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(usec);
    return SemWaitUntil(sem, &deadline);
}

s32 PS5_SYSV_ABI scePthreadSemPost(PthreadSem* sem) {
    if (!IsSem(sem)) {
        return SemError(POSIX_EINVAL);
    }
    s32 count = sem->count.load();
    do {
        if (count == std::numeric_limits<s32>::max()) {
            return SemError(POSIX_EOVERFLOW);
        }
    } while (!sem->count.compare_exchange_weak(count, count + 1));

    // From here a waiter may have taken the count and freed the semaphore: only its address is
    // used. One post, one count, one thread: the one that has waited longest.
    std::scoped_lock lk{g_sem_waiters_mutex};
    const auto it = std::ranges::find(g_sem_waiters, sem, &SemWaiter::key);
    if (it != g_sem_waiters.end()) {
        SemWaiter* waiter = *it;
        g_sem_waiters.erase(it);
        waiter->is_woken = true;
        waiter->wake.release();
    }
    return 0;
}

s32 PS5_SYSV_ABI scePthreadSemGetvalue(PthreadSem* sem, s32* sval) {
    if (!IsSem(sem)) {
        return SemError(POSIX_EINVAL);
    }
    *sval = sem->count;
    return 0;
}

static s32 PS5_SYSV_ABI posix_sem_init(PthreadSem* sem, s32 pshared, u32 value) {
    const s32 error = scePthreadSemInit(sem, 0, value, nullptr);
    if (error == 0) {
        sem->flags = pshared != 0 ? SEM_PSHARED : 0;
    }
    return PosixSemResult(error);
}

static s32 PS5_SYSV_ABI posix_sem_destroy(PthreadSem* sem) {
    return PosixSemResult(scePthreadSemDestroy(sem));
}

static s32 PS5_SYSV_ABI posix_sem_wait(PthreadSem* sem) {
    return PosixSemResult(scePthreadSemWait(sem));
}

static s32 PS5_SYSV_ABI posix_sem_trywait(PthreadSem* sem) {
    return PosixSemResult(scePthreadSemTrywait(sem));
}

static s32 PS5_SYSV_ABI posix_sem_timedwait(PthreadSem* sem,
                                            const ProsperoKernelTimespec* abstime) {
    if (abstime == nullptr) {
        return posix_sem_wait(sem);
    }
    if (!IsSem(sem)) {
        return PosixSemResult(SemError(POSIX_EINVAL));
    }
    // The time is only checked when there is something to wait for.
    if (SemTake(sem)) {
        return 0;
    }
    if (abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000) {
        return PosixSemResult(SemError(POSIX_EINVAL));
    }
    // Kept to what the host's clock can hold: a game may pass the largest time for "forever".
    constexpr s64 MaxSeconds = 0xFFFFFFFF;
    const ProsperoKernelTimespec until{std::clamp<s64>(abstime->tv_sec, 0, MaxSeconds),
                                       abstime->tv_nsec};
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              until.TimePoint() - std::chrono::system_clock::now());
    return PosixSemResult(SemWaitUntil(sem, &deadline));
}

static s32 PS5_SYSV_ABI posix_sem_reltimedwait_np(PthreadSem* sem, u32 usec) {
    return PosixSemResult(scePthreadSemTimedwait(sem, usec));
}

static s32 PS5_SYSV_ABI posix_sem_post(PthreadSem* sem) {
    return PosixSemResult(scePthreadSemPost(sem));
}

static s32 PS5_SYSV_ABI posix_sem_getvalue(PthreadSem* sem, s32* sval) {
    return PosixSemResult(scePthreadSemGetvalue(sem, sval));
}

static s32 PS5_SYSV_ABI posix_sem_setname(PthreadSem* sem, const char* name) {
    if (name == nullptr) {
        return PosixSemResult(SemError(POSIX_EINVAL));
    }
    // Named once; what isn't a semaphore is EAGAIN here too.
    if (!IsSem(sem) || sem->name_id != SEM_UNNAMED) {
        return PosixSemResult(SemError(POSIX_EAGAIN));
    }
    sem->name_id = 0;
    return 0;
}

namespace {

constexpr s32 SEM_O_CREAT = 0x200;
constexpr s32 SEM_O_EXCL = 0x800;
// libkernel's room for a path, and what it puts before a name in it.
constexpr size_t SEM_MAX_PATH = 1024;
constexpr std::string_view SEM_PATH_PREFIX = "/tmp/SEMD";

struct NamedSem {
    std::string name;
    std::shared_ptr<PthreadSem> sem;
    s32 num_opens;
};

std::mutex g_named_sems_mutex;
// The open ones, by the name they were opened with, even if it has been unlinked.
std::list<NamedSem> g_named_sems;
// The files: a semaphore keeps its count while nobody has it open, until it is unlinked.
std::map<std::string, std::shared_ptr<PthreadSem>, std::less<>> g_sem_files;

bool IsSemPathTooLong(std::string_view name) {
    return SEM_PATH_PREFIX.size() + name.size() >= SEM_MAX_PATH;
}

} // namespace

static void ResetNamedSems() {
    std::scoped_lock lk{g_named_sems_mutex};
    g_named_sems.clear();
    g_sem_files.clear();
}

static PthreadSem* PS5_SYSV_ABI posix_sem_open(const char* name, s32 oflag,
                                               [[maybe_unused]] u32 mode, u32 value) {
    const auto fail = [](s32 error) -> PthreadSem* {
        SemError(error);
        return nullptr;
    };
    if (name == nullptr || name[0] != '/' || (oflag & ~(SEM_O_CREAT | SEM_O_EXCL)) != 0) {
        return fail(POSIX_EINVAL);
    }
    const std::string_view key{name + 1};
    std::scoped_lock lk{g_named_sems_mutex};
    // One that is open is given again, O_EXCL or not.
    const auto open = std::ranges::find(g_named_sems, key, &NamedSem::name);
    if (open != g_named_sems.end()) {
        open->num_opens++;
        return open->sem.get();
    }
    if (IsSemPathTooLong(key)) {
        return fail(POSIX_ENAMETOOLONG);
    }
    auto file = g_sem_files.find(key);
    if (file == g_sem_files.end()) {
        if ((oflag & SEM_O_CREAT) == 0) {
            return fail(POSIX_ENOENT);
        }
        auto sem = std::make_shared<PthreadSem>();
        sem->magic = SEM_MAGIC;
        sem->name_id = SEM_UNNAMED;
        sem->count = static_cast<s32>(value);
        sem->flags = SEM_PSHARED | SEM_NAMED;
        file = g_sem_files.emplace(key, std::move(sem)).first;
    } else if ((oflag & (SEM_O_CREAT | SEM_O_EXCL)) == (SEM_O_CREAT | SEM_O_EXCL)) {
        return fail(POSIX_EEXIST);
    }
    g_named_sems.push_front({.name = std::string{key}, .sem = file->second, .num_opens = 1});
    return file->second.get();
}

static s32 PS5_SYSV_ABI posix_sem_close(PthreadSem* sem) {
    std::scoped_lock lk{g_named_sems_mutex};
    const auto open = std::ranges::find_if(
        g_named_sems, [&](const NamedSem& named) { return named.sem.get() == sem; });
    if (open == g_named_sems.end()) {
        return PosixSemResult(SemError(POSIX_EINVAL));
    }
    if (--open->num_opens == 0) {
        g_named_sems.erase(open);
    }
    return 0;
}

static s32 PS5_SYSV_ABI posix_sem_unlink(const char* name) {
    if (name == nullptr || name[0] != '/') {
        return PosixSemResult(SemError(POSIX_ENOENT));
    }
    const std::string_view key{name + 1};
    if (IsSemPathTooLong(key)) {
        return PosixSemResult(SemError(POSIX_ENAMETOOLONG));
    }
    std::scoped_lock lk{g_named_sems_mutex};
    const auto file = g_sem_files.find(key);
    if (file == g_sem_files.end()) {
        return PosixSemResult(SemError(POSIX_ENOENT));
    }
    g_sem_files.erase(file);
    return 0;
}

void RegisterSemaphore(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&sceKernelCreateSema>("188x57JYp0g");
    lib.Export<&sceKernelWaitSema>("Zxa0VhQVTsk");
    lib.Export<&sceKernelSignalSema>("4czppHBiriw");
    lib.Export<&sceKernelPollSema>("12wOHk8ywb0");
    lib.Export<&sceKernelCancelSema>("4DM06U2BNEY");
    lib.Export<&sceKernelDeleteSema>("R1Jvn8bSCW8");
    lib.Export<&sceKernelOpenSema>("MwhHNKdBXq8");
    lib.Export<&sceKernelCloseSema>("HBkUky2PZPA");

    // Posix-Kernel
    lib.Export<&posix_sem_init>("pDuPEf3m4fI");
    lib.Export<&posix_sem_destroy>("cDW233RAwWo");
    lib.Export<&posix_sem_wait>("YCV5dGGBcCo");
    lib.Export<&posix_sem_trywait>("WBWzsRifCEA");
    lib.Export<&posix_sem_timedwait>("w5IHyvahg-o");
    lib.Export<&posix_sem_reltimedwait_np>("4SbrhCozqQU");
    lib.Export<&posix_sem_post>("IKP8typ0QUk");
    lib.Export<&posix_sem_getvalue>("Bq+LRV-N6Hk");
    lib.Export<&posix_sem_setname>("-wUggz2S5yk");
    lib.Export<&posix_sem_open>("+P6FRnQJc1E");
    lib.Export<&posix_sem_close>("5gXnxR+pdUo");
    lib.Export<&posix_sem_unlink>("OiunYlyJUvc");

    auto& lib_psmkit = module.AddLibrary("libkernel_psmkit", 1, "libkernel");
    lib_psmkit.Export<&posix_sem_setname>("-wUggz2S5yk");
    lib_psmkit.Export<&sceKernelOpenSema>("MwhHNKdBXq8");

    // Posix
    auto& lib_posix = module.AddLibrary("libScePosix", 1, "libkernel");
    lib_posix.Export<&posix_sem_init>("pDuPEf3m4fI");
    lib_posix.Export<&posix_sem_destroy>("cDW233RAwWo");
    lib_posix.Export<&posix_sem_wait>("YCV5dGGBcCo");
    lib_posix.Export<&posix_sem_trywait>("WBWzsRifCEA");
    lib_posix.Export<&posix_sem_timedwait>("w5IHyvahg-o");
    lib_posix.Export<&posix_sem_reltimedwait_np>("4SbrhCozqQU");
    lib_posix.Export<&posix_sem_post>("IKP8typ0QUk");
    lib_posix.Export<&posix_sem_getvalue>("Bq+LRV-N6Hk");
    lib_posix.Export<&posix_sem_unlink>("OiunYlyJUvc");

    // Prospero
    lib.ExportProspero<&scePthreadSemInit>("GEnUkDZoUwY");
    lib.ExportProspero<&scePthreadSemDestroy>("Vwc+L05e6oE");
    lib.ExportProspero<&scePthreadSemWait>("C36iRE0F5sE");
    lib.ExportProspero<&scePthreadSemTrywait>("H2a+IN9TP0E");
    lib.ExportProspero<&scePthreadSemTimedwait>("fjN6NQHhK8k");
    lib.ExportProspero<&scePthreadSemPost>("aishVAiFaYM");
    lib.ExportProspero<&scePthreadSemGetvalue>("DjpBvGlaWbQ");
}

} // namespace Libraries::Kernel
