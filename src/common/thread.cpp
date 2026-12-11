// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  The thread naming of shadPS4's thread.cpp, in place of the stubs that named every
//               thread "main". shadPS4 keeps a guest thread's whole name in its Pthread; here it's
//               kept in the thread itself, for the host's threads too, as Linux truncates the
//               system's names to 15 characters.

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string>

#include "common/error.h"
#include "common/logging/log.h"
#include "common/thread.h"
#ifdef __APPLE__
#include <pthread.h>
#elif defined(_WIN32)
#include <windows.h>
#include "common/string_util.h"
#else
#if defined(__Bitrig__) || defined(__DragonFly__) || defined(__FreeBSD__) || defined(__OpenBSD__)
#include <pthread_np.h>
#else
#include <pthread.h>
#endif
#endif

namespace Common {

namespace {
// The calling thread's whole name, which the system's may be cut from.
thread_local std::string current_thread_name;
} // namespace

#ifdef _WIN32

// Sets the debugger-visible name of the current thread.
void SetCurrentThreadName(const char* name) {
    current_thread_name = name;
#ifdef _MSC_VER
    SetThreadDescription(GetCurrentThread(), UTF8ToUTF16W(name).data());
#endif
}

void SetThreadName([[maybe_unused]] void* thread, [[maybe_unused]] const char* name) {
#ifdef _MSC_VER
    SetThreadDescription(thread, UTF8ToUTF16W(name).data());
#endif
}

#else // !_WIN32, so must be POSIX threads

void SetCurrentThreadName(const char* name) {
    current_thread_name = name;
#ifdef __APPLE__
    pthread_setname_np(name);
#elif defined(__Bitrig__) || defined(__DragonFly__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    pthread_set_name_np(pthread_self(), name);
#elif defined(__NetBSD__)
    pthread_setname_np(pthread_self(), "%s", (void*)name);
#elif defined(__linux__)
    // Linux limits thread names to 15 characters and will outright reject any
    // attempt to set a longer name with ERANGE.
    std::string truncated(name, std::min(std::strlen(name), static_cast<std::size_t>(15)));
    if (int e = pthread_setname_np(pthread_self(), truncated.c_str())) {
        errno = e;
        LOG_ERROR(Common, "Failed to set thread name to '{}': {}", truncated, GetLastErrorMsg());
    }
#else
    pthread_setname_np(pthread_self(), name);
#endif
}

void SetThreadName([[maybe_unused]] void* thread, [[maybe_unused]] const char* name) {
    // TODO
}

#endif

std::string GetCurrentThreadName() {
    if (!current_thread_name.empty()) {
        return current_thread_name;
    }
#if defined(_WIN32) && defined(_MSC_VER)
    PWSTR name{};
    if (FAILED(GetThreadDescription(GetCurrentThread(), &name)) || name == nullptr) {
        return "<unknown name>";
    }
    const auto result = Common::UTF16ToUTF8(name);
    LocalFree(name);
    return result;
#elif defined(_WIN32)
    return "<unknown name>";
#else
    char name[256];
    if (pthread_getname_np(pthread_self(), name, sizeof(name)) != 0) {
        return "<unknown name>";
    }
    return std::string{name};
#endif
}

} // namespace Common
