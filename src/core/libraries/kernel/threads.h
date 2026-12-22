// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-04  From shadPS4's threads.h: the Thread class, a guest thread running a host function,
//               for the audio output threads, with the declarations it uses. Functions use
//               PS5_SYSV_ABI. std::stop_token in place of shadPS4's polyfill.
//   2026-12-22  Run fails when the thread isn't made.

#pragma once

#include <functional>
#include <stop_token>
#include <utility>

#include "core/libraries/kernel/threads/pthread.h"

namespace Libraries::Kernel {

int PS5_SYSV_ABI posix_pthread_attr_init(PthreadAttrT* attr);

int PS5_SYSV_ABI posix_pthread_attr_destroy(PthreadAttrT* attr);

int PS5_SYSV_ABI posix_pthread_create(PthreadT* thread, const PthreadAttrT* attr,
                                      PthreadEntryFunc start_routine, void* arg);

class Thread {
public:
    explicit Thread() = default;
    ~Thread() {
        Stop();
    }

    bool Run(std::function<void(std::stop_token)>&& func) {
        this->func = std::move(func);
        PthreadAttrT attr{};
        posix_pthread_attr_init(&attr);
        const int ret = posix_pthread_create(&thread, &attr, RunWrapper, this);
        posix_pthread_attr_destroy(&attr);
        return ret == 0;
    }

    void Join() {
        if (thread) {
            posix_pthread_join(thread, nullptr);
            thread = nullptr;
        }
    }

    bool Joinable() const {
        return thread != nullptr;
    }

    void Stop() {
        if (Joinable()) {
            stop.request_stop();
            Join();
        }
        thread = nullptr;
        func = nullptr;
        stop = std::stop_source{};
    }

    static void* PS5_SYSV_ABI RunWrapper(void* arg) {
        Thread* thr = (Thread*)arg;
        thr->func(thr->stop.get_token());
        return nullptr;
    }

private:
    PthreadT thread{};
    std::function<void(std::stop_token)> func;
    std::stop_source stop;
};

} // namespace Libraries::Kernel
