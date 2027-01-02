// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's equeue.cpp, without boost: timers keep a deadline, which a wait
//               checks, and the timer interval is kept in microseconds. The queues are shared,
//               so one deleted while waited on stays valid, and its waiters wake with EBADF. A
//               user event's argument is in data too, and HR timers check their time. No I/O
//               events (read, write, vnode), kqueue or kevent yet.
//   2026-12-07  As in libkernel: a wait checks its count first and zeroes the count it returns
//               on every error, and timers are whole milliseconds, at least one. Short HR timers
//               are waited on with the other events, fire with a count of 1, and deleting an HR
//               timer finds either kind.
//   2026-12-11  shadPS4's CloseEqueue and FstatEqueue, for closing and stat'ing a queue's handle;
//               deleting goes through CloseEqueue.
//   2026-12-16  Registered as part of the libkernel HLE module, for the new linker.
//               A queue can have several handles, and closes with the last.
//               A name is at most 31 characters, as 32 bytes hold its terminator too, from
//               shadPS4: the PS5's libkernel passes it to the kernel's named object as the PS4's.
//   2027-01-01  A raised exception interrupts a wait.

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <thread>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

using Clock = std::chrono::steady_clock;

static std::mutex kqueues_mutex;
static std::unordered_map<ProsperoKernelEqueue, std::shared_ptr<EqueueInternal>> kqueues;
static constexpr auto HrTimerSpinlockThresholdNs = 1200000u;

std::shared_ptr<EqueueInternal> GetEqueue(ProsperoKernelEqueue eq) {
    std::scoped_lock lock{kqueues_mutex};
    const auto it = kqueues.find(eq);
    return it != kqueues.end() ? it->second : nullptr;
}

void ResetEqueues() {
    std::unordered_map<ProsperoKernelEqueue, std::shared_ptr<EqueueInternal>> queues;
    {
        std::scoped_lock lock{kqueues_mutex};
        queues.swap(kqueues);
    }
    for (auto& [handle, queue] : queues) {
        queue->Close();
    }
}

void EqueueEvent::TriggerDisplay(void* data) {
    is_triggered = true;
    event.fflags = std::min(event.fflags + 1u, 0xfu);
    u64 count = std::bit_cast<ProsperoVideoOutEventData>(event.data).count;
    if (count != 0xf) {
        count++;
    }
    const u64 arg = reinterpret_cast<u64>(data) & 0xffffffffffffULL;
    event.data = static_cast<s64>((__rdtsc() & 0xfff) | (count << 12) | (arg << 16));
}

// Events are uniquely identified by id and filter.
bool EqueueInternal::AddEvent(EqueueEvent& event) {
    // Save id and filter before event is moved into m_events.
    const u64 id = event.event.ident;
    const auto filter = event.event.filter;

    std::scoped_lock lock{m_mutex};
    if (m_closed) {
        return false;
    }

    // Calculate timer interval
    event.time_added = Clock::now();
    if (event.event.filter == ProsperoKernelEvent::Filter::Timer) {
        // Set timer interval, this is stored in milliseconds for timers.
        event.timer_interval = std::chrono::milliseconds(event.event.data);
    } else if (event.event.filter == ProsperoKernelEvent::Filter::HrTimer) {
        // Retrieve inputted time, this is stored in the bintime format.
        ProsperoKernelBintime* time = reinterpret_cast<ProsperoKernelBintime*>(event.event.data);

        // Convert the bintime format to a timespec.
        ProsperoKernelTimespec ts;
        ts.tv_sec = time->sec;
        ts.tv_nsec = (1000000000 * (time->frac >> 32)) >> 32;

        // Then use the timespec to set the timer interval.
        event.timer_interval = std::chrono::nanoseconds(ts.tv_nsec + ts.tv_sec * 1000000000);
    }
    if (filter == ProsperoKernelEvent::Filter::Timer ||
        filter == ProsperoKernelEvent::Filter::HrTimer) {
        event.deadline = event.time_added + event.timer_interval;
    }

    // Clear input data from event for non-I/O filters.
    event.event.data = 0;

    // Remove add flag from event
    event.event.flags &= ~ProsperoKernelEvent::Flags::Add;

    // Clear flag is appended to most event types internally.
    if (event.event.filter != ProsperoKernelEvent::Filter::User) {
        event.event.flags |= ProsperoKernelEvent::Flags::Clear;
    }

    // First, check if there's already an event with the same id and filter.
    const auto& find_it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
        return ev.event.ident == id && ev.event.filter == filter;
    });
    // If there is a duplicate event, we need to update that instead.
    if (find_it != m_events.cend()) {
        auto& old_event = *find_it;
        old_event.timer_interval = event.timer_interval;
        old_event.deadline = event.deadline;
        old_event.event.udata = event.event.udata;
        old_event.event.flags = event.event.flags;
        old_event.event.fflags = event.event.fflags;
        old_event.event.data = event.event.data;
        if (old_event.IsTriggered()) {
            m_cond.notify_one();
        }
        return true;
    }

    const bool is_triggered = event.IsTriggered();
    m_events.emplace_back(std::move(event));

    // A timer's deadline is new to the waiters too.
    if (is_triggered || filter == ProsperoKernelEvent::Filter::Timer ||
        filter == ProsperoKernelEvent::Filter::HrTimer) {
        m_cond.notify_one();
    }
    return true;
}

