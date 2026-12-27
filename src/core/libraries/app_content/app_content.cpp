// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  sceAppContentInitialize and sceAppContentAppParamGetInt: always the full game,
//               started with no attributes, with the parameters its param.json has.
//   2026-12-27  /download0 and /temp0, and their free space, as shadPS4 has them.

#include <string_view>
#include <system_error>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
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
    lib.Export<&sceAppContentTemporaryDataMount2>("buYbeLOGWmA");
    lib.Export<&sceAppContentTemporaryDataGetAvailableSpaceKb>("SaKib2Ug0yI");
    lib.Export<&sceAppContentDownloadDataGetAvailableSpaceKb>("Gl6w5i0JokY");
}

} // namespace Libraries::AppContent
