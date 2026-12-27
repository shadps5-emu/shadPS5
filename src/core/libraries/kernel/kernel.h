// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's kernel.h: RegisterLib and errno. No ORBIS wrapper, versions or
//               process types yet.
//   2026-12-13  RegisterLib takes the HLE module definition, for the new linker.
//   2026-12-13  shadPS5's NativeToPosixErrno and SetPosixErrno, for the threads and time.
//   2026-12-24  What the firmware's libSceLibcInternal calls, and libSceHttp's system version.

#pragma once

#include "common/types.h"
#include "core/libraries/kernel/prospero_error.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

void ErrSceToPosix(s32 result);
s32 ErrnoToSceKernelError(s32 e);
s32* PS5_SYSV_ABI __Error();
// Sets the guest's errno from the host's.
void SetPosixErrno(s32 e);
s32 PS5_SYSV_ABI posix_sysctlbyname(const char* name, void* oldp, u64* oldlenp, const void* newp,
                                    u64 newlen);
s32 NativeToPosixErrno(s32 const e);

// The system software's version: 0x06020000 is 6.02.
struct SwVersionStruct {
    u64 struct_size;
    char text_representation[0x1c];
    u32 hex_representation;
};
static_assert(sizeof(SwVersionStruct) == 0x28);

s32 PS5_SYSV_ABI sceKernelError(s32 posix_error);
s32 PS5_SYSV_ABI posix_getpagesize();
s32 PS5_SYSV_ABI __sys_regmgr_call(u32 op, u32 key, void* result, void* value, u64 len);
s32 PS5_SYSV_ABI sceKernelGetAppCategoryType(s32 pid, s32* category);
s32 PS5_SYSV_ABI sceKernelIsPs4Process();
s32 PS5_SYSV_ABI sceKernelGetProsperoSystemSwVersion(SwVersionStruct* version);

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Kernel
