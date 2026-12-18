// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Logs the game's C++ exceptions, for finding what a game throws: an import of
//               __cxa_throw, __cxa_rethrow or std::_X*_error is wrapped to log the call, with the
//               thrown type, its first words and any text they point to. The caller is named from
//               the dynamic linker's objects.

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <fmt/format.h>
#include <xbyak/xbyak.h>

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#define SHADPS5_HAS_CXXABI 1
#endif

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/exception_log.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/threads/pthread.h"

namespace Core::ExceptionLog {

namespace {

using LogFn = void(PS5_SYSV_ABI*)(u64 arg0, u64 arg1, u64 arg2, u64 caller);

// "module+offset", or the address when it's in no module.
std::string Caller(u64 caller) {
    const auto* module = CurProc().p_dynlib.GetLibByAddr(caller, 7);
    return module != nullptr ? fmt::format("{}+{:#x}", module->name, caller - module->image_base)
                             : fmt::format("{:#x}", caller);
}

std::string ThreadName() {
    const auto* thread = Libraries::Kernel::g_curthread;
    return thread != nullptr ? thread->name : std::string{"(no guest thread)"};
}

// A mangled type name, demangled where the host can.
std::string TypeName(const char* mangled) {
    if (mangled == nullptr) {
        return "(no name)";
    }
#ifdef SHADPS5_HAS_CXXABI
    int status = -1;
    char* demangled = abi::__cxa_demangle(mangled, nullptr, nullptr, &status);
    if (status == 0 && demangled != nullptr) {
        std::string result = fmt::format("{} ({})", demangled, mangled);
        std::free(demangled);
        return result;
    }
#endif
    return mangled;
}

// The text at address, if it's readable guest memory holding up to 256 printable characters
// and a terminating zero.
std::optional<std::string> GuestString(u64 address) {
    if (address == 0) {
        return std::nullopt;
    }
    ::Libraries::Kernel::ProsperoVirtualQueryInfo info{};
    if (Memory::Instance()->VirtualQuery(address, 0, &info) != KernelError::Ok ||
        (info.protection & 1) == 0) {
        return std::nullopt;
    }
    const auto* text = reinterpret_cast<const char*>(address);
    const u64 limit = std::min<u64>(256, info.end - address);
    std::string result;
    for (u64 i = 0; i < limit; ++i) {
        const char c = text[i];
        if (c == '\0') {
            return result.empty() ? std::nullopt : std::optional{result};
        }
        if (static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\t') {
            return std::nullopt;
        }
        result += c;
    }
    return std::nullopt;
}

// __cxa_throw(void* object, std::type_info* type, void (*destructor)(void*)). An Itanium
// type_info holds its vtable, then its mangled name. The object's first words are logged, with
// any text they point to: a standard exception keeps its message there.
void PS5_SYSV_ABI LogThrow(u64 object, u64 type, u64, u64 caller) {
    const char* name = type != 0 ? *reinterpret_cast<const char* const*>(type + 8) : nullptr;
    const auto* words = reinterpret_cast<const u64*>(object);
    LOG_WARNING(Lib_Kernel,
                "The game throws {} from {} in thread {}: object {:#x}, starting {:#x} {:#x} "
                "{:#x} {:#x}",
                TypeName(name), Caller(caller), ThreadName(), object, object ? words[0] : 0,
                object ? words[1] : 0, object ? words[2] : 0, object ? words[3] : 0);
    for (int i = 1; object != 0 && i < 4; ++i) {
        if (const auto text = GuestString(words[i])) {
            LOG_WARNING(Lib_Kernel, "  word {} points to \"{}\"", i, *text);
        }
    }
}

void PS5_SYSV_ABI LogRethrow(u64, u64, u64, u64 caller) {
    LOG_WARNING(Lib_Kernel, "The game rethrows from {} in thread {}", Caller(caller), ThreadName());
}

// std::_Xout_of_range(const char* message) and the like.
template <const char* Kind>
void PS5_SYSV_ABI LogStdError(u64 message, u64, u64, u64 caller) {
    LOG_WARNING(Lib_Kernel, "The game throws std::{} from {} in thread {}: {}", Kind,
                Caller(caller), ThreadName(),
                message != 0 ? reinterpret_cast<const char*>(message) : "(no message)");
}

constexpr char OUT_OF_RANGE[] = "out_of_range";
constexpr char LENGTH_ERROR[] = "length_error";
constexpr char INVALID_ARGUMENT[] = "invalid_argument";
constexpr char RUNTIME_ERROR[] = "runtime_error";

// The wrapped functions, by NID.
const std::map<std::string_view, LogFn> HOOKS = {
    {"vkuuLfhnSZI", LogThrow},                      // __cxa_throw
    {"ZL9FV4mJXxo", LogRethrow},                    // __cxa_rethrow
    {"ozMAr28BwSY", LogStdError<OUT_OF_RANGE>},     // std::_Xout_of_range(const char*)
    {"rz4orEE7dz4", LogStdError<LENGTH_ERROR>},     // std::_Xlength_error(const char*)
    {"689rtL7cUR8", LogStdError<INVALID_ARGUMENT>}, // std::_Xinvalid_argument(const char*)
    {"jENeQ9X6EJQ", LogStdError<RUNTIME_ERROR>},    // std::_Xruntime_error(const char*)
};

// Calls log with the first three arguments and the caller, then jumps on: no frame of its own
// stays on the stack, so an exception unwinds as if the game had called target.
class Wrapper : public Xbyak::CodeGenerator {
public:
    Wrapper(LogFn log, VAddr target) : Xbyak::CodeGenerator(128) {
        using namespace Xbyak::util;
        mov(rax, ptr[rsp]); // the caller
        push(rdi);
        push(rsi);
        push(rdx);
        push(rcx);
        sub(rsp, 8); // 16-byte aligned for the call
        mov(rcx, rax);
        mov(rax, reinterpret_cast<u64>(log));
        call(rax);
        add(rsp, 8);
        pop(rcx);
        pop(rdx);
        pop(rsi);
        pop(rdi);
        mov(rax, target);
        jmp(rax);
        ready();
    }
};

std::mutex g_mutex;
std::map<std::pair<std::string, VAddr>, std::unique_ptr<Wrapper>> g_wrappers;

} // namespace

VAddr Hook(std::string_view nid, VAddr address) {
    if (address == 0 || !EmulatorSettings.IsLogExceptions()) {
        return address;
    }
    const auto hook = HOOKS.find(nid);
    if (hook == HOOKS.end()) {
        return address;
    }
    std::scoped_lock lk{g_mutex};
    auto& wrapper = g_wrappers[{std::string{nid}, address}];
    if (!wrapper) {
        wrapper = std::make_unique<Wrapper>(hook->second, address);
        LOG_INFO(Core_Linker, "Logging the calls of {} at {:#x}", nid, address);
    }
    return reinterpret_cast<VAddr>(wrapper->getCode());
}

void Reset() {
    std::scoped_lock lk{g_mutex};
    g_wrappers.clear();
}

} // namespace Core::ExceptionLog
