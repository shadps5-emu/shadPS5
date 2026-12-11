// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's systemservice.h: the parameter IDs and values, the status and
//               the event type, and sceSystemServiceGetStatus, sceSystemServiceParamGetInt,
//               sceSystemServiceHideSplashScreen and sceSystemServiceReceiveEvent. Functions
//               use PS5_SYSV_ABI. No events are sent yet. Reset, for a game that ends.

#pragma once

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::SystemService {

enum class ProsperoSystemServiceParamId {
    Lang = 1,
    DateFormat = 2,
    TimeFormat = 3,
    TimeZone = 4,
    Summertime = 5,
    SystemName = 6,
    GameParentalLevel = 7,

    // Closed Caption Settings
    ClosedCaptionDisplay = 100,
    ClosedCaptionEnabled = 101,
    ClosedCaptionTextSize = 102,
    ClosedCaptionFont = 103,
    ClosedCaptionTextColor = 104,
    ClosedCaptionTextOpacity = 105,
    ClosedCaptionEdgeType = 106,
    ClosedCaptionEdgeColor = 107,
    ClosedCaptionBackgroundColor = 108,
    ClosedCaptionBackgroundOpacity = 109,
    ClosedCaptionWindowColor = 110,
    ClosedCaptionWindowOpacity = 111,

    // Accessibility Settings
    AccessibilityHighContrast = 200,
    AccessibilityInvertColors = 201,
    AccessibilityLargeText = 202,
    AccessibilityBoldText = 203,
    AccessibilityZoom = 204,

    // Controller Settings
    CustomButtonAssignments = 300,

    EnterButtonAssign = 1000,
};

enum class ProsperoSystemParamDateFormat {
    FmtYYYYMMDD = 0,
    FmtDDMMYYYY = 1,
    FmtMMDDYYYY = 2,
};

enum class ProsperoSystemParamTimeFormat {
    Fmt12Hour = 0,
    Fmt24Hour = 1,
};

enum class ProsperoSystemParamGameParentalLevel {
    Off = 0,
};

enum class ProsperoSystemParamEnterButtonAssign {
    Circle = 0,
    Cross = 1,
};

struct ProsperoSystemServiceStatus {
    s32 event_num;
    bool is_system_ui_overlaid;
    bool is_in_background_execution;
    bool is_cpu_mode7_cpu_normal;
    bool is_game_live_streaming_on_air;
    bool is_out_of_vr_play_area;
    u8 reserved[];
};

// Only its type is read here: no events are sent yet.
struct ProsperoSystemServiceEvent;

// Whether the game hasn't hidden its splash screen.
bool IsSplashVisible();

s32 PS5_SYSV_ABI sceSystemServiceGetStatus(ProsperoSystemServiceStatus* status);
s32 PS5_SYSV_ABI sceSystemServiceHideSplashScreen();
s32 PS5_SYSV_ABI sceSystemServiceParamGetInt(ProsperoSystemServiceParamId param_id, int* value);
s32 PS5_SYSV_ABI sceSystemServiceReceiveEvent(ProsperoSystemServiceEvent* event);

// The splash screen shows again, as before the game.
void Reset();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::SystemService
