// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  sceNpEntitlementAccessInitialize and
//               sceNpEntitlementAccessGetAddcontEntitlementInfoList. No additional content is
//               installed yet, so the user has none.

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_entitlement_access.h"
#include "core/libraries/np/np_error.h"

namespace Libraries::Np::NpEntitlementAccess {

s32 PS5_SYSV_ABI
sceNpEntitlementAccessInitialize(const ProsperoNpEntitlementAccessInitParam* init_param,
                                 ProsperoNpEntitlementAccessBootParam* boot_param) {
    LOG_INFO(Lib_NpEntitlement, "called");
    if (init_param == nullptr || boot_param == nullptr) {
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    *boot_param = {};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoList(
    u32 service_label, [[maybe_unused]] ProsperoNpEntitlementAccessAddcontEntitlementInfo* list,
    u32 list_num, u32* hit_num) {
    LOG_INFO(Lib_NpEntitlement, "service_label = {}, list_num = {}: none", service_label, list_num);
    if (hit_num == nullptr) {
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    // TODO: the additional content the user installed.
    *hit_num = 0;
    return PROSPERO_OK;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpEntitlementAccess", 1, "libSceNpEntitlementAccess");
    lib.Export<&sceNpEntitlementAccessInitialize>("jO8DM8oyego");
    lib.Export<&sceNpEntitlementAccessGetAddcontEntitlementInfoList>("TFyU+KFBv54");
}

} // namespace Libraries::Np::NpEntitlementAccess
