// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  What the NP libraries' contexts share: the ids that name nothing, the service
//               labels and whether a user is logged in.

#pragma once

#include <algorithm>

#include "common/types.h"
#include "core/user_settings.h"

namespace Libraries::Np {

constexpr s32 INVALID_ID = -1;
constexpr u32 SERVICE_LABEL_MAX = 99;

inline bool IsLoggedIn(s32 user_id) {
    const auto users = UserManagement.GetLoggedInUsers();
    return std::ranges::any_of(
        users, [&](const User* user) { return user != nullptr && user->user_id == user_id; });
}

} // namespace Libraries::Np
