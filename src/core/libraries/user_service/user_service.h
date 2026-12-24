// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's userservice.
//   2026-12-20  Added Initialize, GetInitialUser and GetLoginUserIdList
//   2026-12-21  GetEvent, GetUserName and GetUserColor, as shadps5test's.
//   2026-12-23  Terminate.
//   2026-12-24  shadps5test's GetUserNumber.

#pragma once

#include <cstddef>
#include <vector>
#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::UserService {

// Maximum number of users that can be logged in at once
constexpr int PROSPERO_USER_SERVICE_MAX_LOGIN_USERS = 4;
// Maximum number of users that can be registered in the system
constexpr int PROSPERO_USER_SERVICE_MAX_REGISTER_USERS = 16;
// Maximum user name length
constexpr int PROSPERO_USER_SERVICE_MAX_USER_NAME_LENGTH = 16;

constexpr int PROSPERO_USER_SERVICE_USER_ID_SYSTEM = 0xFF;
constexpr int PROSPERO_USER_SERVICE_USER_ID_EVERYONE = 0xFE;
constexpr int PROSPERO_USER_SERVICE_USER_ID_INVALID = -1;

// The range of a user's ID, which the system libraries check
constexpr s32 PROSPERO_USER_SERVICE_USER_ID_FIRST = 0x10000000;
constexpr s32 PROSPERO_USER_SERVICE_USER_ID_LAST = 0x3FFFFFFF;

// Whether user_id is a user's ID. With allow_global, also the IDs some functions take for no
// particular user: 0, SYSTEM, EVERYONE and INVALID.
constexpr bool IsValidUserId(s32 user_id, bool allow_global = false) {
    if (user_id >= PROSPERO_USER_SERVICE_USER_ID_FIRST &&
        user_id <= PROSPERO_USER_SERVICE_USER_ID_LAST) {
        return true;
    }
    return allow_global && (user_id == 0 || user_id == PROSPERO_USER_SERVICE_USER_ID_SYSTEM ||
                            user_id == PROSPERO_USER_SERVICE_USER_ID_EVERYONE ||
                            user_id == PROSPERO_USER_SERVICE_USER_ID_INVALID);
}

// An age level with no restriction
constexpr u32 PROSPERO_USER_SERVICE_AGE_LEVEL_ANY = 0xFFFFFFFF;

// The intensities the vibration and trigger effect settings give
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_OFF = 0;
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_STRONG = 1;
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_MEDIUM = 2;
constexpr s32 PROSPERO_USER_SERVICE_INTENSITY_WEAK = 3;

// A game preset the user hasn't set
constexpr u32 PROSPERO_USER_SERVICE_GAME_PRESETS_NOT_SET = 0;

using ProsperoUserServiceUserId = s32;

struct ProsperoUserServiceGamePresets {
    std::size_t thisSize;
    u32 difficulty;
    u32 priority;
    u32 invert_flags[4];
    u32 display_subtitles;
    u32 audio_language;
    u32 joinable_user_type;
    u32 invitable_user_type;
};
static_assert(sizeof(ProsperoUserServiceGamePresets) == 48);

struct ProsperoUserServiceInitializeParams {
    s32 priority;
};

struct ProsperoUserServiceLoginUserIdList {
    int user_id[PROSPERO_USER_SERVICE_MAX_LOGIN_USERS];
};

struct ProsperoUserServiceRegisteredUserIdList {
    ProsperoUserServiceUserId userId[PROSPERO_USER_SERVICE_MAX_REGISTER_USERS];
};

enum class ProsperoUserServiceUserColor {
    Blue = 0,
    Red = 1,
    Green = 2,
    Pink = 3,
};

enum class ProsperoUserServiceEventType {
    Login = 0,  // Login event
    Logout = 1, // Logout event
};

struct ProsperoUserServiceEvent {
    ProsperoUserServiceEventType event;
    ProsperoUserServiceUserId userId;
};

using ProsperoUserServiceEventCallback =
    PS5_SYSV_ABI void (*)(const ProsperoUserServiceEvent* event, void* userdata);

void AddUserServiceEvent(const ProsperoUserServiceEvent e);
void Reset();

s32 PS5_SYSV_ABI sceUserServiceGetInitialUser(int* user_id);
s32 PS5_SYSV_ABI sceUserServiceGetLoginUserIdList(ProsperoUserServiceLoginUserIdList* userIdList);
s32 PS5_SYSV_ABI sceUserServiceInitialize(const ProsperoUserServiceInitializeParams* initParams);
s32 PS5_SYSV_ABI sceUserServiceTerminate();
s32 PS5_SYSV_ABI sceUserServiceGetEvent(ProsperoUserServiceEvent* event);
s32 PS5_SYSV_ABI sceUserServiceGetUserName(int user_id, char* user_name, std::size_t size);
s32 PS5_SYSV_ABI sceUserServiceGetUserNumber(int user_id, s32* number);
s32 PS5_SYSV_ABI sceUserServiceGetUserColor(int user_id, ProsperoUserServiceUserColor* color);

void RegisterLib(HleModuleDefinition& module);
} // namespace Libraries::UserService
