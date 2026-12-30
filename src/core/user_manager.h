// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's user manager.
//   2026-12-19  Modifications for shadPS5.
//               - The default user is 0x10000000, in the range of a user's ID.
//               - AddUser refuses an ID out of the range. RemoveInvalidUsers removes those users,
//                 and makes the default user when no user is left.
//               - The users' directories are the PS5's: /user/home/<ID in hex> with
//                 savedata_prospero, savedata_prospero_meta/user and trophy2/nobackup/data, and
//                 /system_data's priv/home/<ID> and savedata_prospero/<ID>/db/user. shadPS5's
//                 inputs are in the user directory's inputs/<ID in hex>, not in the PS5's folders.
//   2026-12-21  shadLauncher5's device fields, so that saving users.json keeps them.
#pragma once
#include <array>
#include <filesystem>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "common/types.h"

// A user's accessibility settings. The vibration and trigger effect are an intensity: 0 off,
// 1 strong, 2 medium, 3 weak. The others are 0 off or 1 on.
struct UserAccessibility {
    s32 chat_transcription = 0;
    s32 press_and_hold_delay = 0;
    s32 trigger_effect = 1;
    s32 vibration = 1;
    s32 zoom_enabled = 0;
    s32 zoom_follow_focus = 0;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UserAccessibility, chat_transcription,
                                                press_and_hold_delay, trigger_effect, vibration,
                                                zoom_enabled, zoom_follow_focus)

// A user's game presets, as a game gets them. 0 is a preset the user hasn't set.
struct UserGamePresets {
    u32 difficulty = 0;
    u32 priority = 0;
    std::array<u32, 4> invert_flags{};
    u32 display_subtitles = 0;
    u32 audio_language = 0;
    u32 joinable_user_type = 0;
    u32 invitable_user_type = 0;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UserGamePresets, difficulty, priority, invert_flags,
                                                display_subtitles, audio_language,
                                                joinable_user_type, invitable_user_type)

struct User {
    s32 user_id = -1;
    std::string user_name = "";
    u32 user_color = 1;
    int player_index = 0; // 1-4
    bool logged_in = false;
    // The controller or keyboard shadLauncher5 assigns to the user. Kept, not used here yet.
    std::string device_guid = "";
    std::string device_serial = "";
    std::string device_path = "";
    // The settings the user service gives
    u32 age_level = 0xFFFFFFFF; // no age restriction
    UserAccessibility accessibility{};
    UserGamePresets game_presets{};
};

struct Users {
    std::vector<User> user{};
    std::string commit_hash{};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(User, user_id, user_color, user_name, player_index,
                                                age_level, accessibility, game_presets, device_guid,
                                                device_serial, device_path)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Users, user, commit_hash)

using LoggedInUsers = std::array<User*, 4>;

class UserManager {
public:
    UserManager() = default;

    bool AddUser(const User& user);
    bool RemoveUser(s32 user_id);
    bool RenameUser(s32 user_id, const std::string& new_name);
    User* GetUserByID(s32 user_id);
    User* GetUserByPlayerIndex(s32 index);
    const std::vector<User>& GetAllUsers() const;
    static std::filesystem::path GetHomeDir(s32 user_id);
    static std::filesystem::path GetInputsDir(s32 user_id);
    // Creates the folders that the users don't have, as when the PS5's root folder is a new one.
    void CreateAllUserDirs() const;
    Users CreateDefaultUsers();
    bool RemoveInvalidUsers();
    bool SetDefaultUser(s32 user_id);
    User GetDefaultUser();
    void SetControllerPort(s32 user_id, int port);
    std::vector<User> GetValidUsers() const;
    LoggedInUsers GetLoggedInUsers() const;
    void LoginUser(User* u, s32 player_index);
    void LogoutUser(User* u);

    Users& GetUsers() {
        return m_users;
    }
    const Users& GetUsers() const {
        return m_users;
    }

    bool Save() const;

private:
    static void CreateUserDirs(s32 user_id);
    static void RemoveUserDirs(s32 user_id);

    Users m_users;
    LoggedInUsers logged_in_users{};
};