bool EqueueInternal::RemoveEvent(u64 id, s16 filter) {
    bool has_found = false;
    std::scoped_lock lock{m_mutex};

    const auto& it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
        return ev.event.ident == id && ev.event.filter == filter;
    });
    if (it != m_events.cend()) {
        m_events.erase(it);
        has_found = true;
    }
    return has_found;
}

void EqueueInternal::TriggerExpiredTimers(Clock::time_point now) {
    for (auto& event : m_events) {
        if (event.deadline == Clock::time_point{} || event.deadline > now) {
            continue;
        }
        if (event.event.filter == ProsperoKernelEvent::Filter::Timer &&
            event.timer_interval.count() > 0) {
            // A periodic timer counts every period that ended.
            const u64 count = 1 + (now - event.deadline) / event.timer_interval;
            event.TriggerTimer(count);
            event.deadline += count * event.timer_interval;
        } else {
            event.TriggerTimer();
            event.deadline = {};
        }
    }
}

Clock::time_point EqueueInternal::NextDeadline() const {
    auto next = Clock::time_point::max();
    for (const auto& event : m_events) {
        if (event.deadline != Clock::time_point{}) {
            next = std::min(next, event.deadline);
        }
    }
    return next;
}

int EqueueInternal::WaitForEvents(ProsperoKernelEvent* ev, int num,
                                  const ProsperoKernelUseconds* timo) {
    // With no timeout, wait until an event arrives; a timeout of zero is a poll. A timer's
    // deadline wakes the wait early, to fire it.
    const auto end = timo == nullptr ? Clock::time_point::max()
                                     : Clock::now() + std::chrono::microseconds(*timo);
    std::unique_lock lock{m_mutex};
    while (true) {
        if (m_closed) {
            return PROSPERO_KERNEL_ERROR_EBADF;
        }
        const auto now = Clock::now();
        int count = GetExpiredSmallTimers(ev, num, now);
        if (count < num) {
            count += GetTriggeredEvents(ev + count, num - count);
        }
        if (count > 0) {
            return count;
        }
        if (now >= end) {
            return 0;
        }
        if (!m_small_timers.empty()) {
            // A short HR timer is spun on, as the condition variable would fire it late.
            lock.unlock();
            {
                const InterruptibleWait wait;
                std::this_thread::yield();
            }
            lock.lock();
            continue;
        }
        const auto wake = std::min(end, NextDeadline());
        if (wake == Clock::time_point::max()) {
            m_cond.wait(lock);
        } else {
            m_cond.wait_until(lock, wake);
        }
    }
}

bool EqueueInternal::TriggerEvent(u64 ident, s16 filter, void* trigger_data) {
    bool has_found = false;
    {
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return false;
        }
        for (auto& event : m_events) {
            if (event.event.ident == ident && event.event.filter == filter) {
                if (filter == ProsperoKernelEvent::Filter::VideoOut) {
                    event.TriggerDisplay(trigger_data);
                } else if (filter == ProsperoKernelEvent::Filter::User) {
                    event.TriggerUser(trigger_data);
                } else if (filter == ProsperoKernelEvent::Filter::Timer ||
                           filter == ProsperoKernelEvent::Filter::HrTimer) {
                    event.TriggerTimer();
                } else {
                    event.Trigger(trigger_data);
                }
                has_found = true;
            }
        }
    }
    m_cond.notify_one();
    return has_found;
}

