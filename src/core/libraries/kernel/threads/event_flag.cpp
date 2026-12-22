// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  From shadPS4's event_flag.cpp, held as the kernel semaphores are: by handles from
//   1,
//               which PS5's libkernel writes as 64 bits, and by whoever waits on one, so deleting
//               it doesn't free it under them. Unlike shadPS4's, a set takes the waiters it wakes
//               off the list, so the next set doesn't clear bits for them again; the highest
//               priority (the lowest number) wakes first; a wait that slept gives back its
//               remaining time, as the semaphores' do; and a bad attribute or wait mode is EINVAL
//               instead of stopping the emulator.
//   2026-12-22  sceKernelOpenEventFlag, which gives another handle for the event flag with a name,
//               and sceKernelCloseEventFlag, which gives that handle back. Their arguments are as
//               in PS5's libkernel; what the kernel does with them isn't known: only the game's own
//               event flags are found, ENOENT when there is none, and ESRCH for closing a handle
//               that wasn't opened.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

constexpr u32 PROSPERO_KERNEL_EVF_ATTR_TH_FIFO = 0x01;
constexpr u32 PROSPERO_KERNEL_EVF_ATTR_TH_PRIO = 0x02;
constexpr u32 PROSPERO_KERNEL_EVF_ATTR_SINGLE = 0x10;
constexpr u32 PROSPERO_KERNEL_EVF_ATTR_MULTI = 0x20;

constexpr u32 PROSPERO_KERNEL_EVF_WAITMODE_AND = 0x01;
constexpr u32 PROSPERO_KERNEL_EVF_WAITMODE_OR = 0x02;
constexpr u32 PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_ALL = 0x10;
constexpr u32 PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_PAT = 0x20;

namespace {

class EventFlag {
public:
    EventFlag(std::string_view name_, u64 bits_, bool is_multi_, bool is_prio_)
        : name{name_}, bits{bits_}, is_multi{is_multi_}, is_prio{is_prio_} {}

    // Not once it is deleted, when only opened handles are left.
    bool IsNamed(std::string_view other) {
        std::scoped_lock lk{mutex};
        return !is_deleted && name == other;
    }

    s32 Wait(u64 pattern, u32 mode, u64* result, u32* timeout) {
        std::unique_lock lk{mutex};
        Waiter waiter{.pattern = pattern, .mode = mode};
        s32 error = TryTake(waiter);
        if (error == PROSPERO_KERNEL_ERROR_EBUSY) {
            error =
                timeout != nullptr && *timeout == 0 ? TimeOut(waiter) : Sleep(lk, waiter, timeout);
        }
        // Not touched by a wait that is refused.
        if (result != nullptr && waiter.has_result) {
            *result = waiter.result;
        }
        return error;
    }

    s32 Poll(u64 pattern, u32 mode, u64* result) {
        std::scoped_lock lk{mutex};
        Waiter waiter{.pattern = pattern, .mode = mode};
        const s32 error = TryTake(waiter);
        if (error == PROSPERO_KERNEL_ERROR_EBUSY) {
            waiter.SetResult(bits);
        }
        if (result != nullptr && waiter.has_result) {
            *result = waiter.result;
        }
        return error;
    }

    s32 Set(u64 pattern) {
        std::scoped_lock lk{mutex};
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        bits |= pattern;
        // In order: the bits one waiter clears aren't there for those after it.
        for (auto it = waiters.begin(); it != waiters.end();) {
            Waiter* waiter = *it;
            if (!IsMet(*waiter)) {
                ++it;
                continue;
            }
            it = waiters.erase(it);
            Take(*waiter);
            waiter->Wake(PROSPERO_OK);
        }
        return PROSPERO_OK;
    }

    // Keeps the bits that are in pattern.
    s32 Clear(u64 pattern) {
        std::scoped_lock lk{mutex};
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        bits &= pattern;
        return PROSPERO_OK;
    }

    s32 Cancel(u64 pattern, s32* num_waiters) {
        std::scoped_lock lk{mutex};
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        if (num_waiters != nullptr) {
            *num_waiters = static_cast<s32>(waiters.size());
        }
        bits = pattern;
        WakeAll(PROSPERO_KERNEL_ERROR_ECANCELED);
        return PROSPERO_OK;
    }

    void Delete() {
        std::scoped_lock lk{mutex};
        is_deleted = true;
        WakeAll(PROSPERO_KERNEL_ERROR_EACCES);
    }

private:
    struct Waiter {
        u64 pattern;
        u32 mode;
        BinarySemaphore sem{0};
        u64 result{};
        s32 error{};
        int priority{};
        bool has_result{};
        bool is_woken{};

        void SetResult(u64 bits) {
            result = bits;
            has_result = true;
        }

        // With the event flag locked, and the waiter off the list.
        void Wake(s32 error_) {
            error = error_;
            is_woken = true;
            sem.release();
        }
    };

    bool IsMet(const Waiter& waiter) const {
        return (waiter.mode & PROSPERO_KERNEL_EVF_WAITMODE_AND) != 0
                   ? (bits & waiter.pattern) == waiter.pattern
                   : (bits & waiter.pattern) != 0;
    }

