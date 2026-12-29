// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-29  shadPS4's play_time.txt, which shadLauncher5 shows. The time the game is paused
//               isn't counted, and the file is replaced as a whole.

#pragma once

#include <filesystem>
#include <string_view>

#include "common/types.h"

namespace Core::PlayTime {

/// Counts how long the game is played from now on, in play_time.txt in the user folder. It's saved
/// each minute. Nothing for a game without an ID.
void Start(std::string_view title_id);

/// Saves the time since the last save, as the emulator is about to end.
void Save();

/// Adds to a game's line in the file: "<title ID> <hours>:<minutes>:<seconds> <when it was last
/// played, in Unix time>". The others stay as they are. False if it can't be written.
bool Add(const std::filesystem::path& file, std::string_view title_id, u64 seconds,
         s64 last_played);

} // namespace Core::PlayTime
