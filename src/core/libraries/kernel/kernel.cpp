// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's kernel.cpp: the stack guard, stack_chk_fail, errno and RegisterLib,
//               with the runtime linker's and the memory functions only. No service thread,
//               environment or program name yet.
//   2026-11-25  The mutexes.
//   2026-11-25  The condition variables.
//   2026-11-25  NativeToPosixErrno and SetPosixErrno.
//   2026-11-25  The time functions.
//   2026-12-07  The kernel semaphores.
//   2026-12-07  open, close, read, write and lseek.
//   2026-12-07  The event queues.
//   2026-12-10  Thread-specific data.
//   2026-12-10  The kernel event flags.

#include <cerrno>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/tcb.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "core/linker.h"

namespace Libraries::Kernel {

static u64 g_stack_chk_guard = 0xDEADBEEF54321ABC; // dummy return

static PS5_SYSV_ABI void stack_chk_fail() {
    void* caller = __builtin_return_address(0);
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    auto* mod = linker ? linker->FindByAddress(reinterpret_cast<VAddr>(caller)) : nullptr;
    if (mod) {
        LOG_CRITICAL(Lib_Kernel, "called from {:p} (module: {}, offset: {:#x})", caller, mod->name,
                     reinterpret_cast<VAddr>(caller) - mod->GetBaseAddress());
    } else {
        LOG_CRITICAL(Lib_Kernel, "called from {:p} (unknown module)", caller);
    }
    UNREACHABLE();
}

static thread_local s32 g_posix_errno = 0;

s32* PS5_SYSV_ABI __Error() {
    return &g_posix_errno;
}

void ErrSceToPosix(s32 error) {
    g_posix_errno = error - PROSPERO_KERNEL_ERROR_UNKNOWN;
}

s32 ErrnoToSceKernelError(s32 error) {
    return error + PROSPERO_KERNEL_ERROR_UNKNOWN;
}

s32 NativeToPosixErrno(s32 const e) {
    // Some error numbers are different between supported OSes
    switch (e) {
    case 0:
        return 0;
    case EPERM:
        return POSIX_EPERM;
        break;
    case ENOENT:
        return POSIX_ENOENT;
        break;
    case EINTR:
        return POSIX_EINTR;
        break;
    case EDEADLK:
        return POSIX_EDEADLK;
        break;
    case ENOMEM:
        return POSIX_ENOMEM;
        break;
    case EACCES:
        return POSIX_EACCES;
        break;
    case EFAULT:
        return POSIX_EFAULT;
        break;
    case EINVAL:
        return POSIX_EINVAL;
        break;
    case ENOSPC:
        return POSIX_ENOSPC;
        break;
    case ERANGE:
        return POSIX_ERANGE;
        break;
    case EAGAIN:
        return POSIX_EAGAIN;
        break;
    case ETIMEDOUT:
        return POSIX_ETIMEDOUT;
        break;
    default:
        LOG_WARNING(Kernel, "Unhandled errno {}", e);
        return e;
    }
}

void SetPosixErrno(s32 e) {
    g_posix_errno = NativeToPosixErrno(e);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    // TODO: the service thread, and the other parts of libkernel as they're ported. shadPS4
    // registers the runtime linker's functions in RegisterThreads.
    Libraries::Kernel::RegisterRtld(sym);
    Libraries::Kernel::RegisterMemory(sym);
    Libraries::Kernel::RegisterProcess(sym);
    Libraries::Kernel::RegisterThreadAttr(sym);
    Libraries::Kernel::RegisterThread(sym);
    Libraries::Kernel::RegisterMutex(sym);
    Libraries::Kernel::RegisterCond(sym);
    Libraries::Kernel::RegisterSpec(sym);
    Libraries::Kernel::RegisterTime(sym);
    Libraries::Kernel::RegisterSemaphore(sym);
    Libraries::Kernel::RegisterEventFlag(sym);
    Libraries::Kernel::RegisterFileSystem(sym);
    Libraries::Kernel::RegisterEventQueue(sym);

    LIB_OBJ("f7uOxY9mM1U", "libkernel", 1, "libkernel", &g_stack_chk_guard);
    LIB_FUNCTION("Ou3iL1abvng", "libkernel", 1, "libkernel", stack_chk_fail);
    LIB_FUNCTION("9BcDykPmo1I", "libkernel", 1, "libkernel", __Error);
}

} // namespace Libraries::Kernel
