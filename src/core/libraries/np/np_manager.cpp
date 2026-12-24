// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  sceNpCheckCallback, which a game calls each frame: it's told there of the trophies
//               unlocked since. The other NP callbacks are for a console that's online.

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_manager.h"
#include "core/libraries/np/np_trophy2.h"

namespace Libraries::Np::NpManager {

s32 PS5_SYSV_ABI sceNpCheckCallback() {
    LOG_TRACE(Lib_NpManager, "called");
    NpTrophy2::RunUnlockCallbacks();
    return PROSPERO_OK;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpManager", 1, "libSceNpManager");
    lib.Export<&sceNpCheckCallback>("3Zl8BePTh9Y");
}

} // namespace Libraries::Np::NpManager
