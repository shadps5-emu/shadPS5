// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's systemservice.cpp: sceSystemServiceGetStatus,
//               sceSystemServiceParamGetInt, sceSystemServiceHideSplashScreen and
//               sceSystemServiceReceiveEvent. The PS5 has every language, so the console
//               language isn't mapped by the game's SDK version. No events are sent yet, so
//               there are none to count or receive. Reset.

#include <ctime>

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/libs.h"
#include "core/libraries/system/systemservice.h"
#include "core/libraries/system/systemservice_error.h"

namespace Libraries::SystemService {

namespace {
bool g_splash_status{true};
} // namespace

bool IsSplashVisible() {
    return g_splash_status;
}

s32 PS5_SYSV_ABI sceSystemServiceGetStatus(ProsperoSystemServiceStatus* status) {
    LOG_TRACE(Lib_SystemService, "called");
    if (status == nullptr) {
        LOG_ERROR(Lib_SystemService, "ProsperoSystemServiceStatus is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }

    status->event_num = 0;
    status->is_system_ui_overlaid = false;
    status->is_in_background_execution = false;
    status->is_cpu_mode7_cpu_normal = true;
    status->is_game_live_streaming_on_air = false;
    status->is_out_of_vr_play_area = false;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceHideSplashScreen() {
    LOG_INFO(Lib_SystemService, "called");
    g_splash_status = false;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceParamGetInt(ProsperoSystemServiceParamId param_id, int* value) {
    // TODO this probably should be stored in config for UI configuration
    LOG_DEBUG(Lib_SystemService, "called param_id {}", u32(param_id));
    if (value == nullptr) {
        LOG_ERROR(Lib_SystemService, "value is null");
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    switch (param_id) {
    case ProsperoSystemServiceParamId::Lang:
        *value = EmulatorSettings.GetConsoleLanguage();
        break;
    case ProsperoSystemServiceParamId::DateFormat:
        *value = u32(ProsperoSystemParamDateFormat::FmtDDMMYYYY);
        break;
    case ProsperoSystemServiceParamId::TimeFormat:
        *value = u32(ProsperoSystemParamTimeFormat::Fmt24Hour);
        break;
    case ProsperoSystemServiceParamId::TimeZone: {
#ifdef _WIN32
        _tzset();
        *value = -static_cast<int>(_timezone / 60);
#else
        time_t t = time(nullptr);
        struct tm tm_val;
        localtime_r(&t, &tm_val);
        long dst_sec = (tm_val.tm_isdst > 0) ? 3600 : 0;
        long standard_offset_sec = tm_val.tm_gmtoff - dst_sec;
        *value = static_cast<int>(standard_offset_sec / 60);
#endif
        break;
    }
    case ProsperoSystemServiceParamId::Summertime: {
        time_t t = time(nullptr);
        struct tm tm_val;
#ifdef _WIN32
        localtime_s(&tm_val, &t);
#else
        localtime_r(&t, &tm_val);
#endif
        *value = (tm_val.tm_isdst > 0) ? 1 : 0;
        break;
    }
    case ProsperoSystemServiceParamId::GameParentalLevel:
        *value = u32(ProsperoSystemParamGameParentalLevel::Off);
        break;
    case ProsperoSystemServiceParamId::EnterButtonAssign:
        *value =
            u32(EmulatorSettings.IsCircleEnter() ? ProsperoSystemParamEnterButtonAssign::Circle
                                                 : ProsperoSystemParamEnterButtonAssign::Cross);
        break;
    case ProsperoSystemServiceParamId::ClosedCaptionDisplay:
    case ProsperoSystemServiceParamId::ClosedCaptionEnabled:
    case ProsperoSystemServiceParamId::ClosedCaptionTextSize:
    case ProsperoSystemServiceParamId::ClosedCaptionFont:
    case ProsperoSystemServiceParamId::ClosedCaptionTextColor:
    case ProsperoSystemServiceParamId::ClosedCaptionTextOpacity:
    case ProsperoSystemServiceParamId::ClosedCaptionEdgeType:
    case ProsperoSystemServiceParamId::ClosedCaptionEdgeColor:
    case ProsperoSystemServiceParamId::ClosedCaptionBackgroundColor:
    case ProsperoSystemServiceParamId::ClosedCaptionBackgroundOpacity:
    case ProsperoSystemServiceParamId::ClosedCaptionWindowColor:
    case ProsperoSystemServiceParamId::ClosedCaptionWindowOpacity:
    case ProsperoSystemServiceParamId::AccessibilityHighContrast:
    case ProsperoSystemServiceParamId::AccessibilityInvertColors:
    case ProsperoSystemServiceParamId::AccessibilityLargeText:
    case ProsperoSystemServiceParamId::AccessibilityBoldText:
    case ProsperoSystemServiceParamId::AccessibilityZoom:
    case ProsperoSystemServiceParamId::CustomButtonAssignments:
        *value = 0;
        break;
    default:
        LOG_ERROR(Lib_SystemService, "param_id {} unsupported!", u32(param_id));
        *value = 0;
    }

    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSystemServiceReceiveEvent(ProsperoSystemServiceEvent* event) {
    LOG_TRACE(Lib_SystemService, "called");
    if (event == nullptr) {
        return PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    }
    return PROSPERO_SYSTEM_SERVICE_ERROR_NO_EVENT;
}

void Reset() {
    g_splash_status = true;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("rPo6tV8D9bM", "libSceSystemService", 1, "libSceSystemService",
                 sceSystemServiceGetStatus);
    LIB_FUNCTION("Vo5V8KAwCmk", "libSceSystemService", 1, "libSceSystemService",
                 sceSystemServiceHideSplashScreen);
    LIB_FUNCTION("fZo48un7LK4", "libSceSystemService", 1, "libSceSystemService",
                 sceSystemServiceParamGetInt);
    LIB_FUNCTION("656LMQSrg6U", "libSceSystemService", 1, "libSceSystemService",
                 sceSystemServiceReceiveEvent);
}

} // namespace Libraries::SystemService
