// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  libSceNpEntitlementAccess's sceNpEntitlementAccessInitialize and
//               sceNpEntitlementAccessGetAddcontEntitlementInfoList.
//   2026-12-25  sceNpEntitlementAccessGetAddcontEntitlementInfo.
//   2026-12-30  The additional content that's installed, the functions that ask for a user's, and
//               sceNpEntitlementAccessGetEntitlementKey.

#pragma once

#include <algorithm>
#include <string_view>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Np::NpEntitlementAccess {

struct ProsperoNpEntitlementAccessInitParam {
    u8 reserved[32];
};

struct ProsperoNpEntitlementAccessBootParam {
    u8 reserved[32];
};

struct ProsperoNpUnifiedEntitlementLabel {
    char data[17];
    u8 padding[3];
};
static_assert(sizeof(ProsperoNpUnifiedEntitlementLabel) == 20);

[[nodiscard]] inline std::string_view LabelText(const ProsperoNpUnifiedEntitlementLabel& label) {
    return {label.data, std::ranges::find(label.data, '\0')};
}

// With files of its own, or a license for what the game has already.
constexpr u32 PROSPERO_NP_ENTITLEMENT_ACCESS_PACKAGE_TYPE_PSAC = 2;
constexpr u32 PROSPERO_NP_ENTITLEMENT_ACCESS_PACKAGE_TYPE_PSAL = 3;

struct ProsperoNpEntitlementAccessEntitlementKey {
    u8 data[16];
};

struct ProsperoNpEntitlementAccessAddcontEntitlementInfo {
    ProsperoNpUnifiedEntitlementLabel entitlement_label;
    u32 package_type;
    u32 download_status;
};
static_assert(sizeof(ProsperoNpEntitlementAccessAddcontEntitlementInfo) == 28);

s32 PS5_SYSV_ABI
sceNpEntitlementAccessInitialize(const ProsperoNpEntitlementAccessInitParam* init_param,
                                 ProsperoNpEntitlementAccessBootParam* boot_param);
// hit_num is how many the user has, which may be more than the list has room for.
s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoList(
    u32 service_label, ProsperoNpEntitlementAccessAddcontEntitlementInfo* list, u32 list_num,
    u32* hit_num);
s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfo(
    u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoNpEntitlementAccessAddcontEntitlementInfo* info);
s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoListIndividual(
    s32 user_id, u32 service_label, ProsperoNpEntitlementAccessAddcontEntitlementInfo* list,
    u32 list_num, u32* hit_num);
s32 PS5_SYSV_ABI sceNpEntitlementAccessGetAddcontEntitlementInfoIndividual(
    s32 user_id, u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoNpEntitlementAccessAddcontEntitlementInfo* info);
s32 PS5_SYSV_ABI sceNpEntitlementAccessGetEntitlementKey(
    u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoNpEntitlementAccessEntitlementKey* key);

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Np::NpEntitlementAccess
