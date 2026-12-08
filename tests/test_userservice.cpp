// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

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

} // namespace
