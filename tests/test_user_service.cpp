// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <memory>
#include <string_view>
#include <gtest/gtest.h>

#include "core/libraries/libs.h"
#include "core/libraries/user_service/user_service.h"
#include "core/libraries/user_service/user_service_error.h"
#include "core/user_settings.h"

using namespace Libraries::UserService;

namespace {

constexpr s32 First = PROSPERO_USER_SERVICE_USER_ID_FIRST;

// Fresh user settings with the default users, the first four logged in as the emulator does.
class UserServiceTest : public ::testing::Test {
protected:
    void SetUp() override {
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        Reset();
    }

    void TearDown() override {
        Reset();
        UserSettingsImpl::SetInstance(nullptr);
    }

    static void LogInFour() {
        for (s32 index = 1; index <= 4; index++) {
            UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(index), index);
        }
    }
};

} // namespace

TEST_F(UserServiceTest, FourDefaultUsersOnTheirOwnControllers) {
    const auto& users = UserManagement.GetAllUsers();
    ASSERT_EQ(users.size(), 4u);
    for (s32 index = 1; index <= 4; index++) {
        const auto* user = UserManagement.GetUserByPlayerIndex(index);
        ASSERT_NE(user, nullptr) << "player index " << index;
        EXPECT_EQ(user->user_id, First + index - 1);
        EXPECT_TRUE(IsValidUserId(user->user_id));
    }
    EXPECT_EQ(UserManagement.GetDefaultUser().user_id, First);
}

