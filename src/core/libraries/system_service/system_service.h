// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's systemservice.h: sceSystemServiceGetStatus,
//               sceSystemServiceParamGetInt and sceSystemServiceHideSplashScreen. The status and
//               the accessibility parameters are the PS5's. Reset, for a game that ends.
//   2026-12-23  sceSystemServiceReceiveEvent.
//   2026-12-23  sceSystemServiceParamGetString.
//   2026-12-23  sceSystemServiceGetDisplaySafeAreaInfo.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::SystemService {

// The least room for a text parameter, which fills it.
constexpr u64 SYSTEM_PARAM_STRING_SIZE = 65;

struct ProsperoSystemServiceDisplaySafeAreaInfo {
    // How much of the display's width and height is sure to be seen
    float ratio;
    u8 reserved[128];
};

enum class ProsperoSystemServiceParamId : s32 {
    Lang = 1,
    DateFormat = 2,
    TimeFormat = 3,
    TimeZone = 4,
    Summertime = 5,
    SystemName = 6,

    // Closed captions
    ClosedCaptionDisplay = 100,
    ClosedCaptionContentSpecified = 101,
    ClosedCaptionFont = 102,
    ClosedCaptionTextSize = 103,
    ClosedCaptionTextColor = 104,
    ClosedCaptionEdgeType = 105,
    ClosedCaptionEdgeColor = 106,
    ClosedCaptionTextOpacity = 107,
    ClosedCaptionBackgroundColor = 108,
    ClosedCaptionBackgroundOpacity = 109,
    ClosedCaptionWindowColor = 110,
    ClosedCaptionWindowOpacity = 111,

    // Accessibility, whose IDs aren't the PS4's. The library takes 200, whose meaning is unknown.
    Accessibility200 = 200,
    AccessibilityTextSize = 201,
    AccessibilityBoldText = 202,
    AccessibilityHighContrastText = 203,
    AccessibilityAutoScrollSpeed = 204,
    AccessibilityInvertColors = 205,
    AccessibilityColorFilter = 206,
    AccessibilityColorFilterIntensity = 207,
    AccessibilityScreenReader = 208,
    AccessibilityScreenReaderSpeed = 209,
    AccessibilityScreenReaderVolume = 210,
    AccessibilityScreenReaderVoiceType = 211,
    AccessibilityReduceMotion = 212,
    AccessibilityClearSwitches = 213,

    CustomButtonAssignments = 300,

    // The language as the console has it, where Lang is one the game's SDK knows
    SystemLang = 400,
};

enum class ProsperoSystemParamDateFormat : s32 {
    FmtYYYYMMDD = 0,
    FmtDDMMYYYY = 1,
    FmtMMDDYYYY = 2,
};

enum class ProsperoSystemParamTimeFormat : s32 {
    Fmt12Hour = 0,
    Fmt24Hour = 1,
};

enum class ProsperoSystemParamLang : s32 {
    EnglishUs = 1,
    French = 2,
    EnglishGb = 18,
    Arabic = 21,
    FrenchCanada = 22,
    Czech = 23,
    Romanian = 26,
    Thai = 27,
    Indonesian = 29,
    Ukrainian = 30,
};

enum class ProsperoSystemParamClosedCaptionFont : s32 {
    MonospacedWithoutSerifs = 2,
};

enum class ProsperoSystemParamVoiceType : s32 {
    Female = 0,
    Male = 1,
};

// A closed caption colour: 0 to 2 for each of red, green and blue, a byte each.
enum class ProsperoSystemParamClosedCaptionColor : s32 {
    Black = 0x000000,
    White = 0x020202,
};

struct ProsperoSystemServiceStatus {
    s32 event_num;
    bool is_system_ui_overlaid;
    bool is_in_background_execution;
    // The PS4 has is_cpu_mode7_cpu_normal here, which is normally set.
    bool is_vr_play_area_boundary_overlaid;
    u8 reserved[127];
};
static_assert(sizeof(ProsperoSystemServiceStatus) == 136);

// What happened to the game. None is sent yet.
struct ProsperoSystemServiceEvent;

// Whether the game hasn't hidden its splash screen.
bool IsSplashVisible();

s32 PS5_SYSV_ABI
sceSystemServiceGetDisplaySafeAreaInfo(ProsperoSystemServiceDisplaySafeAreaInfo* info);
s32 PS5_SYSV_ABI sceSystemServiceGetStatus(ProsperoSystemServiceStatus* status);
s32 PS5_SYSV_ABI sceSystemServiceHideSplashScreen();
s32 PS5_SYSV_ABI sceSystemServiceReceiveEvent(ProsperoSystemServiceEvent* event);
s32 PS5_SYSV_ABI sceSystemServiceParamGetInt(ProsperoSystemServiceParamId param_id, s32* value);
s32 PS5_SYSV_ABI sceSystemServiceParamGetString(ProsperoSystemServiceParamId param_id, char* buf,
                                                u64 buf_size);

// The splash screen shows again, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::SystemService
