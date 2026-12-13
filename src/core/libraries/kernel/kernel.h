// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's kernel.h: RegisterLib and errno. No ORBIS wrapper, versions or
//               process types yet.
//   2026-12-13  RegisterLib takes the HLE module definition, for the new linker.
//   2026-12-13  shadPS5's NativeToPosixErrno and SetPosixErrno, for the threads and time.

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
s32 NativeToPosixErrno(s32 const e);

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Kernel
