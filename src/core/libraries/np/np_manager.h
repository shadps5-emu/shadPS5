// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  libSceNpManager's sceNpCheckCallback.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Np::NpManager {

s32 PS5_SYSV_ABI sceNpCheckCallback();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Np::NpManager
