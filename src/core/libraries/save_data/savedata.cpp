// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  libSceSaveData's PS5 functions, as libSceSaveData has them: Initialize3 and
//               Terminate, the transaction resources, DirNameSearch with its patterns, sorts,
//               parameters and sizes, Mount3's open and create modes over 16 mount slots,
//               Umount2, Prepare and Commit, which commit at once, Delete, SetParam and
//               SaveIcon. A save is a folder of the user's savedata_prospero/<title ID>, with its
//               size and parameters in sce_sys; files are replaced through a temporary file, so
//               a failed write keeps the old one.

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/libs.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/save_data/savedata_error.h"
#include "core/user_manager.h"

namespace Libraries::SaveData {

namespace fs = std::filesystem;

namespace {

constexpr size_t NUM_MOUNT_SLOTS = 16;

std::mutex g_mutex;
std::array<std::optional<fs::path>, NUM_MOUNT_SLOTS> g_mounts;
s32 g_next_transaction_resource = 1;

std::string MountPointName(size_t slot) {
    return fmt::format("/savedata{}", slot);
}

bool ValidPathComponent(std::string_view name) {
    return !name.empty() && name != "." && name != ".." &&
           name.find_first_not_of(
               "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.@") ==
               std::string_view::npos;
}

// A name in a fixed array, if it ends within it.
template <size_t N>
std::optional<std::string_view> FixedString(const char (&data)[N]) {
    const auto* end = std::find(data, data + N, '\0');
    if (end == data + N) {
        return std::nullopt;
    }
    return std::string_view(data, static_cast<size_t>(end - data));
}

template <size_t N>
bool ValidPathComponent(const char (&data)[N]) {
    const auto name = FixedString(data);
    return name && ValidPathComponent(*name);
}

std::string TitleId() {
    const auto& info = Common::ElfInfo::Instance();
    if (info.IsInitialized() && ValidPathComponent(info.GameSerial())) {
        return std::string(info.GameSerial());
    }
    return "UNKNOWN";
}

fs::path SysDir(const fs::path& save) {
    return save / "sce_sys";
}

fs::path ParamPath(const fs::path& save) {
    return SysDir(save) / "param.bin";
}

fs::path BlocksPath(const fs::path& save) {
    return SysDir(save) / "blocks.bin";
}

// Writes a file through a temporary one, so a failed write keeps the old file.
s32 WriteSaveFile(const fs::path& path, const void* data, size_t size) {
    const auto temporary = fs::path(path.string() + ".tmp");
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        file.flush();
        if (!file) {
            std::error_code ec;
            fs::remove(temporary, ec);
            return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
        }
    }
    std::error_code ec;
    fs::rename(temporary, path, ec);
    if (ec) {
        fs::remove(temporary, ec);
        return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
    }
    return PROSPERO_OK;
}

// Reads a file of exactly the object's size.
template <typename T>
s32 ReadSaveFile(const fs::path& path, T* value) {
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return ec ? PROSPERO_SAVE_DATA_ERROR_INTERNAL : PROSPERO_SAVE_DATA_ERROR_NOT_FOUND;
    }
    if (fs::file_size(path, ec) != sizeof(T) || ec) {
        return PROSPERO_SAVE_DATA_ERROR_BROKEN;
    }
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(value), sizeof(T));
    return file ? PROSPERO_OK : PROSPERO_SAVE_DATA_ERROR_BROKEN;
}

s32 ReadBlocks(const fs::path& save, u64* blocks) {
    u64 value = 0;
    if (ReadSaveFile(BlocksPath(save), &value) != PROSPERO_OK || value < SAVE_DATA_BLOCKS_MIN ||
        value > SAVE_DATA_BLOCKS_MAX) {
        return PROSPERO_SAVE_DATA_ERROR_BROKEN;
    }
    *blocks = value;
    return PROSPERO_OK;
}

// The newest write to a file of the save, in seconds since 1970.
s64 NewestWrite(const fs::path& save) {
    s64 newest = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator
             it(save, fs::directory_options::skip_permission_denied, ec),
         end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (it->is_regular_file(ec) && !ec) {
            const auto time = fs::last_write_time(it->path(), ec);
            if (!ec) {
                const auto system = std::chrono::clock_cast<std::chrono::system_clock>(time);
                newest = std::max<s64>(newest, std::chrono::duration_cast<std::chrono::seconds>(
                                                   system.time_since_epoch())
                                                   .count());
            }
        }
        ec.clear();
    }
    return newest;
}

