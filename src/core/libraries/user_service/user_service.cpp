// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's userservice.
//   2026-12-20  Added Initialize, GetInitialUser and GetLoginUserIdList
//   2026-12-21  shadps5test's GetEvent, GetUserName and GetUserColor, so that a game learns of
//               players logging in and out and can show their names and colours.
//   2026-12-23  Terminate.
//   2026-12-24  shadps5test's GetUserNumber: the user's player number, 1 to 4.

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

/**
 * Helper functions
 *
 */
struct UserServiceEventCallbackEntry {
    ProsperoUserServiceEventCallback func{nullptr};
    void* userdata{nullptr};
};

// The service's state, as Initialize makes it and a game's end clears it.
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
/**
 * user service functions
 *
 */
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

s32 PS5_SYSV_ABI sceUserServiceTerminate() {
    LOG_INFO(Lib_UserService, "called");
    if (!IsInitialized()) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    Reset();
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceUserServiceGetInitialUser(int* user_id) {
    LOG_DEBUG(Lib_UserService, "called");
    if (!IsInitialized()) {
        LOG_ERROR(Lib_UserService, "userservice not init");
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
        LOG_ERROR(Lib_UserService, "userservice not init");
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

s32 PS5_SYSV_ABI sceUserServiceGetEvent(ProsperoUserServiceEvent* event) {
    LOG_TRACE(Lib_UserService, "called");
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    if (event == nullptr) {
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    while (!g_events.empty()) {
        const ProsperoUserServiceEvent e = g_events.front();
        g_events.pop_front();
        if (e.event != ProsperoUserServiceEventType::Login &&
            e.event != ProsperoUserServiceEventType::Logout) {
            continue;
        }
        *event = e;
        LOG_INFO(Lib_UserService, "Event processed by the game: {} {}", (u8)e.event, e.userId);
        return PROSPERO_OK;
    }
    return PROSPERO_USER_SERVICE_ERROR_NO_EVENT;
}

s32 PS5_SYSV_ABI sceUserServiceGetUserName(int user_id, char* user_name, std::size_t size) {
    LOG_DEBUG(Lib_UserService, "called user_id = {}, size = {} ", user_id, size);
    if (!IsInitialized()) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    if (user_id == PROSPERO_USER_SERVICE_USER_ID_INVALID) {
        LOG_ERROR(Lib_UserService, "invalid user_id");
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    if (user_name == nullptr) {
        LOG_ERROR(Lib_UserService, "user_name is null");
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }

    auto const* u = UserManagement.GetUserByID(user_id);
    if (u == nullptr) {
        LOG_ERROR(Lib_UserService, "No user found for user_id = {}", user_id);
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    const std::string& name = u->user_name;

    if (size < name.length() + 1) {
        LOG_ERROR(Lib_UserService, "buffer is too short");
        return PROSPERO_USER_SERVICE_ERROR_BUFFER_TOO_SHORT;
    }
    snprintf(user_name, size, "%s", name.c_str());
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceUserServiceGetUserNumber(int user_id, s32* number) {
    LOG_DEBUG(Lib_UserService, "called user_id = {}", user_id);
    if (!IsInitialized()) {
        return PROSPERO_USER_SERVICE_ERROR_NOT_INITIALIZED;
    }
    const auto* user = UserManagement.GetUserByID(user_id);
    if (user == nullptr || !user->logged_in) {
        LOG_ERROR(Lib_UserService, "No user is logged in for user_id = {}", user_id);
        return PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN;
    }
    if (number == nullptr) {
        LOG_ERROR(Lib_UserService, "number is null");
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    // The user's player number, 1 to 4.
    *number = user->player_index;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceUserServiceGetUserColor(int user_id, ProsperoUserServiceUserColor* color) {
    LOG_DEBUG(Lib_UserService, "called user_id = {}", user_id);
    if (color == nullptr) {
        LOG_ERROR(Lib_UserService, "color is null");
        return PROSPERO_USER_SERVICE_ERROR_INVALID_ARGUMENT;
    }
    const auto* user = UserManagement.GetUserByID(user_id);
    if (user == nullptr) {
        LOG_ERROR(Lib_UserService, "No user found for user_id = {}", user_id);
        return PROSPERO_USER_SERVICE_ERROR_NOT_LOGGED_IN;
    }
    s32 color_idx = static_cast<s32>(user->user_color) - 1;
    if (color_idx < 0 || color_idx > 3) {
        color_idx = std::clamp(user->player_index - 1, 0, 3);
    }
    *color = static_cast<ProsperoUserServiceUserColor>(color_idx);
    return PROSPERO_OK;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceUserService", 1, "libSceUserService");
    lib.Export<&sceUserServiceGetInitialUser>("CdWp0oHWGr0");
    lib.Export<&sceUserServiceGetLoginUserIdList>("fPhymKNvK-A");
    lib.Export<&sceUserServiceTerminate>("bwFjS+bX9mA");
    lib.Export<&sceUserServiceInitialize>("j3YMu1MVNNo");
    lib.Export<&sceUserServiceGetEvent>("yH17Q6NWtVg");
    lib.Export<&sceUserServiceGetUserName>("1xxcMiGu2fo");
    lib.Export<&sceUserServiceGetUserNumber>("qbwy0Ub8b3M");
    lib.Export<&sceUserServiceGetUserColor>("lUoqwTQu4Go");
}

} // namespace Libraries::UserService
