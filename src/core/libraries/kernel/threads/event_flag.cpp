// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's event_flag.cpp: the kernel event flags (sceKernel*EventFlag),
//               without opening and closing named ones yet. As libkernel, a flag's handle is a
//               small number (from 1) rather than a pointer, only its low 32 bits count, and
//               creating one with an option parameter is EINVAL. A flag is held by whoever
//               waits on it, so deleting it wakes them with EACCES without freeing it under
//               them. A bad attribute or wait mode is EINVAL, waiters wake by priority (the
//               lowest number first) unless the flag is FIFO, and a wait with time left gets
//               the rest back.

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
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

constexpr size_t PROSPERO_KERNEL_EVF_NAME_MAX = 32;

class ProsperoEventFlag {
public:
    struct Waiter {
        std::condition_variable cv;
        u64 bits;
        u32 wait_mode;
        u32 priority;
        u64 result = 0;
        bool ready = false;
        bool canceled = false;
        bool deleted = false;
    };

    ProsperoEventFlag(std::string_view name, bool is_multi, bool is_fifo, u64 bits)
        : name{name}, is_multi{is_multi}, is_fifo{is_fifo}, bits{bits} {}

    s32 Wait(u64 pattern, u32 wait_mode, u64* result, u32* timeout) {
        std::unique_lock lock{mutex};
        if (!is_multi && !waiters.empty()) {
            return PROSPERO_KERNEL_ERROR_EPERM;
        }

        Waiter waiter{.bits = pattern, .wait_mode = wait_mode, .priority = 0};
        if (ConditionMet(waiter)) {
            if (result) {
                *result = bits;
            }
            ApplyClear(waiter);
            return PROSPERO_OK;
        }
        if (timeout && *timeout == 0) {
            if (result) {
                *result = bits;
            }
            return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
        }

        if (!is_fifo) {
            waiter.priority = g_curthread->attr.prio;
        }
        const auto it = AddWaiter(&waiter);
        const auto woken = [&] { return waiter.ready || waiter.canceled || waiter.deleted; };
        if (!timeout) {
            waiter.cv.wait(lock, woken);
        } else {
            const auto start = std::chrono::steady_clock::now();
            const bool in_time =
                waiter.cv.wait_for(lock, std::chrono::microseconds(*timeout), woken);
            const auto spent = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
            if (!in_time) {
                waiters.erase(it);
                if (result) {
                    *result = bits;
                }
                *timeout = 0;
                return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
            }
            *timeout = static_cast<u64>(spent) < *timeout ? *timeout - static_cast<u32>(spent) : 0;
        }

        if (result) {
            *result = waiter.result;
        }
        if (waiter.canceled) {
            return PROSPERO_KERNEL_ERROR_ECANCELED;
        }
        if (waiter.deleted) {
            return PROSPERO_KERNEL_ERROR_EACCES;
        }
        return PROSPERO_OK;
    }

    void Set(u64 pattern) {
        std::scoped_lock lock{mutex};
        bits |= pattern;
        for (auto it = waiters.begin(); it != waiters.end();) {
            Waiter* waiter = *it;
            if (!ConditionMet(*waiter)) {
                ++it;
                continue;
            }
            waiter->result = bits;
            ApplyClear(*waiter);
            waiter->ready = true;
            waiter->cv.notify_one();
            it = waiters.erase(it);
        }
    }

    void Clear(u64 pattern) {
        std::scoped_lock lock{mutex};
        bits &= pattern;
    }

    void Cancel(u64 pattern, s32* num_waiters) {
        std::scoped_lock lock{mutex};
        if (num_waiters) {
            *num_waiters = static_cast<s32>(waiters.size());
        }
        bits = pattern;
        for (Waiter* waiter : waiters) {
            waiter->result = pattern;
            waiter->canceled = true;
            waiter->cv.notify_one();
        }
        waiters.clear();
    }

