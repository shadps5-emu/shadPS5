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
//   2027-01-01  A raised exception no longer stops a thread inside the emulator, where it may hold
//               a lock that the other threads need to go on: it waits until the thread is back in
//               the game's code, or in a wait that can be interrupted. One raised while the handler
//               runs comes after it.

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/signal_context.h"
#include "common/thread.h"
#include "core/kernel/address_space.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/host_call.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/interrupt.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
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

void RunExceptionHandler(void* host_context) {
    const auto handler = g_exception_handlers[POSIX_SIGUSR1 - 1].load();
    if (handler == nullptr) {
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
    g_num_interrupts++;
}

// Runs the handler for what was raised on the current thread, also while it ran.
void Deliver(Pthread* thread, void* host_context) {
    // The handler's own waits are interruptible, but don't run another: the signal is blocked in
    // it.
    const bool interruptible = g_interruptible.exchange(false);
    while (thread->exception_pending.exchange(false)) {
        g_in_exception_handler = true;
        g_interrupt_pending = false;
        RunExceptionHandler(host_context);
        g_in_exception_handler = false;
    }
    g_interruptible = interruptible;
}

bool IsGameCode(VAddr address) {
    return address >= Core::SYSTEM_MANAGED_MIN && address <= Core::USER_MAX;
}

#ifndef _WIN32
// The thread interrupted itself, to run the handler where it is.
constinit thread_local std::atomic<bool> g_deliver_here{false};
#endif

// Runs on the interrupted thread, which may be anywhere, with any of the emulator's locks: nothing
// here may take one, the log's among them.
void OnInterrupt(void* host_context) {
    Pthread* thread = g_curthread;
    if (thread == nullptr) {
        return;
    }
    thread->interrupt_queued = false;
    if (!thread->exception_pending || g_in_exception_handler) {
        return;
    }
    bool can_deliver = g_interruptible || IsGameCode(Common::GetRegisters(host_context).rip);
#ifndef _WIN32
    can_deliver |= g_deliver_here;
#endif
    if (can_deliver) {
        Deliver(thread, host_context);
    } else {
        g_interrupt_pending = true;
    }
}

#ifdef _WIN32
void __stdcall HostInterrupt(void*, void*, void*, PCONTEXT context) {
    const DWORD saved_error = GetLastError();
    const int saved_errno = errno;
    // GetRegisters takes what an exception handler is given.
    EXCEPTION_POINTERS pointers{.ExceptionRecord = nullptr, .ContextRecord = context};
    OnInterrupt(&pointers);
    errno = saved_errno;
    SetLastError(saved_error);
}

bool SendInterrupt(Pthread* thread) {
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
    OnInterrupt(context);
    errno = saved_errno;
}

bool SendInterrupt(Pthread* thread) {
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

// With the thread's lock, so that it doesn't end meanwhile. One that hasn't started is interrupted
// later.
bool Interrupt(Pthread* thread) {
    if (!thread->native_ready || thread->interrupt_queued.exchange(true)) {
        return true;
    }
    if (!SendInterrupt(thread)) {
        thread->interrupt_queued = false;
        return false;
    }
    return true;
}

// Interrupts the threads again that were inside the emulator, until their handler runs: one may go
// back to the game's code, or into a wait, without having seen that it's to run it.
class InterruptRetrier {
public:
    static InterruptRetrier& Instance() {
        // Never destroyed, as its thread runs until the process ends.
        static auto* const instance = new InterruptRetrier;
        return *instance;
    }

    void Add(Pthread* thread) {
        {
            std::scoped_lock lock{m_mutex};
            AddLocked(thread);
        }
        m_added.notify_one();
    }

    void Clear() {
        std::scoped_lock lock{m_mutex};
        m_threads.clear();
    }

private:
    InterruptRetrier() {
        std::thread{[this] { Run(); }}.detach();
    }

    void AddLocked(Pthread* thread) {
        if (std::ranges::find(m_threads, thread) == m_threads.end()) {
            m_threads.push_back(thread);
        }
    }

    [[noreturn]] void Run() {
        Common::SetCurrentThreadName("shadPS5:Exceptions");
        std::vector<Pthread*> threads;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            {
                std::unique_lock lock{m_mutex};
                for (Pthread* thread : threads) {
                    AddLocked(thread);
                }
                m_added.wait(lock, [this] { return !m_threads.empty(); });
                threads = std::exchange(m_threads, {});
            }
            std::erase_if(threads, [](Pthread* thread) { return !Retry(thread); });
        }
    }

    // Whether it's still to run its handler.
    static bool Retry(Pthread* thread) {
        if (ThrState::Instance()->FindThread(thread, false) != 0) {
            return false;
        }
        std::scoped_lock lock{std::adopt_lock, *thread->lock};
        return thread->exception_pending && Interrupt(thread);
    }

    std::mutex m_mutex;
    std::condition_variable m_added;
    std::vector<Pthread*> m_threads;
};

} // namespace

void RunPendingInterrupt() {
    g_interrupt_pending = false;
    Pthread* thread = g_curthread;
    if (thread == nullptr || g_in_exception_handler || !thread->exception_pending) {
        return;
    }
#ifdef _WIN32
    const DWORD saved_error = GetLastError();
    const int saved_errno = errno;
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_POINTERS pointers{.ExceptionRecord = nullptr, .ContextRecord = &context};
    Deliver(thread, &pointers);
    errno = saved_errno;
    SetLastError(saved_error);
#else
    // From a signal, as when it interrupts the game's code, for its context and its stack.
    g_deliver_here = true;
    pthread_kill(pthread_self(), SIGUSR1);
    g_deliver_here = false;
#endif
}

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
    if (ThrState::Instance()->FindThread(thread, false) != 0) {
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    {
        std::scoped_lock lock{std::adopt_lock, *thread->lock};
        thread->exception_pending = true;
        if (!Interrupt(thread)) {
            thread->exception_pending = false;
            return PROSPERO_KERNEL_ERROR_ESRCH;
        }
    }
    InterruptRetrier::Instance().Add(thread);
    return PROSPERO_OK;
}

void ResetExceptionHandlers() {
    for (auto& handler : g_exception_handlers) {
        handler = nullptr;
    }
    InterruptRetrier::Instance().Clear();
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
