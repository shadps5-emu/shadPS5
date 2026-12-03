// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  Copied from shadPS4 Emulator Project. shadPS5 has no signal handlers or emulator
//               shutdown yet, so a failed assert flushes the log and crashes.
//  2026-12-03   It removes the signal handlers first, through SetCrashCleanup.

#include <atomic>
#include <stdexcept>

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

void SetCrashCleanup(void (*cleanup)()) {
    g_crash_cleanup = cleanup;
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
    assert_fail_impl();
}