    void Delete() {
        std::scoped_lock lock{mutex};
        for (Waiter* waiter : waiters) {
            waiter->deleted = true;
            waiter->cv.notify_one();
        }
        waiters.clear();
    }

private:
    using WaitList = std::list<Waiter*>;

    bool ConditionMet(const Waiter& waiter) const {
        if (waiter.wait_mode & PROSPERO_KERNEL_EVF_WAITMODE_AND) {
            return (bits & waiter.bits) == waiter.bits;
        }
        return (bits & waiter.bits) != 0;
    }

    void ApplyClear(const Waiter& waiter) {
        if (waiter.wait_mode & PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_ALL) {
            bits = 0;
        } else if (waiter.wait_mode & PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_PAT) {
            bits &= ~waiter.bits;
        }
    }

    WaitList::iterator AddWaiter(Waiter* waiter) {
        if (is_fifo) {
            waiters.push_back(waiter);
            return --waiters.end();
        }
        // Before the first with a lower priority (a greater number).
        auto it = waiters.begin();
        while (it != waiters.end() && (*it)->priority <= waiter->priority) {
            ++it;
        }
        return waiters.insert(it, waiter);
    }

    std::mutex mutex;
    WaitList waiters;
    std::string name;
    bool is_multi;
    bool is_fifo;
    u64 bits;
};

using ProsperoKernelEventFlag = u64;
using ProsperoKernelUseconds = u32;

struct ProsperoKernelEventFlagOptParam {
    u64 size;
};

static constexpr u32 MAX_PROSPERO_EVENT_FLAGS = std::numeric_limits<u16>::max();

namespace {

// The flags by handle: slot handle - 1. Callers take a reference, so a flag lives until its last
// waiter leaves.
std::mutex g_flags_mutex;
std::vector<std::shared_ptr<ProsperoEventFlag>> g_flags;

std::shared_ptr<ProsperoEventFlag> FindFlag(ProsperoKernelEventFlag ef) {
    const auto handle = static_cast<u32>(ef);
    std::scoped_lock lk{g_flags_mutex};
    if (handle == 0 || handle > g_flags.size()) {
        return nullptr;
    }
    return g_flags[handle - 1];
}

bool ValidWaitMode(u64 pattern, u32 wait_mode) {
    const u32 mode = wait_mode & 0xf;
    const u32 clear = wait_mode & 0xf0;
    return pattern != 0 && (wait_mode & ~0xffu) == 0 &&
           (mode == PROSPERO_KERNEL_EVF_WAITMODE_AND || mode == PROSPERO_KERNEL_EVF_WAITMODE_OR) &&
           (clear == 0 || clear == PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_ALL ||
            clear == PROSPERO_KERNEL_EVF_WAITMODE_CLEAR_PAT);
}

} // namespace

