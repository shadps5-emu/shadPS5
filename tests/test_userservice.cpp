// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstddef>
#include <cstring>
#include <vector>

#include "common/path_util.h"
#include "core/libraries/system/userservice.h"
#include "core/libraries/system/userservice_error.h"
#include "core/user_settings.h"
#include "guest_test.h"

using namespace Libraries::UserService;

namespace {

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
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "home");
        std::filesystem::create_directories(root / "home");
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
    EXPECT_EQ(user, 1000);
    EXPECT_EQ(GetInitialUser()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);

    ProsperoUserServiceLoginUserIdList list{};
    EXPECT_EQ(GetLoginUserIdList()(&list), PROSPERO_OK);
    EXPECT_EQ(list.user_id[0], 1000);
    for (int i = 1; i < PROSPERO_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        EXPECT_EQ(list.user_id[i], PROSPERO_USER_SERVICE_USER_ID_INVALID);
    }
    EXPECT_EQ(GetLoginUserIdList()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);

    char name[32]{};
    EXPECT_EQ(GetUserName()(1000, name, sizeof(name)), PROSPERO_OK);
    EXPECT_STREQ(name, "shadPS5");
    EXPECT_EQ(GetUserName()(1000, name, 4), PROSPERO_USER_SERVICE_ERROR_BUFFER_TOO_SHORT);
}

TEST_F(UserServiceTest, InitializeQueuesTheLoggedInUsers) {
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);

    ProsperoUserServiceEvent event{};
    EXPECT_EQ(GetEvent()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(event.userId, 1000);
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
    EXPECT_EQ(g_seen[0].userId, 1000);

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
    ProsperoUserServiceGamePresets presets{.thisSize = sizeof(presets)};
    char name[32]{};
    EXPECT_EQ(IsLoggedIn()(1000), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetUserNumber()(1000, &value), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetAgeLevel()(1000, &age_level), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetGamePresets()(1000, &presets), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(GetUserName()(1000, name, sizeof(name)), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    for (const auto& setting : AccessibilitySettings) {
        EXPECT_EQ(UserService<GetS32Fn>(setting.nid)(1000, &value),
                  PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED)
            << setting.nid;
    }

    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    EXPECT_EQ(IsLoggedIn()(1000), 1);
    EXPECT_EQ(IsLoggedIn()(1001), 0);
    EXPECT_EQ(GetUserNumber()(1001, &value), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(GetAgeLevel()(1001, &age_level), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(GetGamePresets()(1001, &presets), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(GetUserNumber()(1000, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetAgeLevel()(1000, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetGamePresets()(1000, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetUserName()(12345, name, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    for (const auto& setting : AccessibilitySettings) {
        const auto get = UserService<GetS32Fn>(setting.nid);
        EXPECT_EQ(get(1001, &value), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN) << setting.nid;
        EXPECT_EQ(get(1000, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT) << setting.nid;
        value = -1;
        EXPECT_EQ(get(1000, &value), PROSPERO_OK) << setting.nid;
        EXPECT_EQ(value, setting.value) << setting.nid;
    }

    EXPECT_EQ(GetUserNumber()(1000, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);
    EXPECT_EQ(GetAgeLevel()(1000, &age_level), PROSPERO_OK);
    EXPECT_EQ(age_level, PROSPERO_USER_SERVICE_AGE_LEVEL_ANY);
}

TEST_F(UserServiceTest, GamePresetsAreNotSet) {
    ASSERT_EQ(Initialize()(nullptr), PROSPERO_OK);
    ProsperoUserServiceGamePresets presets;
    std::memset(&presets, 0xAA, sizeof(presets));
    presets.thisSize = sizeof(presets);
    EXPECT_EQ(GetGamePresets()(1000, &presets), PROSPERO_OK);
    EXPECT_EQ(presets.thisSize, sizeof(presets));
    EXPECT_EQ(presets.difficulty, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);
    EXPECT_EQ(presets.invitable_user_type, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);

    // A smaller struct only gets its own size written.
    std::memset(&presets, 0xAA, sizeof(presets));
    presets.thisSize = offsetof(ProsperoUserServiceGamePresets, invert_flags);
    EXPECT_EQ(GetGamePresets()(1000, &presets), PROSPERO_OK);
    EXPECT_EQ(presets.priority, PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET);
    EXPECT_EQ(presets.invert_flags[0], 0xAAAAAAAAu);

    presets.thisSize = 0;
    EXPECT_EQ(GetGamePresets()(1000, &presets), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
}

} // namespace
