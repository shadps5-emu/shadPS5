// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's tls.cpp. macOS keeps the TCB in a pthread key, as on POSIX hosts
//               that aren't x86-64, instead of an LDT entry: guest fs reads are patched there as
//               on Windows. Linux reads the TCB through gs, where shadPS4 uses the guest
//               thread's pointer.
//   2026-12-08  Linux's SetTcbBase and GetTcbBase are noinline, so that a ThinLTO Release build
//               links with GNU ld.
//   2026-12-13  Taken from shadPS5 again, with guest threads: InitializeTLS sets the guest
//               thread's TCB.

#include <mutex>
#include "common/arch.h"
#include "common/assert.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/tls.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__FreeBSD__)
#include <machine/sysarch.h>
#else
#include <pthread.h>
#endif
#if defined(__linux__) && defined(ARCH_X86_64)
#include <asm/prctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Core {

#ifdef _WIN32

// Windows

static DWORD slot = 0;
static std::once_flag slot_alloc_flag;

static void AllocTcbKey() {
    slot = TlsAlloc();
}

u32 GetTcbKey() {
    std::call_once(slot_alloc_flag, &AllocTcbKey);
    return slot;
}

void SetTcbBase(void* image_address) {
    const BOOL result = TlsSetValue(GetTcbKey(), image_address);
    ASSERT(result != 0);
}

Tcb* GetTcbBase() {
    return reinterpret_cast<Tcb*>(TlsGetValue(GetTcbKey()));
}

#elif defined(ARCH_X86_64) && !defined(__APPLE__)

// Linux x86_64

// Whether this thread's gs points at a TCB. Reading gs:[0] without one would fault.
static thread_local bool tcb_set = false;

// SetTcbBase and GetTcbBase are noinline so that ThinLTO doesn't import them into other files:
// tcb_set would then be exported, and where the imported copy is optimized away its object can
// keep an undefined non-TLS tcb_set, which GNU ld refuses next to the TLS one ("TLS reference ...
// mismatches non-TLS reference").

#if defined(__FreeBSD__)
[[gnu::noinline]] void SetTcbBase(void* image_address) {
    amd64_set_gsbase(image_address);
    tcb_set = image_address != nullptr;
}
#else
[[gnu::noinline]] void SetTcbBase(void* image_address) {
    const int ret = syscall(SYS_arch_prctl, ARCH_SET_GS, (unsigned long)image_address);
    ASSERT_MSG(ret == 0, "Failed to set GS base: errno {}", errno);
    tcb_set = image_address != nullptr;
}
#endif

[[gnu::noinline]] Tcb* GetTcbBase() {
    // The TCB's first field points to itself.
    if (!tcb_set) {
        return nullptr;
    }
    Tcb* tcb;
    asm volatile("mov %%gs:0x0, %0" : "=r"(tcb));
    return tcb;
}

#else

// macOS, and POSIX non-x86_64
// Just sets up a simple thread-local variable to store it, then instruction patching or
// translation can point code to it.

static pthread_key_t slot = 0;
static std::once_flag slot_alloc_flag;

static void AllocTcbKey() {
    ASSERT(pthread_key_create(&slot, nullptr) == 0);
}

#ifdef __APPLE__
u32 GetTcbKey() {
    std::call_once(slot_alloc_flag, &AllocTcbKey);
    return static_cast<u32>(slot);
}
#else
pthread_key_t GetTcbKey() {
    std::call_once(slot_alloc_flag, &AllocTcbKey);
    return slot;
}
#endif

void SetTcbBase(void* image_address) {
    ASSERT(pthread_setspecific(GetTcbKey(), image_address) == 0);
}

Tcb* GetTcbBase() {
    return static_cast<Tcb*>(pthread_getspecific(GetTcbKey()));
}

#endif

thread_local std::once_flag init_tls_flag;

void InitializeTLS() {
    std::call_once(init_tls_flag, [] { SetTcbBase(Libraries::Kernel::g_curthread->tcb); });
}

} // namespace Core
