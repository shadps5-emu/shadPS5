// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  sceAppContentInitialize and sceAppContentAppParamGetInt: always the full game,
//               started with no attributes, with the parameters its param.json has.
//   2026-12-27  /download0 and /temp0, and their free space, as shadPS4 has them.
//   2026-12-30  sceAppContentGetAddcontInfoList, GetAddcontInfo, AddcontMount and AddcontUnmount.

#include <algorithm>
#include <string>
#include <string_view>
#include <system_error>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/app_content/addcont.h"
#include "core/libraries/app_content/app_content.h"
#include "core/libraries/libs.h"

namespace Libraries::AppContent {

// Set before the game runs, and only read by it.
static std::array<s32, 4> g_user_defined_params{};
static std::filesystem::path g_temporary_folder;

static constexpr std::string_view TEMPORARY_MOUNT = "/temp0";
static constexpr std::string_view DOWNLOAD_MOUNT = "/download0";

// What's free, however much is used: 1 GiB.
static constexpr u64 AVAILABLE_SPACE_KB = 1048576;

using Np::NpEntitlementAccess::LabelText;
using Np::NpEntitlementAccess::ProsperoNpUnifiedEntitlementLabel;

static bool MountFolder(const std::filesystem::path& folder, std::string_view mount_point) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (!std::filesystem::is_directory(folder, ec)) {
        LOG_ERROR(Lib_AppContent, "Can't create the folder for {}: {}", mount_point, ec.message());
        return false;
    }
    Common::Singleton<Core::FileSys::MntPoints>::Instance()->Mount(folder,
                                                                   std::string{mount_point});
    return true;
}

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

