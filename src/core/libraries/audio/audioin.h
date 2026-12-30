// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  libSceAudioIn, from shadPS4's audioin.h: what it implements. Its stubs are left to
//               the loader, which logs the calls that nothing implements.

#pragma once

#include "common/types.h"
#include "core/libraries/user_service/user_service.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::AudioIn {

constexpr s32 PROSPERO_AUDIO_IN_NUM_PORTS = 7;

enum class ProsperoAudioInParamFormat : u32 { S16Mono = 0, S16Stereo = 2 };

/// There's no microphone, or the user turned it off.
constexpr int PROSPERO_AUDIO_IN_SILENT_STATE_DEVICE_NONE = 0x00000001;

int PS5_SYSV_ABI sceAudioInInit();
int PS5_SYSV_ABI sceAudioInOpen(UserService::ProsperoUserServiceUserId userId, u32 type, u32 index,
                                u32 len, u32 freq, u32 param);
int PS5_SYSV_ABI sceAudioInHqOpen(UserService::ProsperoUserServiceUserId userId, u32 type,
                                  u32 index, u32 len, u32 freq, u32 param);
int PS5_SYSV_ABI sceAudioInClose(s32 handle);
/// Waits for len samples and gives their number.
int PS5_SYSV_ABI sceAudioInInput(s32 handle, void* dest);
int PS5_SYSV_ABI sceAudioInGetSilentState(s32 handle);

/// Closes the ports a game left open.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::AudioIn
