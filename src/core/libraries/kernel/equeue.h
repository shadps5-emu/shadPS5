// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's equeue.h, without boost: timers keep a deadline, which a wait
//               checks. The queues are shared, so one deleted while waited on stays valid until
//               the wait ends. No I/O events (read, write, vnode) or kqueue yet. A video out
//               event counts its triggers and packs its data.
//   2026-12-07  As in libkernel: an event's data is signed, and the process descriptor, Ampr,
//               external trigger and Ampr system filters and three more flags are named. Short
//               HR timers are waited on with the other events.
//   2026-12-11  shadPS4's CloseEqueue and FstatEqueue, for closing and stat'ing a queue's handle.
//   2026-12-16  RegisterEventQueue takes the HLE module definition, for the new linker.
//               A queue can have several handles, and closes with the last.
//   2027-01-01  A raised exception interrupts a wait.

#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/types.h"
#include "core/libraries/kernel/sync/condition.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

class EqueueInternal;
struct EqueueEvent;

struct ProsperoKernelBintime {
    s64 sec;
    s64 frac;
};

using ProsperoKernelUseconds = u32;
using ProsperoKernelEqueue = s64;

struct ProsperoKernelEvent {
    enum Filter : s16 {
        None = 0,
        Read = -1,
        Write = -2,
        Aio = -3,
        Vnode = -4,
        Proc = -5,
        Signal = -6,
        Timer = -7,
        ProcDesc = -8,
        Fs = -9,
        Lio = -10,
        User = -11,
        Polling = -12,
        VideoOut = -13,
        GraphicsCore = -14,
        HrTimer = -15,
        Ampr = -25,
        ExternalTrigger = -29,
        AmprSystem = -30,
    };

    enum Flags : u16 {
        Add = 1u,
        Delete = 2u,
        Enable = 4u,
        Disable = 8u,
        OneShot = 0x10u,
        Clear = 0x20u,
        Receipt = 0x40u,
        Dispatch = 0x80u,
        ForceOneShot = 0x100u,
        Drop = 0x1000u,
        Flag1 = 0x2000u,
        Flag2 = 0x4000u,
        Error = 0x4000u,
        Eof = 0x8000u,
        System = 0xf000u,
    };

    u64 ident = 0;                /* identifier for this event */
    Filter filter = Filter::None; /* filter for event */
    u16 flags = 0;
    u32 fflags = 0;
    s64 data = 0;
    void* udata = nullptr; /* opaque user data identifier */
};
static_assert(sizeof(ProsperoKernelEvent) == 0x20);

// A video out event's data: the low 12 bits of the TSC, how many times it was triggered since it
// was last delivered, and the trigger's argument.
struct ProsperoVideoOutEventData {
    u64 time : 12;
    u64 count : 4;
    u64 flip_arg : 48;
};

struct EqueueEvent {
    ProsperoKernelEvent event;
    void* data = nullptr;
    std::chrono::steady_clock::time_point time_added;
    std::chrono::nanoseconds timer_interval{};
    // When a timer next fires; a time point of zero for other events.
    std::chrono::steady_clock::time_point deadline{};

    void Clear() {
        is_triggered = false;
        event.fflags = 0;
        event.data = 0;
        event.flags &= ~(ProsperoKernelEvent::Flags::Error | ProsperoKernelEvent::Flags::Eof);
    }

    void Trigger(void* data) {
        is_triggered = true;
        event.data = reinterpret_cast<intptr_t>(data);
    }

    // The argument is in data as well.
    void TriggerUser(void* data) {
        is_triggered = true;
        event.data = reinterpret_cast<intptr_t>(data);
        event.udata = data;
    }

    void TriggerTimer(s64 count = 1) {
        is_triggered = true;
        event.data += count;
    }

    // fflags and the data's count go up to 15, and the argument is in data's upper 48 bits.
    void TriggerDisplay(void* data);

    bool IsTriggered() const {
        return is_triggered;
    }

    bool operator==(const EqueueEvent& ev) const {
        return ev.event.ident == event.ident && ev.event.filter == event.filter;
    }

private:
    bool is_triggered = false;
};

class EqueueInternal {
    struct SmallTimer {
        ProsperoKernelEvent event;
        std::chrono::steady_clock::time_point added;
        std::chrono::nanoseconds interval;
    };

public:
    explicit EqueueInternal(ProsperoKernelEqueue handle, std::string_view name)
        : m_handle(handle), m_name(name) {}

    ProsperoKernelEqueue GetHandle() const {
        return m_handle;
    }

    std::string_view GetName() const {
        return m_name;
    }

    bool AddEvent(EqueueEvent& event);
    bool RemoveEvent(u64 id, s16 filter);
    int WaitForEvents(ProsperoKernelEvent* ev, int num, const ProsperoKernelUseconds* timo);
    bool TriggerEvent(u64 ident, s16 filter, void* trigger_data);
    int GetTriggeredEvents(ProsperoKernelEvent* ev, int num);

    bool AddSmallTimer(EqueueEvent& event);
    bool RemoveSmallTimer(u64 id) {
        std::scoped_lock lock{m_mutex};
        return m_small_timers.erase(id) > 0;
    }

    bool EventExists(u64 id, s16 filter);

    /// Wakes the waiters, which then find no events.
    void Close();

private:
    int GetExpiredSmallTimers(ProsperoKernelEvent* ev, int num,
                              std::chrono::steady_clock::time_point now);
    void TriggerExpiredTimers(std::chrono::steady_clock::time_point now);
    std::chrono::steady_clock::time_point NextDeadline() const;

    ProsperoKernelEqueue m_handle;
    std::string m_name;
    std::mutex m_mutex;
    std::vector<EqueueEvent> m_events;
    Condition m_cond;
    std::unordered_map<u64, SmallTimer> m_small_timers;
    bool m_closed = false;
};

/// The queue with this handle, kept while it's used; null if there's none.
std::shared_ptr<EqueueInternal> GetEqueue(ProsperoKernelEqueue eq);

// Gives the queue with this handle a second one, for dup and dup2.
void DuplicateEqueue(ProsperoKernelEqueue eq, ProsperoKernelEqueue new_eq);

// Removes a queue's handle: deleting it, or closing it. The last one closes the queue, waking its
// waiters.
bool CloseEqueue(ProsperoKernelEqueue eq);

// fstat on a queue's handle: a FIFO.
s32 FstatEqueue(s32 fd, struct ProsperoKernelStat* sb);
/// Deletes every queue, as a game that ends leaves them.
void ResetEqueues();

s32 PS5_SYSV_ABI sceKernelCreateEqueue(ProsperoKernelEqueue* eq, const char* name);
s32 PS5_SYSV_ABI sceKernelDeleteEqueue(ProsperoKernelEqueue eq);
s32 PS5_SYSV_ABI sceKernelWaitEqueue(ProsperoKernelEqueue eq, ProsperoKernelEvent* ev, int num,
                                     int* out, ProsperoKernelUseconds* timo);
s64 PS5_SYSV_ABI sceKernelGetEventData(const ProsperoKernelEvent* ev);

void RegisterEventQueue(HleModuleDefinition& module);

} // namespace Libraries::Kernel
