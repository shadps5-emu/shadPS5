// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  libSceSaveData's PS5 functions, with the argument checks and the errors the library
//               has: Initialize3 and Terminate, the transaction resources, DirNameSearch with its
//               patterns, sorts, parameters and sizes, Mount3's open and create modes over 16
//               mount slots, Umount2, Prepare, Commit and Cancel, SetParam and SaveIcon. Prepare
//               keeps a copy of the save until its update is committed. The console calls a save
//               broken when its update wasn't; here it goes back to that copy.
//   2026-12-23  sceSaveDataDelete.
//   2026-12-23  DescribeSave, for the save data dialog.
//   2026-12-23  Prepare makes a save that's mounted read-only writable, until its update ends:
//               //Void Terrarium++ writes all of its saves so.
//   2026-12-25  sceSaveDataGetEventResult, with the events of Umount2's and Commit's backups. No
//               backup is made: they end at once.
//   2026-12-29  An icon can be of any size.
//   2026-12-29  The save data memory, as shadPS4 has it. Unity's settings are in it. It's written
//               to its save's memory.dat each time it's set, so Sync has nothing left to write.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/libs.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/save_data/savedata_error.h"
#include "core/user_settings.h"

namespace Libraries::SaveData {

namespace fs = std::filesystem;

namespace {

// The folders kept beside the saves, whose names no save can have. A copy is made as the first and
// renamed to the second once it's whole, and goes the other way when it's dropped: a folder of the
// second kind is always a save to go back to.
constexpr std::string_view TEMPORARY_PREFIX = "sce_tmp_";
constexpr std::string_view COPY_PREFIX = "sce_prepare_";

struct MountedSave {
    s32 user_id;
    fs::path path;
    // Where the game has it.
    std::string mount_point;
    // As it was mounted. It's writable during an update anyway.
    bool read_only = false;
    // The resource of the update Prepare started, until it's committed.
    std::optional<s32> update;
};

std::mutex g_mutex;
bool g_initialized = false;
std::array<std::optional<MountedSave>, SAVE_DATA_MOUNT_MAX_COUNT> g_mounts;
std::set<s32> g_resources;
// What GetEventResult gives, oldest first. A game that never asks loses the oldest ones.
constexpr size_t MAX_EVENTS = 20;
std::deque<ProsperoSaveDataEvent> g_events;

struct SaveMemory {
    fs::path path;
    std::vector<u8> data;
};
// By user and slot, those that were set up.
std::map<std::pair<s32, u32>, SaveMemory> g_memories;

std::string MountPointName(size_t slot) {
    return fmt::format("/savedata{}", slot);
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

// The console's rule, where _ isn't allowed: it's a search's wildcard. The names of dots alone
// aren't folders on the host.
bool IsDirName(std::string_view name) {
    return !name.empty() && name.find_first_not_of('.') != std::string_view::npos &&
           std::ranges::all_of(name, [](unsigned char c) {
               return std::isalnum(c) != 0 || c == '-' || c == '.' || c == '@';
           });
}

// The save data memory's own saves, which a game may only read.
bool IsMemoryDirName(std::string_view name) {
    return name == "sce_sdmemory" || name == "sce_sdmemory1" || name == "sce_sdmemory2" ||
           name == "sce_sdmemory3";
}

// Four capital letters and five digits.
bool IsTitleId(std::string_view id) {
    return id.size() == 9 &&
           std::ranges::all_of(id.substr(0, 4), [](char c) { return c >= 'A' && c <= 'Z'; }) &&
           std::ranges::all_of(id.substr(4), [](char c) { return c >= '0' && c <= '9'; });
}

std::string TitleId() {
    const auto& info = Common::ElfInfo::Instance();
    if (info.IsInitialized() && IsTitleId(info.GameSerial())) {
        return std::string(info.GameSerial());
    }
    return "UNKNOWN";
}

bool IsLoggedIn(s32 user_id) {
    const auto users = UserManagement.GetLoggedInUsers();
    return std::ranges::any_of(
        users, [&](const User* user) { return user != nullptr && user->user_id == user_id; });
}

fs::path Beside(const fs::path& save, std::string_view prefix) {
    return save.parent_path() /
           (std::string(prefix) + Common::FS::PathToUTF8String(save.filename()));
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
bool WriteSaveFile(const fs::path& path, const void* data, size_t size) {
    auto temporary = path;
    temporary += ".tmp";
    std::error_code ec;
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        file.close();
        if (!file) {
            LOG_ERROR(Lib_SaveData, "Couldn't write {}", Common::FS::PathToUTF8String(temporary));
            fs::remove(temporary, ec);
            return false;
        }
    }
    fs::rename(temporary, path, ec);
    if (ec) {
        LOG_ERROR(Lib_SaveData, "Couldn't replace {}: {}", Common::FS::PathToUTF8String(path),
                  ec.message());
        fs::remove(temporary, ec);
        return false;
    }
    return true;
}

// Reads a file of exactly the value's size.
template <typename T>
bool ReadSaveFile(const fs::path& path, T& value) {
    std::error_code ec;
    if (fs::file_size(path, ec) != sizeof(T) || ec) {
        return false;
    }
    std::ifstream file(path, std::ios::binary);
    T read{};
    file.read(reinterpret_cast<char*>(&read), sizeof(T));
    if (!file) {
        return false;
    }
    value = read;
    return true;
}

// Keeps a copy of the save as it is.
bool KeepCopy(const fs::path& save) {
    const auto temporary = Beside(save, TEMPORARY_PREFIX);
    std::error_code ec;
    fs::remove_all(temporary, ec);
    fs::copy(save, temporary, fs::copy_options::recursive, ec);
    if (!ec) {
        fs::rename(temporary, Beside(save, COPY_PREFIX), ec);
    }
    if (ec) {
        LOG_ERROR(Lib_SaveData, "Couldn't copy {}: {}", Common::FS::PathToUTF8String(save),
                  ec.message());
        fs::remove_all(temporary, ec);
        return false;
    }
    return true;
}

// Lets go of the save's copy, if it has one: the save is as it should be.
bool DropCopy(const fs::path& save) {
    const auto copy = Beside(save, COPY_PREFIX);
    const auto temporary = Beside(save, TEMPORARY_PREFIX);
    std::error_code ec;
    if (!fs::exists(copy, ec)) {
        return true;
    }
    fs::remove_all(temporary, ec);
    fs::rename(copy, temporary, ec);
    if (ec) {
        LOG_ERROR(Lib_SaveData, "Couldn't commit {}: {}", Common::FS::PathToUTF8String(save),
                  ec.message());
        return false;
    }
    fs::remove_all(temporary, ec);
    return true;
}

// Puts the save's copy back in its place. When it can't, the copy stays for the next time.
bool PutCopyBack(const fs::path& save) {
    std::error_code ec;
    fs::remove_all(save, ec);
    if (!ec) {
        fs::rename(Beside(save, COPY_PREFIX), save, ec);
    }
    if (ec) {
        LOG_ERROR(Lib_SaveData, "Couldn't bring {} back: {}", Common::FS::PathToUTF8String(save),
                  ec.message());
        return false;
    }
    return true;
}

bool IsMounted(const fs::path& save) {
    return std::ranges::any_of(
        g_mounts, [&](const auto& mounted) { return mounted && mounted->path == save; });
}

// The names of what's in a folder, or none if it isn't there.
std::vector<std::string> NamesIn(const fs::path& folder) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        names.push_back(Common::FS::PathToUTF8String(it->path().filename()));
    }
    return names;
}

// Brings back the saves whose updates were never committed: the emulator closed or crashed first.
void BringBackSaves(const fs::path& root) {
    for (const auto& name : NamesIn(root)) {
        if (!name.starts_with(COPY_PREFIX)) {
            continue;
        }
        const auto save = root / name.substr(COPY_PREFIX.size());
        if (!IsMounted(save) && PutCopyBack(save)) {
            LOG_WARNING(Lib_SaveData, "The last update of {} wasn't committed: it's as before it",
                        Common::FS::PathToUTF8String(save));
        }
    }
}

struct SaveSize {
    u64 blocks = 0;
    u64 free_blocks = 0;
    // The newest write to one of its files, in seconds since 1970.
    s64 mtime = 0;
};

SaveSize GetSize(const fs::path& save) {
    SaveSize size;
    ReadSaveFile(BlocksPath(save), size.blocks);
    u64 used = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(save, ec), end; !ec && it != end; it.increment(ec)) {
        const auto info = Common::FS::GetFileInfo(it->path());
        if (info && !info->is_directory) {
            used += (info->size + SAVE_DATA_BLOCK_SIZE - 1) / SAVE_DATA_BLOCK_SIZE;
            size.mtime = std::max(size.mtime, info->mtime_sec);
        }
    }
    size.free_blocks = size.blocks > used ? size.blocks - used : 0;
    return size;
}

