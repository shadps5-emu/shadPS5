// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  libSceAppContent's sceAppContentInitialize and sceAppContentAppParamGetInt.

#pragma once

#include <array>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::AppContent {

constexpr s32 PROSPERO_APP_CONTENT_ERROR_PARAMETER = 0x80D90002;

// The parameters a game can ask for: whether it's a trial, and its param.json's own four.
constexpr u32 PROSPERO_APP_CONTENT_APPPARAM_ID_SKU_FLAG = 0;
constexpr u32 PROSPERO_APP_CONTENT_APPPARAM_ID_USER_DEFINED_PARAM_1 = 1;
constexpr u32 PROSPERO_APP_CONTENT_APPPARAM_ID_USER_DEFINED_PARAM_4 = 4;

constexpr s32 PROSPERO_APP_CONTENT_APPPARAM_SKU_FLAG_FULL = 3;

struct ProsperoAppContentInitParam {
    u8 reserved[32];
};

struct ProsperoAppContentBootParam {
    u8 reserved1[4];
    u32 attr;
    u8 reserved2[32];
};
static_assert(sizeof(ProsperoAppContentBootParam) == 40);

s32 PS5_SYSV_ABI sceAppContentInitialize(const ProsperoAppContentInitParam* init_param,
                                         ProsperoAppContentBootParam* boot_param);
s32 PS5_SYSV_ABI sceAppContentAppParamGetInt(u32 param_id, s32* value);

// userDefinedParam1 to 4 of the game's param.json.
void SetUserDefinedParams(const std::array<s32, 4>& params);

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::AppContent
