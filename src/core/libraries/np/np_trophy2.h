// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  libSceNpTrophy2's contexts and its unlock callback. A PS5 game doesn't unlock
//               trophies, the console does by the events it posts: see trophies.h.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Np::NpTrophy2 {

constexpr size_t TROPHY2_CONTEXT_MAX_COUNT = 8;

using ProsperoNpTrophy2UnlockCallback = void PS5_SYSV_ABI (*)(s32 context, s32 trophy_id,
                                                              void* userdata);

struct UnlockCallback {
    ProsperoNpTrophy2UnlockCallback function = nullptr;
    void* userdata = nullptr;
};

s32 PS5_SYSV_ABI sceNpTrophy2CreateContext(s32* context, s32 user_id, u32 service_label,
                                           u64 options);
s32 PS5_SYSV_ABI sceNpTrophy2RegisterUnlockCallback(ProsperoNpTrophy2UnlockCallback callback,
                                                    void* userdata);

// What the game wants to be told of an unlocked trophy with, from its sceNpCheckCallback.
UnlockCallback GetUnlockCallback();

// No contexts and no callback, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Np::NpTrophy2
