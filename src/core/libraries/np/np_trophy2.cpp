// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  sceNpTrophy2CreateContext and sceNpTrophy2RegisterUnlockCallback, with the
//               library's argument checks, errors and limit of contexts. The callback is kept, but
//               not called: that's for sceNpCheckCallback.
//   2026-12-23  The handles, destroying and registering a context, sceNpTrophy2GetGameInfo and
//               sceNpTrophy2GetTrophyInfo, with the library's checks, in its order.
//   2026-12-24  sceNpTrophy2GetTrophyInfoArray. The unlock callback is called for each trophy
//               unlocked, from sceNpCheckCallback.

#include <algorithm>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_common.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_trophy2.h"
#include "core/libraries/np/trophies.h"

namespace Libraries::Np::NpTrophy2 {

namespace {

struct Context {
    s32 user_id;
    u32 service_label;
    bool registered = false;
};

std::mutex g_mutex;
// By their ids, and the handles.
std::map<s32, Context> g_contexts;
std::set<s32> g_handles;
s32 g_last_context = 0;
s32 g_last_handle = 0;
UnlockCallback g_unlock_callback;
// The contexts and trophies the game is to be told of.
std::vector<std::pair<s32, s32>> g_unlocked;

// The context, if a game can ask about its trophies with the handle, or else the error. g_mutex is
// held.
s32 FindContext(s32 context, s32 handle, Context*& found) {
    if (!g_handles.contains(handle)) {
        LOG_ERROR(Lib_NpTrophy2, "There's no handle {}", handle);
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE;
    }
    const auto it = g_contexts.find(context);
    if (it == g_contexts.end()) {
        LOG_ERROR(Lib_NpTrophy2, "There's no context {}", context);
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT;
    }
    found = &it->second;
    return PROSPERO_OK;
}

// The console's checks before it looks for them.
s32 CheckIds(s32 context, s32 handle) {
    return context == INVALID_ID  ? PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT
           : handle == INVALID_ID ? PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE
                                  : PROSPERO_OK;
}

// As much of the text as there's room for, with its end.
template <size_t N>
void CopyText(char (&to)[N], const std::string& text) {
    auto size = std::min(text.size(), N - 1);
    // Not a part of a character.
    while (size < text.size() && size > 0 && (text[size] & 0xC0) == 0x80) {
        size--;
    }
    std::ranges::fill(to, '\0');
    std::copy_n(text.data(), size, to);
}

ProsperoNpTrophy2Grade Grade(char grade) {
    switch (grade) {
    case 'P':
        return ProsperoNpTrophy2Grade::Platinum;
    case 'G':
        return ProsperoNpTrophy2Grade::Gold;
    case 'S':
        return ProsperoNpTrophy2Grade::Silver;
    case 'B':
        return ProsperoNpTrophy2Grade::Bronze;
    default:
        return ProsperoNpTrophy2Grade::Unknown;
    }
}

ProsperoNpTrophy2Progress Progress(bool has_progress, u64 value) {
    if (!has_progress) {
        return {};
    }
    return {ProsperoNpTrophy2ProgressType::UInt64, {}, value};
}

// The seconds from the year 1 to 1970.
constexpr u64 UNIX_EPOCH = 62'135'596'800;

// What a game sees of a trophy. Either may be null.
void Describe(s32 trophy_id, const Trophies::TrophyInfo& info, ProsperoNpTrophy2Details* details,
              ProsperoNpTrophy2Data* data) {
    const bool has_progress = info.target.has_value();
    if (details != nullptr) {
        *details = {};
        details->trophy_id = trophy_id;
        details->grade = Grade(info.grade);
        details->group_id = info.group_id;
        details->hidden = info.hidden;
        details->has_reward = info.has_reward;
        details->target = Progress(has_progress, info.target.value_or(0));
        CopyText(details->name, info.name);
        CopyText(details->description, info.description);
        CopyText(details->reward, info.reward);
    }
    if (data != nullptr) {
        *data = {};
        data->trophy_id = trophy_id;
        data->unlocked = info.unlock_time.has_value();
        data->progress = Progress(has_progress, info.progress);
        data->timestamp = info.unlock_time ? (*info.unlock_time + UNIX_EPOCH) * 1'000'000 : 0;
    }
}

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
    if (std::ranges::any_of(g_contexts, [&](const auto& entry) {
            return entry.second.user_id == user_id && entry.second.service_label == service_label;
        })) {
        LOG_ERROR(Lib_NpTrophy2, "It has one already");
        return PROSPERO_NP_TROPHY2_ERROR_CONTEXT_ALREADY_EXISTS;
    }
    if (g_contexts.size() == TROPHY2_CONTEXT_MAX_COUNT) {
        LOG_ERROR(Lib_NpTrophy2, "Too many contexts");
        return PROSPERO_NP_TROPHY2_ERROR_CONTEXT_EXCEEDS_MAX;
    }
    *context = ++g_last_context;
    g_contexts.emplace(*context, Context{user_id, service_label});
    LOG_INFO(Lib_NpTrophy2, "context = {}", *context);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpTrophy2DestroyContext(s32 context) {
    LOG_INFO(Lib_NpTrophy2, "context = {}", context);
    std::scoped_lock lock{g_mutex};
    return g_contexts.erase(context) != 0 ? PROSPERO_OK : PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceNpTrophy2RegisterContext(s32 context, s32 handle, u64 options) {
    LOG_INFO(Lib_NpTrophy2, "context = {}, handle = {}, options = {:#x}", context, handle, options);
    if (const s32 error = CheckIds(context, handle); error != PROSPERO_OK) {
        return error;
    }
    if (options != 0) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    Context* found = nullptr;
    if (const s32 error = FindContext(context, handle, found); error != PROSPERO_OK) {
        return error;
    }
    if (found->registered) {
        LOG_ERROR(Lib_NpTrophy2, "It's registered already");
        return PROSPERO_NP_TROPHY2_ERROR_ALREADY_REGISTERED;
    }
    if (!Trophies::GetSetInfo(found->user_id, found->service_label)) {
        LOG_ERROR(Lib_NpTrophy2, "Service label {} has no trophies", found->service_label);
        return PROSPERO_NP_TROPHY2_ERROR_NP_BIND_DAT_NOT_FOUND;
    }
    found->registered = true;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpTrophy2CreateHandle(s32* handle) {
    if (handle == nullptr) {
        LOG_ERROR(Lib_NpTrophy2, "handle is null");
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    *handle = INVALID_ID;
    std::scoped_lock lock{g_mutex};
    if (g_handles.size() == TROPHY2_HANDLE_MAX_COUNT) {
        LOG_ERROR(Lib_NpTrophy2, "Too many handles");
        return PROSPERO_NP_TROPHY2_ERROR_HANDLE_EXCEEDS_MAX;
    }
    *handle = ++g_last_handle;
    g_handles.insert(*handle);
    LOG_DEBUG(Lib_NpTrophy2, "handle = {}", *handle);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpTrophy2DestroyHandle(s32 handle) {
    LOG_DEBUG(Lib_NpTrophy2, "handle = {}", handle);
    std::scoped_lock lock{g_mutex};
    return g_handles.erase(handle) != 0 ? PROSPERO_OK : PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE;
}

s32 PS5_SYSV_ABI sceNpTrophy2GetGameInfo(s32 context, s32 handle,
                                         ProsperoNpTrophy2GameDetails* details,
                                         ProsperoNpTrophy2GameData* data) {
    if (const s32 error = CheckIds(context, handle); error != PROSPERO_OK) {
        return error;
    }
    if (details == nullptr && data == nullptr) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    Context* found = nullptr;
    if (const s32 error = FindContext(context, handle, found); error != PROSPERO_OK) {
        return error;
    }
    const auto info = found->registered ? Trophies::GetSetInfo(found->user_id, found->service_label)
                                        : std::nullopt;
    if (!info) {
        LOG_ERROR(Lib_NpTrophy2, "Context {} isn't registered", context);
        return PROSPERO_NP_TROPHY2_ERROR_NOT_REGISTERED;
    }
    LOG_INFO(Lib_NpTrophy2, "context = {}: {} of {} trophies", context, info->unlocked.total,
             info->trophies.total);
    if (details != nullptr) {
        details->num_groups = info->num_groups;
        details->num_trophies = info->trophies.total;
        details->num_platinum = info->trophies.platinum;
        details->num_gold = info->trophies.gold;
        details->num_silver = info->trophies.silver;
        details->num_bronze = info->trophies.bronze;
        CopyText(details->title, info->title);
    }
    if (data != nullptr) {
        *data = {.unlocked_trophies = info->unlocked.total,
                 .unlocked_platinum = info->unlocked.platinum,
                 .unlocked_gold = info->unlocked.gold,
                 .unlocked_silver = info->unlocked.silver,
                 .unlocked_bronze = info->unlocked.bronze,
                 .progress_percentage = info->unlocked.total * 100 / info->trophies.total};
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpTrophy2GetTrophyInfo(s32 context, s32 handle, s32 trophy_id,
                                           ProsperoNpTrophy2Details* details,
                                           ProsperoNpTrophy2Data* data) {
    if (const s32 error = CheckIds(context, handle); error != PROSPERO_OK) {
        return error;
    }
    if (trophy_id < 0 || trophy_id >= TROPHY2_NUM_MAX) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_TROPHY_ID;
    }
    if (details == nullptr && data == nullptr) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    Context* found = nullptr;
    if (const s32 error = FindContext(context, handle, found); error != PROSPERO_OK) {
        return error;
    }
    if (!found->registered) {
        LOG_ERROR(Lib_NpTrophy2, "Context {} isn't registered", context);
        return PROSPERO_NP_TROPHY2_ERROR_NOT_REGISTERED;
    }
    const auto info = Trophies::GetTrophyInfo(found->user_id, found->service_label, trophy_id);
    if (!info) {
        LOG_ERROR(Lib_NpTrophy2, "There's no trophy {}", trophy_id);
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_TROPHY_ID;
    }
    LOG_DEBUG(Lib_NpTrophy2, "context = {}, trophy {}: {}", context, trophy_id,
              info->unlock_time ? "unlocked" : "locked");
    Describe(trophy_id, *info, details, data);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpTrophy2GetTrophyInfoArray(s32 context, s32 handle, u32 offset, u32 limit,
                                                ProsperoNpTrophy2Details* details,
                                                ProsperoNpTrophy2Data* data, u32* count) {
    if (const s32 error = CheckIds(context, handle); error != PROSPERO_OK) {
        return error;
    }
    if (count == nullptr || (details == nullptr && data == nullptr)) {
        return PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    Context* found = nullptr;
    if (const s32 error = FindContext(context, handle, found); error != PROSPERO_OK) {
        return error;
    }
    if (!found->registered) {
        LOG_ERROR(Lib_NpTrophy2, "Context {} isn't registered", context);
        return PROSPERO_NP_TROPHY2_ERROR_NOT_REGISTERED;
    }
    const auto ids = Trophies::GetTrophyIds(found->service_label);
    u32 given = 0;
    for (size_t i = offset; i < ids.size() && given < limit; i++) {
        const auto info = Trophies::GetTrophyInfo(found->user_id, found->service_label, ids[i]);
        if (!info) {
            break;
        }
        Describe(ids[i], *info, details != nullptr ? &details[given] : nullptr,
                 data != nullptr ? &data[given] : nullptr);
        given++;
    }
    *count = given;
    LOG_INFO(Lib_NpTrophy2, "context = {}, offset = {}, limit = {}: {} of {} trophies", context,
             offset, limit, given, ids.size());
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

void OnTrophyUnlocked(s32 user_id, u32 service_label, s32 trophy_id) {
    std::scoped_lock lock{g_mutex};
    if (g_unlock_callback.function == nullptr) {
        return;
    }
    for (const auto& [id, context] : g_contexts) {
        if (context.registered && context.user_id == user_id &&
            context.service_label == service_label) {
            g_unlocked.emplace_back(id, trophy_id);
        }
    }
}

void RunUnlockCallbacks() {
    std::vector<std::pair<s32, s32>> unlocked;
    UnlockCallback callback;
    {
        std::scoped_lock lock{g_mutex};
        unlocked = std::exchange(g_unlocked, {});
        callback = g_unlock_callback;
    }
    // Not under the lock: the callback may ask about the trophy.
    for (const auto& [context, trophy_id] : unlocked) {
        LOG_INFO(Lib_NpTrophy2, "Telling the game of trophy {}", trophy_id);
        callback.function(context, trophy_id, callback.userdata);
    }
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_contexts.clear();
    g_handles.clear();
    g_last_context = 0;
    g_last_handle = 0;
    g_unlock_callback = {};
    g_unlocked.clear();
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpTrophy2", 1, "libSceNpTrophy2");
    lib.Export<&sceNpTrophy2CreateContext>("Bagshr7OQ6Q");
    lib.Export<&sceNpTrophy2CreateHandle>("Gz1rmUZpROM");
    lib.Export<&sceNpTrophy2DestroyContext>("sysY2FHYff4");
    lib.Export<&sceNpTrophy2DestroyHandle>("d8P11CI40KE");
    lib.Export<&sceNpTrophy2GetGameInfo>("4IzqhhUQ3nk");
    lib.Export<&sceNpTrophy2GetTrophyInfo>("EwNylPdWUTM");
    lib.Export<&sceNpTrophy2GetTrophyInfoArray>("y3zHpdZO6ME");
    lib.Export<&sceNpTrophy2RegisterContext>("bIDov3wBu5Q");
    lib.Export<&sceNpTrophy2RegisterUnlockCallback>("sUXGfNMalIo");
}

} // namespace Libraries::Np::NpTrophy2
