// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "common/path_util.h"
#include "core/libraries/system/userservice.h"
#include "core/libraries/system/userservice_error.h"
#include "core/user_settings.h"
#include "guest_test.h"

using namespace Libraries::UserService;

namespace {

// The default user's ID, and a user that isn't logged in.
constexpr s32 Player1Id = PROSPERO_USER_SERVICE_USER_ID_FIRST;
constexpr s32 OtherUserId = PROSPERO_USER_SERVICE_USER_ID_FIRST + 1;

// The user directory, and the PS5's folders in it, in a new temporary folder until destroyed.
class TempUserDir {
public:
    explicit TempUserDir(const char* name) : dir{std::filesystem::temp_directory_path() / name} {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        for (const auto type : Types) {
            saved.push_back(Common::FS::GetUserPath(type));
        }
        Common::FS::CreatePs5Folders(dir / "ps5");
        Common::FS::SetUserPath(Common::FS::PathType::UserDir, dir);
        Common::FS::SetUserPath(Common::FS::PathType::Ps5Dir, dir / "ps5");
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, dir / "ps5" / "user" / "home");
    }

    ~TempUserDir() {
        for (std::size_t i = 0; i < saved.size(); i++) {
            Common::FS::SetUserPath(Types[i], saved[i]);
        }
        std::filesystem::remove_all(dir);
    }

    const std::filesystem::path dir;

private:
    static constexpr Common::FS::PathType Types[] = {
        Common::FS::PathType::UserDir, Common::FS::PathType::Ps5Dir, Common::FS::PathType::HomeDir};
    std::vector<std::filesystem::path> saved;
};

template <typename F>
F UserService(const char* nid) {
    return Guest::Hle<F>(nid, "libSceUserService", "libSceUserService");
}

using InitializeFn = s32(PS5_SYSV_ABI*)(const ProsperoUserServiceInitializeParams*);
using Initialize2Fn = s32(PS5_SYSV_ABI*)(s32, u64);
using VoidFn = s32(PS5_SYSV_ABI*)();
using GetInitialUserFn = s32(PS5_SYSV_ABI*)(s32*);
using GetLoginUserIdListFn = s32(PS5_SYSV_ABI*)(ProsperoUserServiceLoginUserIdList*);
using GetEventFn = s32(PS5_SYSV_ABI*)(ProsperoUserServiceEvent*);
using CallbackFn = s32(PS5_SYSV_ABI*)(ProsperoUserServiceEventCallback, void*);
using GetUserNameFn = s32(PS5_SYSV_ABI*)(s32, char*, std::size_t);
using IsLoggedInFn = s32(PS5_SYSV_ABI*)(s32);
using GetS32Fn = s32(PS5_SYSV_ABI*)(s32, s32*);
using GetAgeLevelFn = s32(PS5_SYSV_ABI*)(s32, u32*);
using GetGamePresetsFn = s32(PS5_SYSV_ABI*)(s32, ProsperoUserServiceGamePresets*);

InitializeFn Initialize() {
    return UserService<InitializeFn>("j3YMu1MVNNo");
}
Initialize2Fn Initialize2() {
    return UserService<Initialize2Fn>("az-0R6eviZ0");
}
VoidFn Terminate() {
    return UserService<VoidFn>("bwFjS+bX9mA");
}
GetInitialUserFn GetInitialUser() {
    return UserService<GetInitialUserFn>("CdWp0oHWGr0");
}
GetLoginUserIdListFn GetLoginUserIdList() {
    return UserService<GetLoginUserIdListFn>("fPhymKNvK-A");
}
GetEventFn GetEvent() {
    return UserService<GetEventFn>("yH17Q6NWtVg");
}
CallbackFn RegisterEventCallback() {
    return UserService<CallbackFn>("wuI7c7UNk0A");
}
CallbackFn UnregisterEventCallback() {
    return UserService<CallbackFn>("spW--yoLQ9o");
}
GetUserNameFn GetUserName() {
    return UserService<GetUserNameFn>("1xxcMiGu2fo");
}
IsLoggedInFn IsLoggedIn() {
    return UserService<IsLoggedInFn>("MZxH8029+Wg");
}
GetS32Fn GetUserNumber() {
    return UserService<GetS32Fn>("qbwy0Ub8b3M");
}
GetAgeLevelFn GetAgeLevel() {
    return UserService<GetAgeLevelFn>("woNpu+45RLk");
}
GetGamePresetsFn GetGamePresets() {
    return UserService<GetGamePresetsFn>("-sD02mFDBh4");
}

