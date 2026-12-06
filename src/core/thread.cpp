// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's thread.cpp. A host thread is joined when its guest thread is
//               collected, so nothing uses its stack or its NativeThread after.
//   2026-12-06  Join reads the pthread_t as Create wrote it, which builds on macOS too.

#include <algorithm>
#include "common/alignment.h"
#include "common/arch.h"
#include "common/assert.h"
#include "core/thread.h"
#ifdef _WIN64
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <pthread.h>
#include <unistd.h>
#ifdef ARCH_X86_64
#include <xmmintrin.h>
#endif
#endif
#if defined(_WIN64) && defined(ARCH_X86_64)
#include <xmmintrin.h>
#endif

namespace Core {

static constexpr u32 PROSPERO_MXCSR = 0x9fc0;
static constexpr u32 PROSPERO_FPUCW = 0x037f;

NativeThread::NativeThread() : native_handle{0} {}

NativeThread::~NativeThread() {}

int NativeThread::Create(ThreadFunc func, void* arg) {
#ifndef _WIN64
    pthread_t* pthr = reinterpret_cast<pthread_t*>(&native_handle);
    return pthread_create(pthr, nullptr, func, arg);
#else
    native_handle = CreateThread(nullptr, 0, func, arg, 0, nullptr);
    if (native_handle == nullptr) {
        return GetLastError();
    }
    return 0;
#endif
}

void NativeThread::Exit() {
    if (!native_handle) {
        return;
    }

    tid = 0;

#ifdef _WIN64
    ExitThread(0);
#else
    // Disable and free the signal stack.
    stack_t sig_stack{};
    sig_stack.ss_flags = SS_DISABLE;
    sigaltstack(&sig_stack, nullptr);

    if (sig_stack_ptr) {
        free(sig_stack_ptr);
        sig_stack_ptr = nullptr;
    }

    pthread_exit(nullptr);
#endif
}

void NativeThread::Join() {
    if (!native_handle) {
        return;
    }
#ifdef _WIN64
    WaitForSingleObject(native_handle, INFINITE);
    CloseHandle(native_handle);
    native_handle = nullptr;
#else
    // Read as Create wrote it: pthread_t is an integer on Linux, a pointer on macOS.
    pthread_join(*reinterpret_cast<pthread_t*>(&native_handle), nullptr);
    native_handle = 0;
#endif
}

void NativeThread::Initialize() {
#ifdef ARCH_X86_64
    // Set MXCSR and FPUCW registers to the values used by Prospero.
    _mm_setcsr(PROSPERO_MXCSR);
    asm volatile("fldcw %0" : : "m"(PROSPERO_FPUCW));
#endif
#if _WIN64
    tid = GetCurrentThreadId();
#else
    tid = (u64)pthread_self();

    // Set up an alternate signal handler stack to avoid overflowing small thread stacks.
    const size_t page_size = getpagesize();
    const size_t sig_stack_size = Common::AlignUp(std::max<size_t>(64_KB, MINSIGSTKSZ), page_size);
    ASSERT_MSG(posix_memalign(&sig_stack_ptr, page_size, sig_stack_size) == 0,
               "Failed to allocate signal stack: {}", errno);

    stack_t sig_stack;
    sig_stack.ss_sp = sig_stack_ptr;
    sig_stack.ss_size = sig_stack_size;
    sig_stack.ss_flags = 0;
    ASSERT_MSG(sigaltstack(&sig_stack, nullptr) == 0, "Failed to set signal stack: {}", errno);
#endif
}

} // namespace Core