    // Gives the waiter the bits, as they were before it clears any.
    void Take(Waiter& waiter) {
        waiter.SetResult(bits);
        if ((waiter.mode & PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_ALL) != 0) {
            bits = 0;
        } else if ((waiter.mode & PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_PAT) != 0) {
            bits &= ~waiter.pattern;
        }
    }

    // EBUSY when the bits aren't there yet.
    s32 TryTake(Waiter& waiter) {
        // Found just before it was deleted: gone, as its handle is.
        if (is_deleted) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        if (!is_multi && !waiters.empty()) {
            return PROSPERO_KERNEL_ERROR_EPERM;
        }
        if (!IsMet(waiter)) {
            return PROSPERO_KERNEL_ERROR_EBUSY;
        }
        Take(waiter);
        return PROSPERO_OK;
    }

    s32 TimeOut(Waiter& waiter) const {
        waiter.SetResult(bits);
        return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    }

    s32 Sleep(std::unique_lock<std::mutex>& lk, Waiter& waiter, u32* timeout) {
        auto at = waiters.end();
        if (is_prio) {
            // Before the first with a lower priority, which is a greater number.
            waiter.priority = g_curthread->attr.prio;
            at = std::ranges::find_if(
                waiters, [&](const Waiter* other) { return other->priority > waiter.priority; });
        }
        const auto it = waiters.insert(at, &waiter);
        lk.unlock();
        if (timeout == nullptr) {
            waiter.sem.acquire();
            lk.lock();
            return waiter.error;
        }
        const auto start = std::chrono::steady_clock::now();
        waiter.sem.try_acquire_for(std::chrono::microseconds(*timeout));
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
        lk.lock();
        if (!waiter.is_woken) {
            waiters.erase(it);
            *timeout = 0;
            return TimeOut(waiter);
        }
        *timeout = static_cast<u32>(std::max<s64>(static_cast<s64>(*timeout) - elapsed, 0));
        return waiter.error;
    }

    void WakeAll(s32 error) {
        for (auto* waiter : waiters) {
            waiter->SetResult(bits);
            waiter->Wake(error);
        }
        waiters.clear();
    }

    std::mutex mutex;
    std::list<Waiter*> waiters;
    std::string name;
    u64 bits;
    bool is_multi;
    bool is_prio;
    bool is_deleted{};
};

constexpr u32 MAX_EVENT_FLAGS = std::numeric_limits<u16>::max();
constexpr size_t MAX_NAME_SIZE = 32;

struct Handle {
    std::shared_ptr<EventFlag> flag;
    // From sceKernelOpenEventFlag.
    bool is_opened{};
};

// The event flags by handle: slot handle - 1. Callers take a reference, so an event flag lives
// until its last waiter leaves.
std::mutex g_event_flags_mutex;
std::vector<Handle> g_event_flags;

// With g_event_flags_mutex.
s32 AddHandle(Handle&& added, ProsperoKernelEventFlag* ef) {
    auto slot = std::ranges::find(g_event_flags, nullptr, &Handle::flag);
    if (slot == g_event_flags.end()) {
        if (g_event_flags.size() >= MAX_EVENT_FLAGS) {
            LOG_ERROR(Kernel_Event, "No room for another event flag");
            return PROSPERO_KERNEL_ERROR_EAGAIN;
        }
        slot = g_event_flags.emplace(g_event_flags.end());
    }
    *slot = std::move(added);
    *ef = static_cast<ProsperoKernelEventFlag>(slot - g_event_flags.begin()) + 1;
    return PROSPERO_OK;
}

std::shared_ptr<EventFlag> FindEventFlag(ProsperoKernelEventFlag ef) {
    // The kernel's handles are 32 bits: libkernel passes it no more.
    const u32 handle = static_cast<u32>(ef);
    std::scoped_lock lk{g_event_flags_mutex};
    if (handle == 0 || handle > g_event_flags.size()) {
        return nullptr;
    }
    return g_event_flags[handle - 1].flag;
}

// One bit of each pair at most, and no others.
bool IsWaitValid(u64 pattern, u32 mode) {
    const u32 condition = mode & 0xF;
    const u32 clear = mode & ~0xFu;
    return pattern != 0 &&
           (condition == PROSPERO_KERNEL_EVF_WAITMODE_AND ||
            condition == PROSPERO_KERNEL_EVF_WAITMODE_OR) &&
           (clear == 0 || clear == PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_ALL ||
            clear == PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_PAT);
}

} // namespace

