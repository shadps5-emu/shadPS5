// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  From shadPS4's systemservice.cpp: sceSystemServiceGetStatus,
//               sceSystemServiceParamGetInt and sceSystemServiceHideSplashScreen. The PS5 has
//               every language, so the console's isn't mapped by the game's SDK version. No
//               events are sent yet, so the status counts none. Reset, for a game that ends.

#include <atomic>
#include <ctime>

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/libs.h"
#include "core/libraries/system/systemservice.h"
#include "core/libraries/system/systemservice_error.h"

namespace Libraries::SystemService {

namespace {

std::atomic<bool> g_splash_visible{true};

bool IsSummertime() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    return local.tm_isdst > 0;
}

// The time zone's offset from UTC in minutes, without summer time.
s32 TimeZoneMinutes() {
#ifdef _WIN32
    _tzset();
    long seconds_west = 0;
    _get_timezone(&seconds_west);
    return static_cast<s32>(-seconds_west / 60);
#else
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    const long summertime = local.tm_isdst > 0 ? 3600 : 0;
    return static_cast<s32>((local.tm_gmtoff - summertime) / 60);
#endif
}

} // namespace

bool IsSplashVisible() {
    return g_splash_visible;
}

s32 PS5_SYSV_ABI sceSystemServiceGetStatus(ProsperoSystemServiceStatus* status) {
    LOG_TRACE(Lib_SystemService, "called");
    if (status == nullptr) {
        LOG_ERROR(Lib_SystemService, "status is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    status->event_num = 0;
    status->is_system_ui_overlaid = false;
    status->is_in_background_execution = false;
    status->is_vr_play_area_boundary_overlaid = false;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceHideSplashScreen() {
    LOG_INFO(Lib_SystemService, "called");
    g_splash_visible = false;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceParamGetInt(ProsperoSystemServiceParamId param_id, s32* value) {
    if (value == nullptr) {
        LOG_ERROR(Lib_SystemService, "value is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    // TODO: settings for these, where 0 or a fixed value is given.
    switch (param_id) {
    case ProsperoSystemServiceParamId::Lang:
        *value = EmulatorSettings.GetConsoleLanguage();
        break;
    case ProsperoSystemServiceParamId::DateFormat:
        *value = static_cast<s32>(ProsperoSystemParamDateFormat::FmtDDMMYYYY);
        break;
    case ProsperoSystemServiceParamId::TimeFormat:
        *value = static_cast<s32>(ProsperoSystemParamTimeFormat::Fmt24Hour);
        break;
    case ProsperoSystemServiceParamId::TimeZone:
        *value = TimeZoneMinutes();
        break;
    case ProsperoSystemServiceParamId::Summertime:
        *value = IsSummertime() ? 1 : 0;
        break;
    // The captions are off. A game that draws them anyway gets white text on black.
    case ProsperoSystemServiceParamId::ClosedCaptionTextColor:
        *value = static_cast<s32>(ProsperoSystemParamClosedCaptionColor::White);
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionBackgroundColor:
    case ProsperoSystemServiceParamId::ClosedCaptionWindowColor:
        *value = static_cast<s32>(ProsperoSystemParamClosedCaptionColor::Black);
        break;
    // In percent. The screen reader is off too, but its volume is never 0.
    case ProsperoSystemServiceParamId::ClosedCaptionTextSize:
    case ProsperoSystemServiceParamId::ClosedCaptionTextOpacity:
    case ProsperoSystemServiceParamId::ClosedCaptionBackgroundOpacity:
    case ProsperoSystemServiceParamId::AccessibilityScreenReaderVolume:
        *value = 100;
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionDisplay:
    case ProsperoSystemServiceParamId::ClosedCaptionContentSpecified:
    case ProsperoSystemServiceParamId::ClosedCaptionFont:
    case ProsperoSystemServiceParamId::ClosedCaptionEdgeType:
    case ProsperoSystemServiceParamId::ClosedCaptionEdgeColor:
    case ProsperoSystemServiceParamId::ClosedCaptionWindowOpacity:
    case ProsperoSystemServiceParamId::AccessibilityTextSize:
    case ProsperoSystemServiceParamId::AccessibilityBoldText:
    case ProsperoSystemServiceParamId::AccessibilityHighContrastText:
    case ProsperoSystemServiceParamId::AccessibilityAutoScrollSpeed:
    case ProsperoSystemServiceParamId::AccessibilityInvertColors:
    case ProsperoSystemServiceParamId::AccessibilityColorFilter:
    case ProsperoSystemServiceParamId::AccessibilityColorFilterIntensity:
    case ProsperoSystemServiceParamId::AccessibilityScreenReader:
    case ProsperoSystemServiceParamId::AccessibilityScreenReaderSpeed:
    case ProsperoSystemServiceParamId::AccessibilityScreenReaderVoiceType:
    case ProsperoSystemServiceParamId::AccessibilityReduceMotion:
    case ProsperoSystemServiceParamId::AccessibilityClearSwitches:
        // Off, or the normal size and speed.
        *value = 0;
        break;
    default:
        LOG_ERROR(Lib_SystemService, "param_id {} unsupported!", static_cast<s32>(param_id));
        *value = 0;
        return PROSPERO_OK;
    }
    LOG_INFO(Lib_SystemService, "param_id = {}, value = {}", static_cast<s32>(param_id), *value);
    return PROSPERO_OK;
}

void Reset() {
    g_splash_visible = true;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceSystemService", 1, "libSceSystemService");
    lib.Export<&sceSystemServiceGetStatus>("rPo6tV8D9bM");
    lib.Export<&sceSystemServiceHideSplashScreen>("Vo5V8KAwCmk");
    lib.Export<&sceSystemServiceParamGetInt>("fZo48un7LK4");
}

} // namespace Libraries::SystemService
