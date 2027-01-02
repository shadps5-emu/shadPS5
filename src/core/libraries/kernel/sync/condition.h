// SPDX-FileCopyrightText: Copyright 2027 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2027-01-01  A condition variable whose waits a raised exception can interrupt.

#pragma once

#include <algorithm>
#include <chrono>
#include <mutex>
#include <vector>

#include "core/libraries/kernel/sync/semaphore.h"

namespace Libraries::Kernel {

// As std::condition_variable, for the game's threads: its waits are interruptible, so the caller
// may hold no lock but the one it gives.
class Condition {
public:
    void wait(std::unique_lock<std::mutex>& lock) {
        BinarySemaphore wake{0};
        Add(wake);
        lock.unlock();
        wake.acquire();
        {
            // Until the one that woke it is done with the semaphore.
            std::scoped_lock waiters_lock{m_mutex};
        }
        lock.lock();
    }

    template <typename Predicate>
    void wait(std::unique_lock<std::mutex>& lock, Predicate predicate) {
        while (!predicate()) {
            wait(lock);
        }
    }

    // False if the time came first.
    template <typename Clock, typename Duration>
    bool wait_until(std::unique_lock<std::mutex>& lock,
                    const std::chrono::time_point<Clock, Duration>& time) {
        BinarySemaphore wake{0};
        Add(wake);
        lock.unlock();
        wake.try_acquire_until(time);
        bool woken;
        {
            std::scoped_lock waiters_lock{m_mutex};
            woken = std::erase(m_waiters, &wake) == 0;
        }
        lock.lock();
        return woken;
    }

    template <typename Clock, typename Duration, typename Predicate>
    bool wait_until(std::unique_lock<std::mutex>& lock,
                    const std::chrono::time_point<Clock, Duration>& time, Predicate predicate) {
        while (!predicate()) {
            if (!wait_until(lock, time)) {
                return predicate();
            }
        }
        return true;
    }

    void notify_one() {
        std::scoped_lock waiters_lock{m_mutex};
        if (!m_waiters.empty()) {
            m_waiters.front()->release();
            m_waiters.erase(m_waiters.begin());
        }
    }

    void notify_all() {
        std::scoped_lock waiters_lock{m_mutex};
        for (auto* wake : m_waiters) {
            wake->release();
        }
        m_waiters.clear();
    }

private:
    void Add(BinarySemaphore& wake) {
        std::scoped_lock waiters_lock{m_mutex};
        m_waiters.push_back(&wake);
    }

    std::mutex m_mutex;
    std::vector<BinarySemaphore*> m_waiters; // oldest first
};

} // namespace Libraries::Kernel
