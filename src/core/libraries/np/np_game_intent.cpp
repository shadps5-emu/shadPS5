// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  The functions Dreaming Sarah imports and Terminate, with the library's argument
//               checks and errors. The game is never started for an intent, so there's none to
//               receive.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_game_intent.h"

namespace Libraries::Np::NpGameIntent {

static std::atomic<bool> g_initialized{false};

s32 PS5_SYSV_ABI sceNpGameIntentInitialize(const ProsperoNpGameIntentInitParam* param) {
    LOG_INFO(Lib_NpGameIntent, "called");
    if (g_initialized) {
        return PROSPERO_NP_GAME_INTENT_ERROR_ALREADY_INITIALIZED;
    }
    if (param == nullptr || param->size != sizeof(*param)) {
        LOG_ERROR(Lib_NpGameIntent, "Bad param");
        return PROSPERO_NP_GAME_INTENT_ERROR_INVALID_ARGUMENT;
    }
    g_initialized = true;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpGameIntentTerminate() {
    LOG_INFO(Lib_NpGameIntent, "called");
    return g_initialized.exchange(false) ? PROSPERO_OK
                                         : PROSPERO_NP_GAME_INTENT_ERROR_NOT_INITIALIZED;
}

s32 PS5_SYSV_ABI sceNpGameIntentReceiveIntent(ProsperoNpGameIntentInfo* info) {
    LOG_DEBUG(Lib_NpGameIntent, "called");
    if (!g_initialized) {
        return PROSPERO_NP_GAME_INTENT_ERROR_NOT_INITIALIZED;
    }
    if (info == nullptr || info->size != sizeof(*info)) {
        LOG_ERROR(Lib_NpGameIntent, "Bad info");
        return PROSPERO_NP_GAME_INTENT_ERROR_INVALID_ARGUMENT;
    }
    return PROSPERO_NP_GAME_INTENT_ERROR_INTENT_NOT_FOUND;
}

s32 PS5_SYSV_ABI sceNpGameIntentGetPropertyValueString(const ProsperoNpGameIntentData* data,
                                                       const char* key, char* value, u64 size) {
    if (!g_initialized) {
        return PROSPERO_NP_GAME_INTENT_ERROR_NOT_INITIALIZED;
    }
    if (data == nullptr || key == nullptr || value == nullptr || size == 0 || *key == '\0') {
        LOG_ERROR(Lib_NpGameIntent, "Bad arguments");
        return PROSPERO_NP_GAME_INTENT_ERROR_INVALID_ARGUMENT;
    }
    std::memset(value, 0, size);
    const auto* end = std::find(data->data, std::end(data->data), '\0');
    const auto json = nlohmann::json::parse(data->data, end, nullptr, false);
    if (json.is_discarded()) {
        LOG_ERROR(Lib_NpGameIntent, "The intent's data isn't JSON");
        return PROSPERO_NP_GAME_INTENT_ERROR_UNKNOWN;
    }
    const auto it = json.find(key);
    // An empty text is as none.
    if (it == json.end() || !it->is_string() || it->get_ref<const std::string&>().empty()) {
        return PROSPERO_NP_GAME_INTENT_ERROR_VALUE_NOT_FOUND;
    }
    const auto& text = it->get_ref<const std::string&>();
    if (size <= text.size()) {
        return PROSPERO_NP_GAME_INTENT_ERROR_INSUFFICIENT_BUFFER;
    }
    text.copy(value, text.size());
    return PROSPERO_OK;
}

void Reset() {
    g_initialized = false;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpGameIntent", 1, "libSceNpGameIntent");
    lib.Export<&sceNpGameIntentInitialize>("m87BHxt-H60");
    lib.Export<&sceNpGameIntentTerminate>("0HBYxYAjmf0");
    lib.Export<&sceNpGameIntentReceiveIntent>("jEIXUAr9XE8");
    lib.Export<&sceNpGameIntentGetPropertyValueString>("rPl0INNc-M8");
}

} // namespace Libraries::Np::NpGameIntent
