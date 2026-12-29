// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's signals.cpp: the handlers and their dispatch. A fault that no
//               handler takes is reported with the module and offset, the instruction, the
//               registers and the stack, and PS5 libc's fatal errors (int 0x45)
//               with their code, then the process stops. Windows passes on exceptions that aren't
//               faults, such as C++ exceptions. No guest signal handlers or thread suspension
//               (SIGUSR1, SIGSLEEP) yet.
//   2026-12-13  Modules are found through the new linker.
//   2026-12-17  The crash report ends with the stub calls.
//   2026-12-18  Every handler is dispatched, same priorities in the order they were registered.
//   2026-12-26  The crash report has the calls that led to the fault, their code in the game's
//               modules, and the memory the registers point to.

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <Zydis/Zydis.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include "common/arch.h"
#include "common/assert.h"
#include "common/decoder.h"
#include "common/logging/log.h"
#include "common/signal_context.h"
#include "core/aerolib/stubs.h"
#include "core/kernel/dynlib.h"
#include "core/signals.h"
#include "core/tls.h"

#ifdef _WIN32
#include <windows.h>
static constexpr DWORD MS_VC_EXCEPTION = 0x406D1388;
#else
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/uio.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
#endif

namespace Core {

namespace {

// Whether this thread is writing a crash report, so a fault while writing it stops at once.
thread_local bool g_reporting = false;

// Copies memory that may not be readable, without faulting.
bool SafeRead(u64 address, void* out, size_t size) {
#if defined(_WIN32)
    SIZE_T read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), out, size,
                             &read) != 0 &&
           read == size;
#elif defined(__linux__)
    iovec local{out, size};
    iovec remote{reinterpret_cast<void*>(address), size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
#elif defined(__APPLE__)
    mach_vm_size_t read = 0;
    return mach_vm_read_overwrite(mach_task_self(), address, size,
                                  reinterpret_cast<mach_vm_address_t>(out),
                                  &read) == KERN_SUCCESS &&
           read == size;
#else
    return false;
#endif
}

// "eboot.bin+0x1234" for an address in a module, empty otherwise.
std::string DescribeAddress(u64 address) {
    // Not locked: the process is stopping, and the fault may have come with the lock held.
    for (const auto& module : CurProc().p_dynlib.objects) {
        if (module.image_base != 0 && address >= module.image_base &&
            address - module.image_base < module.mapsize) {
            return fmt::format("{}+{:#x}", module.name, address - module.image_base);
        }
    }
    return {};
}

std::string DisassembleInstruction(u64 address) {
    std::array<u8, ZYDIS_MAX_INSTRUCTION_LENGTH> bytes{};
    size_t size = bytes.size();
    // The instruction may end before a page that can't be read.
    while (size > 0 && !SafeRead(address, bytes.data(), size)) {
        size--;
    }
    if (size == 0) {
        return "<unreadable>";
    }
    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(Common::Decoder::Instance()->decodeInstruction(instruction, operands,
                                                                     bytes.data(), size))) {
        return "<unable to decode>";
    }
    return Common::Decoder::Instance()->disassembleInst(instruction, operands, address);
}

// Logs the memory from an address up to an end, in lines of 32 bytes, as far as it can be read.
void LogMemory(std::string_view name, u64 address, u64 end) {
    std::array<u8, 32> bytes{};
    for (; address < end; address += bytes.size()) {
        if (SafeRead(address, bytes.data(), bytes.size())) {
            LOG_CRITICAL(Core, "  {} {:#x}: {:02x}", name, address, fmt::join(bytes, ""));
        }
    }
}

// Logs the calls that led to the fault, through the frame pointers the game's code keeps, and the
// code around the fault and the nearest calls, if it's in a module.
void LogCalls(u64 rip, u64 rbp) {
    constexpr size_t MAX_CALLS = 32;
    constexpr size_t MAX_CODE = 8;
    constexpr u64 CODE_BEFORE = 0x800;
    constexpr u64 CODE_AFTER = 0x200;
    std::array<u64, MAX_CALLS + 1> calls{rip};
    size_t count = 1;
    std::array<u64, 2> frame{};
    while (count < calls.size() && SafeRead(rbp, frame.data(), sizeof(frame)) && frame[1] != 0) {
        const auto where = DescribeAddress(frame[1]);
        LOG_CRITICAL(Core, "  called from {:#018x}{}{}", frame[1], where.empty() ? "" : " ", where);
        calls[count++] = frame[1];
        // The callers' frames are higher up the stack.
        if (frame[0] <= rbp) {
            break;
        }
        rbp = frame[0];
    }
    size_t logged = 0;
    for (size_t i = 0; i < count && logged < MAX_CODE; i++) {
        if (!DescribeAddress(calls[i]).empty()) {
            LogMemory("code", calls[i] - CODE_BEFORE, calls[i] + CODE_AFTER);
            logged++;
        }
    }
}

