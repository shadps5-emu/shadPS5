// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-09  From shadPS4's user manager. One default user, shadPS5, and no save or
//               trophy migration. Users' directories are under the user directory's home/, as
//               shadPS4's when no home directory is set. GetDefaultUser is no user when no
//               user is at player index 1. SetDefaultUser and SetControllerPort take
//               an s32 user ID, as the other functions do.
//   2026-12-10  The default user is 0x10000000, in the range of a user's ID. AddUser refuses an
//               ID out of the range. RemoveInvalidUsers removes those users, and makes the
//               default user when no user is left.
//   2026-12-10  The users' directories are the PS5's: /user/home/<ID in hex> with
//               savedata_prospero, savedata_prospero_meta/user and trophy2/nobackup/data, and
//               /system_data's priv/home/<ID> and savedata_prospero/<ID>/db/user. shadPS5's
//               inputs are in the user directory's inputs/<ID in hex>, not in the PS5's folders.
//               MoveOldHomeDirs moves the ones named with the decimal ID in the user
//               directory's home/.

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <common/assert.h>
#include <common/path_util.h>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "libraries/system/userservice.h"
#include "user_manager.h"
#include "user_settings.h"

namespace fs = std::filesystem;

namespace {

std::string UserDirName(s32 user_id) {
    return fmt::format("{:08x}", static_cast<u32>(user_id));
}

// The user's folders in /system_data.
std::array<fs::path, 2> SystemDataDirs(s32 user_id) {
    const auto name = UserDirName(user_id);
    return {Common::FS::GetPs5Path("/system_data/priv/home") / name,
            Common::FS::GetPs5Path("/system_data/savedata_prospero") / name};
}

} // namespace

fs::path UserManager::GetHomeDir(s32 user_id) {
    return Common::FS::GetUserPath(Common::FS::PathType::HomeDir) / UserDirName(user_id);
}

fs::path UserManager::GetInputsDir(s32 user_id) {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "inputs" / UserDirName(user_id);
}

void UserManager::CreateUserDirs(s32 user_id) {
    const auto home_dir = GetHomeDir(user_id);
    const auto system_data = SystemDataDirs(user_id);
    std::error_code ec;
    for (const auto& dir :
         {home_dir / "savedata_prospero", home_dir / "savedata_prospero_meta" / "user",
          home_dir / "trophy2" / "nobackup" / "data", system_data[0],
          system_data[1] / "db" / "user", GetInputsDir(user_id)}) {
        fs::create_directories(dir, ec);
    }
}

void UserManager::RemoveUserDirs(s32 user_id) {
    std::error_code ec;
    fs::remove_all(GetHomeDir(user_id), ec);
    fs::remove_all(GetInputsDir(user_id), ec);
    for (const auto& dir : SystemDataDirs(user_id)) {
        fs::remove_all(dir, ec);
    }
}

int UserManager::MoveOldHomeDirs() {
    const auto old_home = Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "home";
    std::error_code ec;
    if (!fs::is_directory(old_home, ec) ||
        fs::equivalent(old_home, Common::FS::GetUserPath(Common::FS::PathType::HomeDir), ec)) {
        return 0;
    }

    std::vector<fs::path> old_dirs;
    for (const auto& entry : fs::directory_iterator(old_home, ec)) {
        old_dirs.push_back(entry.path());
    }

    int moved = 0;
    for (const auto& old_dir : old_dirs) {
        const auto name = old_dir.filename().string();
        s32 user_id{};
        const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), user_id);
        if (error != std::errc{} || end != name.data() + name.size() ||
            !fs::is_directory(old_dir, ec) || !Libraries::UserService::IsValidUserId(user_id)) {
            continue;
        }
        const auto home_dir = GetHomeDir(user_id);
        if (fs::exists(home_dir, ec)) {
            LOG_WARNING(Config, "Not moving {}, {} is already there", old_dir.string(),
                        home_dir.string());
            continue;
        }
        // The inputs are shadPS5's, they don't go in the PS5's folders.
        const auto inputs_dir = GetInputsDir(user_id);
        if (fs::is_directory(old_dir / "inputs", ec) && !fs::exists(inputs_dir, ec)) {
            fs::create_directories(inputs_dir.parent_path(), ec);
            fs::rename(old_dir / "inputs", inputs_dir, ec);
            if (ec) {
                LOG_ERROR(Config, "Can't move {} to {}: {}", (old_dir / "inputs").string(),
                          inputs_dir.string(), ec.message());
            }
        }
        fs::create_directories(home_dir.parent_path(), ec);
        fs::rename(old_dir, home_dir, ec);
        if (ec) {
            LOG_ERROR(Config, "Can't move {} to {}: {}", old_dir.string(), home_dir.string(),
                      ec.message());
            continue;
        }
        // The old folders, when nothing is in them; the PS5's are made instead.
        for (const char* folder : {"savedata", "trophy"}) {
            fs::remove(home_dir / folder, ec);
        }
        CreateUserDirs(user_id);
        LOG_INFO(Config, "Moved {} to {}", old_dir.string(), home_dir.string());
        ++moved;
    }

    if (!fs::remove(old_home, ec)) {
        LOG_WARNING(Config, "{} isn't used anymore, the users' directories are in {}",
                    old_home.string(),
                    Common::FS::GetUserPath(Common::FS::PathType::HomeDir).string());
    }
    return moved;
}

