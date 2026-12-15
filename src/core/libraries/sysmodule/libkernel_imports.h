// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-15  From shadPS4's libkernel_imports.h: the libkernel functions libSceSysmodule
//               calls, bound to the loaded libkernel. Without sceKernelGetCompiledSdkVersion and
//               sceKernelIsNeoMode, which the PS5 version doesn't call.
//   2026-12-15  sceKernelGetProsperoCompiledSdkVersion, the dynlib load and object-member calls,
//               and the two unnamed exports the PS5 library imports.

#pragma once

#include "core/libraries/kernel/process.h"
#include "core/libraries/libs.h"

namespace Libraries::SysModule {

struct LibkernelImports {
    Symbol<&Kernel::sceKernelGetModuleInfoForUnwind, "RpQJJVKTiFM"> sceKernelGetModuleInfoForUnwind;
    Symbol<&Kernel::sceKernelGetProsperoCompiledSdkVersion, "GGeRJk1XdWc">
        sceKernelGetProsperoCompiledSdkVersion;
    Symbol<&Kernel::sceKernelLoadStartModuleForSysmodule, "Gg3+yWL6DWU">
        sceKernelLoadStartModuleForSysmodule;
    Symbol<&Kernel::sceKernelStopUnloadModule, "QKd0qM58Qes"> sceKernelStopUnloadModule;
    Symbol<&Kernel::SysDynlibLoadPrx, "nZHk+lpqwVQ"> sys_dynlib_load_prx;
    Symbol<&Kernel::SysDynlibGetObjMember, "6eh9QGpaRWw"> dynlib_get_obj_member;
    // Two whose names aren't known: whether an address is in a module, and a module SDK check.
    Symbol<&Kernel::KernelIsAddressInModule, "2xg4JXvaJ6k"> isAddressInModule;
    Symbol<&Kernel::KernelCheckModuleSdkVersion, "cvFtKaAYbHE"> checkModuleSdkVersion;
};

extern const LibkernelImports* g_libkernel;

} // namespace Libraries::SysModule
