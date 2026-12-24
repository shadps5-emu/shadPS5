// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  What the firmware's libSceHttp and Arkanoid - Eternal Battle import, with no
//               network.

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/network/net_error.h"
#include "core/libraries/network/netctl.h"

namespace Libraries::NetCtl {

s32 PS5_SYSV_ABI sceNetCtlInit() {
    LOG_INFO(Lib_NetCtl, "called");
    return PROSPERO_OK;
}

void PS5_SYSV_ABI sceNetCtlTerm() {
    LOG_INFO(Lib_NetCtl, "called");
}

s32 PS5_SYSV_ABI sceNetCtlGetInfo(s32 code, void* info) {
    LOG_DEBUG(Lib_NetCtl, "code = {}", code);
    return info == nullptr ? PROSPERO_NET_CTL_ERROR_INVALID_ADDR
                           : PROSPERO_NET_CTL_ERROR_NOT_CONNECTED;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNetCtl", 1, "libSceNetCtl");
    lib.Export<&sceNetCtlInit>("gky0+oaNM4k");
    lib.Export<&sceNetCtlTerm>("Z4wwCFiBELQ");
    lib.Export<&sceNetCtlGetInfo>("obuxdTiwkF8");
}

} // namespace Libraries::NetCtl
