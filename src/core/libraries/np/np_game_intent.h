// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  libSceNpGameIntent: what the console starts the game for, as an activity's card.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Np::NpGameIntent {

struct ProsperoNpGameIntentInitParam {
    u64 size;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoNpGameIntentInitParam) == 0x28);

// JSON, with a null after it.
struct ProsperoNpGameIntentData {
    char data[16_KB + 1];
    u8 padding[7];
};

struct ProsperoNpGameIntentInfo {
    u64 size;
    s32 user_id;
    char intent_type[33];
    u8 padding[7];
    u8 reserved[256];
    ProsperoNpGameIntentData intent_data;
};
static_assert(sizeof(ProsperoNpGameIntentInfo) == 0x4140);

s32 PS5_SYSV_ABI sceNpGameIntentInitialize(const ProsperoNpGameIntentInitParam* param);
s32 PS5_SYSV_ABI sceNpGameIntentTerminate();
s32 PS5_SYSV_ABI sceNpGameIntentReceiveIntent(ProsperoNpGameIntentInfo* info);
s32 PS5_SYSV_ABI sceNpGameIntentGetPropertyValueString(const ProsperoNpGameIntentData* data,
                                                       const char* key, char* value, u64 size);

// Not initialised, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Np::NpGameIntent
