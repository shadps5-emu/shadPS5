// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  sceNpEntitlementAccessInitialize and
//               sceNpEntitlementAccessGetAddcontEntitlementInfoList. No additional content is
//               installed yet, so the user has none.
//   2026-12-25  sceNpEntitlementAccessGetAddcontEntitlementInfo, which says so for each.
//   2026-12-30  Both have what's in the DLC folder. The Individual ones, and
//               sceNpEntitlementAccessGetEntitlementKey, which has no keys yet.

#include <algorithm>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/app_content/addcont.h"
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

static ProsperoNpEntitlementAccessAddcontEntitlementInfo InfoOf(
    const AppContent::Addcont& addcont) {
    ProsperoNpEntitlementAccessAddcontEntitlementInfo info{};
    addcont.label.copy(info.entitlement_label.data, sizeof(info.entitlement_label.data) - 1);
    if (addcont.has_data) {
        info.package_type = PROSPERO_NP_ENTITLEMENT_ACCESS_PACKAGE_TYPE_PSAC;
        info.download_status = AppContent::ADDCONT_STATUS_INSTALLED;
    } else {
        info.package_type = PROSPERO_NP_ENTITLEMENT_ACCESS_PACKAGE_TYPE_PSAL;
        info.download_status = AppContent::ADDCONT_STATUS_NO_EXTRA_DATA;
    }
    return info;
}

s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoList(
    u32 service_label, ProsperoNpEntitlementAccessAddcontEntitlementInfo* list, u32 list_num,
    u32* hit_num) {
    if (hit_num == nullptr) {
        LOG_ERROR(Lib_NpEntitlement, "service_label = {}, no hit_num", service_label);
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    const auto& all = AppContent::GetAddcont();
    const u32 count = service_label == 0 ? static_cast<u32>(all.size()) : 0;
    LOG_INFO(Lib_NpEntitlement, "service_label = {}, list_num = {}: {}", service_label, list_num,
             count);
    for (u32 i = 0; list != nullptr && i < std::min(count, list_num); i++) {
        list[i] = InfoOf(all[i]);
    }
    *hit_num = count;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfo(
    u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoNpEntitlementAccessAddcontEntitlementInfo* info) {
    if (entitlement_label == nullptr || info == nullptr) {
        LOG_ERROR(Lib_NpEntitlement, "entitlement_label = {}, info = {}",
                  fmt::ptr(entitlement_label), fmt::ptr(info));
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    const auto label = LabelText(*entitlement_label);
    const auto* addcont = AppContent::FindAddcont(service_label, label);
    LOG_INFO(Lib_NpEntitlement, "service_label = {}, entitlement_label = {}: {}", service_label,
             label, addcont ? "there" : "not there");
    if (addcont == nullptr) {
        *info = {};
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_NO_ENTITLEMENT;
    }
    *info = InfoOf(*addcont);
    return PROSPERO_OK;
}

// The content is there for every user.
s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoListIndividual(
    s32 user_id, u32 service_label, ProsperoNpEntitlementAccessAddcontEntitlementInfo* list,
    u32 list_num, u32* hit_num) {
    if (user_id == -1) {
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    return sceNpEntitlementAccessGetAddcontEntitlementInfoList(service_label, list, list_num,
                                                               hit_num);
}

s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoIndividual(
    s32 user_id, u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoNpEntitlementAccessAddcontEntitlementInfo* info) {
    if (user_id == -1) {
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    return sceNpEntitlementAccessGetAddcontEntitlementInfo(service_label, entitlement_label, info);
}

s32 PS5_SYSV_ABI sceNpEntitlementAccessGetEntitlementKey(
    u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoNpEntitlementAccessEntitlementKey* key) {
    if (entitlement_label == nullptr || key == nullptr) {
        return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    }
    // TODO: a license's key, which some games decrypt their additional content with.
    LOG_ERROR(Lib_NpEntitlement,
              "service_label = {}, entitlement_label = {}: keys aren't supported", service_label,
              LabelText(*entitlement_label));
    return PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_NO_ENTITLEMENT;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpEntitlementAccess", 1, "libSceNpEntitlementAccess");
    lib.Export<&sceNpEntitlementAccessInitialize>("jO8DM8oyego");
    lib.Export<&sceNpEntitlementAccessGetAddcontEntitlementInfoList>("TFyU+KFBv54");
    lib.Export<&sceNpEntitlementAccessGetAddcontEntitlementInfo>("xddD23+8TfQ");
    lib.Export<&sceNpEntitlementAccessGetAddcontEntitlementInfoListIndividual>("l0MTQHIcH3M");
    lib.Export<&sceNpEntitlementAccessGetAddcontEntitlementInfoIndividual>("3Cy40mvJFyE");
    lib.Export<&sceNpEntitlementAccessGetEntitlementKey>("5LiMEPuW0DQ");
}

} // namespace Libraries::Np::NpEntitlementAccess
