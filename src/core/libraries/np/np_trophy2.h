// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  libSceNpTrophy2's contexts and its unlock callback. A PS5 game doesn't unlock
//               trophies, the console does by the events it posts: see trophies.h.
//   2026-12-23  The handles, registering a context, and what a game asks of its trophies.
//   2026-12-24  sceNpTrophy2GetTrophyInfoArray, and the unlock callback is called.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Np::NpTrophy2 {

constexpr size_t TROPHY2_CONTEXT_MAX_COUNT = 8;
constexpr size_t TROPHY2_HANDLE_MAX_COUNT = 4;
constexpr s32 TROPHY2_NUM_MAX = 1000;

enum class ProsperoNpTrophy2Grade : s32 {
    Unknown = 0,
    Platinum = 1,
    Gold = 2,
    Silver = 3,
    Bronze = 4,
};

enum class ProsperoNpTrophy2ProgressType : s32 {
    None = 0,
    UInt64 = 1,
};

struct ProsperoNpTrophy2Progress {
    ProsperoNpTrophy2ProgressType type;
    u8 reserved[4];
    u64 value;
};

struct ProsperoNpTrophy2GameDetails {
    u32 num_groups;
    u32 num_trophies;
    u32 num_platinum;
    u32 num_gold;
    u32 num_silver;
    u32 num_bronze;
    char title[128];
};
static_assert(sizeof(ProsperoNpTrophy2GameDetails) == 0x98);

struct ProsperoNpTrophy2GameData {
    u32 unlocked_trophies;
    u32 unlocked_platinum;
    u32 unlocked_gold;
    u32 unlocked_silver;
    u32 unlocked_bronze;
    u32 progress_percentage;
};
static_assert(sizeof(ProsperoNpTrophy2GameData) == 0x18);

struct ProsperoNpTrophy2Details {
    s32 trophy_id;
    ProsperoNpTrophy2Grade grade;
    s32 group_id;
    bool hidden;
    bool has_reward;
    u8 reserved[2];
    ProsperoNpTrophy2Progress target;
    char name[128];
    char description[1024];
    char reward[128];
};
static_assert(sizeof(ProsperoNpTrophy2Details) == 0x520);

struct ProsperoNpTrophy2Data {
    s32 trophy_id;
    bool unlocked;
    u8 reserved[3];
    ProsperoNpTrophy2Progress progress;
    u64 timestamp; // in microseconds since the year 1
};
static_assert(sizeof(ProsperoNpTrophy2Data) == 0x20);

using ProsperoNpTrophy2UnlockCallback = void PS5_SYSV_ABI (*)(s32 context, s32 trophy_id,
                                                              void* userdata);

struct UnlockCallback {
    ProsperoNpTrophy2UnlockCallback function = nullptr;
    void* userdata = nullptr;
};

s32 PS5_SYSV_ABI sceNpTrophy2CreateContext(s32* context, s32 user_id, u32 service_label,
                                           u64 options);
s32 PS5_SYSV_ABI sceNpTrophy2DestroyContext(s32 context);
s32 PS5_SYSV_ABI sceNpTrophy2RegisterContext(s32 context, s32 handle, u64 options);
s32 PS5_SYSV_ABI sceNpTrophy2CreateHandle(s32* handle);
s32 PS5_SYSV_ABI sceNpTrophy2DestroyHandle(s32 handle);
// Either may be null, but not both.
s32 PS5_SYSV_ABI sceNpTrophy2GetGameInfo(s32 context, s32 handle,
                                         ProsperoNpTrophy2GameDetails* details,
                                         ProsperoNpTrophy2GameData* data);
s32 PS5_SYSV_ABI sceNpTrophy2GetTrophyInfo(s32 context, s32 handle, s32 trophy_id,
                                           ProsperoNpTrophy2Details* details,
                                           ProsperoNpTrophy2Data* data);
// Those from offset on, limit at most: count is how many it gives. Either array may be null, but
// not both.
s32 PS5_SYSV_ABI sceNpTrophy2GetTrophyInfoArray(s32 context, s32 handle, u32 offset, u32 limit,
                                                ProsperoNpTrophy2Details* details,
                                                ProsperoNpTrophy2Data* data, u32* count);
s32 PS5_SYSV_ABI sceNpTrophy2RegisterUnlockCallback(ProsperoNpTrophy2UnlockCallback callback,
                                                    void* userdata);

// What the game wants to be told of an unlocked trophy with, from its sceNpCheckCallback.
UnlockCallback GetUnlockCallback();

// A user has a new trophy: the game is told at its next sceNpCheckCallback, if it has a registered
// context for it and a callback.
void OnTrophyUnlocked(s32 user_id, u32 service_label, s32 trophy_id);

// sceNpCheckCallback's part: calls the game's callback for each new trophy, on its own thread.
void RunUnlockCallbacks();

// No contexts and no callback, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Np::NpTrophy2
