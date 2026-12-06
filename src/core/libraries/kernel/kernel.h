// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's kernel.h: RegisterLib, errno and the ORBIS error wrapper.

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

template <auto f>
struct OrbisWrapperImpl;

template <class R, class... Args, PS5_SYSV_ABI R (*f)(Args...)>
struct OrbisWrapperImpl<f> {
    static R PS5_SYSV_ABI wrap(Args... args) {
        u32 ret = f(args...);
        if (ret != 0) {
            ret += PROSPERO_KERNEL_ERROR_UNKNOWN;
        }
        return ret;
    }
};

#define ORBIS(func) (Libraries::Kernel::OrbisWrapperImpl<func>::wrap)

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
