// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's user manager. One default user, shadPS5, and no save or
//               trophy migration. Users' directories are under the user directory's home/, as
//               shadPS4's when no home directory is set. GetDefaultUser is no user when no
//               user is at player index 1. SetDefaultUser and SetControllerPort take
//               an s32 user ID, as the other functions do.
//   2026-12-19  The default user is 0x10000000, in the range of a user's ID. AddUser refuses an
//               ID out of the range. RemoveInvalidUsers removes those users, and makes the
//               default user when no user is left.
//   2026-12-19  The users' directories are the PS5's: /user/home/<ID in hex> with
//               savedata_prospero, savedata_prospero_meta/user and trophy2/nobackup/data, and
//               /system_data's priv/home/<ID> and savedata_prospero/<ID>/db/user. shadPS5's
//               inputs are in the user directory's inputs/<ID in hex>, not in the PS5's folders.
//   2026-12-21  The four default users have the colours 1 to 4, blue, red, green and pink, as
//               shadPS4's, not all blue.
//   2026-12-19  Four default users, shadPS5 to shadPS5-4, at player indices 1 to 4.

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <common/assert.h>
#include <common/path_util.h>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "libraries/user_service/user_service.h"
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

void UserManager::CreateAllUserDirs() const {
    for (const auto& user : m_users.user) {
        CreateUserDirs(user.user_id);
    }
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
            Save();
            return true;
        }
    }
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
        },
        {
            .user_id = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_FIRST + 1,
            .user_name = "shadPS5-2",
            .user_color = 2,
            .player_index = 2,
        },
        {
            .user_id = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_FIRST + 2,
            .user_name = "shadPS5-3",
            .user_color = 3,
            .player_index = 3,
        },
        {
            .user_id = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_FIRST + 3,
            .user_name = "shadPS5-4",
            .user_color = 4,
            .player_index = 4,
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
    bool changed = invalid != m_users.user.end();
    m_users.user.erase(invalid, m_users.user.end());

    if (m_users.user.empty()) {
        m_users.user = CreateDefaultUsers().user;
        changed = true;
    } else if (GetUserByPlayerIndex(1) == nullptr) {
        m_users.user.front().player_index = 1;
        changed = true;
    }
    return changed;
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