// The accessibility getters and the value each gives.
struct Setting {
    const char* nid;
    s32 value;
};
constexpr Setting AccessibilitySettings[] = {
    {"rnEhHqG-4xo", 0},                                      // ChatTranscription
    {"ZKJtxdgvzwg", 0},                                      // PressAndHoldDelay
    {"-3Y5GO+-i78", PROSPERO_USER_SERVICE_INTENSITY_STRONG}, // TriggerEffect
    {"qWYHOFwqCxY", PROSPERO_USER_SERVICE_INTENSITY_STRONG}, // Vibration
    {"hD-H81EN9Vg", 0},                                      // ZoomEnabled
    {"O6IW1-Dwm-w", 0},                                      // ZoomFollowFocus
};

std::vector<ProsperoUserServiceEvent> g_seen;

void PS5_SYSV_ABI Record(const ProsperoUserServiceEvent* event, void*) {
    g_seen.push_back(*event);
}

// The default user, logged in at player index 1, as the emulator does when a game loads.
class UserServiceTest : public Guest::GameTest {
protected:
    void SetUp() override {
        GameTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        Common::FS::CreatePs5Folders(root / "ps5");
        Common::FS::SetUserPath(Common::FS::PathType::Ps5Dir, root / "ps5");
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "ps5" / "user" / "home");
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(Player1(), 1);
        g_seen.clear();
    }

    void TearDown() override {
        if (memory != nullptr) {
            UserManagement.LogoutUser(Player1());
            Libraries::UserService::Reset();
        }
        GameTest::TearDown();
    }

    static User* Player1() {
        return UserManagement.GetUserByPlayerIndex(1);
    }
};

