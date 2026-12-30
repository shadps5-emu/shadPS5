// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The game's installed additional content (DLC), for libSceAppContent and
//               libSceNpEntitlementAccess.

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"

namespace Libraries::AppContent {

struct Addcont {
    std::string label; // the last 16 characters of its content ID
    std::filesystem::path path;
    bool has_data = false; // false when it only unlocks what the game has already
};

constexpr u32 ADDCONT_STATUS_NO_EXTRA_DATA = 0;
constexpr u32 ADDCONT_STATUS_INSTALLED = 4;

// Finds what's in the game's folder, <DLC folder>/<title ID>, as shadLauncher5 installs it: a
// folder, .zar or .pkg for each, with its sce_sys/param.json. Called before the game runs.
void LoadAddcont(const std::filesystem::path& folder);
// Unmounts and forgets it all.
void ResetAddcont();

// It doesn't change while the game runs.
[[nodiscard]] const std::vector<Addcont>& GetAddcont();
// Only the game's own service, 0, has any. Null when it isn't there.
[[nodiscard]] const Addcont* FindAddcont(u32 service_label, std::string_view label);

// Mounts it read-only at /addcont and its number. Empty when it has no data, or can't be read.
[[nodiscard]] std::optional<std::string> MountAddcont(const Addcont& addcont);
// False when nothing is mounted there.
bool UnmountAddcont(std::string_view mount_point);

} // namespace Libraries::AppContent