s32 PS5_SYSV_ABI sceAppContentTemporaryDataMount2(u32 option,
                                                  ProsperoAppContentMountPoint* mount_point) {
    LOG_INFO(Lib_AppContent, "option = {:#x}", option);
    if (mount_point == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    if (g_temporary_folder.empty()) {
        return PROSPERO_APP_CONTENT_ERROR_INTERNAL;
    }
    if ((option & PROSPERO_APP_CONTENT_TEMPORARY_DATA_OPTION_FORMAT) != 0) {
        std::error_code ec;
        std::filesystem::remove_all(g_temporary_folder, ec);
    }
    if (!MountFolder(g_temporary_folder, TEMPORARY_MOUNT)) {
        return PROSPERO_APP_CONTENT_ERROR_INTERNAL;
    }
    *mount_point = {};
    TEMPORARY_MOUNT.copy(mount_point->data, sizeof(mount_point->data) - 1);
    return PROSPERO_OK;
}

static s32 GetAvailableSpaceKb(const ProsperoAppContentMountPoint* mount_point,
                               u64* available_space_kb) {
    if (mount_point == nullptr || available_space_kb == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    *available_space_kb = AVAILABLE_SPACE_KB;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAppContentTemporaryDataGetAvailableSpaceKb(
    const ProsperoAppContentMountPoint* mount_point, u64* available_space_kb) {
    LOG_DEBUG(Lib_AppContent, "called");
    return GetAvailableSpaceKb(mount_point, available_space_kb);
}

s32 PS5_SYSV_ABI sceAppContentDownloadDataGetAvailableSpaceKb(
    const ProsperoAppContentMountPoint* mount_point, u64* available_space_kb) {
    LOG_DEBUG(Lib_AppContent, "called");
    return GetAvailableSpaceKb(mount_point, available_space_kb);
}

static ProsperoAppContentAddcontInfo InfoOf(const Addcont& addcont) {
    ProsperoAppContentAddcontInfo info{};
    addcont.label.copy(info.entitlement_label.data, sizeof(info.entitlement_label.data) - 1);
    info.status = addcont.has_data ? ADDCONT_STATUS_INSTALLED : ADDCONT_STATUS_NO_EXTRA_DATA;
    return info;
}

s32 PS5_SYSV_ABI sceAppContentGetAddcontInfoList(u32 service_label,
                                                 ProsperoAppContentAddcontInfo* list, u32 list_num,
                                                 u32* hit_num) {
    const bool has_list = list != nullptr && list_num != 0;
    if (!has_list && hit_num == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    const auto& all = GetAddcont();
    const u32 count = service_label == 0 ? static_cast<u32>(all.size()) : 0;
    LOG_INFO(Lib_AppContent, "service_label = {}, list_num = {}: {}", service_label, list_num,
             count);
    for (u32 i = 0; has_list && i < std::min(count, list_num); i++) {
        list[i] = InfoOf(all[i]);
    }
    if (hit_num != nullptr) {
        *hit_num = count;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAppContentGetAddcontInfo(
    u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoAppContentAddcontInfo* info) {
    if (entitlement_label == nullptr || info == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    const auto label = LabelText(*entitlement_label);
    const auto* addcont = FindAddcont(service_label, label);
    LOG_INFO(Lib_AppContent, "service_label = {}, entitlement_label = {}: {}", service_label, label,
             addcont ? "there" : "not there");
    if (addcont == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_DRM_NO_ENTITLEMENT;
    }
    *info = InfoOf(*addcont);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAppContentAddcontMount(
    u32 service_label, const ProsperoNpUnifiedEntitlementLabel* entitlement_label,
    ProsperoAppContentMountPoint* mount_point) {
    if (entitlement_label == nullptr || mount_point == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    const auto label = LabelText(*entitlement_label);
    const auto* addcont = FindAddcont(service_label, label);
    const auto mounted = addcont ? MountAddcont(*addcont) : std::nullopt;
    if (!mounted) {
        LOG_ERROR(Lib_AppContent, "service_label = {}, entitlement_label = {}: {}", service_label,
                  label, addcont ? "it has no files to mount" : "not there");
        return PROSPERO_APP_CONTENT_ERROR_NOT_FOUND;
    }
    LOG_INFO(Lib_AppContent, "service_label = {}, entitlement_label = {}: at {}", service_label,
             label, *mounted);
    *mount_point = {};
    mounted->copy(mount_point->data, sizeof(mount_point->data) - 1);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAppContentAddcontUnmount(const ProsperoAppContentMountPoint* mount_point) {
    if (mount_point == nullptr) {
        return PROSPERO_APP_CONTENT_ERROR_PARAMETER;
    }
    const auto& data = mount_point->data;
    const std::string_view name{data, std::ranges::find(data, '\0')};
    LOG_INFO(Lib_AppContent, "mount_point = {}", name);
    return UnmountAddcont(name) ? PROSPERO_OK : PROSPERO_APP_CONTENT_ERROR_NOT_MOUNTED;
}

void SetDataFolders(const std::filesystem::path& download, const std::filesystem::path& temporary) {
    g_temporary_folder = temporary;
    MountFolder(download, DOWNLOAD_MOUNT);
}

void SetUserDefinedParams(const std::array<s32, 4>& params) {
    g_user_defined_params = params;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAppContent", 1, "libSceAppContentUtil");
    lib.Export<&sceAppContentInitialize>("R9lA82OraNs");
    lib.Export<&sceAppContentAppParamGetInt>("99b82IKXpH4");
    lib.Export<&sceAppContentGetAddcontInfoList>("xnd8BJzAxmk");
    lib.Export<&sceAppContentGetAddcontInfo>("m47juOmH0VE");
    lib.Export<&sceAppContentAddcontMount>("VANhIWcqYak");
    lib.Export<&sceAppContentAddcontUnmount>("3rHWaV-1KC4");
    lib.Export<&sceAppContentTemporaryDataMount2>("buYbeLOGWmA");
    lib.Export<&sceAppContentTemporaryDataGetAvailableSpaceKb>("SaKib2Ug0yI");
    lib.Export<&sceAppContentDownloadDataGetAvailableSpaceKb>("Gl6w5i0JokY");
}

} // namespace Libraries::AppContent
