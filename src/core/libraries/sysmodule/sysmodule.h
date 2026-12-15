// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-12  From shadPS4's sysmodule.h. Functions use PS5_SYSV_ABI. Reset, for a game that
//               ends.
//   2026-12-15  RegisterLib takes the HLE module; no PreloadModulesForLibkernel.
//   2026-12-15  The parameters of sceSysmoduleIsCalledFromSysModule,
//               sceSysmoduleMapLibcForLibkernel and the by-name functions.

#pragma once

#include "common/types.h"
#include "core/libraries/kernel/process.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::SysModule {

using ProsperoSysModule = u16;
using ProsperoSysModuleInternal = u32;

s32 PS5_SYSV_ABI sceSysmoduleGetModuleHandleInternal(ProsperoSysModuleInternal id, s32* handle);
s32 PS5_SYSV_ABI sceSysmoduleGetModuleInfoForUnwind(VAddr addr, s32 flags,
                                                    Kernel::ProsperoModuleInfoForUnwind* info);
s32 PS5_SYSV_ABI sceSysmoduleIsCalledFromSysModule(VAddr addr);
s32 PS5_SYSV_ABI sceSysmoduleIsCameraPreloaded();
s32 PS5_SYSV_ABI sceSysmoduleIsLoaded(ProsperoSysModule id);
s32 PS5_SYSV_ABI sceSysmoduleIsLoadedInternal(ProsperoSysModuleInternal id);
s32 PS5_SYSV_ABI sceSysmoduleLoadModule(ProsperoSysModule id);
s32 PS5_SYSV_ABI sceSysmoduleLoadModuleByNameInternal(const char* name, s32 argc, const void* argv,
                                                      u32 flags, s32* res_out);
s32 PS5_SYSV_ABI sceSysmoduleLoadModuleInternal(ProsperoSysModuleInternal id);
s32 PS5_SYSV_ABI sceSysmoduleLoadModuleInternalWithArg(ProsperoSysModuleInternal id, s32 argc,
                                                       const void* argv, u64 unk, s32* res_out);
s32 PS5_SYSV_ABI sceSysmoduleMapLibcForLibkernel(s32* handle);
s32 PS5_SYSV_ABI sceSysmodulePreloadModuleForLibkernel();
s32 PS5_SYSV_ABI sceSysmoduleUnloadModule(ProsperoSysModule id);
s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleByNameInternal(s32 handle, s32 argc, const void* argv,
                                                        u32 flags, s32* res_out);
s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleInternal(ProsperoSysModuleInternal id);
s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleInternalWithArg(ProsperoSysModuleInternal id, s32 argc,
                                                         const void* argv, u64 unk, s32* res_out);

// Every module counts as unloaded, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);
} // namespace Libraries::SysModule
