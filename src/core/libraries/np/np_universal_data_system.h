// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  libSceNpUniversalDataSystem's contexts, handles and events, with string, number
//               and array properties. The console unlocks trophies and fills the player's activity
//               by the events; here they unlock trophies, and are logged.
//   2026-12-24  Objects in arrays.

#pragma once

#include <string>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Np::NpUniversalDataSystem {

constexpr size_t UDS_CONTEXT_MAX_COUNT = 8;
constexpr size_t UDS_HANDLE_MAX_COUNT = 8;
constexpr u64 UDS_EVENT_DATA_SIZE_MAX = 20_KB;
constexpr u64 UDS_POST_EVENT_OPTION_GENERATED_BY_CODEGEN = 1;

struct ProsperoNpUniversalDataSystemInitParam {
    u64 size;
    u64 pool_size;
};
static_assert(sizeof(ProsperoNpUniversalDataSystemInitParam) == 0x10);

// The game only has pointers to these. An object has values by name, an array has them in order,
// and each is in the event or in the value it was set in.
struct ProsperoNpUniversalDataSystemEvent;
struct ProsperoNpUniversalDataSystemEventPropertyObject;
struct ProsperoNpUniversalDataSystemEventPropertyArray;

s32 PS5_SYSV_ABI
sceNpUniversalDataSystemInitialize(const ProsperoNpUniversalDataSystemInitParam* param);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemCreateContext(s32* context, s32 user_id, u32 service_label,
                                                       u64 options);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemRegisterContext(s32 context, s32 handle, u64 options);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemCreateHandle(s32* handle);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemDestroyHandle(s32 handle);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemCreateEvent(
    const char* event_name, const ProsperoNpUniversalDataSystemEventPropertyObject* properties,
    ProsperoNpUniversalDataSystemEvent** new_event,
    ProsperoNpUniversalDataSystemEventPropertyObject** new_properties);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemDestroyEvent(ProsperoNpUniversalDataSystemEvent* event);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetString(
    ProsperoNpUniversalDataSystemEventPropertyObject* object, const char* key, const char* value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetInt32(
    ProsperoNpUniversalDataSystemEventPropertyObject* object, const char* key, s32 value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetUInt32(
    ProsperoNpUniversalDataSystemEventPropertyObject* object, const char* key, u32 value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetInt64(
    ProsperoNpUniversalDataSystemEventPropertyObject* object, const char* key, s64 value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetUInt64(
    ProsperoNpUniversalDataSystemEventPropertyObject* object, const char* key, u64 value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetArray(
    ProsperoNpUniversalDataSystemEventPropertyObject* object, const char* key,
    const ProsperoNpUniversalDataSystemEventPropertyArray* value,
    ProsperoNpUniversalDataSystemEventPropertyArray** new_value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyArraySetString(
    ProsperoNpUniversalDataSystemEventPropertyArray* array, const char* value);
// Adds an object of its own, a copy of value's if it isn't null, for the game to set values in.
s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyArraySetObject(
    ProsperoNpUniversalDataSystemEventPropertyArray* array,
    const ProsperoNpUniversalDataSystemEventPropertyObject* value,
    ProsperoNpUniversalDataSystemEventPropertyObject** new_value);
s32 PS5_SYSV_ABI sceNpUniversalDataSystemPostEvent(s32 context, s32 handle,
                                                   const ProsperoNpUniversalDataSystemEvent* event,
                                                   u64 options);

// The event's properties in JSON, as they're logged, or nothing if there's no such event.
std::string EventProperties(const ProsperoNpUniversalDataSystemEvent* event);

// Not initialised, and with no contexts, handles or events, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Np::NpUniversalDataSystem
