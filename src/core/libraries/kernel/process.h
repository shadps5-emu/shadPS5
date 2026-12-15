// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's process.h: the process and module functions of libkernel and the
//               process entry. No neo mode.
//   2026-12-15  sceKernelGetProsperoCompiledSdkVersion, KernelIsAddressInModule,
//               KernelCheckModuleSdkVersion and the dynlib wrappers libSceSysmodule imports.

#pragma once

#include <array>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

static constexpr u64 PROSPERO_DBG_MAX_NAME_LENGTH = 256;

struct ProsperoModuleInfoForUnwind {
    u64 st_size;
    std::array<char, PROSPERO_DBG_MAX_NAME_LENGTH> name;
    VAddr eh_frame_hdr_addr;
    VAddr eh_frame_addr;
    u64 eh_frame_size;
    VAddr seg0_addr;
    u64 seg0_size;
};

s32 PS5_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver);
s32 PS5_SYSV_ABI sceKernelGetProsperoCompiledSdkVersion(s32* ver);
s32 PS5_SYSV_ABI sceKernelLoadStartModule(const char* moduleFileName, u64 args, const void* argp,
                                          u32 flags, const void* pOpt, s32* pRes);
s32 PS5_SYSV_ABI sceKernelLoadStartModuleForSysmodule(const char* moduleFileName, u64 args,
                                                      const void* argp, u32 flags, const void* pOpt,
                                                      s32* pRes);

s32 PS5_SYSV_ABI sceKernelGetModuleInfoForUnwind(VAddr addr, s32 flags,
                                                 ProsperoModuleInfoForUnwind* info);

s32 PS5_SYSV_ABI sceKernelStopUnloadModule(s32 handle, u64 args, const void* argp, u32 flags,
                                           const void* pOpt, s32* pRes);

// The dynlib system calls' wrappers: 0, or -1 with errno set.
s32 PS5_SYSV_ABI SysDynlibLoadPrx(const char* path, u32 flags, s32* handle, u32);
s32 PS5_SYSV_ABI SysDynlibGetObjMember(s32 handle, u32 member, VAddr* value);

// Two libkernel exports whose names aren't known, which libSceSysmodule imports. The first
// (2xg4JXvaJ6k) tells whether addr is inside the module handle names. The second (cvFtKaAYbHE)
// checks a module's SDK version against the system software's: 0, or
// PROSPERO_KERNEL_ERROR_EOPNOTSUPP when its major and minor version are newer.
bool PS5_SYSV_ABI KernelIsAddressInModule(s32 handle, VAddr addr);
s32 PS5_SYSV_ABI KernelCheckModuleSdkVersion(u32 sdk_version);

// libkernel's start: links the game's modules, runs their initializers and jumps to the game's
// entry on the initial stack.
[[noreturn]] void HleProcessEntry(VAddr stack_base);
void RegisterProcess(HleModuleDefinition& module);

} // namespace Libraries::Kernel
