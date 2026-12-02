// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's kernel.h: RegisterLib and errno. No ORBIS wrapper, versions or
//               process types yet.

#pragma once

#include "common/types.h"
#include "core/libraries/kernel/prospero_error.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {

void ErrSceToPosix(s32 result);
s32 ErrnoToSceKernelError(s32 e);
s32* PS5_SYSV_ABI __Error();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
