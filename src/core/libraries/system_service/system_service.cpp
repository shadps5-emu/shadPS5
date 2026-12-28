// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's systemservice.cpp: sceSystemServiceGetStatus,
//               sceSystemServiceParamGetInt and sceSystemServiceHideSplashScreen. No events are
//               sent yet, so the status counts none. Reset, for a game that ends.
//   2026-12-23  As the PS5's libSceSystemService: the languages by both of the game's SDK
//               versions, the defaults of the captions and of the screen reader, and an error
//               for an unknown parameter. The whole status is cleared.
//   2026-12-23  sceSystemServiceReceiveEvent, which has none.
//   2026-12-23  sceSystemServiceParamGetString, for the console's name.
//   2026-12-23  shadPS4's sceSystemServiceGetDisplaySafeAreaInfo.
//   2026-12-28  The date's and the time's formats are settings.

#include <algorithm>
#include <atomic>
#include <ctime>
#include <string_view>

#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/kernel/dynlib.h"
#include "core/libraries/libs.h"
#include "core/libraries/system_service/system_service.h"
#include "core/libraries/system_service/system_service_error.h"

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

// The settings, or the default for a value that isn't a format.
s32 DateFormat() {
    using enum ProsperoSystemParamDateFormat;
    const auto format =
        static_cast<ProsperoSystemParamDateFormat>(EmulatorSettings.GetDateFormat());
    const bool is_known = format == FmtYYYYMMDD || format == FmtDDMMYYYY || format == FmtMMDDYYYY;
    return static_cast<s32>(is_known ? format : FmtDDMMYYYY);
}

s32 TimeFormat() {
    using enum ProsperoSystemParamTimeFormat;
    const auto format =
        static_cast<ProsperoSystemParamTimeFormat>(EmulatorSettings.GetTimeFormat());
    return static_cast<s32>(format == Fmt12Hour ? Fmt12Hour : Fmt24Hour);
}

// The console's language, or the one the game gets in its place when its SDK is older than it.
s32 GameLanguage() {
    using enum ProsperoSystemParamLang;
    const auto& dynlib = Core::CurProc().p_dynlib;
    const auto lang = static_cast<ProsperoSystemParamLang>(EmulatorSettings.GetConsoleLanguage());
    const auto known = [&] {
        if (lang == Arabic && dynlib.ps4_sdk_version < 0x2000000) {
            return EnglishGb;
        }
        if (lang == FrenchCanada && dynlib.ps4_sdk_version < 0x2500000) {
            return French;
        }
        // Czech, Hungarian, Greek and Romanian, then Thai, Vietnamese and Indonesian.
        if (lang >= Czech && lang <= Romanian && dynlib.ps4_sdk_version < 0x5000000) {
            return EnglishGb;
        }
        if (lang >= Thai && lang <= Indonesian && dynlib.ps4_sdk_version < 0x5000000) {
            return EnglishUs;
        }
        // The only one that goes by the PS5's SDK.
        if (lang == Ukrainian && dynlib.sdk_version < 0x6000000) {
            return EnglishGb;
        }
        return lang;
    }();
    return static_cast<s32>(known);
}

} // namespace

bool IsSplashVisible() {
    return g_splash_visible;
}

