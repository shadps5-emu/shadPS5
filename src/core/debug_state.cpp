// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Cut down from shadPS4's debug_state.cpp: the instance and the menu bar's flag.
//   2026-12-18  CollectShader, with what the shader list shows.
//   2026-12-29  shadPS4's pause of the game's threads.
//   2027-01-01  No count of the pauses: only a sleep used it.

#include <chrono>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#endif

#include "common/assert.h"
#include "common/singleton.h"
#include "core/libraries/kernel/time.h"
#include "debug_state.h"

using namespace DebugStateType;

DebugStateImpl& DebugState = *Common::Singleton<DebugStateImpl>::Instance();

bool DebugStateType::showing_debug_menu_bar = false;

#ifndef _WIN32
// shadPS4's SIGSLEEP.
static constexpr int PauseSignal = SIGVTALRM;

static void PauseSignalHandler(int) {
    // The interrupted code may be about to read it.
    const int saved_errno = errno;
    DebugState.WaitWhilePaused();
    errno = saved_errno;
}

static void InstallPauseHandler() {
    static const bool installed = [] {
        struct sigaction action{};
        action.sa_handler = PauseSignalHandler;
        // On the thread's signal stack, as the game's own may have data below its pointer.
        action.sa_flags = SA_ONSTACK | SA_RESTART;
        sigemptyset(&action.sa_mask);
        return sigaction(PauseSignal, &action, nullptr) == 0;
    }();
    ASSERT_MSG(installed, "Failed to register the pause signal's handler: {}", errno);
}
#endif

void DebugStateImpl::WaitWhilePaused() {
    guest_threads_waiting++;
    while (guest_threads_paused.load() != 0) {
        guest_threads_paused.wait(1);
    }
    guest_threads_waiting--;
}

void DebugStateImpl::AddCurrentThreadToGuestList() {
    {
        std::scoped_lock lock{guest_threads_mutex};
#ifdef _WIN32
        guest_threads.push_back(GetCurrentThreadId());
#else
        guest_threads.push_back(pthread_self());
#endif
    }
    WaitWhilePaused();
}

void DebugStateImpl::RemoveCurrentThreadFromGuestList() {
    std::scoped_lock lock{guest_threads_mutex};
#ifdef _WIN32
    std::erase(guest_threads, GetCurrentThreadId());
#else
    std::erase_if(guest_threads,
                  [](ThreadID thread) { return pthread_equal(thread, pthread_self()) != 0; });
#endif
}

void DebugStateImpl::PauseGuestThreads() {
    // Held throughout, so that none of them exits meanwhile.
    std::scoped_lock lock{guest_threads_mutex};
    if (IsGuestThreadsPaused()) {
        return;
    }
#ifdef _WIN32
    // Before the first is suspended, as that one may be in the allocator.
    suspended_threads.reserve(guest_threads.size());
    guest_threads_paused = 1;
    for (const auto id : guest_threads) {
        const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, id);
        if (thread == nullptr) {
            continue;
        }
        SuspendThread(thread);
        // It's only asked to stop until its context is read.
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        GetThreadContext(thread, &context);
        suspended_threads.push_back(thread);
    }
#else
    InstallPauseHandler();
    guest_threads_paused = 1;
    int signalled = 0;
    for (const auto thread : guest_threads) {
        signalled += pthread_kill(thread, PauseSignal) == 0 ? 1 : 0;
    }
    // Until they've all stopped. One that can't be interrupted, as in the host's kernel, stops
    // when it's back.
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds{100};
    while (guest_threads_waiting < signalled && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::microseconds{50});
    }
#endif
    Libraries::Kernel::PauseProcessTime();
}

void DebugStateImpl::ResumeGuestThreads() {
    std::scoped_lock lock{guest_threads_mutex};
    if (!IsGuestThreadsPaused()) {
        return;
    }
    Libraries::Kernel::ResumeProcessTime();
    guest_threads_paused = 0;
    guest_threads_paused.notify_all();
#ifdef _WIN32
    for (void* thread : suspended_threads) {
        ResumeThread(thread);
        CloseHandle(thread);
    }
    suspended_threads.clear();
#endif
}

void DebugStateImpl::CollectShader(ShaderDump shader) {
    std::scoped_lock lock{shader_dump_list_mutex};
    for (const auto& dump : shader_dump_list) {
        if (dump.name == shader.name) {
            return;
        }
    }
    shader_dump_list.push_back(std::move(shader));
}