s32 LoadParam(const fs::path& save, ProsperoSaveDataParam* param) {
    *param = {};
    const s32 status = ReadSaveFile(ParamPath(save), param);
    if (status == PROSPERO_OK) {
        param->mtime = NewestWrite(save);
    }
    return status;
}

std::string ToLower(std::string_view text) {
    std::string lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

// A directory name pattern: % matches any run of characters, _ any one.
bool DirNameMatch(const char* str, const char* pattern) {
    while (*str != '\0' && *pattern != '\0') {
        if (*pattern == '%') {
            for (const char* s = str;; s++) {
                if (DirNameMatch(s, pattern + 1)) {
                    return true;
                }
                if (*s == '\0') {
                    break;
                }
            }
            return false;
        }
        if (*pattern != '_' && *pattern != *str) {
            return false;
        }
        str++;
        pattern++;
    }
    while (*pattern == '%') {
        pattern++;
    }
    return *str == '\0' && *pattern == '\0';
}

// The slot a mount point names, or none.
std::optional<size_t> FindMount(const ProsperoSaveDataMountPoint& mount_point) {
    const auto name = FixedString(mount_point.data);
    if (!name) {
        return std::nullopt;
    }
    for (size_t slot = 0; slot < NUM_MOUNT_SLOTS; slot++) {
        if (g_mounts[slot] && MountPointName(slot) == *name) {
            return slot;
        }
    }
    return std::nullopt;
}

bool IsMounted(const fs::path& save) {
    for (const auto& mounted : g_mounts) {
        std::error_code ec;
        if (mounted && (*mounted == save || fs::equivalent(*mounted, save, ec))) {
            return true;
        }
    }
    return false;
}

} // namespace

fs::path SaveUserDir(std::string_view title_id, s32 user_id) {
    return UserManager::GetHomeDir(user_id) / "savedata_prospero" / title_id;
}

