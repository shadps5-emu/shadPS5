// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's exception.cpp: the two sceKernelDebugRaiseException functions, by
//               the errors the games' libc.prx raises. The one for release mode logs and returns:
//               libc calls it in every exit(), and before it prints a failed assert. No signal
//               reaches a game yet, so _sigprocmask blocks none and signal keeps no handler.

#include <string>
#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/host_call.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/libs.h"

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
}

} // namespace Libraries::Kernel