int EqueueInternal::GetTriggeredEvents(ProsperoKernelEvent* ev, int num) {
    TriggerExpiredTimers(Clock::now());
    int count = 0;
    for (auto it = m_events.begin(); it != m_events.end();) {
        if (it->IsTriggered()) {
            ev[count++] = it->event;
            if (it->event.flags & ProsperoKernelEvent::Flags::Clear) {
                it->Clear();
            }
            if (it->event.flags & ProsperoKernelEvent::Flags::OneShot) {
                it = m_events.erase(it);
            } else {
                ++it;
            }

            if (count == num) {
                break;
            }
        } else {
            ++it;
        }
    }

    return count;
}

bool EqueueInternal::AddSmallTimer(EqueueEvent& ev) {
    // Retrieve inputted time, this is stored in the bintime format
    ProsperoKernelBintime* time = reinterpret_cast<ProsperoKernelBintime*>(ev.event.data);
    ProsperoKernelTimespec ts;
    ts.tv_sec = time->sec;
    ts.tv_nsec = ((1000000000 * (time->frac >> 32)) >> 32);

    // Create the small timer. It fires once, like the other HR timers.
    SmallTimer st;
    st.event = ev.event;
    st.event.flags &= ~ProsperoKernelEvent::Flags::Add;
    st.event.flags |= ProsperoKernelEvent::Flags::Clear;
    st.event.data = 1;
    st.added = Clock::now();
    st.interval = std::chrono::nanoseconds(ts.tv_nsec + ts.tv_sec * 1000000000);
    {
        std::scoped_lock lock{m_mutex};
        if (m_closed) {
            return false;
        }
        m_small_timers[st.event.ident] = std::move(st);
    }
    // A waiter asleep on the condition variable has to spin now.
    m_cond.notify_one();
    return true;
}

int EqueueInternal::GetExpiredSmallTimers(ProsperoKernelEvent* ev, int num, Clock::time_point now) {
    int count = 0;
    for (auto it = m_small_timers.begin(); it != m_small_timers.end() && count < num;) {
        if (now - it->second.added >= it->second.interval) {
            ev[count++] = it->second.event;
            it = m_small_timers.erase(it);
        } else {
            ++it;
        }
    }
    return count;
}

bool EqueueInternal::EventExists(u64 id, s16 filter) {
    std::scoped_lock lock{m_mutex};

    const auto& it = std::ranges::find_if(m_events, [id, filter](auto& ev) {
        return ev.event.ident == id && ev.event.filter == filter;
    });

    return it != m_events.cend();
}

void EqueueInternal::Close() {
    {
        std::scoped_lock lock{m_mutex};
        m_closed = true;
        m_events.clear();
        m_small_timers.clear();
    }
    m_cond.notify_all();
}

