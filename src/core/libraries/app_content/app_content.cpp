// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  sceAppContentInitialize and sceAppContentAppParamGetInt: always the full game,
//               started with no attributes, with the parameters its param.json has.

#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/app_content/app_content.h"
#include "core/libraries/libs.h"

namespace Libraries::AppContent {

// Set before the game runs, and only read by it.
static std::array<s32, 4> g_user_defined_params{};

s32 PS5_SYSV_ABI
sceAppContentInitialize([[maybe_unused]] const ProsperoAppContentInitParam* init_param,
                        ProsperoAppContentBootParam* boot_param) {
    LOG_INFO(Lib_AppContent, "called");
    if (boot_param != nullptr) {
        *boot_param = {};
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAppContentAppParamGetInt(u32 param_id, s32* value) {
    if (value == nullptr || param_id > PROSPERO_APP_CONTENT_APPPARAM_ID_USER_DEFINED_PARAM_4) {
        LOG_ERROR(Lib_AppContent, "param_id = {}, value = {}", param_id, fmt::ptr(value));
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    *value = param_id == PROSPERO_APP_CONTENT_APPPARAM_ID_SKU_FLAG
                 ? PROSPERO_APP_CONTENT_APPPARAM_SKU_FLAG_FULL
                 : g_user_defined_params[param_id -
                                         PROSPERO_APP_CONTENT_APPPARAM_ID_USER_DEFINED_PARAM_1];
    LOG_INFO(Lib_AppContent, "param_id = {}, value = {}", param_id, *value);
    return PROSPERO_OK;
}

void SetUserDefinedParams(const std::array<s32, 4>& params) {
    g_user_defined_params = params;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAppContent", 1, "libSceAppContentUtil");
    lib.Export<&sceAppContentInitialize>("R9lA82OraNs");
    lib.Export<&sceAppContentAppParamGetInt>("99b82IKXpH4");
}

} // namespace Libraries::AppContent
