// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  sceNpTrophy2CreateContext and sceNpTrophy2RegisterUnlockCallback, with the
//               library's argument checks, errors and limit of contexts. The callback is kept, but
//               not called: that's for sceNpCheckCallback.

#include <algorithm>
#include <mutex>
#include <vector>

#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_common.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_trophy2.h"

namespace Libraries::Np::NpTrophy2 {

namespace {

struct Context {
    s32 user_id;
    u32 service_label;

    bool operator==(const Context&) const = default;
};

std::mutex g_mutex;
// A context's id is its place here, from 1.
std::vector<Context> g_contexts;
UnlockCallback g_unlock_callback;

} // namespace

s32 PS5_SYSV_ABI sceNpTrophy2CreateContext(s32* context, s32 user_id, u32 service_label,
                                           u64 options) {
    LOG_INFO(Lib_NpTrophy2, "user_id = {:#x}, service_label = {}, options = {:#x}", user_id,
             service_label, options);
    if (context == nullptr || options != 0) {
        LOG_ERROR(Lib_NpTrophy2, "context = {}", fmt::ptr(context));
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    if (user_id == INVALID_ID) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_USER_ID;
    }
    if (service_label > SERVICE_LABEL_MAX) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_NP_SERVICE_LABEL;
    }
    *context = INVALID_ID;
    if (UserManagement.GetUserByID(user_id) == nullptr) {
        LOG_ERROR(Lib_NpTrophy2, "There's no user {:#x}", user_id);
        return PROSPERO_NP_TROPHY2_ERROR_USER_NOT_FOUND;
    }
    if (!IsLoggedIn(user_id)) {
        LOG_ERROR(Lib_NpTrophy2, "User {:#x} isn't logged in", user_id);
        return PROSPERO_NP_TROPHY2_ERROR_USER_NOT_LOGGED_IN;
    }

    std::scoped_lock lock{g_mutex};
    const Context created{user_id, service_label};
    if (std::ranges::find(g_contexts, created) != g_contexts.end()) {
        LOG_ERROR(Lib_NpTrophy2, "It has one already");
        return PROSPERO_NP_TROPHY2_ERROR_CONTEXT_ALREADY_EXISTS;
    }
    if (g_contexts.size() == TROPHY2_CONTEXT_MAX_COUNT) {
        LOG_ERROR(Lib_NpTrophy2, "Too many contexts");
        return PROSPERO_NP_TROPHY2_ERROR_CONTEXT_EXCEEDS_MAX;
    }
    g_contexts.push_back(created);
    *context = static_cast<s32>(g_contexts.size());
    LOG_INFO(Lib_NpTrophy2, "context = {}", *context);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpTrophy2RegisterUnlockCallback(ProsperoNpTrophy2UnlockCallback callback,
                                                    void* userdata) {
    LOG_INFO(Lib_NpTrophy2, "callback = {}, userdata = {}",
             fmt::ptr(reinterpret_cast<void*>(callback)), fmt::ptr(userdata));
    if (callback == nullptr) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    g_unlock_callback = {callback, userdata};
    return PROSPERO_OK;
}

UnlockCallback GetUnlockCallback() {
    std::scoped_lock lock{g_mutex};
    return g_unlock_callback;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_contexts.clear();
    g_unlock_callback = {};
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpTrophy2", 1, "libSceNpTrophy2");
    lib.Export<&sceNpTrophy2CreateContext>("Bagshr7OQ6Q");
    lib.Export<&sceNpTrophy2RegisterUnlockCallback>("sUXGfNMalIo");
}

} // namespace Libraries::Np::NpTrophy2