TEST_F(UserServiceTest, NothingBeforeInitialize) {
    LogInFour();
    s32 user_id = 0;
    EXPECT_EQ(sceUserServiceGetInitialUser(&user_id), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    ProsperoUserServiceLoginUserIdList list{};
    EXPECT_EQ(sceUserServiceGetLoginUserIdList(&list), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
}

TEST_F(UserServiceTest, InitializesOnce) {
    ProsperoUserServiceInitializeParams bad{.priority = 0};
    EXPECT_EQ(sceUserServiceInitialize(&bad), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    EXPECT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_USER_SERVICE_ERROR_ALREADY_INITIALIZED);
    // A game's end terminates it.
    Reset();
    ProsperoUserServiceInitializeParams params{.priority = 700};
    EXPECT_EQ(sceUserServiceInitialize(&params), PROSPERO_OK);
    // And so can the game.
    EXPECT_EQ(sceUserServiceTerminate(), PROSPERO_OK);
    EXPECT_EQ(sceUserServiceTerminate(), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
}

TEST_F(UserServiceTest, TheInitialUserIsTheFirstPlayers) {
    LogInFour();
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    s32 user_id = 0;
    EXPECT_EQ(sceUserServiceGetInitialUser(&user_id), PROSPERO_OK);
    EXPECT_EQ(user_id, First);
    EXPECT_EQ(sceUserServiceGetInitialUser(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
}

TEST_F(UserServiceTest, ListsTheLoggedInUsersByPlayerIndex) {
    LogInFour();
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    ProsperoUserServiceLoginUserIdList list{};
    EXPECT_EQ(sceUserServiceGetLoginUserIdList(&list), PROSPERO_OK);
    for (int i = 0; i < PROSPERO_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        EXPECT_EQ(list.user_id[i], First + i) << "slot " << i;
    }
    EXPECT_EQ(sceUserServiceGetLoginUserIdList(nullptr),
              PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
}

TEST_F(UserServiceTest, EmptySlotsAreInvalid) {
    UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    ProsperoUserServiceLoginUserIdList list{};
    ASSERT_EQ(sceUserServiceGetLoginUserIdList(&list), PROSPERO_OK);
    EXPECT_EQ(list.user_id[0], First);
    for (int i = 1; i < PROSPERO_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        EXPECT_EQ(list.user_id[i], PROSPERO_USER_SERVICE_USER_ID_INVALID) << "slot " << i;
    }
}

// The game calls the three through libSceUserService's exports.
TEST_F(UserServiceTest, ExportedByTheHleModule) {
    LogInFour();
    Libraries::HleModuleRegistry registry;
    Libraries::InitHLELibs(registry);
    const auto* module = registry.FindModule("libSceUserService");
    ASSERT_NE(module, nullptr);
    const auto address = [&](const char* nid) -> void* {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == "libSceUserService" && std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<void*>(entry.address);
                }
            }
        }
        return nullptr;
    };
    using InitializeFn = s32 PS5_SYSV_ABI (*)(const ProsperoUserServiceInitializeParams*);
    using InitialUserFn = s32 PS5_SYSV_ABI (*)(s32*);
    using ListFn = s32 PS5_SYSV_ABI (*)(ProsperoUserServiceLoginUserIdList*);
    const auto initialize = reinterpret_cast<InitializeFn>(address("j3YMu1MVNNo"));
    const auto initial_user = reinterpret_cast<InitialUserFn>(address("CdWp0oHWGr0"));
    const auto list = reinterpret_cast<ListFn>(address("fPhymKNvK-A"));
    ASSERT_NE(initialize, nullptr);
    ASSERT_NE(initial_user, nullptr);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(address("bwFjS+bX9mA"),
              reinterpret_cast<void*>(HleFunctionAddress<&sceUserServiceTerminate>()));

    EXPECT_EQ(initialize(nullptr), PROSPERO_OK);
    s32 user_id = 0;
    EXPECT_EQ(initial_user(&user_id), PROSPERO_OK);
    EXPECT_EQ(user_id, First);
    ProsperoUserServiceLoginUserIdList ids{};
    EXPECT_EQ(list(&ids), PROSPERO_OK);
    EXPECT_EQ(ids.user_id[3], First + 3);
}

TEST_F(UserServiceTest, SomeoneIsAlwaysOnPortOne) {
    UserManagement.GetUserByPlayerIndex(1)->player_index = -1;
    EXPECT_TRUE(UserManagement.RemoveInvalidUsers());
    EXPECT_EQ(UserManagement.GetDefaultUser().user_id, First);
    EXPECT_FALSE(UserManagement.RemoveInvalidUsers());
}

namespace {

// libSceUserService's export, as the game calls it.
template <typename F>
F Export(const char* nid) {
    static const auto registry = [] {
        auto r = std::make_unique<Libraries::HleModuleRegistry>();
        Libraries::InitHLELibs(*r);
        return r;
    }();
    for (const auto& lib : registry->FindModule("libSceUserService")->libraries) {
        for (const auto& entry : lib.exports) {
            if (lib.name == "libSceUserService" && std::strcmp(entry.nid, nid) == 0) {
                return reinterpret_cast<F>(entry.address);
            }
        }
    }
    return nullptr;
}

using GetEventFn = s32 PS5_SYSV_ABI (*)(ProsperoUserServiceEvent*);
using GetUserNameFn = s32 PS5_SYSV_ABI (*)(int, char*, std::size_t);
using GetUserColorFn = s32 PS5_SYSV_ABI (*)(int, ProsperoUserServiceUserColor*);

GetEventFn GetEvent() {
    return Export<GetEventFn>("yH17Q6NWtVg");
}
GetUserNameFn GetUserName() {
    return Export<GetUserNameFn>("1xxcMiGu2fo");
}
GetUserColorFn GetUserColor() {
    return Export<GetUserColorFn>("lUoqwTQu4Go");
}

} // namespace

// The game takes the logins and logouts one by one, oldest first, from when it started the
// service: those before are its logged in users, one Login each.
TEST_F(UserServiceTest, EventsComeOneByOne) {
    ASSERT_NE(GetEvent(), nullptr);
    ProsperoUserServiceEvent event{};
    EXPECT_EQ(GetEvent()(&event), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    EXPECT_EQ(GetEvent()(nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);

    ASSERT_EQ(GetEvent()(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(event.userId, First);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_USER_SERVICE_ERROR_NO_EVENT);

    // A second player joins, then leaves.
    auto* player2 = UserManagement.GetUserByPlayerIndex(2);
    UserManagement.LoginUser(player2, 2);
    UserManagement.LogoutUser(player2);
    ASSERT_EQ(GetEvent()(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(event.userId, First + 1);
    ASSERT_EQ(GetEvent()(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Logout);
    EXPECT_EQ(event.userId, First + 1);
    EXPECT_EQ(GetEvent()(&event), PROSPERO_USER_SERVICE_ERROR_NO_EVENT);
}

TEST_F(UserServiceTest, UserNames) {
    char name[17]{};
    EXPECT_EQ(GetUserName()(First, name, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    ASSERT_EQ(GetUserName()(First, name, sizeof(name)), PROSPERO_OK);
    EXPECT_STREQ(name, "shadPS5");
    ASSERT_EQ(GetUserName()(First + 3, name, sizeof(name)), PROSPERO_OK);
    EXPECT_STREQ(name, "shadPS5-4");

    // The name and its terminator must fit.
    char short_name[7]{};
    EXPECT_EQ(GetUserName()(First, short_name, sizeof(short_name)),
              PROSPERO_USER_SERVICE_ERROR_BUFFER_TOO_SHORT);
    char exact[8]{};
    EXPECT_EQ(GetUserName()(First, exact, sizeof(exact)), PROSPERO_OK);
    EXPECT_STREQ(exact, "shadPS5");

    EXPECT_EQ(GetUserName()(First, nullptr, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetUserName()(PROSPERO_USER_SERVICE_USER_ID_INVALID, name, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetUserName()(First + 100, name, sizeof(name)),
              PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
}

// The four default players are blue, red, green and pink, as on a console.
// A logged in user's player number.
TEST_F(UserServiceTest, UserNumbers) {
    const auto get_number = Export<s32 PS5_SYSV_ABI (*)(int, s32*)>("qbwy0Ub8b3M");
    ASSERT_NE(get_number, nullptr);
    LogInFour();
    s32 number = -1;
    EXPECT_EQ(get_number(First, &number), PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    for (s32 i = 0; i < 4; i++) {
        ASSERT_EQ(get_number(First + i, &number), PROSPERO_OK);
        EXPECT_EQ(number, i + 1);
    }
    EXPECT_EQ(get_number(First, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    number = -1;
    EXPECT_EQ(get_number(First + 100, &number), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(2));
    EXPECT_EQ(get_number(First + 1, &number), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
    EXPECT_EQ(number, -1) << "left alone";
}

TEST_F(UserServiceTest, UserColors) {
    using enum ProsperoUserServiceUserColor;
    ProsperoUserServiceUserColor color{};
    const ProsperoUserServiceUserColor expected[] = {Blue, Red, Green, Pink};
    for (int i = 0; i < 4; i++) {
        ASSERT_EQ(GetUserColor()(First + i, &color), PROSPERO_OK);
        EXPECT_EQ(color, expected[i]) << "player " << i + 1;
    }
    // A colour out of range falls back to the player's.
    UserManagement.GetUserByPlayerIndex(3)->user_color = 9;
    ASSERT_EQ(GetUserColor()(First + 2, &color), PROSPERO_OK);
    EXPECT_EQ(color, Green);

    EXPECT_EQ(GetUserColor()(First, nullptr), PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(GetUserColor()(First + 100, &color), PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN);
}
