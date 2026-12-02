// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's memory.cpp: _sceKernelRtldSetApplicationHeapAPI only.

#include "common/singleton.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/libs.h"
#include "core/linker.h"

namespace Libraries::Kernel {

void PS5_SYSV_ABI _sceKernelRtldSetApplicationHeapAPI(void* func[]) {
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    linker->SetHeapAPI(func);
}

void RegisterMemory(Core::Loader::SymbolsResolver* sym) {
    // TODO: the sceKernel* memory functions.
    LIB_FUNCTION("p5EcQeEeJAE", "libkernel", 1, "libkernel", _sceKernelRtldSetApplicationHeapAPI);
}

} // namespace Libraries::Kernel
