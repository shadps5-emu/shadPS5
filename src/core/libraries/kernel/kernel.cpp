// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's kernel.cpp: the stack guard, stack_chk_fail, errno and RegisterLib,
//               with the runtime linker's and the memory functions only. No service thread,
//               environment or program name yet.
//   2026-12-13  Registered as an HLE module, with the process functions and the process entry the
//               new linker starts the game with, as in shadPS4. stack_chk_fail finds the caller's
//               module through the linker.
//   2026-12-13  shadPS5's NativeToPosixErrno and SetPosixErrno, and the threads, their
//               mutexes, condition variables, rwlocks and keys, and the time functions, as
//               shadPS5 registers them.
//   2026-12-14  Registers the file system.
//   2026-12-15  The kernel semaphores.
//   2026-12-23  The exceptions a game raises, and the signals.

#include <cerrno>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/kernel/dynlib.h"
#include "core/libraries/kernel/apr.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/tcb.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

static u64 g_stack_chk_guard = 0xDEADBEEF54321ABC; // dummy return

static PS5_SYSV_ABI void stack_chk_fail() {
    void* caller = reinterpret_cast<void*>(Core::g_guest_caller_address);
    auto& dl = Core::CurProc().p_dynlib;
    auto* mod = dl.GetLibByAddr(reinterpret_cast<VAddr>(caller), 1);
    if (mod) {
        LOG_CRITICAL(Lib_Kernel, "called from {:p} (module: {}, offset: {:#x})", caller, mod->name,
                     reinterpret_cast<VAddr>(caller) - mod->relocbase);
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

s32 ErrnoToSceKernelError(s32 error) {
    return error + PROSPERO_KERNEL_ERROR_UNKNOWN;
}

void RegisterLib(HleModuleDefinition& module) {
    module.entry = HleProcessEntry;
    module.AddLibrary("libkernel", 1, "libkernel");
    module.AddLibrary("libScePosix", 1, "libkernel");

    // TODO: the service thread, and the other parts of libkernel as they're ported. shadPS4
    // registers the runtime linker's functions in RegisterThreads.
    Libraries::Kernel::RegisterRtld(module);
    Libraries::Kernel::RegisterMemory(module);
    Libraries::Kernel::RegisterProcess(module);
    Libraries::Kernel::RegisterThreadAttr(module);
    Libraries::Kernel::RegisterThread(module);
    Libraries::Kernel::RegisterMutex(module);
    Libraries::Kernel::RegisterCond(module);
    Libraries::Kernel::RegisterRwlock(module);
    Libraries::Kernel::RegisterBarrier(module);
    Libraries::Kernel::RegisterSpinlock(module);
    Libraries::Kernel::RegisterSemaphore(module);
    Libraries::Kernel::RegisterEventFlag(module);
    Libraries::Kernel::RegisterSpec(module);
    Libraries::Kernel::RegisterException(module);
    Libraries::Kernel::RegisterTime(module);
    Libraries::Kernel::RegisterFileSystem(module);
    Libraries::Kernel::RegisterEventQueue(module);
    Libraries::Kernel::RegisterApr(module);

    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&g_stack_chk_guard>("f7uOxY9mM1U");
    lib.Export<&stack_chk_fail>("Ou3iL1abvng");
    lib.Export<&__Error>("9BcDykPmo1I");
}

} // namespace Libraries::Kernel