s32 PS5_SYSV_ABI
sceSystemServiceGetDisplaySafeAreaInfo(ProsperoSystemServiceDisplaySafeAreaInfo* info) {
    LOG_DEBUG(Lib_SystemService, "called");
    if (info == nullptr) {
        LOG_ERROR(Lib_SystemService, "info is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    // A window shows all of it.
    info->ratio = 1.0f;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceGetStatus(ProsperoSystemServiceStatus* status) {
    LOG_TRACE(Lib_SystemService, "called");
    if (status == nullptr) {
        LOG_ERROR(Lib_SystemService, "status is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    // No events, and nothing over the game.
    *status = {};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceHideSplashScreen() {
    LOG_INFO(Lib_SystemService, "called");
    g_splash_visible = false;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceReceiveEvent(ProsperoSystemServiceEvent* event) {
    LOG_TRACE(Lib_SystemService, "event = {}", fmt::ptr(event));
    // As the status counts none. The library doesn't look at event before there's one.
    return PROSPERO_SYSTEM_SERVICE_ERROR_NO_EVENT;
}

s32 PS5_SYSV_ABI sceSystemServiceParamGetInt(ProsperoSystemServiceParamId param_id, s32* value) {
    if (value == nullptr) {
        LOG_ERROR(Lib_SystemService, "value is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    // TODO: settings for these, where 0 or a fixed value is given.
    switch (param_id) {
    case ProsperoSystemServiceParamId::Lang:
        *value = GameLanguage();
        break;
    case ProsperoSystemServiceParamId::SystemLang:
        *value = EmulatorSettings.GetConsoleLanguage();
        break;
    case ProsperoSystemServiceParamId::DateFormat:
        *value = DateFormat();
        break;
    case ProsperoSystemServiceParamId::TimeFormat:
        *value = TimeFormat();
        break;
    case ProsperoSystemServiceParamId::TimeZone:
        *value = TimeZoneMinutes();
        break;
    case ProsperoSystemServiceParamId::Summertime:
        *value = IsSummertime() ? 1 : 0;
        break;
    // The captions are off. Their style is white text on black, in a window that isn't drawn.
    case ProsperoSystemServiceParamId::ClosedCaptionContentSpecified:
        *value = 1;
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionFont:
        *value = static_cast<s32>(ProsperoSystemParamClosedCaptionFont::MonospacedWithoutSerifs);
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionTextColor:
    case ProsperoSystemServiceParamId::ClosedCaptionWindowColor:
        *value = static_cast<s32>(ProsperoSystemParamClosedCaptionColor::White);
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionBackgroundColor:
        *value = static_cast<s32>(ProsperoSystemParamClosedCaptionColor::Black);
        break;
    // In percent.
    case ProsperoSystemServiceParamId::ClosedCaptionTextSize:
    case ProsperoSystemServiceParamId::ClosedCaptionTextOpacity:
    case ProsperoSystemServiceParamId::ClosedCaptionBackgroundOpacity:
        *value = 100;
        break;
    // The screen reader is off too. The library turns the console's settings into these: a speed
    // from -5 to 10 and a volume from 1 to 97, whose middle is what it gives for a bad one.
    case ProsperoSystemServiceParamId::AccessibilityScreenReaderSpeed:
        *value = 1;
        break;
    case ProsperoSystemServiceParamId::AccessibilityScreenReaderVolume:
        *value = 71;
        break;
    case ProsperoSystemServiceParamId::AccessibilityScreenReaderVoiceType:
        *value = static_cast<s32>(ProsperoSystemParamVoiceType::Male);
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionDisplay:
    case ProsperoSystemServiceParamId::ClosedCaptionEdgeType:
    case ProsperoSystemServiceParamId::ClosedCaptionEdgeColor:
    case ProsperoSystemServiceParamId::ClosedCaptionWindowOpacity:
    case ProsperoSystemServiceParamId::Accessibility200:
    case ProsperoSystemServiceParamId::AccessibilityTextSize:
    case ProsperoSystemServiceParamId::AccessibilityBoldText:
    case ProsperoSystemServiceParamId::AccessibilityHighContrastText:
    case ProsperoSystemServiceParamId::AccessibilityAutoScrollSpeed:
    case ProsperoSystemServiceParamId::AccessibilityInvertColors:
    case ProsperoSystemServiceParamId::AccessibilityColorFilter:
    case ProsperoSystemServiceParamId::AccessibilityColorFilterIntensity:
    case ProsperoSystemServiceParamId::AccessibilityScreenReader:
    case ProsperoSystemServiceParamId::AccessibilityReduceMotion:
    case ProsperoSystemServiceParamId::AccessibilityClearSwitches:
    case ProsperoSystemServiceParamId::CustomButtonAssignments:
        // Off, or the normal size and speed.
        *value = 0;
        break;
    default:
        // Two of the PS4's too, 7 and 1000, which a PS5 game can't have.
        LOG_ERROR(Lib_SystemService, "Unknown param_id {}", static_cast<s32>(param_id));
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    LOG_INFO(Lib_SystemService, "param_id = {}, value = {}", static_cast<s32>(param_id), *value);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceParamGetString(ProsperoSystemServiceParamId param_id, char* buf,
                                                u64 buf_size) {
    if (buf == nullptr || param_id != ProsperoSystemServiceParamId::SystemName ||
        buf_size < SYSTEM_PARAM_STRING_SIZE) {
        LOG_ERROR(Lib_SystemService, "param_id = {}, buf = {}, buf_size = {}",
                  static_cast<s32>(param_id), fmt::ptr(buf), buf_size);
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    // TODO: a setting for the console's name.
    constexpr std::string_view name = "shadPS5";
    std::fill_n(buf, SYSTEM_PARAM_STRING_SIZE, '\0');
    std::ranges::copy(name, buf);
    LOG_INFO(Lib_SystemService, "param_id = {}, value = {}", static_cast<s32>(param_id), name);
    return PROSPERO_OK;
}

void Reset() {
    g_splash_visible = true;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceSystemService", 1, "libSceSystemService");
    lib.Export<&sceSystemServiceGetDisplaySafeAreaInfo>("1n37q1Bvc5Y");
    lib.Export<&sceSystemServiceGetStatus>("rPo6tV8D9bM");
    lib.Export<&sceSystemServiceHideSplashScreen>("Vo5V8KAwCmk");
    lib.Export<&sceSystemServiceReceiveEvent>("656LMQSrg6U");
    lib.Export<&sceSystemServiceParamGetInt>("fZo48un7LK4");
    lib.Export<&sceSystemServiceParamGetString>("SsC-m-S9JTA");
}

} // namespace Libraries::SystemService
