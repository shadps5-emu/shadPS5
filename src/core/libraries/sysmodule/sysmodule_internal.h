// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-12  From shadPS4's sysmodule_internal.h. validateModuleId returns s32, where
//               shadPS4 declares bool: its error codes through a bool are all true, which never
//               fails a caller's `result < PROSPERO_OK` check. A module loaded at boot isn't
//               started there. resetModules.
//   2026-12-15  loadModuleInternal and preloadModulesForLibkernel always start what they load.
//   2026-12-15  loadModuleInternal's preload flag, mapLibcForLibkernel and isCalledFromSysModule.

#pragma once

#include "common/types.h"

namespace Libraries::SysModule {

s32 getModuleHandle(s32 id, s32* handle);
bool shouldHideName(const char* module_name);
bool isDebugModule(s32 id);
s32 validateModuleId(s32 id);
// preload marks the module as one the preload loaded, which unloading keeps.
s32 loadModuleInternal(s32 index, s32 argc, const void* argv, s32* res_out, bool preload = false);
s32 loadModule(s32 id, s32 argc, const void* argv, s32* res_out);
s32 unloadModule(s32 id, s32 argc, const void* argv, s32* res_out, bool is_internal);
s32 preloadModulesForLibkernel();
s32 mapLibcForLibkernel(s32* handle);
bool isCalledFromSysModule(VAddr addr);
void resetModules();

} // namespace Libraries::SysModule