s32 PS5_SYSV_ABI sceKernelCreateEqueue(ProsperoKernelEqueue* eq, const char* name) {
    if (eq == nullptr) {
        LOG_ERROR(Kernel_Event, "Event queue is null!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    if (name == nullptr) {
        LOG_ERROR(Kernel_Event, "Event queue name is null!");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    // Maximum is 32 including null terminator
    static constexpr u64 MaxEventQueueNameSize = 32;
    if (std::strlen(name) >= MaxEventQueueNameSize) {
        LOG_ERROR(Kernel_Event, "Event queue name exceeds 32 bytes!");
        return PROSPERO_KERNEL_ERROR_ENAMETOOLONG;
    }

    LOG_INFO(Kernel_Event, "name = {}", name);

    // Reserve a file handle for the kqueue
    auto* handles = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    ProsperoKernelEqueue kqueue_handle = handles->CreateHandle();
    auto* kqueue_file = handles->GetFile(kqueue_handle);
    kqueue_file->type = Core::FileSys::FileType::Equeue;

    // Create the equeue
    {
        std::scoped_lock lock{kqueues_mutex};
        kqueues[kqueue_handle] = std::make_shared<EqueueInternal>(kqueue_handle, name);
    }
    *eq = kqueue_handle;

    return PROSPERO_OK;
}

void DuplicateEqueue(ProsperoKernelEqueue eq, ProsperoKernelEqueue new_eq) {
    std::scoped_lock lock{kqueues_mutex};
    const auto it = kqueues.find(eq);
    if (it != kqueues.end()) {
        // A copy, as inserting can rehash and leave the iterator dangling.
        const auto equeue = it->second;
        kqueues[new_eq] = equeue;
    }
}

bool CloseEqueue(ProsperoKernelEqueue eq) {
    std::shared_ptr<EqueueInternal> equeue;
    {
        std::scoped_lock lock{kqueues_mutex};
        const auto it = kqueues.find(eq);
        if (it == kqueues.end()) {
            return false;
        }
        equeue = std::move(it->second);
        kqueues.erase(it);
        if (std::ranges::any_of(kqueues,
                                [&](const auto& other) { return other.second == equeue; })) {
            return true;
        }
    }

    equeue->Close();
    return true;
}

s32 FstatEqueue(s32 fd, ProsperoKernelStat* sb) {
    if (sb == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (!GetEqueue(fd)) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    std::memset(sb, 0, sizeof(ProsperoKernelStat));
    sb->st_mode = 0010000u;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelDeleteEqueue(ProsperoKernelEqueue eq) {
    if (!CloseEqueue(eq)) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    auto* handles = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    handles->DeleteHandle(static_cast<int>(eq));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelWaitEqueue(ProsperoKernelEqueue eq, ProsperoKernelEvent* ev, int num,
                                     int* out, ProsperoKernelUseconds* timo) {
    // As in libkernel, the count is checked first, and every error zeroes out.
    if (num < 1) {
        *out = 0;
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        *out = 0;
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    LOG_TRACE(Kernel_Event, "equeue = {} num = {}", equeue->GetName(), num);

    if (ev == nullptr) {
        *out = 0;
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }

    const int count = equeue->WaitForEvents(ev, num, timo);
    if (count < 0) {
        // Deleted while waited on.
        *out = 0;
        return count;
    }
    *out = count;

    if (*out == 0) {
        return PROSPERO_KERNEL_ERROR_ETIMEDOUT;
    }

    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelAddHRTimerEvent(ProsperoKernelEqueue eq, int id,
                                          ProsperoKernelTimespec* ts, void* udata) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    if (ts == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000 ||
        ts->tv_sec > std::numeric_limits<s64>::max() / 1000000000 - 1) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    const auto total_ns = ts->tv_sec * 1000000000 + ts->tv_nsec;

    EqueueEvent event{};
    event.event.ident = id;
    event.event.filter = ProsperoKernelEvent::Filter::HrTimer;
    event.event.flags = ProsperoKernelEvent::Flags::Add | ProsperoKernelEvent::Flags::OneShot;
    event.event.fflags = 0;
    // Data is stored as the address of a ProsperoKernelBintime struct.
    ProsperoKernelBintime time{ts->tv_sec, ts->tv_nsec * 0x44b82fa09};
    event.event.data = reinterpret_cast<u64>(&time);
    event.event.udata = udata;

    // HR timers lose their precision on the queue's condition variable: a 100us timer's trigger
    // time drifts by +50-700%, depending on the host PC and workload. A small wait (below
    // `HrTimerSpinlockThresholdNs`) spins instead.
    if (total_ns < HrTimerSpinlockThresholdNs) {
        return equeue->AddSmallTimer(event) ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ENOMEM;
    }

    if (!equeue->AddEvent(event)) {
        return PROSPERO_KERNEL_ERROR_ENOMEM;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelDeleteHRTimerEvent(ProsperoKernelEqueue eq, int id) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    if (equeue->RemoveSmallTimer(id) ||
        equeue->RemoveEvent(id, ProsperoKernelEvent::Filter::HrTimer)) {
        return PROSPERO_OK;
    }
    return PROSPERO_KERNEL_ERROR_ENOENT;
}

s32 PS5_SYSV_ABI sceKernelAddTimerEvent(ProsperoKernelEqueue eq, int id,
                                        ProsperoKernelUseconds usec, void* udata) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    EqueueEvent event{};
    event.event.ident = static_cast<u64>(id);
    event.event.filter = ProsperoKernelEvent::Filter::Timer;
    event.event.flags = ProsperoKernelEvent::Flags::Add;
    event.event.fflags = 0;
    // libkernel passes the kernel whole milliseconds, and the kernel makes a periodic timer of
    // 0 one of 1, as FreeBSD does.
    event.event.data = std::max<s64>(usec / 1000, 1);
    event.event.udata = udata;

    if (!equeue->AddEvent(event)) {
        return PROSPERO_KERNEL_ERROR_ENOMEM;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelDeleteTimerEvent(ProsperoKernelEqueue eq, int id) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    return equeue->RemoveEvent(id, ProsperoKernelEvent::Filter::Timer)
               ? PROSPERO_OK
               : PROSPERO_KERNEL_ERROR_ENOENT;
}

s32 PS5_SYSV_ABI sceKernelAddUserEvent(ProsperoKernelEqueue eq, int id) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    EqueueEvent event{};
    event.event.ident = id;
    event.event.filter = ProsperoKernelEvent::Filter::User;
    event.event.udata = 0;
    event.event.flags = ProsperoKernelEvent::Flags::Add;
    event.event.fflags = 0;
    event.event.data = 0;

    return equeue->AddEvent(event) ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ENOMEM;
}

s32 PS5_SYSV_ABI sceKernelAddUserEventEdge(ProsperoKernelEqueue eq, int id) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    EqueueEvent event{};
    event.event.ident = id;
    event.event.filter = ProsperoKernelEvent::Filter::User;
    event.event.udata = 0;
    event.event.flags = ProsperoKernelEvent::Flags::Add | ProsperoKernelEvent::Flags::Clear;
    event.event.fflags = 0;
    event.event.data = 0;

    return equeue->AddEvent(event) ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ENOMEM;
}

void* PS5_SYSV_ABI sceKernelGetEventUserData(const ProsperoKernelEvent* ev) {
    ASSERT(ev);
    return ev->udata;
}

u64 PS5_SYSV_ABI sceKernelGetEventId(const ProsperoKernelEvent* ev) {
    return ev->ident;
}

s32 PS5_SYSV_ABI sceKernelTriggerUserEvent(ProsperoKernelEqueue eq, int id, void* udata) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    if (!equeue->TriggerEvent(id, ProsperoKernelEvent::Filter::User, udata)) {
        return PROSPERO_KERNEL_ERROR_ENOENT;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelDeleteUserEvent(ProsperoKernelEqueue eq, int id) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    if (!equeue->RemoveEvent(id, ProsperoKernelEvent::Filter::User)) {
        return PROSPERO_KERNEL_ERROR_ENOENT;
    }
    return PROSPERO_OK;
}

int PS5_SYSV_ABI sceKernelGetEventFilter(const ProsperoKernelEvent* ev) {
    return ev->filter;
}

s64 PS5_SYSV_ABI sceKernelGetEventData(const ProsperoKernelEvent* ev) {
    ASSERT(ev);
    return ev->data;
}

u32 PS5_SYSV_ABI sceKernelGetEventFflags(const ProsperoKernelEvent* ev) {
    ASSERT(ev);
    return ev->fflags;
}

int PS5_SYSV_ABI sceKernelGetEventError(const ProsperoKernelEvent* ev) {
    ASSERT(ev);
    return ev->fflags != 0 ? static_cast<int>(0x80020000 | ev->fflags) : 0;
}

void RegisterEventQueue(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&sceKernelCreateEqueue>("D0OdFMjp46I");
    lib.Export<&sceKernelDeleteEqueue>("jpFjmgAC5AE");
    lib.Export<&sceKernelWaitEqueue>("fzyMKs9kim0");
    lib.Export<&sceKernelGetEventUserData>("vz+pg2zdopI");
    lib.Export<&sceKernelAddUserEvent>("4R6-OvI2cEA");
    lib.Export<&sceKernelAddUserEventEdge>("WDszmSbWuDk");
    lib.Export<&sceKernelAddHRTimerEvent>("R74tt43xP6k");
    lib.Export<&sceKernelDeleteHRTimerEvent>("J+LF6LwObXU");
    lib.Export<&sceKernelAddTimerEvent>("57ZK+ODEXWY");
    lib.Export<&sceKernelDeleteTimerEvent>("YWQFUyXIVdU");
    lib.Export<&sceKernelTriggerUserEvent>("F6e0kwo4cnk");
    lib.Export<&sceKernelDeleteUserEvent>("LJDwdSNTnDg");
    lib.Export<&sceKernelGetEventId>("mJ7aghmgvfc");
    lib.Export<&sceKernelGetEventFilter>("23CPPI1tyBY");
    lib.Export<&sceKernelGetEventData>("kwGyyjohI50");
    lib.Export<&sceKernelGetEventError>("Uu-iDFC9aUc");
    lib.Export<&sceKernelGetEventFflags>("Q0qr9AyqJSk");
}

} // namespace Libraries::Kernel
