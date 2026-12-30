// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  libSceAppContent's sceAppContentInitialize and sceAppContentAppParamGetInt.
//   2026-12-27  The game's download data and temporary data.
//   2026-12-30  The additional content that's installed: its list, and mounting it.

#pragma once

#include <array>
#include <filesystem>

#include "common/types.h"
#include "core/libraries/np/np_entitlement_access.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::AppContent {

constexpr s32 PROSPERO_APP_CONTENT_ERROR_PARAMETER = 0x80D90002;
constexpr s32 PROSPERO_APP_CONTENT_ERROR_NOT_MOUNTED = 0x80D90004;
constexpr s32 PROSPERO_APP_CONTENT_ERROR_NOT_FOUND = 0x80D90005;
constexpr s32 PROSPERO_APP_CONTENT_ERROR_DRM_NO_ENTITLEMENT = 0x80D90007;
constexpr s32 PROSPERO_APP_CONTENT_ERROR_INTERNAL = 0x80D9000A;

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

struct ProsperoAppContentMountPoint {
    char data[16];
};

struct ProsperoAppContentAddcontInfo {
    Np::NpEntitlementAccess::ProsperoNpUnifiedEntitlementLabel entitlement_label;
    u32 status;
};
static_assert(sizeof(ProsperoAppContentAddcontInfo) == 24);

// Empties the temporary data as it's mounted.
constexpr u32 PROSPERO_APP_CONTENT_TEMPORARY_DATA_OPTION_FORMAT = 1;

s32 PS5_SYSV_ABI sceAppContentInitialize(const ProsperoAppContentInitParam* init_param,
                                         ProsperoAppContentBootParam* boot_param);
s32 PS5_SYSV_ABI sceAppContentAppParamGetInt(u32 param_id, s32* value);
s32 PS5_SYSV_ABI sceAppContentTemporaryDataMount2(u32 option,
                                                  ProsperoAppContentMountPoint* mount_point);
s32 PS5_SYSV_ABI sceAppContentTemporaryDataGetAvailableSpaceKb(
    const ProsperoAppContentMountPoint* mount_point, u64* available_space_kb);
s32 PS5_SYSV_ABI sceAppContentDownloadDataGetAvailableSpaceKb(
    const ProsperoAppContentMountPoint* mount_point, u64* available_space_kb);

// hit_num is how many there are, which may be more than the list has room for.
s32 PS5_SYSV_ABI sceAppContentGetAddcontInfoList(u32 service_label,
                                                 ProsperoAppContentAddcontInfo* list, u32 list_num,
                                                 u32* hit_num);
s32 PS5_SYSV_ABI sceAppContentGetAddcontInfo(
    u32 service_label,
    const Np::NpEntitlementAccess::ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoAppContentAddcontInfo* info);
s32 PS5_SYSV_ABI sceAppContentAddcontMount(
    u32 service_label,
    const Np::NpEntitlementAccess::ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoAppContentMountPoint* mount_point);
s32 PS5_SYSV_ABI sceAppContentAddcontUnmount(const ProsperoAppContentMountPoint* mount_point);

// userDefinedParam1 to 4 of the game's param.json.
void SetUserDefinedParams(const std::array<s32, 4>& params);

// The game's folders on the host. The download data is mounted at /download0 right away, the
// temporary data at /temp0 when the game asks.
void SetDataFolders(const std::filesystem::path& download, const std::filesystem::path& temporary);

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::AppContent
