// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-15  From shadPS4's libkernel_imports.h: the libkernel functions libSceSysmodule
//               calls, bound to the loaded libkernel. Without sceKernelGetCompiledSdkVersion and
//               sceKernelIsNeoMode, which the PS5 version doesn't call.

#pragma once

#include "core/libraries/kernel/process.h"
#include "core/libraries/libs.h"

namespace Libraries::SysModule {

struct LibkernelImports {
    Symbol<&Kernel::sceKernelGetModuleInfoForUnwind, "RpQJJVKTiFM"> sceKernelGetModuleInfoForUnwind;
    Symbol<&Kernel::sceKernelLoadStartModuleForSysmodule, "Gg3+yWL6DWU">
        sceKernelLoadStartModuleForSysmodule;
    Symbol<&Kernel::sceKernelStopUnloadModule, "QKd0qM58Qes"> sceKernelStopUnloadModule;
};

extern const LibkernelImports* g_libkernel;

} // namespace Libraries::SysModule
