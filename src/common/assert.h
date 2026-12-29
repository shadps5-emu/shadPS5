// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  Copied from shadPS4 Emulator Project
//   2026-11-30  Fixed ASSERT macro
//   2026-12-03  SetCrashCleanup, for the signal handlers to be removed before an assert crashes.
//   2026-12-29  ReportFatalError, for the launcher to say why the emulator ended.

#pragma once

#include <string_view>

#include "common/logging/log.h"

// Sometimes we want to try to continue even after hitting an assert.
// However touching this file yields a global recompilation as this header is included almost
// everywhere. So let's just move the handling of the failed assert to a single cpp file.

void assert_fail_impl();
[[noreturn]] void unreachable_impl();

namespace Common {
// What a failed assert does before it crashes: removing the signal handlers, so the crash goes to
// the OS.
void SetCrashCleanup(void (*cleanup)());

// Who's told why the emulator can't go on. It may be called on any thread, also in a signal
// handler.
void SetFatalErrorListener(void (*listener)(std::string_view error));

// Tells the listener why the emulator is about to end, a failed assert included. It doesn't log it
// and doesn't end the emulator.
void ReportFatalError(std::string_view error);
} // namespace Common

#ifdef _MSC_VER
#define SHAD_NO_INLINE __declspec(noinline)
#else
#define SHAD_NO_INLINE __attribute__((cold, noinline))
#endif

namespace Common::Detail {

void LogFailure(const char* file, int line, const char* func, fmt::string_view format,
                fmt::format_args args);

template <typename... Args>
SHAD_NO_INLINE void AssertFail(const char* file, int line, const char* func,
                               fmt::format_string<Args...> format, Args... args) {
    LogFailure(file, line, func, format.get(), fmt::make_format_args(args...));
    assert_fail_impl();
}

template <typename... Args>
[[noreturn]] SHAD_NO_INLINE void UnreachableFail(const char* file, int line, const char* func,
                                                 fmt::format_string<Args...> format, Args... args) {
    LogFailure(file, line, func, format.get(), fmt::make_format_args(args...));
    unreachable_impl();
}

} // namespace Common::Detail

#define ASSERT(_a_)                                                                                \
    do {                                                                                           \
        if (!(_a_)) [[unlikely]] {                                                                 \
            [&, shad_func_ = __func__]() SHAD_NO_INLINE {                                          \
                Common::Detail::AssertFail(__FILE__, __LINE__, shad_func_, "Assertion Failed!\n"); \
            }();                                                                                   \
        }                                                                                          \
    } while (false)

#define ASSERT_MSG(_a_, ...)                                                                       \
    do {                                                                                           \
        if (!(_a_)) [[unlikely]] {                                                                 \
            Common::Detail::AssertFail(__FILE__, __LINE__, __func__,                               \
                                       "Assertion Failed!\n" __VA_ARGS__);                         \
        }                                                                                          \
    } while (0)

#define UNREACHABLE()                                                                              \
    Common::Detail::UnreachableFail(__FILE__, __LINE__, __func__, "Unreachable code!\n")

#define UNREACHABLE_MSG(...)                                                                       \
    Common::Detail::UnreachableFail(__FILE__, __LINE__, __func__, "Unreachable code!\n" __VA_ARGS__)

#ifdef _DEBUG
#define DEBUG_ASSERT(_a_) ASSERT(_a_)
#define DEBUG_ASSERT_MSG(_a_, ...) ASSERT_MSG(_a_, __VA_ARGS__)
#else // not debug
#define DEBUG_ASSERT(_a_)                                                                          \
    do {                                                                                           \
    } while (0)
#define DEBUG_ASSERT_MSG(_a_, _desc_, ...)                                                         \
    do {                                                                                           \
    } while (0)
#endif

#define UNIMPLEMENTED() ASSERT_MSG(false, "Unimplemented code!")
#define UNIMPLEMENTED_MSG(...) ASSERT_MSG(false, __VA_ARGS__)

#define UNIMPLEMENTED_IF(cond) ASSERT_MSG(!(cond), "Unimplemented code!")
#define UNIMPLEMENTED_IF_MSG(cond, ...) ASSERT_MSG(!(cond), __VA_ARGS__)
