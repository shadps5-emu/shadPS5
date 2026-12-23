// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-23  The game's trophies and what each user has of them. The events the game posts
//               unlock them, as on the console.

#pragma once

#include <functional>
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

// No trophies, as before the game.
void Reset();

} // namespace Libraries::Np::Trophies
