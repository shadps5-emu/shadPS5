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
