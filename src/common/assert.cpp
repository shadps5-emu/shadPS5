// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  Copied from shadPS4 Emulator Project. shadPS5 has no signal handlers or emulator
//               shutdown yet, so a failed assert flushes the log and crashes.
//  2026-12-03   It removes the signal handlers first, through SetCrashCleanup.
//   2026-12-29  It tells ReportFatalError's listener why.

#include <atomic>
#include <stdexcept>
#include <string>
#include <fmt/format.h>

#include "common/arch.h"
#include "common/assert.h"

#if defined(ARCH_X86_64)
#define Crash() __asm__ __volatile__("int $3")
#elif defined(ARCH_ARM64)
#define Crash() __asm__ __volatile__("brk 0")
#else
#error "Missing Crash() implementation for target CPU architecture."
#endif

namespace Common {
static std::atomic<void (*)()> g_crash_cleanup{nullptr};
static std::atomic<void (*)(std::string_view)> g_fatal_error_listener{nullptr};

void SetCrashCleanup(void (*cleanup)()) {
    g_crash_cleanup = cleanup;
}

void SetFatalErrorListener(void (*listener)(std::string_view error)) {
    g_fatal_error_listener = listener;
}

void ReportFatalError(std::string_view error) {
    if (auto* listener = g_fatal_error_listener.load()) {
        listener(error);
    }
}

void Detail::LogFailure(const char* file, int line, const char* func, fmt::string_view format,
                        fmt::format_args args) {
    Log::VLog(Log::Class::Debug, Log::Level::Critical, file, line, func, format, args);
    ReportFatalError(fmt::vformat(format, args));
}
} // namespace Common

void assert_fail_impl() {
    // TODO: shut the emulator down first, as shadPS4 does.
    if (auto* cleanup = Common::g_crash_cleanup.load()) {
        cleanup();
    }
    Common::Log::Flush();
    Crash();
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    Common::ReportFatalError(msg);
    assert_fail_impl();
}