s32 PS5_SYSV_ABI sceKernelCreateEventFlag(ProsperoKernelEventFlag* ef, const char* pName, u32 attr,
                                          u64 initPattern, const void* pOptParam) {
    const u32 queue = attr & 0xF;
    const u32 threads = attr & ~0xFu;
    // Neither of a pair is its first: FIFO, and a single thread.
    if (pOptParam != nullptr || ef == nullptr || pName == nullptr ||
        (queue != 0 && queue != PROSPERO_KERNEL_EVF_ATTR_TH_FIFO &&
         queue != PROSPERO_KERNEL_EVF_ATTR_TH_PRIO) ||
        (threads != 0 && threads != PROSPERO_KERNEL_EVF_ATTR_SINGLE &&
         threads != PROSPERO_KERNEL_EVF_ATTR_MULTI)) {
        LOG_ERROR(Kernel_Event, "Event flag creation parameters are invalid! attr = {:#x}", attr);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (strnlen(pName, MAX_NAME_SIZE) == MAX_NAME_SIZE) {
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }
    auto created =
        std::make_shared<EventFlag>(pName, initPattern, threads == PROSPERO_KERNEL_EVF_ATTR_MULTI,
                                    queue == PROSPERO_KERNEL_EVF_ATTR_TH_PRIO);
    std::scoped_lock lk{g_event_flags_mutex};
    return AddHandle({.flag = std::move(created)}, ef);
}

s32 PS5_SYSV_ABI sceKernelOpenEventFlag(ProsperoKernelEventFlag* ef, const char* pName) {
    if (ef == nullptr || pName == nullptr) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (strnlen(pName, MAX_NAME_SIZE) == MAX_NAME_SIZE) {
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }
    std::scoped_lock lk{g_event_flags_mutex};
    const auto found = std::ranges::find_if(g_event_flags, [&](const Handle& handle) {
        return handle.flag && handle.flag->IsNamed(pName);
    });
    if (found == g_event_flags.end()) {
        // The system's own processes have some too, which aren't here.
        LOG_ERROR(Kernel_Event, "No event flag is named {}", pName);
        return PROSPERO_KERNEL_ERROR_ENOENT;
    }
    return AddHandle({.flag = found->flag, .is_opened = true}, ef);
}

// The event flag stays, and so do its waiters, whichever handle they wait by.
s32 PS5_SYSV_ABI sceKernelCloseEventFlag(ProsperoKernelEventFlag ef) {
    const u32 handle = static_cast<u32>(ef);
    std::scoped_lock lk{g_event_flags_mutex};
    if (handle == 0 || handle > g_event_flags.size() || !g_event_flags[handle - 1].is_opened) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    g_event_flags[handle - 1] = {};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelDeleteEventFlag(ProsperoKernelEventFlag ef) {
    std::shared_ptr<EventFlag> found;
    {
        const u32 handle = static_cast<u32>(ef);
        std::scoped_lock lk{g_event_flags_mutex};
        if (handle == 0 || handle > g_event_flags.size() || !g_event_flags[handle - 1].flag) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        found = std::move(g_event_flags[handle - 1].flag);
        g_event_flags[handle - 1] = {};
    }
    found->Delete();
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelWaitEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern, u32 waitMode,
                                        u64* pResultPat, u32* pTimeout) {
    const auto found = FindEventFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    if (!IsWaitValid(bitPattern, waitMode)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return found->Wait(bitPattern, waitMode, pResultPat, pTimeout);
}

s32 PS5_SYSV_ABI sceKernelPollEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern, u32 waitMode,
                                        u64* pResultPat) {
    const auto found = FindEventFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    if (!IsWaitValid(bitPattern, waitMode)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return found->Poll(bitPattern, waitMode, pResultPat);
}

s32 PS5_SYSV_ABI sceKernelSetEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern) {
    const auto found = FindEventFlag(ef);
    return found ? found->Set(bitPattern) : PROSPERO_KERNEL_ERROR_ESRCH;
}

s32 PS5_SYSV_ABI sceKernelClearEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern) {
    const auto found = FindEventFlag(ef);
    return found ? found->Clear(bitPattern) : PROSPERO_KERNEL_ERROR_ESRCH;
}

s32 PS5_SYSV_ABI sceKernelCancelEventFlag(ProsperoKernelEventFlag ef, u64 setPattern,
                                          s32* pNumWaitThreads) {
    const auto found = FindEventFlag(ef);
    return found ? found->Cancel(setPattern, pNumWaitThreads) : PROSPERO_KERNEL_ERROR_ESRCH;
}

void ResetEventFlags() {
    std::vector<Handle> handles;
    {
        std::scoped_lock lk{g_event_flags_mutex};
        handles.swap(g_event_flags);
    }
    for (const auto& handle : handles) {
        if (handle.flag) {
            handle.flag->Delete();
        }
    }
}

void RegisterEventFlag(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&sceKernelCreateEventFlag>("BpFoboUJoZU");
    lib.Export<&sceKernelDeleteEventFlag>("8mql9OcQnd4");
    lib.Export<&sceKernelWaitEventFlag>("JTvBflhYazQ");
    lib.Export<&sceKernelPollEventFlag>("9lvj5DjHZiA");
    lib.Export<&sceKernelSetEventFlag>("IOnSvHzqu6A");
    lib.Export<&sceKernelClearEventFlag>("7uhBFWRAS60");
    lib.Export<&sceKernelCancelEventFlag>("PZku4ZrXJqg");
    lib.Export<&sceKernelOpenEventFlag>("1vDaenmJtyA");
    lib.Export<&sceKernelCloseEventFlag>("s9-RaxukuzQ");
}

} // namespace Libraries::Kernel