char Lower(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

// A search's pattern, whatever the case: % matches any run of characters, _ any one.
bool DirNameMatch(std::string_view name, std::string_view pattern) {
    if (pattern.empty()) {
        return name.empty();
    }
    if (pattern.front() == '%') {
        return DirNameMatch(name, pattern.substr(1)) ||
               (!name.empty() && DirNameMatch(name.substr(1), pattern));
    }
    return !name.empty() &&
           (pattern.front() == '_' || Lower(pattern.front()) == Lower(name.front())) &&
           DirNameMatch(name.substr(1), pattern.substr(1));
}

// The slot a mount point names, or none.
std::optional<size_t> FindMount(const ProsperoSaveDataMountPoint& mount_point) {
    const auto name = FixedString(mount_point.data);
    for (size_t slot = 0; name && slot < g_mounts.size(); slot++) {
        if (g_mounts[slot] && MountPointName(slot) == *name) {
            return slot;
        }
    }
    return std::nullopt;
}

void Unmount(size_t slot) {
    Common::Singleton<Core::FileSys::MntPoints>::Instance()->Unmount(MountPointName(slot));
    g_mounts[slot].reset();
}

// Mounts the save again, as it's writable now or not. The files the game has open stay as they are.
void MountSave(const MountedSave& save) {
    Common::Singleton<Core::FileSys::MntPoints>::Instance()->Mount(save.path, save.mount_point,
                                                                   save.read_only && !save.update);
}

// Ends the update of the save in a slot, whose files are written as the game wrote them.
s32 CommitSave(MountedSave& save) {
    Common::Singleton<Core::FileSys::HandleTable>::Instance()->FlushAll();
    if (!DropCopy(save.path)) {
        return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
    }
    save.update.reset();
    MountSave(save);
    return PROSPERO_OK;
}

// The end of a save's backup.
void AddBackupEvent(ProsperoSaveDataEventType type, const MountedSave& save) {
    ProsperoSaveDataEvent event{};
    event.type = type;
    event.error_code = PROSPERO_OK;
    event.user_id = save.user_id;
    const auto title_id = TitleId();
    const auto dir_name = Common::FS::PathToUTF8String(save.path.filename());
    title_id.copy(event.title_id.data, sizeof(event.title_id.data) - 1);
    dir_name.copy(event.dir_name.data, sizeof(event.dir_name.data) - 1);
    if (g_events.size() == MAX_EVENTS) {
        g_events.pop_front();
    }
    g_events.push_back(event);
}

std::string MemoryDirName(u32 slot_id) {
    return slot_id == 0 ? "sce_sdmemory" : fmt::format("sce_sdmemory{}", slot_id);
}

fs::path MemoryPath(const fs::path& save) {
    return save / "memory.dat";
}

SaveMemory* FindMemory(s32 user_id, u32 slot_id) {
    const auto it = g_memories.find({user_id, slot_id});
    if (it == g_memories.end()) {
        LOG_INFO(Lib_SaveData, "The memory of user {:#x}, slot {} isn't set up", user_id, slot_id);
        return nullptr;
    }
    return &it->second;
}

bool CreateSave(const fs::path& save, u64 blocks, bool copy_icon) {
    std::error_code ec;
    fs::create_directories(SysDir(save), ec);
    const ProsperoSaveDataParam param{};
    if (ec || !WriteSaveFile(BlocksPath(save), &blocks, sizeof(blocks)) ||
        !WriteSaveFile(ParamPath(save), &param, sizeof(param))) {
        LOG_ERROR(Lib_SaveData, "Couldn't make {}", Common::FS::PathToUTF8String(save));
        fs::remove_all(save, ec);
        return false;
    }
    if (copy_icon) {
        const auto icon = Common::Singleton<Core::FileSys::MntPoints>::Instance()->ReadFile(
            "/app0/sce_sys/save_data.png");
        if (!icon || !WriteSaveFile(SysDir(save) / "icon0.png", icon->data(), icon->size())) {
            LOG_WARNING(Lib_SaveData, "No icon from sce_sys/save_data.png for {}",
                        Common::FS::PathToUTF8String(save));
        }
    }
    return true;
}

} // namespace