s32 PS5_SYSV_ABI sceKernelCreateEventFlag(ProsperoKernelEventFlag* ef, const char* pName, u32 attr,
                                          u64 initPattern,
                                          const ProsperoKernelEventFlagOptParam* pOptParam) {
    if (pOptParam) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const u32 queue = attr & 0xf;
    const u32 thread = attr & 0xf0;
    if (!ef || !pName || (attr & ~0xffu) != 0 ||
        (queue != 0 && queue != PROSPERO_KERNEL_EVF_ATTR_TH_FIFO &&
         queue != PROSPERO_KERNEL_EVF_ATTR_TH_PRIO) ||
        (thread != 0 && thread != PROSPERO_KERNEL_EVF_ATTR_SINGLE &&
         thread != PROSPERO_KERNEL_EVF_ATTR_MULTI)) {
        LOG_ERROR(Kernel_Event, "Event flag creation parameters are invalid (attr = {:#x})", attr);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (std::strlen(pName) >= PROSPERO_KERNEL_EVF_NAME_MAX) {
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }
    LOG_INFO(Kernel_Event, "name = {}, attr = {:#x}, initPattern = {:#x}", pName, attr,
             initPattern);

    auto created =
        std::make_shared<ProsperoEventFlag>(pName, thread == PROSPERO_KERNEL_EVF_ATTR_MULTI,
                                            queue != PROSPERO_KERNEL_EVF_ATTR_TH_PRIO, initPattern);
    std::scoped_lock lk{g_flags_mutex};
    for (size_t i = 0; i < g_flags.size(); i++) {
        if (!g_flags[i]) {
            g_flags[i] = std::move(created);
            *ef = i + 1;
            return PROSPERO_OK;
        }
    }
    if (g_flags.size() >= MAX_PROSPERO_EVENT_FLAGS) {
        LOG_ERROR(Kernel_Event, "No room for event flag {}", pName);
        return PROSPERO_KERNEL_ERROR_EAGAIN;
    }
    g_flags.push_back(std::move(created));
    *ef = g_flags.size();
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelDeleteEventFlag(ProsperoKernelEventFlag ef) {
    const auto handle = static_cast<u32>(ef);
    std::shared_ptr<ProsperoEventFlag> found;
    {
        std::scoped_lock lk{g_flags_mutex};
        if (handle == 0 || handle > g_flags.size() || !g_flags[handle - 1]) {
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
        found = std::move(g_flags[handle - 1]);
    }
    found->Delete();
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelWaitEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern, u32 waitMode,
                                        u64* pResultPat, ProsperoKernelUseconds* pTimeout) {
    const auto found = FindFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    if (!ValidWaitMode(bitPattern, waitMode)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return found->Wait(bitPattern, waitMode, pResultPat, pTimeout);
}

s32 PS5_SYSV_ABI sceKernelPollEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern, u32 waitMode,
                                        u64* pResultPat) {
    const auto found = FindFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    if (!ValidWaitMode(bitPattern, waitMode)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    u32 timeout = 0;
    const s32 result = found->Wait(bitPattern, waitMode, pResultPat, &timeout);
    return result == PROSPERO_KERNEL_ERROR_ETIMEDOUT ? PROSPERO_KERNEL_ERROR_EBUSY : result;
}

s32 PS5_SYSV_ABI sceKernelSetEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern) {
    const auto found = FindFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    found->Set(bitPattern);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelClearEventFlag(ProsperoKernelEventFlag ef, u64 bitPattern) {
    const auto found = FindFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    found->Clear(bitPattern);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelCancelEventFlag(ProsperoKernelEventFlag ef, u64 setPattern,
                                          s32* pNumWaitThreads) {
    const auto found = FindFlag(ef);
    if (!found) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    found->Cancel(setPattern, pNumWaitThreads);
    return PROSPERO_OK;
}

void RegisterEventFlag(Core::Loader::SymbolsResolver* sym) {
    {
        std::scoped_lock lk{g_flags_mutex};
        g_flags.clear();
    }

    // Prospero
    LIB_FUNCTION("BpFoboUJoZU", "libkernel", 1, "libkernel", sceKernelCreateEventFlag);
    LIB_FUNCTION("8mql9OcQnd4", "libkernel", 1, "libkernel", sceKernelDeleteEventFlag);
    LIB_FUNCTION("JTvBflhYazQ", "libkernel", 1, "libkernel", sceKernelWaitEventFlag);
    LIB_FUNCTION("9lvj5DjHZiA", "libkernel", 1, "libkernel", sceKernelPollEventFlag);
    LIB_FUNCTION("IOnSvHzqu6A", "libkernel", 1, "libkernel", sceKernelSetEventFlag);
    LIB_FUNCTION("7uhBFWRAS60", "libkernel", 1, "libkernel", sceKernelClearEventFlag);
    LIB_FUNCTION("PZku4ZrXJqg", "libkernel", 1, "libkernel", sceKernelCancelEventFlag);
}

} // namespace Libraries::Kernel