TEST_F(UserServiceTest, InitializeChecksThePriority) {
    ProsperoUserServiceInitializeParams params{.priority = 255};
    EXPECT_EQ(Initialize()(&params), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    params.priority = 768;
    EXPECT_EQ(Initialize()(&params), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(Initialize2()(255, 0), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(Initialize2()(768, 0), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);

    params.priority = 256;
    EXPECT_EQ(Initialize()(&params), PROSPERO_OK);
    EXPECT_EQ(Initialize()(&params), PROSPERO_USER_SERVICE_ERROR_ALREADY_INITIALIZED);
    EXPECT_EQ(Initialize()(nullptr), PROSPERO_USER_SERVICE_ERROR_ALREADY_INITIALIZED);
    EXPECT_EQ(Initialize2()(767, 0), PROSPERO_USER_SERVICE_ERROR_ALREADY_INITIALIZED);
    EXPECT_EQ(Terminate()(), PROSPERO_OK);

    EXPECT_EQ(Initialize()(nullptr), PROSPERO_OK);
    EXPECT_EQ(Terminate()(), PROSPERO_OK);
    EXPECT_EQ(Initialize2()(767, 1), PROSPERO_OK);
    EXPECT_EQ(Terminate()(), PROSPERO_OK);
}

TEST_F(UserServiceTest, NeedsInitialize) {
    s32 user = -1;
    ProsperoUserServiceLoginUserIdList list{};
    ProsperoUserServiceEvent event{};
    EXPECT_EQ(Terminate()(), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetInitialUser()(&user), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetLoginUserIdList()(&list), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(RegisterEventCallback()(Record, nullptr),
              PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(UnregisterEventCallback()(Record, nullptr),
              PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(user, -1);

    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    EXPECT_EQ(Terminate()(), PROSPERO_OK);
    EXPECT_EQ(Terminate()(), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetInitialUser()(&user), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
}

TEST_F(UserServiceTest, GivesTheLoggedInUser) {
    ProsperoUserServiceInitializeParams params{.priority = 256};
    ASSERT_EQ(Initialize()(&params), PROSPERO_OK);

    s32 user = -1;
    EXPECT_EQ(GetInitialUser()(&user), PROSPERO_OK);
    EXPECT_EQ(user, Player1Id);
    EXPECT_EQ(GetInitialUser()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);

    ProsperoUserServiceLoginUserIdList list{};
    EXPECT_EQ(GetLoginUserIdList()(&list), PROSPERO_OK);
    EXPECT_EQ(list.user_id[0], Player1Id);
    for (int i = 1; i < PROSPERO_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        EXPECT_EQ(list.user_id[i], PROSPERO_USER_SERVICE_USER_ID_INVALID);
    }
    EXPECT_EQ(GetLoginUserIdList()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);

    char name[32]{};
    EXPECT_EQ(GetUserName()(Player1Id, name, sizeof(name)), PROSPERO_OK);
    EXPECT_STREQ(name, "shadPS5");
    EXPECT_EQ(GetUserName()(Player1Id, name, 4), PROSPERO_USER_SERVICE_ERROR_BUFFER_TOO_SHORT);
}

TEST_F(UserServiceTest, InitializeQueuesTheLoggedInUsers) {
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);

    ProsperoUserServiceEvent event{};
    EXPECT_EQ(GetEvent()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(event.userId, Player1Id);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_USER_SERVICE_ERROR_NO_EVENT);

    // Terminate empties the queue, and Initialize queues the logged in users again.
    UserManagement.LogoutUser(Player1());
    UserManagement.LoginUser(Player1(), 1);
    EXPECT_EQ(Terminate()(), PROSPERO_OK);
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_USER_SERVICE_ERROR_NO_EVENT);
}

TEST_F(UserServiceTest, CallbacksGetTheEvents) {
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    int a = 0;
    int b = 0;
    EXPECT_EQ(RegisterEventCallback()(nullptr, &a), PROSPERO_OK);
    EXPECT_EQ(RegisterEventCallback()(Record, &a), PROSPERO_OK);
    EXPECT_EQ(RegisterEventCallback()(Record, &a), PROSPERO_OK);
    EXPECT_EQ(RegisterEventCallback()(Record, &b), PROSPERO_OK);

    UserManagement.LogoutUser(Player1());
    ASSERT_EQ(g_seen.size(), 2u);
    EXPECT_EQ(g_seen[0].event, ProsperoUserServiceEventType::Logout);
    EXPECT_EQ(g_seen[0].userId, Player1Id);

    // Only the exact userdata is unregistered.
    EXPECT_EQ(UnregisterEventCallback()(nullptr, &a), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(UnregisterEventCallback()(Record, nullptr), PROSPERO_OK);
    EXPECT_EQ(UnregisterEventCallback()(Record, &a), PROSPERO_OK);
    EXPECT_EQ(UnregisterEventCallback()(Record, &a), PROSPERO_OK);
    g_seen.clear();
    UserManagement.LoginUser(Player1(), 1);
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].event, ProsperoUserServiceEventType::Login);

    // Terminate forgets the callbacks.
    EXPECT_EQ(Terminate()(), PROSPERO_OK);
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    g_seen.clear();
    UserManagement.LogoutUser(Player1());
    EXPECT_TRUE(g_seen.empty());
    UserManagement.LoginUser(Player1(), 1);
}

TEST_F(UserServiceTest, GettersCheckTheUser) {
    s32 value = -1;
    u32 age_level = 0;
    ProsperoUserServiceGamePresets presets{};
    presets.thisSize = sizeof(presets);
    char name[32]{};
    EXPECT_EQ(IsLoggedIn()(Player1Id), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetUserNumber()(Player1Id, &value), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetAgeLevel()(Player1Id, &age_level), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetGamePresets()(Player1Id, &presets), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetUserName()(Player1Id, name, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    for (const auto& setting : AccessibilitySettings) {
        EXPECT_EQ(UserService<GetS32Fn>(setting.nid)(Player1Id, &value),
                  PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED)
            << setting.nid;
    }

    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    EXPECT_EQ(IsLoggedIn()(Player1Id), 1);
    EXPECT_EQ(IsLoggedIn()(OtherUserId), 0);
    EXPECT_EQ(GetUserNumber()(OtherUserId, &value), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(GetAgeLevel()(OtherUserId, &age_level), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(GetGamePresets()(OtherUserId, &presets), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(GetUserNumber()(Player1Id, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetAgeLevel()(Player1Id, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetGamePresets()(Player1Id, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetUserName()(12345, name, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    for (const auto& setting : AccessibilitySettings) {
        const auto get = UserService<GetS32Fn>(setting.nid);
        EXPECT_EQ(get(OtherUserId, &value), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN)
            << setting.nid;
        EXPECT_EQ(get(Player1Id, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT)
            << setting.nid;
        value = -1;
        EXPECT_EQ(get(Player1Id, &value), PROSPERO_OK) << setting.nid;
        EXPECT_EQ(value, setting.value) << setting.nid;
    }

    EXPECT_EQ(GetUserNumber()(Player1Id, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);
    EXPECT_EQ(GetAgeLevel()(Player1Id, &age_level), PROSPERO_OK);
    EXPECT_EQ(age_level, PROSPERO_USER_SERVICE_AGE_LEVEL_ANY);
}

TEST_F(UserServiceTest, GamePresetsAreNotSet) {
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    ProsperoUserServiceGamePresets presets;
    std::memset(&presets, 0xAA, sizeof(presets));
    presets.thisSize = sizeof(presets);
    EXPECT_EQ(GetGamePresets()(Player1Id, &presets), PROSPERO_OK);
    EXPECT_EQ(presets.thisSize, sizeof(presets));
    EXPECT_EQ(presets.difficulty, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);
    EXPECT_EQ(presets.invitable_user_type, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);

    // A smaller struct only gets its own size written.
    std::memset(&presets, 0xAA, sizeof(presets));
    presets.thisSize = offsetof(ProsperoUserServiceGamePresets, invert_flags);
    EXPECT_EQ(GetGamePresets()(Player1Id, &presets), PROSPERO_OK);
    EXPECT_EQ(presets.priority, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);
    EXPECT_EQ(presets.invert_flags[0], 0xAAAAAAAAu);

    presets.thisSize = 0;
    EXPECT_EQ(GetGamePresets()(Player1Id, &presets), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
}

// The settings are the user's, from users.json.
TEST_F(UserServiceTest, GettersGiveTheUsersSettings) {
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    Player1()->age_level = 12;
    Player1()->accessibility.vibration = PROSPERO_USER_SERVICE_INTENSITY_WEAK;
    Player1()->accessibility.zoom_enabled = 1;
    Player1()->game_presets.difficulty = 3;
    Player1()->game_presets.invert_flags[1] = 1;
    Player1()->game_presets.invitable_user_type = 2;

    u32 age_level = 0;
    EXPECT_EQ(GetAgeLevel()(Player1Id, &age_level), PROSPERO_OK);
    EXPECT_EQ(age_level, 12u);
    s32 value = -1;
    EXPECT_EQ(UserService<GetS32Fn>("qWYHOFwqCxY")(Player1Id, &value), PROSPERO_OK);
    EXPECT_EQ(value, PROSPERO_USER_SERVICE_INTENSITY_WEAK);
    EXPECT_EQ(UserService<GetS32Fn>("hD-H81EN9Vg")(Player1Id, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);

    ProsperoUserServiceGamePresets presets{};
    presets.thisSize = sizeof(presets);
    EXPECT_EQ(GetGamePresets()(Player1Id, &presets), PROSPERO_OK);
    EXPECT_EQ(presets.difficulty, 3u);
    EXPECT_EQ(presets.invert_flags[0], PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);
    EXPECT_EQ(presets.invert_flags[1], 1u);
    EXPECT_EQ(presets.invitable_user_type, 2u);
}

// users.json without the settings gives their defaults, and saving writes them.
TEST(UserSettingsTest, SettingsHaveDefaults) {
    const auto user = nlohmann::json::parse(R"({"user_id": 268435456})").get<User>();
    EXPECT_EQ(user.age_level, PROSPERO_USER_SERVICE_AGE_LEVEL_ANY);
    EXPECT_EQ(user.accessibility.vibration, PROSPERO_USER_SERVICE_INTENSITY_STRONG);
    EXPECT_EQ(user.accessibility.trigger_effect, PROSPERO_USER_SERVICE_INTENSITY_STRONG);
    EXPECT_EQ(user.accessibility.zoom_enabled, 0);
    EXPECT_EQ(user.game_presets.difficulty, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);

    const auto j = nlohmann::json::parse(
        R"({"user_id": 268435456, "accessibility": {"vibration": 3},
            "game_presets": {"invert_flags": [0, 1, 0, 0]}})");
    const auto set = j.get<User>();
    EXPECT_EQ(set.accessibility.vibration, PROSPERO_USER_SERVICE_INTENSITY_WEAK);
    EXPECT_EQ(set.accessibility.trigger_effect, PROSPERO_USER_SERVICE_INTENSITY_STRONG);
    EXPECT_EQ(set.game_presets.invert_flags[1], 1u);
    const nlohmann::json saved = set;
    EXPECT_EQ(saved["accessibility"]["vibration"], 3);
    EXPECT_EQ(saved["age_level"], PROSPERO_USER_SERVICE_AGE_LEVEL_ANY);
}

TEST(UserIdTest, IsInTheRange) {
    EXPECT_TRUE(IsValidUserId(PROSPERO_USER_SERVICE_USER_ID_FIRST));
    EXPECT_TRUE(IsValidUserId(PROSPERO_USER_SERVICE_USER_ID_LAST));
    EXPECT_FALSE(IsValidUserId(PROSPERO_USER_SERVICE_USER_ID_FIRST - 1));
    EXPECT_FALSE(IsValidUserId(PROSPERO_USER_SERVICE_USER_ID_LAST + 1));
    EXPECT_FALSE(IsValidUserId(1000, true));
    for (const s32 user_id : {0, 0xFE, 0xFF, -1}) {
        EXPECT_FALSE(IsValidUserId(user_id)) << user_id;
        EXPECT_TRUE(IsValidUserId(user_id, true)) << user_id;
    }
}

// A users.json from before the range was checked, with the default user 1000.
TEST(UserIdTest, LoadRemovesUsersOutOfTheRange) {
    const TempUserDir temp{"shadps5_user_id_test"};
    const auto& dir = temp.dir;

    const auto load = [&](const char* users) {
        std::ofstream(dir / "users.json") << R"({"Users": {"user": [)" << users << "]}}";
        EXPECT_TRUE(UserSettings.Load());
        return UserManagement.GetAllUsers();
    };

    // Another user takes player index 1.
    auto users = load(R"({"user_id": 1000, "player_index": 1},
                         {"user_id": 268435461, "player_index": 2})");
    ASSERT_EQ(users.size(), 1u);
    EXPECT_EQ(users[0].user_id, PROSPERO_USER_SERVICE_USER_ID_FIRST + 5);
    EXPECT_EQ(users[0].player_index, 1);

    // With no user left, the default user is made, and saved.
    users = load(R"({"user_id": 1000, "player_index": 1})");
    ASSERT_EQ(users.size(), 1u);
    EXPECT_EQ(users[0].user_id, Player1Id);
    EXPECT_EQ(users[0].player_index, 1);
    EXPECT_EQ(
        nlohmann::json::parse(std::ifstream(dir / "users.json"))["Users"]["user"][0]["user_id"],
        Player1Id);

    User old_user{};
    old_user.user_id = 1000;
    EXPECT_FALSE(UserManagement.AddUser(old_user));
    EXPECT_EQ(UserManagement.GetAllUsers().size(), 1u);
}

// A user's folders are named with the ID in hex, in the PS5's /user/home and /system_data.
TEST(UserDirTest, UsersHaveThePs5Folders) {
    const TempUserDir temp{"shadps5_user_dir_test"};
    const auto ps5 = temp.dir / "ps5";
    UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();

    User user{};
    user.user_id = OtherUserId;
    ASSERT_TRUE(UserManagement.AddUser(user));
    const auto home = ps5 / "user" / "home" / "10000001";
    EXPECT_EQ(UserManager::GetHomeDir(OtherUserId), home);
    for (const auto& dir :
         {home / "savedata_prospero", home / "savedata_prospero_meta" / "user",
          home / "trophy2" / "nobackup" / "data", temp.dir / "inputs" / "10000001",
          ps5 / "system_data" / "priv" / "home" / "10000001",
          ps5 / "system_data" / "savedata_prospero" / "10000001" / "db" / "user"}) {
        EXPECT_TRUE(std::filesystem::is_directory(dir)) << dir;
    }

    EXPECT_TRUE(UserManagement.RemoveUser(OtherUserId));
    EXPECT_FALSE(std::filesystem::exists(home));
    EXPECT_FALSE(std::filesystem::exists(temp.dir / "inputs" / "10000001"));
    EXPECT_FALSE(std::filesystem::exists(ps5 / "system_data" / "priv" / "home" / "10000001"));
    EXPECT_TRUE(std::filesystem::is_directory(UserManager::GetHomeDir(Player1Id)));
}

} // namespace