// PS5 libc stops on a fatal error with 'mov dword fs:[0x28], <code>' and 'int 0x45': the code,
// if the fault is that.
bool GetPs5FatalError(u64 address, u32* code) {
    std::array<u8, 2> bytes{};
    if (!SafeRead(address, bytes.data(), bytes.size()) || bytes[0] != 0xCD || bytes[1] != 0x45) {
        return false;
    }
    const auto* tcb = GetTcbBase();
    return tcb != nullptr &&
           SafeRead(reinterpret_cast<u64>(tcb) + offsetof(Tcb, tcb_canary), code, sizeof(*code));
}

// Logs what the thread was doing when the fault came, and stops.
[[noreturn]] void ReportAndStop(void* context, const std::string& what) {
    if (g_reporting) {
        // The report itself faulted.
        Signals::Instance()->RemoveHandlers();
        std::abort();
    }
    g_reporting = true;

    const auto regs = Common::GetRegisters(context);
    u32 fatal_error = 0;
    if (GetPs5FatalError(regs.rip, &fatal_error)) {
        LOG_CRITICAL(Core, "PS5 fatal error 0x{:08X} (int 0x45)", fatal_error);
        Common::ReportFatalError(fmt::format("PS5 fatal error 0x{:08X}", fatal_error));
    } else {
        LOG_CRITICAL(Core, "{}", what);
        const auto where = DescribeAddress(regs.rip);
        Common::ReportFatalError(where.empty() ? what : fmt::format("{}, at {}", what, where));
    }
    LOG_CRITICAL(Core, "  at {:#018x} {}: {}", regs.rip, DescribeAddress(regs.rip),
                 DisassembleInstruction(regs.rip));
    LOG_CRITICAL(Core, "  rax={:016x} rbx={:016x} rcx={:016x} rdx={:016x}", regs.rax, regs.rbx,
                 regs.rcx, regs.rdx);
    LOG_CRITICAL(Core, "  rsi={:016x} rdi={:016x} rbp={:016x} rsp={:016x}", regs.rsi, regs.rdi,
                 regs.rbp, regs.rsp);
    LOG_CRITICAL(Core, "  r8 ={:016x} r9 ={:016x} r10={:016x} r11={:016x}", regs.r8, regs.r9,
                 regs.r10, regs.r11);
    LOG_CRITICAL(Core, "  r12={:016x} r13={:016x} r14={:016x} r15={:016x}", regs.r12, regs.r13,
                 regs.r14, regs.r15);
    // The top of the stack, with what's in a module named: return addresses, mostly.
    std::array<u64, 16> stack{};
    if (SafeRead(regs.rsp, stack.data(), sizeof(stack))) {
        for (size_t i = 0; i < stack.size(); i++) {
            const auto where = DescribeAddress(stack[i]);
            LOG_CRITICAL(Core, "  [rsp+{:#04x}] {:016x}{}{}", i * sizeof(u64), stack[i],
                         where.empty() ? "" : " ", where);
        }
    } else {
        LOG_CRITICAL(Core, "  the stack at {:#x} can't be read", regs.rsp);
    }
    LogCalls(regs.rip, regs.rbp);
    const std::pair<std::string_view, u64> pointers[] = {
        {"rax", regs.rax}, {"rbx", regs.rbx}, {"rcx", regs.rcx}, {"rdx", regs.rdx},
        {"rsi", regs.rsi}, {"rdi", regs.rdi}, {"r8", regs.r8},   {"r9", regs.r9},
        {"r10", regs.r10}, {"r11", regs.r11}, {"r12", regs.r12}, {"r13", regs.r13},
        {"r14", regs.r14}, {"r15", regs.r15}};
    for (const auto& [name, value] : pointers) {
        LogMemory(name, value, value + 0x80);
    }
    // The stubs the game called, which may be why it faulted.
    AeroLib::LogStubCalls();
    Common::Log::Flush();

    Signals::Instance()->RemoveHandlers();
    std::abort();
}

} // namespace

#if defined(_WIN32)

