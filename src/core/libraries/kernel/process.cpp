// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's process.cpp: sceKernelGetProcParam and exit. exit logs the code and
//               ends the emulator, where shadPS4 asserts. No module loading, process info or
//               properties yet.
//   2026-12-10  shadPS4's sceKernelGetModuleInfoForUnwind. As libkernel has it, a null info with
//               bad flags is an error, not a write to it, and the info keeps its size. Each call
//               is logged at Debug with its module.
//   2026-12-10  exit logs the stub calls before it ends the emulator.

#include <cstdlib>
#include <cstring>
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/aerolib/stubs.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/linker.h"

namespace Libraries::Kernel {

void* PS5_SYSV_ABI sceKernelGetProcParam() {
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    return linker->GetProcParam();
}

s32 PS5_SYSV_ABI sceKernelGetModuleInfoForUnwind(VAddr addr, s32 flags,
                                                 ProsperoModuleInfoForUnwind* info) {
    if (flags >= 3) {
        if (info != nullptr) {
            std::memset(info, 0, sizeof(ProsperoModuleInfoForUnwind));
        }
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (!info) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (info->st_size < sizeof(ProsperoModuleInfoForUnwind)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    // Find module that contains specified address.
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    auto* module = linker->FindByAddress(addr);
    if (!module) {
        LOG_DEBUG(Lib_Kernel, "addr = {:#x}, flags = {:#x}: in no module", addr, flags);
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    LOG_DEBUG(Lib_Kernel, "addr = {:#x}, flags = {:#x}: {}+{:#x}", addr, flags, module->name,
              addr - module->GetBaseAddress());

    // Fill in module info.
    const VAddr base = module->GetBaseAddress();
    std::memset(info, 0, sizeof(ProsperoModuleInfoForUnwind));
    // The size stays, for the next call with the same info, as libkernel has it.
    info->st_size = sizeof(ProsperoModuleInfoForUnwind);
    info->name = module->info.name;
    info->eh_frame_hdr_addr = base + module->eh_frame_hdr_addr;
    info->eh_frame_addr = base + module->eh_frame_addr;
    info->eh_frame_size = module->eh_frame_size;
    info->seg0_addr = module->info.segments[0].address;
    info->seg0_size = module->info.segments[0].size;
    return PROSPERO_OK;
}

void PS5_SYSV_ABI exit(s32 status) {
    // TODO: end the game, and not the emulator, once every guest thread can be stopped.
    LOG_INFO(Lib_Kernel, "The game exited with code {}", status);
    Core::AeroLib::LogStubCalls();
    Common::Log::Flush();
    std::_Exit(status);
}

void RegisterProcess(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("959qrazPIrg", "libkernel", 1, "libkernel", sceKernelGetProcParam);
    LIB_FUNCTION("6Z83sYWFlA8", "libkernel", 1, "libkernel", exit);
    LIB_FUNCTION("RpQJJVKTiFM", "libkernel", 1, "libkernel", sceKernelGetModuleInfoForUnwind);
}

} // namespace Libraries::Kernel
