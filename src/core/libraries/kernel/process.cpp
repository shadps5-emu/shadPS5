// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's process.cpp: sceKernelGetProcParam and exit. exit logs the code and
//               ends the emulator, where shadPS4 asserts. No module loading, process info or
//               properties yet.

#include <cstdlib>
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/libs.h"
#include "core/linker.h"

namespace Libraries::Kernel {

void* PS5_SYSV_ABI sceKernelGetProcParam() {
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    return linker->GetProcParam();
}

void PS5_SYSV_ABI exit(s32 status) {
    // TODO: end the game, and not the emulator, once every guest thread can be stopped.
    LOG_INFO(Lib_Kernel, "The game exited with code {}", status);
    Common::Log::Flush();
    std::_Exit(status);
}

void RegisterProcess(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("959qrazPIrg", "libkernel", 1, "libkernel", sceKernelGetProcParam);
    LIB_FUNCTION("6Z83sYWFlA8", "libkernel", 1, "libkernel", exit);
}

} // namespace Libraries::Kernel
