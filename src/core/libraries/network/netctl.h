// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  libSceNetCtl of a console with no network.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::NetCtl {

s32 PS5_SYSV_ABI sceNetCtlInit();
void PS5_SYSV_ABI sceNetCtlTerm();
s32 PS5_SYSV_ABI sceNetCtlGetInfo(s32 code, void* info);

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::NetCtl