static LONG WINAPI SignalHandler(EXCEPTION_POINTERS* pExp) noexcept {
    const auto* signals = Signals::Instance();

    DWORD code = 0;
    PVOID address = nullptr;
    if (pExp != nullptr && pExp->ExceptionRecord != nullptr) {
        code = pExp->ExceptionRecord->ExceptionCode;
        address = pExp->ExceptionRecord->ExceptionAddress;
    }

    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: {
        const auto fault_address = pExp->ExceptionRecord->ExceptionInformation[1];
        if (signals->DispatchAccessViolation(pExp, reinterpret_cast<void*>(fault_address))) {
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        const bool is_write = Common::IsWriteError(pExp);
        const bool is_exec = Common::IsExecuteError(pExp);
        ReportAndStop(pExp, fmt::format("Unhandled access violation: {} {:#x}",
                                        is_write  ? "write to"
                                        : is_exec ? "execute at"
                                                  : "read from",
                                        fault_address));
    }
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
        if (signals->DispatchIllegalInstruction(pExp)) {
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        ReportAndStop(pExp, fmt::format("Unhandled illegal instruction (exception {:#x})", code));
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        // TODO: the guest's signal handlers, with the threads.
        ReportAndStop(pExp, fmt::format("Unhandled exception {:#x}", code));
    case DBG_PRINTEXCEPTION_C:
    case DBG_PRINTEXCEPTION_WIDE_C:
        // Used by OutputDebugString functions.
        return EXCEPTION_CONTINUE_EXECUTION;
    case MS_VC_EXCEPTION:
        LOG_DEBUG(Debug, "Pass MS_VC_EXCEPTION at {} to handler", address);
        return EXCEPTION_CONTINUE_SEARCH;
    default:
        // Not a fault: C++ exceptions, breakpoints for a debugger, and the like.
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

#else

static const char* SignalName(int sig) {
    switch (sig) {
    case SIGFPE:
        return "SIGFPE";
    case SIGTRAP:
        return "SIGTRAP";
    case SIGABRT:
        return "SIGABRT";
    case SIGSYS:
        return "SIGSYS";
    default:
        return "signal";
    }
}

void SignalHandler(int sig, siginfo_t* info, void* raw_context) {
    const auto* signals = Signals::Instance();

    switch (sig) {
    case SIGSEGV:
    case SIGBUS: {
        if (signals->DispatchAccessViolation(raw_context, info->si_addr)) {
            return;
        }
        // TODO: the guest's signal handlers, with the threads.
        const bool is_write = Common::IsWriteError(raw_context);
        const bool is_exec = Common::IsExecuteError(raw_context);
        ReportAndStop(raw_context, fmt::format("Unhandled access violation: {} {}",
                                               is_write  ? "write to"
                                               : is_exec ? "execute at"
                                                         : "read from",
                                               fmt::ptr(info->si_addr)));
    }
    case SIGILL:
        if (signals->DispatchIllegalInstruction(raw_context)) {
            return;
        }
        ReportAndStop(raw_context, "Unhandled illegal instruction");
    default:
        ReportAndStop(raw_context, fmt::format("Unhandled {} ({})", SignalName(sig), sig));
    }
}

#endif

SignalDispatch::SignalDispatch() {
#if defined(_WIN32)
    ASSERT_MSG(handle = AddVectoredExceptionHandler(0, SignalHandler),
               "Failed to register exception handler.");
#else
    struct sigaction action{};
    action.sa_sigaction = SignalHandler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);

    ASSERT_MSG(
        sigaction(SIGSEGV, &action, nullptr) == 0 && sigaction(SIGBUS, &action, nullptr) == 0 &&
            sigaction(SIGILL, &action, nullptr) == 0 && sigaction(SIGABRT, &action, nullptr) == 0 &&
            sigaction(SIGTRAP, &action, nullptr) == 0 && sigaction(SIGSYS, &action, nullptr) == 0 &&
            sigaction(SIGFPE, &action, nullptr) == 0,
        "Failed to register signal handlers.");
#endif
    // An assert's crash goes to the OS, not to these handlers.
    Common::SetCrashCleanup([] { Signals::Instance()->RemoveHandlers(); });
}

void SignalDispatch::RemoveHandlers() {
    // asserting here would get into an infinite loop until too
    // many nested exceptions makes the OS kill the process
#if defined(_WIN32)
    if (handle == nullptr) {
        return;
    }
    if (!(RemoveVectoredExceptionHandler(handle))) {
        LOG_CRITICAL(Core, "Failed to remove exception handler.");
        std::quick_exit(1);
    }
    handle = nullptr;
#else
    struct sigaction action{};
    action.sa_handler = SIG_DFL;
    action.sa_flags = 0;
    sigemptyset(&action.sa_mask);

    if (!(sigaction(SIGSEGV, &action, nullptr) == 0 && sigaction(SIGBUS, &action, nullptr) == 0 &&
          sigaction(SIGILL, &action, nullptr) == 0 && sigaction(SIGFPE, &action, nullptr) == 0 &&
          sigaction(SIGTRAP, &action, nullptr) == 0 && sigaction(SIGSYS, &action, nullptr) == 0 &&
          sigaction(SIGABRT, &action, nullptr) == 0)) {
        LOG_CRITICAL(Core, "Failed to remove signal handlers.");
        std::quick_exit(1);
    }
#endif
}

SignalDispatch::~SignalDispatch() {
    RemoveHandlers();
}

bool SignalDispatch::DispatchAccessViolation(void* context, void* fault_address) const {
    for (const auto& entry : access_violation_handlers) {
        if (entry.handler(context, fault_address)) {
            return true;
        }
    }
    return false;
}

bool SignalDispatch::DispatchIllegalInstruction(void* context) const {
    for (const auto& entry : illegal_instruction_handlers) {
        if (entry.handler(context)) {
            return true;
        }
    }
    return false;
}

} // namespace Core
