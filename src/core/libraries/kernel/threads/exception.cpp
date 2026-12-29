// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's exception.cpp: the two sceKernelDebugRaiseException functions, by
//               the errors the games' libc.prx raises. The one for release mode logs and returns:
//               libc calls it in every exit(), and before it prints a failed assert. No signal
//               reaches a game yet, so _sigprocmask blocks none and signal keeps no handler.
//   2026-12-29  From shadPS4's exception.cpp: the exception handlers, and sceKernelRaiseException
//               to run one on another thread. Unity's garbage collector stops the game's threads
//               with it. The changes a handler makes to the context aren't kept.

#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <string>
#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/signal_context.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/host_call.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"

#ifdef _WIN32
#include <windows.h>
#include "common/ntapi.h"
#else
#include <csignal>
#include <pthread.h>
#endif

namespace Libraries::Kernel {

namespace {

// What libc.prx raises the error for.
const char* ErrorText(u32 error) {
    switch (error) {
    case 0xA0020001:
    case 0xA0020002:
        return "main returned";
    case 0xA0020003:
    case 0xA0020004:
        return "exit";
    case 0xA0020005:
    case 0xA0020006:
        return "_Exit";
    case 0xA002000C:
    case 0xA002000D:
        return "quick_exit";
    case 0xA0020007:
        return "a failed assert";
    case 0xA0020008:
        return "std::terminate";
    case 0xA0020009:
        return "std::unexpected";
    case 0xA0020012:
        return "the game's malloc replacement isn't whole";
    case 0xA0020013:
        return "malloc couldn't start";
    default:
        return "unknown";
    }
}

std::string CallerText() {
    const VAddr caller = Core::g_guest_caller_address;
    const auto* module = Core::CurProc().p_dynlib.GetLibByAddr(caller, 1);
    return module != nullptr ? fmt::format("{}+{:#x}", module->name, caller - module->relocbase)
                             : fmt::format("{:#x}", caller);
}

std::array<std::atomic<ProsperoKernelExceptionHandler>, POSIX_SIGNAL_MAX> g_exception_handlers{};

bool CanHaveExceptionHandler(s32 sig) {
    switch (sig) {
    case POSIX_SIGHUP:
    case POSIX_SIGILL:
    case POSIX_SIGFPE:
    case POSIX_SIGBUS:
    case POSIX_SIGSEGV:
    case POSIX_SIGUSR1:
        return true;
    default:
        return false;
    }
}

// Runs on the interrupted thread, which may hold any of the emulator's locks: nothing here may
// take one, the log's among them.
void RunExceptionHandler(void* host_context) {
    const auto handler = g_exception_handlers[POSIX_SIGUSR1 - 1].load();
    if (handler == nullptr || g_curthread == nullptr) {
        return;
    }
    const auto regs = Common::GetRegisters(host_context);
    Ucontext context{};
    auto& mc = context.uc_mcontext;
    mc.mc_rdi = regs.rdi;
    mc.mc_rsi = regs.rsi;
    mc.mc_rdx = regs.rdx;
    mc.mc_rcx = regs.rcx;
    mc.mc_r8 = regs.r8;
    mc.mc_r9 = regs.r9;
    mc.mc_rax = regs.rax;
    mc.mc_rbx = regs.rbx;
    mc.mc_rbp = regs.rbp;
    mc.mc_r10 = regs.r10;
    mc.mc_r11 = regs.r11;
    mc.mc_r12 = regs.r12;
    mc.mc_r13 = regs.r13;
    mc.mc_r14 = regs.r14;
    mc.mc_r15 = regs.r15;
    mc.mc_rip = regs.rip;
    mc.mc_rsp = regs.rsp;
    const s32 saved_errno = *__Error();
    handler(POSIX_SIGUSR1, &context);
    *__Error() = saved_errno;
}

#ifdef _WIN32
void __stdcall HostInterrupt(void*, void*, void*, PCONTEXT context) {
    const DWORD saved_error = GetLastError();
    // GetRegisters takes what an exception handler is given.
    EXCEPTION_POINTERS pointers{.ExceptionRecord = nullptr, .ContextRecord = context};
    RunExceptionHandler(&pointers);
    SetLastError(saved_error);
}

bool Interrupt(Pthread* thread) {
    if (NtQueueApcThreadEx == nullptr) {
        Common::NtApi::Initialize();
    }
    // A special APC interrupts a thread that isn't waiting too.
    USER_APC_OPTION option{};
    option.UserApcFlags = QueueUserApcFlagsSpecialUserApc;
    return NtQueueApcThreadEx(reinterpret_cast<HANDLE>(thread->native_thr->GetHandle()), option,
                              HostInterrupt, nullptr, nullptr, nullptr) == 0;
}
#else
void HostInterrupt(int, siginfo_t*, void* context) {
    const int saved_errno = errno;
    RunExceptionHandler(context);
    errno = saved_errno;
}

bool Interrupt(Pthread* thread) {
    static const bool installed = [] {
        struct sigaction action{};
        action.sa_sigaction = HostInterrupt;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        sigemptyset(&action.sa_mask);
        return sigaction(SIGUSR1, &action, nullptr) == 0;
    }();
    // Read as NativeThread wrote it: pthread_t is an integer on Linux, a pointer on macOS.
    const uintptr_t handle = thread->native_thr->GetHandle();
    pthread_t native{};
    std::memcpy(&native, &handle, sizeof(native));
    return installed && pthread_kill(native, SIGUSR1) == 0;
}
#endif

} // namespace

s32 PS5_SYSV_ABI _is_signal_return([[maybe_unused]] VAddr pc) {
    return 0;
}

s32 PS5_SYSV_ABI _sigprocmask(s32 how, const Sigset* set, Sigset* oset) {
    if (set != nullptr && (how < POSIX_SIG_BLOCK || how > POSIX_SIG_SETMASK)) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (oset != nullptr) {
        *oset = {};
    }
    return 0;
}

SigHandler PS5_SYSV_ABI posix_signal(s32 sig, SigHandler func) {
    if (sig < 1 || sig > POSIX_SIGNAL_MAX || sig == POSIX_SIGKILL || sig == POSIX_SIGSTOP) {
        LOG_ERROR(Lib_Kernel, "No handler can be set for signal {}", sig);
        *__Error() = POSIX_EINVAL;
        return reinterpret_cast<SigHandler>(-1);
    }
    LOG_ERROR(Lib_Kernel, "(STUBBED) signal = {}, handler = {:#x}", sig,
              reinterpret_cast<VAddr>(func));
    // The default handler.
    return nullptr;
}

s32 PS5_SYSV_ABI sceKernelInstallExceptionHandler(s32 sig, ProsperoKernelExceptionHandler handler) {
    if (!CanHaveExceptionHandler(sig)) {
        LOG_ERROR(Lib_Kernel, "No handler can be installed for signal {}", sig);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    ProsperoKernelExceptionHandler none = nullptr;
    if (!g_exception_handlers[sig - 1].compare_exchange_strong(none, handler)) {
        LOG_ERROR(Lib_Kernel, "Signal {} has a handler already", sig);
        return PROSPERO_KERNEL_ERROR_EAGAIN;
    }
    if (sig == POSIX_SIGUSR1) {
        LOG_INFO(Lib_Kernel, "signal = {}, handler = {:#x}", sig, reinterpret_cast<VAddr>(handler));
    } else {
        // TODO: the game's handlers for its faults.
        LOG_WARNING(Lib_Kernel, "signal = {}, handler = {:#x}, which isn't called for faults yet",
                    sig, reinterpret_cast<VAddr>(handler));
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelRemoveExceptionHandler(s32 sig) {
    if (!CanHaveExceptionHandler(sig)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    g_exception_handlers[sig - 1] = nullptr;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelRaiseException(Pthread* thread, s32 sig) {
    if (sig != POSIX_SIGUSR1) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    // Without a lock: a thread stopped in a handler could hold it.
    if (thread == nullptr || thread->magic != Pthread::ThrMagic || !thread->native_thr) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    return Interrupt(thread) ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ESRCH;
}

void ResetExceptionHandlers() {
    for (auto& handler : g_exception_handlers) {
        handler = nullptr;
    }
}

s32 PS5_SYSV_ABI sceKernelDebugRaiseException(u32 error, s64 unk) {
    if (unk != 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    LOG_CRITICAL(Lib_Kernel, "The game stopped with error {:#x} ({}), from {}", error,
                 ErrorText(error), CallerText());
    UNREACHABLE_MSG("The game stopped with error {:#x} ({})", error, ErrorText(error));
}

s32 PS5_SYSV_ABI sceKernelDebugRaiseExceptionOnReleaseMode(u32 error, s64 unk) {
    if (unk != 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    LOG_WARNING(Lib_Kernel, "error = {:#x} ({}), from {}", error, ErrorText(error), CallerText());
    return PROSPERO_OK;
}

void RegisterException(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&_is_signal_return>("crb5j7mkk1c");
    lib.Export<&_sigprocmask>("6xVpy0Fdq+I");
    lib.Export<&posix_signal>("VADc3MNQ3cM");
    lib.Export<&sceKernelDebugRaiseException>("OMDRKKAZ8I4");
    lib.Export<&sceKernelDebugRaiseExceptionOnReleaseMode>("zE-wXIZjLoM");
    for (const char* name : {"libkernel", "libkernel_exception", "libkernel_unity"}) {
        auto& library = module.AddLibrary(name, 1, "libkernel");
        library.Export<&sceKernelInstallExceptionHandler>("WkwEd3N7w0Y");
        library.Export<&sceKernelRemoveExceptionHandler>("Qhv5ARAoOEc");
    }
    module.AddLibrary("libkernel_unity", 1, "libkernel")
        .Export<&sceKernelRaiseException>("il03nluKfMk");
}

} // namespace Libraries::Kernel
