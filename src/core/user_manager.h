// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-09  From shadPS4's user manager. GetDefaultUser is the user at player index 1, or no
//               user (an invalid ID) when there isn't one. SetDefaultUser and
//               SetControllerPort take an s32 user ID.
//   2026-12-10  RemoveInvalidUsers, for users whose ID isn't in the range of a user's ID.
//   2026-12-10  GetHomeDir, the PS5's /user/home/<ID in hex>, and GetInputsDir.
//   2026-12-10  A user's accessibility settings, age level and game presets, which the user
//               service gives.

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
    // ShadNet settings
    std::string shadnet_npid = "";     // account identifier
    std::string shadnet_password = ""; // account password
    std::string shadnet_token = "";    // 2FA/validation token (future use)
    std::string shadnet_email = "";    // email address (furute use)
    bool shadnet_enabled = false;      // enable shadnet for user
    // these are used to populate NP profile fields
    std::string np_country = "us";               // ISO 3166-1 alpha-2, e.g. "us", "jp", "gb"
    std::string np_language = "en";              // ISO 639-1, e.g. "en", "ja", "fr"
    u8 np_age = 30;                              // 0..127
    std::string np_date_of_birth = "1994-01-01"; // ISO 8601 date "YYYY-MM-DD"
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
                                                shadnet_npid, shadnet_password, shadnet_token,
                                                shadnet_email, shadnet_enabled, np_country,
                                                np_language, np_age, np_date_of_birth, age_level,
                                                accessibility, game_presets)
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
    // The user's home directory, the PS5's /user/home/<the user's ID in 8 hex digits>.
    static std::filesystem::path GetHomeDir(s32 user_id);
    // The user's shadPS5 inputs, in the user directory's inputs/<the user's ID in 8 hex digits>,
    // outside of the PS5's folders.
    static std::filesystem::path GetInputsDir(s32 user_id);
    Users CreateDefaultUsers();
    // Removes the users whose ID isn't in the range of a user's ID. Returns whether it did.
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