fs::path SaveUserDir(std::string_view title_id, s32 user_id) {
    return UserManager::GetHomeDir(user_id) / "savedata_prospero" / title_id;
}

s32 PS5_SYSV_ABI sceSaveDataInitialize3(const void* init) {
    if (init != nullptr) {
        LOG_ERROR(Lib_SaveData, "init must be null");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "called");
    std::scoped_lock lock{g_mutex};
    g_initialized = true;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataTerminate() {
    LOG_INFO(Lib_SaveData, "called");
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (std::ranges::any_of(g_mounts, [](const auto& mounted) { return mounted.has_value(); })) {
        LOG_ERROR(Lib_SaveData, "A save is still mounted");
        return PROSPERO_SAVE_DATA_ERROR_BUSY;
    }
    g_resources.clear();
    g_events.clear();
    g_memories.clear();
    g_initialized = false;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataCreateTransactionResource(u32 size) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (g_resources.size() >= SAVE_DATA_TRANSACTION_RESOURCE_MAX_COUNT) {
        LOG_ERROR(Lib_SaveData, "There are {} already", g_resources.size());
        return PROSPERO_SAVE_DATA_ERROR_RESOURCE_FULL;
    }
    s32 resource = 1;
    while (g_resources.contains(resource)) {
        resource++;
    }
    g_resources.insert(resource);
    LOG_INFO(Lib_SaveData, "size = {:#x}, resource = {}", size, resource);
    return resource;
}

s32 PS5_SYSV_ABI sceSaveDataDeleteTransactionResource(s32 resource) {
    LOG_INFO(Lib_SaveData, "resource = {}", resource);
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (!g_resources.contains(resource)) {
        return PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID;
    }
    if (std::ranges::any_of(g_mounts, [&](const auto& mounted) {
            return mounted && mounted->update == resource;
        })) {
        return PROSPERO_SAVE_DATA_ERROR_RESOURCE_BUSY;
    }
    g_resources.erase(resource);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataDirNameSearch(const ProsperoSaveDataDirNameSearchCond* cond,
                                          ProsperoSaveDataDirNameSearchResult* result) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (cond == nullptr || result == nullptr) {
        LOG_ERROR(Lib_SaveData, "cond = {}, result = {}", fmt::ptr(cond), fmt::ptr(result));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    result->hit_num = 0;
    result->set_num = 0;
    if (!IsLoggedIn(cond->user_id)) {
        LOG_ERROR(Lib_SaveData, "User {:#x} isn't logged in", cond->user_id);
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    const auto title_id = cond->title_id != nullptr ? FixedString(cond->title_id->data)
                                                    : std::optional<std::string_view>{""};
    const auto pattern = cond->dir_name != nullptr ? FixedString(cond->dir_name->data)
                                                   : std::optional<std::string_view>{""};
    if (!title_id || (cond->title_id != nullptr && !IsTitleId(*title_id)) || !pattern ||
        cond->key > ProsperoSaveDataSortKey::FreeBlocks ||
        cond->order > ProsperoSaveDataSortOrder::Descent || result->dir_names == nullptr ||
        result->dir_names_num == 0 || result->dir_names_num > SAVE_DATA_DIRNAME_MAX_COUNT) {
        LOG_ERROR(Lib_SaveData, "Bad arguments: title_id = {}, key = {}, order = {}, names = {}",
                  title_id.value_or("<bad>"), static_cast<u32>(cond->key),
                  static_cast<u32>(cond->order), result->dir_names_num);
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }

    const auto root = SaveUserDir(title_id->empty() ? TitleId() : *title_id, cond->user_id);
    BringBackSaves(root);

    struct Found {
        std::string name;
        ProsperoSaveDataParam param{};
        SaveSize size;
    };
    std::vector<Found> found;
    std::error_code ec;
    for (const auto& name : NamesIn(root)) {
        const auto path = root / name;
        ProsperoSaveDataDirName dir_name{};
        if (!IsDirName(name) || name.size() >= sizeof(dir_name.data) ||
            !fs::is_directory(SysDir(path), ec) ||
            (!pattern->empty() && !DirNameMatch(name, *pattern))) {
            continue;
        }
        Found save{.name = name, .size = GetSize(path)};
        if (!ReadSaveFile(ParamPath(path), save.param)) {
            LOG_WARNING(Lib_SaveData, "{} has no parameters", Common::FS::PathToUTF8String(path));
        }
        save.param.mtime = save.size.mtime;
        found.push_back(std::move(save));
    }

    // Names break ties, and descending reverses both.
    std::ranges::sort(found, {}, [&](const Found& save) {
        const auto value = [&]() -> u64 {
            switch (cond->key) {
            case ProsperoSaveDataSortKey::UserParam:
                return save.param.user_param;
            case ProsperoSaveDataSortKey::Blocks:
                return save.size.blocks;
            case ProsperoSaveDataSortKey::Mtime:
                return static_cast<u64>(save.size.mtime);
            case ProsperoSaveDataSortKey::FreeBlocks:
                return save.size.free_blocks;
            default:
                return 0;
            }
        }();
        return std::pair<u64, std::string_view>{value, save.name};
    });
    if (cond->order == ProsperoSaveDataSortOrder::Descent) {
        std::ranges::reverse(found);
    }

    const auto count = std::min<size_t>(result->dir_names_num, found.size());
    for (size_t i = 0; i < count; i++) {
        auto& dir_name = result->dir_names[i];
        dir_name = {};
        std::memcpy(dir_name.data, found[i].name.data(), found[i].name.size());
        if (result->params != nullptr) {
            result->params[i] = found[i].param;
        }
        if (result->infos != nullptr) {
            result->infos[i] = {.blocks = found[i].size.blocks,
                                .free_blocks = found[i].size.free_blocks,
                                .reserved = {}};
        }
    }
    result->hit_num = static_cast<u32>(found.size());
    result->set_num = static_cast<u32>(count);
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, title_id = {}, dir_name = {}, key = {}: {} found",
             cond->user_id, title_id->empty() ? "<the game's>" : *title_id,
             pattern->empty() ? "<all>" : *pattern, static_cast<u32>(cond->key), found.size());
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataMount3(const ProsperoSaveDataMount3* mount,
                                   ProsperoSaveDataMountResult* mount_result) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (mount == nullptr || mount_result == nullptr) {
        LOG_ERROR(Lib_SaveData, "mount = {}, mount_result = {}", fmt::ptr(mount),
                  fmt::ptr(mount_result));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    mount_result->required_blocks = 0;
    mount_result->mount_status = 0;
    if (!IsLoggedIn(mount->user_id)) {
        LOG_ERROR(Lib_SaveData, "User {:#x} isn't logged in", mount->user_id);
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    const auto dir_name =
        mount->dir_name != nullptr ? FixedString(mount->dir_name->data) : std::nullopt;
    const u32 mode = mount->mount_mode;
    const bool create = (mode & SAVE_DATA_MOUNT_MODE_CREATE) != 0;
    const bool create2 = (mode & SAVE_DATA_MOUNT_MODE_CREATE2) != 0;
    const bool read_only = (mode & SAVE_DATA_MOUNT_MODE_RDONLY) != 0;
    const bool copy_icon = (mode & SAVE_DATA_MOUNT_MODE_COPY_ICON) != 0;
    constexpr u32 KNOWN_MODES = SAVE_DATA_MOUNT_MODE_RDONLY | SAVE_DATA_MOUNT_MODE_RDWR |
                                SAVE_DATA_MOUNT_MODE_CREATE | SAVE_DATA_MOUNT_MODE_COPY_ICON |
                                SAVE_DATA_MOUNT_MODE_CREATE2 |
                                SAVE_DATA_MOUNT_MODE_IGNORE_CREATE_LIMIT;
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, dir_name = {}, blocks = {}, mode = {:#x}",
             mount->user_id, dir_name.value_or("<bad>"), mount->blocks, mode);
    if (!dir_name || !(IsDirName(*dir_name) || (IsMemoryDirName(*dir_name) && read_only))) {
        LOG_ERROR(Lib_SaveData, "Bad directory name");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if (mode == 0 || (mode & ~KNOWN_MODES) != 0 || (create && create2) ||
        (copy_icon && !create && !create2) ||
        ((create || create2) &&
         (mount->blocks < SAVE_DATA_BLOCKS_MIN || mount->blocks > SAVE_DATA_BLOCKS_MAX))) {
        LOG_ERROR(Lib_SaveData, "Bad mode or blocks");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if ((mode & SAVE_DATA_MOUNT_MODE_RDWR) != 0) {
        LOG_WARNING(Lib_SaveData, "The console refuses the read/write mode");
    }

    const auto root = SaveUserDir(TitleId(), mount->user_id);
    const auto save = root / *dir_name;
    BringBackSaves(root);
    if (IsMounted(save)) {
        LOG_ERROR(Lib_SaveData, "It's mounted already");
        return PROSPERO_SAVE_DATA_ERROR_BUSY;
    }
    std::error_code ec;
    if (fs::exists(Beside(save, COPY_PREFIX), ec)) {
        // It couldn't be brought back.
        return PROSPERO_SAVE_DATA_ERROR_BROKEN;
    }
    const auto free_slot =
        std::ranges::find_if(g_mounts, [](const auto& mounted) { return !mounted.has_value(); });
    if (free_slot == g_mounts.end()) {
        LOG_ERROR(Lib_SaveData, "Too many are mounted");
        return PROSPERO_SAVE_DATA_ERROR_MOUNT_FULL;
    }

    const bool exists = fs::is_directory(save, ec);
    if (!exists && !create && !create2) {
        LOG_INFO(Lib_SaveData, "{} isn't there", *dir_name);
        return PROSPERO_SAVE_DATA_ERROR_NOT_FOUND;
    }
    if (exists && create) {
        LOG_INFO(Lib_SaveData, "{} is there already", *dir_name);
        return PROSPERO_SAVE_DATA_ERROR_EXISTS;
    }
    if (!exists && !CreateSave(save, mount->blocks, copy_icon)) {
        return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
    }

    const auto slot = static_cast<size_t>(free_slot - g_mounts.begin());
    const auto point = MountPointName(slot);
    free_slot->emplace(MountedSave{.user_id = mount->user_id,
                                   .path = save,
                                   .mount_point = point,
                                   .read_only = read_only,
                                   .update = {}});
    MountSave(**free_slot);
    mount_result->mount_point = {};
    std::memcpy(mount_result->mount_point.data, point.data(), point.size());
    mount_result->mount_status = exists ? 0 : SAVE_DATA_MOUNT_STATUS_CREATED;
    LOG_INFO(Lib_SaveData, "{} {} at {}", exists ? "Mounted" : "Made",
             Common::FS::PathToUTF8String(save), point);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataUmount2(u32 mode, const ProsperoSaveDataMountPoint* mount_point) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    // The library takes 2 too, whose meaning is unknown, but not with COMMIT.
    constexpr u32 KNOWN_MODES =
        SAVE_DATA_UMOUNT_MODE_COMMIT | 2 | SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC;
    if (mount_point == nullptr || (mode & ~KNOWN_MODES) != 0 || (mode & 3) == 3) {
        LOG_ERROR(Lib_SaveData, "mode = {:#x}, mount_point = {}", mode, fmt::ptr(mount_point));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "mode = {:#x}, mount_point = {}", mode,
             FixedString(mount_point->data).value_or("<bad>"));
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED;
    }
    auto& save = *g_mounts[*slot];
    if (save.update) {
        if ((mode & SAVE_DATA_UMOUNT_MODE_COMMIT) == 0) {
            LOG_ERROR(Lib_SaveData, "Its update isn't committed");
            return PROSPERO_SAVE_DATA_ERROR_BUSY;
        }
        if (const s32 error = CommitSave(save); error != PROSPERO_OK) {
            return error;
        }
    }
    if ((mode & SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC) != 0) {
        AddBackupEvent(ProsperoSaveDataEventType::UmountBackupEnd, save);
    }
    Unmount(*slot);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataPrepare(const ProsperoSaveDataMountPoint* mount_point,
                                    const ProsperoSaveDataPrepareParam* param) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    constexpr u32 KNOWN_MODES = SAVE_DATA_PREPARE_MODE_DESTRUCT_OFF |
                                SAVE_DATA_PREPARE_MODE_ENABLE_CANCEL |
                                SAVE_DATA_PREPARE_MODE_IGNORE_CANCEL_ON_HOST;
    if (mount_point == nullptr || param == nullptr || (param->prepare_mode & ~KNOWN_MODES) != 0) {
        LOG_ERROR(Lib_SaveData, "mount_point = {}, param = {}, mode = {:#x}", fmt::ptr(mount_point),
                  fmt::ptr(param), param != nullptr ? param->prepare_mode : 0);
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "mount_point = {}, resource = {}, mode = {:#x}",
             FixedString(mount_point->data).value_or("<bad>"), param->resource,
             param->prepare_mode);
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED;
    }
    auto& save = *g_mounts[*slot];
    if (IsMemoryDirName(Common::FS::PathToUTF8String(save.path.filename()))) {
        LOG_ERROR(Lib_SaveData, "It's the save data memory's");
        return PROSPERO_SAVE_DATA_ERROR_BAD_MOUNTED;
    }
    if (!g_resources.contains(param->resource)) {
        LOG_ERROR(Lib_SaveData, "There's no resource {}", param->resource);
        return PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID;
    }
    if (save.update) {
        // Dreaming Sarah does this for each file it writes: they're one update.
        return *save.update == param->resource ? PROSPERO_OK : PROSPERO_SAVE_DATA_ERROR_BUSY;
    }
    // With DESTRUCT_OFF the game means what it wrote to stay, committed or not.
    const bool keep_copy = (param->prepare_mode & SAVE_DATA_PREPARE_MODE_DESTRUCT_OFF) == 0 ||
                           (param->prepare_mode & SAVE_DATA_PREPARE_MODE_ENABLE_CANCEL) != 0;
    if (keep_copy) {
        Common::Singleton<Core::FileSys::HandleTable>::Instance()->FlushAll();
        if (!KeepCopy(save.path)) {
            return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
        }
    }
    save.update = param->resource;
    MountSave(save);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataCommit(const ProsperoSaveDataCommitParam* param) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (param == nullptr || param->commit_mode > SAVE_DATA_COMMIT_MODE_BACKUP_ASYNC) {
        LOG_ERROR(Lib_SaveData, "param = {}, mode = {:#x}", fmt::ptr(param),
                  param != nullptr ? param->commit_mode : 0);
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "resource = {}, mode = {:#x}", param->resource, param->commit_mode);
    if (!g_resources.contains(param->resource)) {
        return PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID;
    }
    bool committed = false;
    for (auto& mounted : g_mounts) {
        if (mounted && mounted->update == param->resource) {
            if (const s32 error = CommitSave(*mounted); error != PROSPERO_OK) {
                return error;
            }
            committed = true;
            if (param->commit_mode == SAVE_DATA_COMMIT_MODE_BACKUP_ASYNC) {
                AddBackupEvent(ProsperoSaveDataEventType::CommitBackupEnd, *mounted);
            }
        }
    }
    if (!committed) {
        LOG_WARNING(Lib_SaveData, "It has no update to commit");
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataCancel(s32 resource) {
    LOG_INFO(Lib_SaveData, "resource = {}", resource);
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (!g_resources.contains(resource)) {
        return PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID;
    }
    for (auto& mounted : g_mounts) {
        if (!mounted || mounted->update != resource) {
            continue;
        }
        std::error_code ec;
        if (fs::exists(Beside(mounted->path, COPY_PREFIX), ec)) {
            if (!PutCopyBack(mounted->path)) {
                return PROSPERO_SAVE_DATA_ERROR_BUSY;
            }
        } else {
            LOG_WARNING(Lib_SaveData, "{} was prepared without a way back",
                        Common::FS::PathToUTF8String(mounted->path));
        }
        mounted->update.reset();
        MountSave(*mounted);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataDelete(const ProsperoSaveDataDelete* del) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (del == nullptr) {
        LOG_ERROR(Lib_SaveData, "del is null");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if (!IsLoggedIn(del->user_id)) {
        LOG_ERROR(Lib_SaveData, "User {:#x} isn't logged in", del->user_id);
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    // A game deletes only its own saves.
    const auto dir_name =
        del->dir_name != nullptr ? FixedString(del->dir_name->data) : std::nullopt;
    if (del->title_id != nullptr || !dir_name || !IsDirName(*dir_name) || del->unused != 0 ||
        std::ranges::any_of(del->reserved, [](u8 byte) { return byte != 0; })) {
        LOG_ERROR(Lib_SaveData, "Bad arguments: title_id = {}, dir_name = {}",
                  fmt::ptr(del->title_id), dir_name.value_or("<bad>"));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, dir_name = {}", del->user_id, *dir_name);
    const auto save = SaveUserDir(TitleId(), del->user_id) / *dir_name;
    if (IsMounted(save)) {
        LOG_ERROR(Lib_SaveData, "It's mounted");
        return PROSPERO_SAVE_DATA_ERROR_BUSY;
    }
    // Its copy first, which would bring it back. Then it's gone at once, by its name, even if some
    // of its files stay. One that isn't there is as deleted.
    std::error_code ec;
    if (!DropCopy(save)) {
        return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
    }
    if (!fs::exists(save, ec)) {
        return PROSPERO_OK;
    }
    const auto temporary = Beside(save, TEMPORARY_PREFIX);
    fs::remove_all(temporary, ec);
    fs::rename(save, temporary, ec);
    if (ec) {
        LOG_ERROR(Lib_SaveData, "Couldn't delete {}: {}", Common::FS::PathToUTF8String(save),
                  ec.message());
        return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
    }
    fs::remove_all(temporary, ec);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataGetEventResult(const void* param, ProsperoSaveDataEvent* event) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (param != nullptr || event == nullptr) {
        LOG_ERROR(Lib_SaveData, "param = {}, event = {}", fmt::ptr(param), fmt::ptr(event));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    // Games ask for one over and over.
    if (g_events.empty()) {
        LOG_TRACE(Lib_SaveData, "None");
        return PROSPERO_SAVE_DATA_ERROR_NOT_FOUND;
    }
    *event = g_events.front();
    g_events.pop_front();
    LOG_DEBUG(Lib_SaveData, "type = {}, dir_name = {}", static_cast<u32>(event->type),
              event->dir_name.data);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataSetParam(const ProsperoSaveDataMountPoint* mount_point, u32 param_type,
                                     const void* param_buf, std::size_t param_buf_size) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (mount_point == nullptr || param_buf == nullptr || param_buf_size == 0 ||
        param_type > SAVE_DATA_PARAM_TYPE_USER_PARAM ||
        (param_type == SAVE_DATA_PARAM_TYPE_ALL &&
         param_buf_size < sizeof(ProsperoSaveDataParam)) ||
        (param_type == SAVE_DATA_PARAM_TYPE_USER_PARAM && param_buf_size != sizeof(u32))) {
        LOG_ERROR(Lib_SaveData, "mount_point = {}, type = {}, buf = {}, size = {}",
                  fmt::ptr(mount_point), param_type, fmt::ptr(param_buf), param_buf_size);
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "mount_point = {}, type = {}, size = {}",
             FixedString(mount_point->data).value_or("<bad>"), param_type, param_buf_size);
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED;
    }
    if (g_mounts[*slot]->read_only && !g_mounts[*slot]->update) {
        return PROSPERO_SAVE_DATA_ERROR_BAD_MOUNTED;
    }
    const auto path = ParamPath(g_mounts[*slot]->path);
    ProsperoSaveDataParam param{};
    if (param_type == SAVE_DATA_PARAM_TYPE_ALL) {
        std::memcpy(&param, param_buf, sizeof(param));
        if (!FixedString(param.title) || !FixedString(param.sub_title) ||
            !FixedString(param.detail)) {
            return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
        }
    } else {
        if (!ReadSaveFile(path, param)) {
            LOG_ERROR(Lib_SaveData, "Couldn't read {}", Common::FS::PathToUTF8String(path));
            return PROSPERO_SAVE_DATA_ERROR_BROKEN;
        }
        if (param_type == SAVE_DATA_PARAM_TYPE_USER_PARAM) {
            std::memcpy(&param.user_param, param_buf, sizeof(param.user_param));
        } else {
            const std::span<char> field =
                param_type == SAVE_DATA_PARAM_TYPE_TITLE       ? std::span<char>{param.title}
                : param_type == SAVE_DATA_PARAM_TYPE_SUB_TITLE ? std::span<char>{param.sub_title}
                                                               : std::span<char>{param.detail};
            // The text must end within its field.
            const auto* text = static_cast<const char*>(param_buf);
            const size_t length = strnlen(text, std::min(param_buf_size, field.size()));
            if (length == field.size()) {
                return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
            }
            std::ranges::fill(field, '\0');
            std::memcpy(field.data(), text, length);
        }
    }
    return WriteSaveFile(path, &param, sizeof(param)) ? PROSPERO_OK
                                                      : PROSPERO_SAVE_DATA_ERROR_INTERNAL;
}

s32 PS5_SYSV_ABI sceSaveDataSaveIcon(const ProsperoSaveDataMountPoint* mount_point,
                                     const ProsperoSaveDataIcon* icon) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (mount_point == nullptr || icon == nullptr) {
        LOG_ERROR(Lib_SaveData, "mount_point = {}, icon = {}", fmt::ptr(mount_point),
                  fmt::ptr(icon));
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    // Any size: Silksong's is a PNG of 776x436 that takes 8 MB.
    if (icon->buf == nullptr || icon->data_size == 0 || icon->data_size > icon->buf_size) {
        LOG_ERROR(Lib_SaveData, "Bad icon: buf = {}, data size = {}, buffer size = {}",
                  fmt::ptr(icon->buf), icon->data_size, icon->buf_size);
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "mount_point = {}, size = {}",
             FixedString(mount_point->data).value_or("<bad>"), icon->data_size);
    const auto slot = FindMount(*mount_point);
    if (!slot) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED;
    }
    if (g_mounts[*slot]->read_only && !g_mounts[*slot]->update) {
        return PROSPERO_SAVE_DATA_ERROR_BAD_MOUNTED;
    }
    return WriteSaveFile(SysDir(g_mounts[*slot]->path) / "icon0.png", icon->buf, icon->data_size)
               ? PROSPERO_OK
               : PROSPERO_SAVE_DATA_ERROR_INTERNAL;
}

s32 PS5_SYSV_ABI sceSaveDataSetupSaveDataMemory2(const ProsperoSaveDataMemorySetup2* setup,
                                                 ProsperoSaveDataMemorySetupResult* result) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (setup == nullptr) {
        LOG_ERROR(Lib_SaveData, "setup is null");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SaveData, "user_id = {:#x}, slot_id = {}, memory_size = {:#x}, option = {:#x}",
             setup->user_id, setup->slot_id, setup->memory_size, setup->option);
    if (setup->slot_id >= SAVE_DATA_MEMORY_SLOTS || setup->memory_size == 0 ||
        setup->memory_size > SAVE_DATA_BLOCKS_MAX * SAVE_DATA_BLOCK_SIZE) {
        LOG_ERROR(Lib_SaveData, "Bad slot or size");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    if (!IsLoggedIn(setup->user_id)) {
        LOG_ERROR(Lib_SaveData, "User {:#x} isn't logged in", setup->user_id);
        return PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER;
    }
    const auto save = SaveUserDir(TitleId(), setup->user_id) / MemoryDirName(setup->slot_id);
    if (IsMounted(save)) {
        LOG_ERROR(Lib_SaveData, "It's mounted");
        return PROSPERO_SAVE_DATA_ERROR_BUSY;
    }

    SaveMemory memory{.path = save, .data = {}};
    std::error_code ec;
    if (fs::is_regular_file(MemoryPath(save), ec)) {
        std::ifstream file(MemoryPath(save), std::ios::binary);
        memory.data.assign(std::istreambuf_iterator<char>(file), {});
    }
    const u64 existed_size = memory.data.size();
    if (existed_size == 0) {
        const u64 blocks =
            std::max(SAVE_DATA_BLOCKS_MIN,
                     (setup->memory_size + SAVE_DATA_BLOCK_SIZE - 1) / SAVE_DATA_BLOCK_SIZE);
        const auto* icon = setup->init_icon;
        const bool has_icon =
            icon != nullptr && icon->buf != nullptr && icon->data_size <= icon->buf_size;
        if (!CreateSave(save, blocks, !has_icon) ||
            (setup->init_param != nullptr &&
             !WriteSaveFile(ParamPath(save), setup->init_param, sizeof(*setup->init_param))) ||
            (has_icon && !WriteSaveFile(SysDir(save) / "icon0.png", icon->buf, icon->data_size))) {
            return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
        }
    }
    // What a game saved stays, if it asks for less now.
    memory.data.resize(std::max(existed_size, setup->memory_size));
    g_memories[{setup->user_id, setup->slot_id}] = std::move(memory);
    if (result != nullptr) {
        *result = {};
        result->existed_memory_size = existed_size;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataGetSaveDataMemory2(ProsperoSaveDataMemoryGet2* get) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (get == nullptr) {
        LOG_ERROR(Lib_SaveData, "get is null");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    const auto* memory = FindMemory(get->user_id, get->slot_id);
    if (memory == nullptr) {
        return PROSPERO_SAVE_DATA_ERROR_MEMORY_NOT_READY;
    }
    if (const auto* data = get->data; data != nullptr) {
        LOG_DEBUG(Lib_SaveData, "offset = {:#x}, size = {:#x}", data->offset, data->buf_size);
        const u64 size = memory->data.size();
        if (data->buf == nullptr || data->offset < 0 || static_cast<u64>(data->offset) > size) {
            LOG_ERROR(Lib_SaveData, "Bad data: buf = {}, offset = {:#x} of {:#x}",
                      fmt::ptr(data->buf), data->offset, size);
            return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
        }
        const auto offset = static_cast<u64>(data->offset);
        std::memcpy(data->buf, memory->data.data() + offset,
                    std::min(data->buf_size, size - offset));
    }
    if (get->param != nullptr && !ReadSaveFile(ParamPath(memory->path), *get->param)) {
        *get->param = {};
    }
    if (get->icon != nullptr) {
        std::ifstream file(SysDir(memory->path) / "icon0.png", std::ios::binary);
        const std::vector<u8> icon{std::istreambuf_iterator<char>(file), {}};
        get->icon->data_size = 0;
        if (get->icon->buf != nullptr && !icon.empty()) {
            get->icon->data_size = std::min(get->icon->buf_size, icon.size());
            std::memcpy(get->icon->buf, icon.data(), get->icon->data_size);
        }
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataSetSaveDataMemory2(const ProsperoSaveDataMemorySet2* set) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (set == nullptr) {
        LOG_ERROR(Lib_SaveData, "set is null");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    auto* memory = FindMemory(set->user_id, set->slot_id);
    if (memory == nullptr) {
        return PROSPERO_SAVE_DATA_ERROR_MEMORY_NOT_READY;
    }
    if (set->data != nullptr) {
        // 0 is one too.
        const std::span parts{set->data, std::max(set->data_num, 1u)};
        const u64 size = memory->data.size();
        for (const auto& part : parts) {
            if (part.buf == nullptr || part.offset < 0 || static_cast<u64>(part.offset) > size ||
                part.buf_size > size - static_cast<u64>(part.offset)) {
                LOG_ERROR(Lib_SaveData, "Bad data: buf = {}, offset = {:#x}, size = {:#x} of {:#x}",
                          fmt::ptr(part.buf), part.offset, part.buf_size, size);
                return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
            }
        }
        for (const auto& part : parts) {
            LOG_DEBUG(Lib_SaveData, "offset = {:#x}, size = {:#x}", part.offset, part.buf_size);
            std::memcpy(memory->data.data() + part.offset, part.buf, part.buf_size);
        }
        if (!WriteSaveFile(MemoryPath(memory->path), memory->data.data(), size)) {
            return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
        }
    }
    if (set->param != nullptr &&
        !WriteSaveFile(ParamPath(memory->path), set->param, sizeof(*set->param))) {
        return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
    }
    if (const auto* icon = set->icon; icon != nullptr) {
        if (icon->buf == nullptr || icon->data_size > icon->buf_size) {
            LOG_ERROR(Lib_SaveData, "Bad icon");
            return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
        }
        if (!WriteSaveFile(SysDir(memory->path) / "icon0.png", icon->buf, icon->data_size)) {
            return PROSPERO_SAVE_DATA_ERROR_INTERNAL;
        }
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSaveDataSyncSaveDataMemory(const ProsperoSaveDataMemorySync* sync) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    }
    if (sync == nullptr) {
        LOG_ERROR(Lib_SaveData, "sync is null");
        return PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    }
    const auto* memory = FindMemory(sync->user_id, sync->slot_id);
    if (memory == nullptr) {
        return PROSPERO_SAVE_DATA_ERROR_MEMORY_NOT_READY;
    }
    AddBackupEvent(ProsperoSaveDataEventType::MemorySyncEnd, MountedSave{.user_id = sync->user_id,
                                                                         .path = memory->path,
                                                                         .mount_point = {},
                                                                         .read_only = false,
                                                                         .update = {}});
    return PROSPERO_OK;
}

std::optional<SaveDescription> DescribeSave(s32 user_id, std::string_view title_id,
                                            std::string_view dir_name) {
    if (!IsDirName(dir_name) || (!title_id.empty() && !IsTitleId(title_id))) {
        return std::nullopt;
    }
    std::scoped_lock lock{g_mutex};
    const auto save = SaveUserDir(title_id.empty() ? TitleId() : title_id, user_id) / dir_name;
    std::error_code ec;
    // The copy of one that couldn't be brought back.
    const bool has_copy = !IsMounted(save) && fs::exists(Beside(save, COPY_PREFIX), ec);
    if (!has_copy && !fs::is_directory(SysDir(save), ec)) {
        return std::nullopt;
    }
    SaveDescription description{};
    description.is_broken = !ReadSaveFile(ParamPath(save), description.param) || has_copy;
    const auto size = GetSize(save);
    description.param.mtime = size.mtime;
    description.size = (size.blocks - size.free_blocks) * SAVE_DATA_BLOCK_SIZE;
    std::ifstream icon(SysDir(save) / "icon0.png", std::ios::binary);
    description.icon.assign(std::istreambuf_iterator<char>(icon), {});
    return description;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    for (size_t slot = 0; slot < g_mounts.size(); slot++) {
        if (g_mounts[slot]) {
            if (g_mounts[slot]->update) {
                LOG_WARNING(Lib_SaveData, "The game ended without committing {}",
                            Common::FS::PathToUTF8String(g_mounts[slot]->path));
            }
            Unmount(slot);
        }
    }
    g_resources.clear();
    g_events.clear();
    g_memories.clear();
    g_initialized = false;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceSaveData_native", 1, "libSceSaveData_native");
    lib.Export<&sceSaveDataCancel>("e6y3WMBYbiM");
    lib.Export<&sceSaveDataCommit>("ie7qhZ4X0Cc");
    lib.Export<&sceSaveDataCreateTransactionResource>("gjRZNnw0JPE");
    lib.Export<&sceSaveDataDeleteTransactionResource>("lJUQuaKqoKY");
    lib.Export<&sceSaveDataDirNameSearch>("dyIhnXq-0SM");
    lib.Export<&sceSaveDataGetEventResult>("j8xKtiFj0SY");
    lib.Export<&sceSaveDataInitialize3>("TywrFKCoLGY");
    lib.Export<&sceSaveDataMount3>("ZP4e7rlzOUk");
    lib.Export<&sceSaveDataPrepare>("sDCBrmc61XU");
    lib.Export<&sceSaveDataSaveIcon>("c88Yy54Mx0w");
    lib.Export<&sceSaveDataSetParam>("85zul--eGXs");
    lib.Export<&sceSaveDataDelete>("S1GkePI17zQ");
    lib.Export<&sceSaveDataTerminate>("yKDy8S5yLA0");
    lib.Export<&sceSaveDataUmount2>("uW4vfTwMQVo");
    lib.Export<&sceSaveDataSetupSaveDataMemory2>("oQySEUfgXRA");
    lib.Export<&sceSaveDataGetSaveDataMemory2>("QwOO7vegnV8");
    lib.Export<&sceSaveDataSetSaveDataMemory2>("cduy9v4YmT4");
    lib.Export<&sceSaveDataSyncSaveDataMemory>("wiT9jeC7xPw");
}

} // namespace Libraries::SaveData
