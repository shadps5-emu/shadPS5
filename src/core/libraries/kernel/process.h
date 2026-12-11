// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's process.h: sceKernelGetProcParam, exit and RegisterProcess.
//   2026-12-10  shadPS4's sceKernelGetModuleInfoForUnwind and its info.
//   2026-12-11  sceKernelGetCurrentCpu.

#pragma once

#include <array>
#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {

struct ProsperoModuleInfoForUnwind {
    u64 st_size;
    std::array<char, 256> name; // SCE_DBG_MAX_NAME_LENGTH
    VAddr eh_frame_hdr_addr;
    VAddr eh_frame_addr;
    u64 eh_frame_size;
    VAddr seg0_addr;
    u64 seg0_size;
};
static_assert(sizeof(ProsperoModuleInfoForUnwind) == 304);

void* PS5_SYSV_ABI sceKernelGetProcParam();

s32 PS5_SYSV_ABI sceKernelGetModuleInfoForUnwind(VAddr addr, s32 flags,
                                                 ProsperoModuleInfoForUnwind* info);

s32 PS5_SYSV_ABI sceKernelGetCurrentCpu();

[[noreturn]] void PS5_SYSV_ABI exit(s32 status);

void RegisterProcess(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