s32 PS5_SYSV_ABI sceSaveDataInitialize3(const void* init) {
    LOG_DEBUG(Lib_SaveData, "init = {}", fmt::ptr(init));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataTerminate() {
    LOG_DEBUG(Lib_SaveData, "called");
    std::scoped_lock lock{g_mutex};
    for (const auto& mounted : g_mounts) {
        if (mounted) {
            return PROSPERO_SAVE_DATA_ERROR_BUSY;
        }
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataCreateTransactionResource(u32 size) {
    LOG_DEBUG(Lib_SaveData, "size = {:#x}", size);
    std::scoped_lock lock{g_mutex};
    return g_next_transaction_resource++;
}

s32 PS5_SYSV_ABI sceSaveDataDeleteTransactionResource(s32 resource) {
    LOG_DEBUG(Lib_SaveData, "resource = {}", resource);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataDirNameSearch(const ProsperoSaveDataDirNameSearchCond* cond,
                                          ProsperoSaveDataDirNameSearchResult* result) {
    if (cond == nullptr || result == nullptr ||
        (cond->title_id != nullptr && !ValidPathComponent(cond->title_id->data)) ||
        (result->dir_names_num != 0 && result->dir_names == nullptr) ||
        (cond->dir_name != nullptr && !FixedString(cond->dir_name->data)) ||
        static_cast<u32>(cond->key) > static_cast<u32>(ProsperoSaveDataSortKey::FreeBlocks) ||
        static_cast<u32>(cond->order) > static_cast<u32>(ProsperoSaveDataSortOrder::Descent)) {
        LOG_ERROR(Lib_SaveData, "Bad arguments: cond = {}, result = {}", fmt::ptr(cond),
                  fmt::ptr(result));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if (cond->user_id < 0) {
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    const std::string title_id =
        cond->title_id != nullptr ? std::string(*FixedString(cond->title_id->data)) : TitleId();
    const std::string pattern =
        cond->dir_name != nullptr ? ToLower(*FixedString(cond->dir_name->data)) : "";
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, title_id = {}, dir_name = {}, key = {}, order = {}",
             cond->user_id, title_id, pattern.empty() ? "<all>" : pattern,
             static_cast<u32>(cond->key), static_cast<u32>(cond->order));

    result->hit_num = 0;
    result->set_num = 0;

    std::scoped_lock lock{g_mutex};
    const auto root = SaveUserDir(title_id, cond->user_id);
    struct Found {
        u64 key = 0;
        std::string name;
        auto operator<=>(const Found&) const = default;
    };
    std::vector<Found> found;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        const auto name = entry.path().filename().string();
        if (!entry.is_directory(ec) || name.starts_with("sce_") || !ValidPathComponent(name) ||
            !fs::exists(ParamPath(entry.path()), ec)) {
            continue;
        }
        if (pattern.empty() || DirNameMatch(ToLower(name).c_str(), pattern.c_str())) {
            found.push_back({.name = name});
        }
    }

    // A save whose size or parameters can't be read sorts as 0.
    for (auto& save : found) {
        const auto dir = root / save.name;
        switch (cond->key) {
        case ProsperoSaveDataSortKey::UserParam: {
            ProsperoSaveDataParam param{};
            ReadSaveFile(ParamPath(dir), &param);
            save.key = param.user_param;
            break;
        }
        case ProsperoSaveDataSortKey::Blocks:
        case ProsperoSaveDataSortKey::FreeBlocks:
            ReadBlocks(dir, &save.key);
            break;
        case ProsperoSaveDataSortKey::Mtime:
            save.key = static_cast<u64>(NewestWrite(dir));
            break;
        default:
            break;
        }
    }
    // Names break ties; descending reverses both.
    std::sort(found.begin(), found.end());
    if (cond->order == ProsperoSaveDataSortOrder::Descent) {
        std::reverse(found.begin(), found.end());
    }

    const auto count = std::min<size_t>(result->dir_names_num, found.size());
    result->hit_num = static_cast<u32>(found.size());
    result->set_num = static_cast<u32>(count);
    for (size_t i = 0; i < count; i++) {
        auto& dir_name = result->dir_names[i];
        std::memset(dir_name.data, 0, sizeof(dir_name.data));
        std::memcpy(dir_name.data, found[i].name.data(),
                    std::min(found[i].name.size(), sizeof(dir_name.data) - 1));
        const auto dir = root / found[i].name;
        if (result->params != nullptr) {
            const s32 status = LoadParam(dir, &result->params[i]);
            if (status != PROSPERO_OK) {
                return status;
            }
        }
        if (result->infos != nullptr) {
            auto& info = result->infos[i];
            info = {};
            const s32 status = ReadBlocks(dir, &info.blocks);
            if (status != PROSPERO_OK) {
                return status;
            }
            // A save on the host has all its blocks free.
            info.free_blocks = info.blocks;
        }
    }
    LOG_INFO(Lib_SaveData, "{} found", found.size());
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataMount3(const ProsperoSaveDataMount3* mount,
                                   ProsperoSaveDataMountResult* mount_result) {
    if (mount == nullptr || mount_result == nullptr || mount->dir_name == nullptr ||
        !ValidPathComponent(mount->dir_name->data)) {
        LOG_ERROR(Lib_SaveData, "Bad arguments: mount = {}, result = {}", fmt::ptr(mount),
                  fmt::ptr(mount_result));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if (mount->user_id < 0) {
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    const std::string dir_name(*FixedString(mount->dir_name->data));
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, dir_name = {}, blocks = {}, mode = {:#x}",
             mount->user_id, dir_name, mount->blocks, mount->mount_mode);

    const bool create = (mount->mount_mode & SAVE_DATA_MOUNT_MODE_CREATE) != 0;
    const bool create2 = (mount->mount_mode & SAVE_DATA_MOUNT_MODE_CREATE2) != 0;
    const bool open =
        (mount->mount_mode & (SAVE_DATA_MOUNT_MODE_RDONLY | SAVE_DATA_MOUNT_MODE_RDWR)) != 0;
    if (!create && !create2 && !open) {
        LOG_ERROR(Lib_SaveData, "Unknown mount mode {:#x}", mount->mount_mode);
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }

    std::scoped_lock lock{g_mutex};
    const auto save = SaveUserDir(TitleId(), mount->user_id) / dir_name;
    if (IsMounted(save)) {
        return PROSPERO_SAVE_DATA_ERROR_BUSY;
    }
    const auto slot = std::find_if(g_mounts.begin(), g_mounts.end(),
                                   [](const auto& mounted) { return !mounted.has_value(); });
    if (slot == g_mounts.end()) {
        return PROSPERO_SAVE_DATA_ERROR_MOUNT_FULL;
    }

    std::error_code ec;
    const bool exists = fs::is_directory(save, ec);
    if (!create && !create2 && !exists) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_FOUND;
    }
    if (create && exists) {
        return PROSPERO_SAVE_DATA_ERROR_EXISTS;
    }
    bool created = false;
    if (!exists) {
        if (mount->blocks < SAVE_DATA_BLOCKS_MIN || mount->blocks > SAVE_DATA_BLOCKS_MAX) {
            return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
        }
        fs::create_directories(SysDir(save), ec);
        const ProsperoSaveDataParam initial{};
        if (ec || WriteSaveFile(BlocksPath(save), &mount->blocks, sizeof(mount->blocks)) != 0 ||
            WriteSaveFile(ParamPath(save), &initial, sizeof(initial)) != 0) {
            fs::remove_all(save, ec);
            return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
        }
        created = true;
    }

    const auto index = static_cast<size_t>(slot - g_mounts.begin());
    const auto point = MountPointName(index);
    Common::Singleton<Core::FileSys::MntPoints>::Instance()->Mount(save, point);
    *slot = save;
    *mount_result = {};
    std::memcpy(mount_result->mount_point.data, point.data(), point.size());
    mount_result->mount_status = created ? SAVE_DATA_MOUNT_STATUS_CREATED : 0;
    LOG_INFO(Lib_SaveData, "{} {} at {}", created ? "Made" : "Mounted", save.string(), point);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataUmount2(u32 mode, const ProsperoSaveDataMountPoint* mount_point) {
    if (mount_point == nullptr) {
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "mode = {:#x}, mount_point = {}", mode,
             FixedString(mount_point->data).value_or("<bad>"));
    std::scoped_lock lock{g_mutex};
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_FOUND;
    }
    Common::Singleton<Core::FileSys::MntPoints>::Instance()->Unmount(MountPointName(*slot));
    g_mounts[*slot].reset();
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataPrepare(const ProsperoSaveDataMountPoint* mount_point,
                                    const ProsperoSaveDataPrepareParam* param) {
    if (mount_point == nullptr || param == nullptr) {
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_DEBUG(Lib_SaveData, "mount_point = {}, resource = {}, mode = {}",
              FixedString(mount_point->data).value_or("<bad>"), param->resource,
              param->prepare_mode);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataCommit(const ProsperoSaveDataCommitParam* param) {
    if (param == nullptr) {
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    // The files were written to the host as the game wrote them.
    LOG_DEBUG(Lib_SaveData, "resource = {}, mode = {}", param->resource, param->commit_mode);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataDelete(const ProsperoSaveDataDelete* del) {
    if (del == nullptr || del->dir_name == nullptr || !ValidPathComponent(del->dir_name->data) ||
        (del->title_id != nullptr && !ValidPathComponent(del->title_id->data))) {
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if (del->user_id < 0) {
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    const std::string title_id =
        del->title_id != nullptr ? std::string(*FixedString(del->title_id->data)) : TitleId();
    const std::string dir_name(*FixedString(del->dir_name->data));
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, title_id = {}, dir_name = {}", del->user_id, title_id,
             dir_name);
    std::scoped_lock lock{g_mutex};
    const auto save = SaveUserDir(title_id, del->user_id) / dir_name;
    if (IsMounted(save)) {
        return PROSPERO_SAVE_DATA_ERROR_BUSY;
    }
    std::error_code ec;
    if (!fs::is_directory(save, ec)) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_FOUND;
    }
    fs::remove_all(save, ec);
    return ec ? PROSPERO_SAVE_DATA_ERROR_INTERNAL : PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataSetParam(const ProsperoSaveDataMountPoint* mount_point, u32 param_type,
                                     const void* param_buf, std::size_t param_buf_size) {
    if (mount_point == nullptr || param_buf == nullptr ||
        param_type > SAVE_DATA_PARAM_TYPE_USER_PARAM || !FixedString(mount_point->data) ||
        (param_type == SAVE_DATA_PARAM_TYPE_ALL &&
         param_buf_size < sizeof(ProsperoSaveDataParam)) ||
        (param_type == SAVE_DATA_PARAM_TYPE_USER_PARAM && param_buf_size < sizeof(u32)) ||
        param_buf_size == 0) {
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_DEBUG(Lib_SaveData, "mount_point = {}, type = {}, size = {}",
              *FixedString(mount_point->data), param_type, param_buf_size);
    std::scoped_lock lock{g_mutex};
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED;
    }
    const auto path = ParamPath(*g_mounts[*slot]);
    ProsperoSaveDataParam param{};
    if (param_type == SAVE_DATA_PARAM_TYPE_ALL) {
        std::memcpy(&param, param_buf, sizeof(param));
    } else {
        const s32 status = ReadSaveFile(path, &param);
        if (status != PROSPERO_OK) {
            return status;
        }
        if (param_type == SAVE_DATA_PARAM_TYPE_USER_PARAM) {
            std::memcpy(&param.user_param, param_buf, sizeof(param.user_param));
        } else {
            const std::span<char> field =
                param_type == SAVE_DATA_PARAM_TYPE_TITLE       ? std::span<char>{param.title}
                : param_type == SAVE_DATA_PARAM_TYPE_SUB_TITLE ? std::span<char>{param.sub_title}
                                                               : std::span<char>{param.detail};
            // The text, cut to fit with its terminator.
            const auto* text = static_cast<const char*>(param_buf);
            const size_t length = std::min(param_buf_size, field.size() - 1);
            const auto* end = static_cast<const char*>(std::memchr(text, '\0', length));
            const size_t count = end != nullptr ? static_cast<size_t>(end - text) : length;
            std::fill(field.begin(), field.end(), '\0');
            std::memcpy(field.data(), text, count);
        }
    }
    return WriteSaveFile(path, &param, sizeof(param));
}

s32 PS5_SYSV_ABI sceSaveDataSaveIcon(const ProsperoSaveDataMountPoint* mount_point,
                                     const ProsperoSaveDataIcon* icon) {
    if (mount_point == nullptr || icon == nullptr || icon->buf == nullptr || icon->data_size == 0 ||
        icon->data_size > icon->buf_size) {
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_DEBUG(Lib_SaveData, "mount_point = {}, size = {}",
              FixedString(mount_point->data).value_or("<bad>"), icon->data_size);
    std::scoped_lock lock{g_mutex};
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED;
    }
    return WriteSaveFile(SysDir(*g_mounts[*slot]) / "icon0.png", icon->buf, icon->data_size);
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    for (size_t slot = 0; slot < NUM_MOUNT_SLOTS; slot++) {
        if (g_mounts[slot]) {
            mnt->Unmount(MountPointName(slot));
            g_mounts[slot].reset();
        }
    }
    g_next_transaction_resource = 1;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    for (const char* lib : {"libSceSaveData", "libSceSaveData_native"}) {
        LIB_FUNCTION("TywrFKCoLGY", lib, 1, lib, sceSaveDataInitialize3);
        LIB_FUNCTION("yKDy8S5yLA0", lib, 1, lib, sceSaveDataTerminate);
        LIB_FUNCTION("gjRZNnw0JPE", lib, 1, lib, sceSaveDataCreateTransactionResource);
        LIB_FUNCTION("lJUQuaKqoKY", lib, 1, lib, sceSaveDataDeleteTransactionResource);
        LIB_FUNCTION("dyIhnXq-0SM", lib, 1, lib, sceSaveDataDirNameSearch);
        LIB_FUNCTION("ZP4e7rlzOUk", lib, 1, lib, sceSaveDataMount3);
        LIB_FUNCTION("uW4vfTwMQVo", lib, 1, lib, sceSaveDataUmount2);
        LIB_FUNCTION("sDCBrmc61XU", lib, 1, lib, sceSaveDataPrepare);
        LIB_FUNCTION("ie7qhZ4X0Cc", lib, 1, lib, sceSaveDataCommit);
        LIB_FUNCTION("S1GkePI17zQ", lib, 1, lib, sceSaveDataDelete);
        LIB_FUNCTION("85zul--eGXs", lib, 1, lib, sceSaveDataSetParam);
        LIB_FUNCTION("c88Yy54Mx0w", lib, 1, lib, sceSaveDataSaveIcon);
    }
}

} // namespace Libraries::SaveData