bool UserManager::AddUser(const User& user) {
    if (!Libraries::UserService::IsValidUserId(user.user_id)) {
        LOG_ERROR(Config, "User ID {:#x} isn't in the range of a user's ID", user.user_id);
        return false;
    }
    for (const auto& u : m_users.user) {
        if (u.user_id == user.user_id)
            return false; // already exists
    }

    m_users.user.push_back(user);

    CreateUserDirs(user.user_id);

    Save();
    return true;
}

bool UserManager::RemoveUser(s32 user_id) {
    auto it = std::remove_if(m_users.user.begin(), m_users.user.end(),
                             [user_id](const User& u) { return u.user_id == user_id; });
    if (it == m_users.user.end())
        return false; // not found

    RemoveUserDirs(user_id);

    m_users.user.erase(it, m_users.user.end());
    Save();
    return true;
}

bool UserManager::RenameUser(s32 user_id, const std::string& new_name) {
    // Find user in the internal list
    for (auto& user : m_users.user) {
        if (user.user_id == user_id) {
            if (user.user_name == new_name)
                return true; // no change

            user.user_name = new_name;
            return true;
        }
    }
    Save();
    return false;
}

User* UserManager::GetUserByID(s32 user_id) {
    for (auto& u : m_users.user) {
        if (u.user_id == user_id)
            return &u;
    }
    return nullptr;
}

User* UserManager::GetUserByPlayerIndex(s32 index) {
    for (auto& u : m_users.user) {
        if (u.player_index == index)
            return &u;
    }
    return nullptr;
}

const std::vector<User>& UserManager::GetAllUsers() const {
    return m_users.user;
}

Users UserManager::CreateDefaultUsers() {
    Users default_users;
    default_users.user = {
        {
            .user_id = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_FIRST,
            .user_name = "shadPS5",
            .user_color = 1,
            .player_index = 1,
            .shadnet_npid = "",
            .shadnet_password = "",
            .shadnet_token = "",
            .shadnet_email = "",
            .shadnet_enabled = false,
        },
    };

    for (const auto& u : default_users.user) {
        CreateUserDirs(u.user_id);
    }

    return default_users;
}

bool UserManager::SetDefaultUser(s32 user_id) {
    auto it = std::find_if(m_users.user.begin(), m_users.user.end(),
                           [user_id](const User& u) { return u.user_id == user_id; });
    if (it == m_users.user.end())
        return false;

    SetControllerPort(user_id, 1); // Set default user to port 1
    return Save();
}

bool UserManager::RemoveInvalidUsers() {
    const auto invalid =
        std::remove_if(m_users.user.begin(), m_users.user.end(), [](const User& u) {
            if (Libraries::UserService::IsValidUserId(u.user_id)) {
                return false;
            }
            LOG_WARNING(Config,
                        "Removing user {} ({:#x}), its ID isn't in the range of a user's ID",
                        u.user_name, u.user_id);
            return true;
        });
    if (invalid == m_users.user.end()) {
        return false;
    }
    m_users.user.erase(invalid, m_users.user.end());

    if (m_users.user.empty()) {
        m_users.user = CreateDefaultUsers().user;
    } else if (GetUserByPlayerIndex(1) == nullptr) {
        m_users.user.front().player_index = 1;
    }
    return true;
}

User UserManager::GetDefaultUser() {
    const auto* user = GetUserByPlayerIndex(1);
    return user != nullptr ? *user : User{};
}

void UserManager::SetControllerPort(s32 user_id, int port) {
    for (auto& u : m_users.user) {
        if (u.user_id != user_id && u.player_index == port)
            u.player_index = -1;
        if (u.user_id == user_id)
            u.player_index = port;
    }
    Save();
}
// Returns a list of users that have valid home directories
std::vector<User> UserManager::GetValidUsers() const {
    std::vector<User> result;
    result.reserve(m_users.user.size());

    for (const auto& user : m_users.user) {
        if (std::filesystem::exists(GetHomeDir(user.user_id))) {
            result.push_back(user);
        }
    }

    return result;
}

LoggedInUsers UserManager::GetLoggedInUsers() const {
    return logged_in_users;
}

using namespace Libraries::UserService;

void UserManager::LoginUser(User* u, s32 player_index) {
    if (!u || player_index < 1 || player_index > static_cast<s32>(logged_in_users.size())) {
        return;
    }

    // if a controller triggers a login event for an already logged in user for the same index (e.g.
    // the primary user is logged on at boot, with no controllers being connected at that time, then
    // a controller is connected, triggering another login for the first user), do nothing
    if (logged_in_users[player_index - 1] == u) {
        return;
    }
    // if the same user is attempted to be registered in two different slots, crash
    for (auto& logged_in_user : logged_in_users) {
        ASSERT(logged_in_user != u);
    }

    u->logged_in = true;
    u->player_index = player_index;
    AddUserServiceEvent({ProsperoUserServiceEventType::Login, u->user_id});
    logged_in_users[player_index - 1] = u;
}

void UserManager::LogoutUser(User* u) {
    if (!u) {
        return;
    }
    u->logged_in = false;
    AddUserServiceEvent({ProsperoUserServiceEventType::Logout, u->user_id});
    if (u->player_index >= 1 && u->player_index <= static_cast<s32>(logged_in_users.size())) {
        logged_in_users[u->player_index - 1] = {};
    }
}

bool UserManager::Save() const {
    return UserSettings.Save();
}
