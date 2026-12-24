// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-23  The game's trophies and what each user has of them. The events the game posts
//               unlock them, as on the console.
//   2026-12-23  What the game asks of them: a set's and a trophy's, with what a user has.
//   2026-12-24  The ids of a set's trophies.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"
#include "core/libraries/np/trophy_rules.h"

namespace Libraries::Np::Trophies {

// A trophy a user has just got.
struct UnlockedTrophy {
    s32 user_id;
    s32 trophy_id;
    char grade; // P, G, S or B: platinum, gold, silver or bronze
    std::string name;
    std::vector<u8> icon; // a PNG, or nothing if the game has none for it
};

using UnlockListener = std::function<void(const UnlockedTrophy&)>;

// Called on the game's thread that posted the event, for each trophy. It stays from game to game.
void SetUnlockListener(UnlockListener listener);

// Reads the trophies of the game at /app0: the sets its npbind.dat names, each a service label's.
void Load();

// What an event of the user's does: the console's own two, which name a trophy, or one of the
// game's, by the stats its files say it moves.
void OnEvent(s32 user_id, u32 service_label, std::string_view event, const Numbers& numbers);

// The trophies of a set, by the names of their grades in the game's files.
struct GradeCounts {
    u32 total = 0;
    u32 platinum = 0;
    u32 gold = 0;
    u32 silver = 0;
    u32 bronze = 0;
};

struct SetInfo {
    std::string title;
    u32 num_groups; // besides the base game's
    GradeCounts trophies;
    GradeCounts unlocked;
};

struct TrophyInfo {
    char grade;
    s32 group_id; // -1 for the base game
    bool hidden;
    bool has_reward;
    std::string name;
    std::string description;
    std::string reward;
    std::optional<u64> target; // of the progress that unlocks it, if one does
    u64 progress;
    std::optional<u64> unlock_time; // in seconds since 1970, if the user has it
};

// Nothing if the game has no such set, or it no such trophy.
std::optional<SetInfo> GetSetInfo(s32 user_id, u32 service_label);
std::optional<TrophyInfo> GetTrophyInfo(s32 user_id, u32 service_label, s32 trophy_id);

// The ids of its trophies, in the order of the game's files.
std::vector<s32> GetTrophyIds(u32 service_label);

// No trophies, as before the game.
void Reset();

} // namespace Libraries::Np::Trophies
