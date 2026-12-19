// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's userservice.
//   2026-12-19  Modifications for shadPS5.

#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"
#include "core/libraries/user_service/user_service.h"
#include "core/libraries/user_service/user_service_error.h"
#include "core/user_settings.h"

namespace Libraries::UserService {


namespace {

struct UserServiceEventCallbackEntry {
    ProsperoUserServiceEventCallback func{nullptr};
    void* userdata{nullptr};
};

// The service's state, as Initialize makes it and Terminate clears it.
std::mutex g_mutex;
bool g_initialized = false;
std::deque<ProsperoUserServiceEvent> g_events;
std::vector<UserServiceEventCallbackEntry> g_callbacks;

constexpr s32 MinPriority = Libraries::Kernel::PROSPERO_KERNEL_PRIO_FIFO_LOWEST;
constexpr s32 MaxPriority = Libraries::Kernel::PROSPERO_KERNEL_PRIO_FIFO_HIGHEST;

bool IsInitialized() {
    std::scoped_lock lock{g_mutex};
    return g_initialized;
}

// 1 when the user is logged in, 0 when not.
s32 IsLoggedIn(s32 user_id) {
    if (!IsInitialized()) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    for (const auto* user : UserManagement.GetLoggedInUsers()) {
        if (user != nullptr && user->user_id == user_id) {
            return 1;
        }
    }
    return 0;
}

s32 CheckLoggedIn(s32 user_id) {
    const s32 logged_in = IsLoggedIn(user_id);
    if (logged_in == PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED) {
        return logged_in;
    }
    if (logged_in != 1) {
        LOG_ERROR(Lib_UserService, "user_id {} isn't logged in", user_id);
        return PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN;
    }
    return PROSPERO_OK;
}

s32 InitializeService(s32 priority) {
    std::scoped_lock lock{g_mutex};
    if (g_initialized) {
        return PROSPERO_USER_SERVICE_ERROR_ALREADY_INITIALIZED;
    }
    LOG_INFO(Lib_UserService, "priority = {}", priority);
    g_events.clear();
    g_callbacks.clear();
    for (const auto* user : UserManagement.GetLoggedInUsers()) {
        if (user != nullptr) {
            g_events.push_back({ProsperoUserServiceEventType::Login, user->user_id});
        }
    }
    g_initialized = true;
    return PROSPERO_OK;
}

} // namespace

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_events.clear();
    g_callbacks.clear();
    g_initialized = false;
}

void AddUserServiceEvent(const ProsperoUserServiceEvent e) {
    std::vector<UserServiceEventCallbackEntry> callbacks;
    {
        std::scoped_lock lock{g_mutex};
        if (!g_initialized) {
            // Initialize queues the logged in users.
            return;
        }
        LOG_DEBUG(Lib_UserService, "Event added to queue: {} {}", (u8)e.event, e.userId);
        g_events.push_back(e);
        callbacks = g_callbacks;
    }
    for (const auto& cb : callbacks) {
        if (cb.func != nullptr) {
            cb.func(&e, cb.userdata);
        }
    }
}

s32 PS5_SYSV_ABI sceUserServiceGetInitialUser(int* user_id) {
    LOG_DEBUG(Lib_UserService, "called");
    if (!IsInitialized()) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    if (user_id == nullptr) {
        LOG_ERROR(Lib_UserService, "user_id is null");
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    *user_id = UserManagement.GetDefaultUser().user_id;
    return PROSPERO_OK;
}
s32 PS5_SYSV_ABI sceUserServiceGetLoginUserIdList(ProsperoUserServiceLoginUserIdList* userIdList) {
    if (!IsInitialized()) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    if (userIdList == nullptr) {
        LOG_ERROR(Lib_UserService, "userIdList is null");
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }

    // Initialize all slots to invalid (-1)
    for (int i = 0; i < PROSPERO_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        userIdList->user_id[i] = PROSPERO_USER_SERVICE_USER_ID_INVALID;
    }

    auto& user_manager = UserManagement;

    auto logged_in_users = user_manager.GetLoggedInUsers();

    for (int i = 0; i < PROSPERO_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        s32 id = logged_in_users[i] ? logged_in_users[i]->user_id
                                    : PROSPERO_USER_SERVICE_USER_ID_INVALID;
        userIdList->user_id[i] = id;
        LOG_DEBUG(Lib_UserService, "Slot {}: User ID {} (port {})", i, id,
                  logged_in_users[i] ? logged_in_users[i]->player_index : -1);
    }
    return PROSPERO_OK;
}
s32 PS5_SYSV_ABI sceUserServiceInitialize(const ProsperoUserServiceInitializeParams* initParams) {
    if (initParams == nullptr) {
        return InitializeService(Libraries::Kernel::PROSPERO_KERNEL_PRIO_FIFO_DEFAULT);
    }
    if (initParams->priority < MinPriority || initParams->priority > MaxPriority) {
        LOG_ERROR(Lib_UserService, "invalid priority {}", initParams->priority);
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    return InitializeService(initParams->priority);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("CdWp0oHWGr0", "libSceUserService", 1, "libSceUserService",
                 sceUserServiceGetInitialUser);
    LIB_FUNCTION("fPhymKNvK-A", "libSceUserService", 1, "libSceUserService",
                 sceUserServiceGetLoginUserIdList);
    LIB_FUNCTION("j3YMu1MVNNo", "libSceUserService", 1, "libSceUserService",
                 sceUserServiceInitialize);

};

} // namespace Libraries::UserService
