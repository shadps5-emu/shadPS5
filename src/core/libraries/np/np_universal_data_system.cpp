// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  The twelve functions Dreaming Sarah imports, with the library's argument checks,
//               errors, limits of contexts and handles, and size of an event. PostEvent logs the
//               event, where the library sends it to the console's own process.
//   2026-12-23  The setters of the other whole numbers, and the events posted unlock trophies.
//   2026-12-24  Objects in arrays, as Puyo Puyo Tetris 2 has them.

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_common.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_universal_data_system.h"
#include "core/libraries/np/trophies.h"

namespace Libraries::Np::NpUniversalDataSystem {

using Object = ProsperoNpUniversalDataSystemEventPropertyObject;
using Array = ProsperoNpUniversalDataSystemEventPropertyArray;
using Event = ProsperoNpUniversalDataSystemEvent;

namespace {

// An array or an object is on its own, so the game's pointer to it holds while values are added
// around it.
using Value =
    std::variant<std::string, Trophies::Number, std::unique_ptr<Array>, std::unique_ptr<Object>>;

struct Context {
    s32 user_id;
    u32 service_label;
    bool registered = false;
};

std::mutex g_mutex;
bool g_initialized = false;
s32 g_last_id = 0;
std::map<s32, Context> g_contexts;
std::set<s32> g_handles;
// The objects and arrays the events have, to know a pointer from the game by.
std::set<const Object*> g_objects;
std::set<const Array*> g_arrays;

} // namespace

struct ProsperoNpUniversalDataSystemEventPropertyArray {
    std::vector<Value> values;

    // Below: its values may be objects, which aren't defined yet.
    ProsperoNpUniversalDataSystemEventPropertyArray();
    ProsperoNpUniversalDataSystemEventPropertyArray(const Array&) = delete;
    Array& operator=(const Array&) = delete;
    ~ProsperoNpUniversalDataSystemEventPropertyArray();
};

struct ProsperoNpUniversalDataSystemEventPropertyObject {
    // In the order they were set.
    std::vector<std::pair<std::string, Value>> values;

    ProsperoNpUniversalDataSystemEventPropertyObject() {
        g_objects.insert(this);
    }
    ProsperoNpUniversalDataSystemEventPropertyObject(const Object&) = delete;
    Object& operator=(const Object&) = delete;
    ~ProsperoNpUniversalDataSystemEventPropertyObject() {
        g_objects.erase(this);
    }

    // A name has one value: the last it was given.
    void Set(std::string_view key, Value value) {
        const auto it = std::ranges::find(values, key, &std::pair<std::string, Value>::first);
        if (it != values.end()) {
            it->second = std::move(value);
        } else {
            values.emplace_back(key, std::move(value));
        }
    }
};

Array::ProsperoNpUniversalDataSystemEventPropertyArray() {
    g_arrays.insert(this);
}

Array::~ProsperoNpUniversalDataSystemEventPropertyArray() {
    g_arrays.erase(this);
}

struct ProsperoNpUniversalDataSystemEvent {
    std::string name;
    Object properties;
};

namespace {

std::map<const Event*, std::unique_ptr<Event>> g_events;

// The library's own check of UTF-8, which lets some bad sequences through, as overlong ones.
bool IsText(const char* text) {
    if (text == nullptr) {
        return false;
    }
    const auto* c = reinterpret_cast<const u8*>(text);
    while (*c != 0) {
        const int more = *c < 0x80                  ? 0
                         : *c >= 0xC2 && *c <= 0xDF ? 1
                         : (*c & 0xF0) == 0xE0      ? 2
                         : (*c & 0xF8) == 0xF0      ? 3
                                                    : -1;
        if (more < 0) {
            return false;
        }
        c++;
        for (int i = 0; i < more; i++, c++) {
            if ((*c & 0xC0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

// An event's name, and a property's.
bool IsName(const char* text) {
    return IsText(text) && *text != '\0';
}

std::unique_ptr<Array> Copy(const Array& array);
std::unique_ptr<Object> Copy(const Object& object);

Value Copy(const Value& value) {
    if (const auto* text = std::get_if<std::string>(&value)) {
        return *text;
    }
    if (const auto* number = std::get_if<Trophies::Number>(&value)) {
        return *number;
    }
    if (const auto* object = std::get_if<std::unique_ptr<Object>>(&value)) {
        return Copy(**object);
    }
    return Copy(*std::get<std::unique_ptr<Array>>(value));
}

std::unique_ptr<Array> Copy(const Array& array) {
    auto copy = std::make_unique<Array>();
    for (const auto& value : array.values) {
        copy->values.push_back(Copy(value));
    }
    return copy;
}

std::unique_ptr<Object> Copy(const Object& object) {
    auto copy = std::make_unique<Object>();
    for (const auto& [key, value] : object.values) {
        copy->values.emplace_back(key, Copy(value));
    }
    return copy;
}

// The sizes are those of MessagePack, which the library has its events in.
u64 TextSize(std::string_view text) {
    const u64 size = text.size();
    return size + (size < 32 ? 1 : size < 0x100 ? 2 : size < 0x10000 ? 3 : 5);
}

u64 NumberSize(const Trophies::Number& number) {
    if (number.IsNegative()) {
        const auto value = static_cast<s64>(number.value);
        return value >= -32             ? 1
               : value >= -0x80         ? 2
               : value >= -0x8000       ? 3
               : value >= -0x80000000LL ? 5
                                        : 9;
    }
    const u64 value = number.value;
    return value < 0x80 ? 1 : value < 0x100 ? 2 : value < 0x10000 ? 3 : value < 0x100000000 ? 5 : 9;
}

// What comes before the values of an object or an array.
u64 HeaderSize(u64 count) {
    return count < 16 ? 1 : count < 0x10000 ? 3 : 5;
}

u64 DataSize(const Object& object);

u64 DataSize(const Value& value) {
    if (const auto* text = std::get_if<std::string>(&value)) {
        return TextSize(*text);
    }
    if (const auto* number = std::get_if<Trophies::Number>(&value)) {
        return NumberSize(*number);
    }
    if (const auto* object = std::get_if<std::unique_ptr<Object>>(&value)) {
        return DataSize(**object);
    }
    const auto& values = std::get<std::unique_ptr<Array>>(value)->values;
    u64 size = HeaderSize(values.size());
    for (const auto& element : values) {
        size += DataSize(element);
    }
    return size;
}

u64 DataSize(const Object& object) {
    u64 size = HeaderSize(object.values.size());
    for (const auto& [key, value] : object.values) {
        size += TextSize(key) + DataSize(value);
    }
    return size;
}

u64 DataSize(const Event& event) {
    return HeaderSize(2) + TextSize("eventName") + TextSize(event.name) + TextSize("properties") +
           DataSize(event.properties);
}

nlohmann::ordered_json ToJson(const Value& value);

nlohmann::ordered_json ObjectToJson(const Object& object) {
    auto json = nlohmann::ordered_json::object();
    for (const auto& [key, value] : object.values) {
        json[key] = ToJson(value);
    }
    return json;
}

nlohmann::ordered_json ToJson(const Value& value) {
    if (const auto* text = std::get_if<std::string>(&value)) {
        return *text;
    }
    if (const auto* number = std::get_if<Trophies::Number>(&value)) {
        return number->IsNegative() ? nlohmann::ordered_json(static_cast<s64>(number->value))
                                    : nlohmann::ordered_json(number->value);
    }
    if (const auto* object = std::get_if<std::unique_ptr<Object>>(&value)) {
        return ObjectToJson(**object);
    }
    auto json = nlohmann::ordered_json::array();
    for (const auto& element : std::get<std::unique_ptr<Array>>(value)->values) {
        json.push_back(ToJson(element));
    }
    return json;
}

std::string ToJson(const Object& object) {
    // The library's check of the text is laxer than JSON's.
    return ObjectToJson(object).dump(-1, ' ', false,
                                     nlohmann::ordered_json::error_handler_t::replace);
}

// The checks each of the setters has, before that of its value.
s32 CheckObject(const Object* object, const char* key) {
    if (!g_initialized) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    }
    if (!g_objects.contains(object)) {
        LOG_ERROR(Lib_NpUds, "There's no object {}", fmt::ptr(object));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_OBJECT;
    }
    if (!IsName(key)) {
        LOG_ERROR(Lib_NpUds, "Bad key");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_KEY;
    }
    return PROSPERO_OK;
}

} // namespace

s32 PS5_SYSV_ABI
sceNpUniversalDataSystemInitialize(const ProsperoNpUniversalDataSystemInitParam* param) {
    std::scoped_lock lock{g_mutex};
    if (g_initialized) {
        LOG_ERROR(Lib_NpUds, "already initialized");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_ALREADY_INITIALIZED;
    }
    if (param == nullptr) {
        LOG_ERROR(Lib_NpUds, "param is null");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    LOG_INFO(Lib_NpUds, "size = {:#x}, pool_size = {:#x}", param->size, param->pool_size);
    if (param->size != sizeof(*param)) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_SIZE;
    }
    // The pool isn't used: the events are in the emulator's memory.
    if (param->pool_size == 0) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    g_initialized = true;
    return PROSPERO_OK;
}

// The contexts and handles don't need the library initialised: only the events do.
s32 PS5_SYSV_ABI sceNpUniversalDataSystemCreateContext(s32* context, s32 user_id, u32 service_label,
                                                       u64 options) {
    LOG_INFO(Lib_NpUds, "user_id = {:#x}, service_label = {}, options = {:#x}", user_id,
             service_label, options);
    if (context == nullptr) {
        LOG_ERROR(Lib_NpUds, "context is null");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    if (user_id == INVALID_ID) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_USER;
    }
    if (service_label > SERVICE_LABEL_MAX) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_NP_SERVICE_LABEL;
    }
    if (options != 0) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    if (UserManagement.GetUserByID(user_id) == nullptr) {
        LOG_ERROR(Lib_NpUds, "There's no user {:#x}", user_id);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_USER;
    }
    if (!IsLoggedIn(user_id)) {
        LOG_ERROR(Lib_NpUds, "User {:#x} isn't logged in", user_id);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_USER_NOT_LOGGED_IN;
    }
    std::scoped_lock lock{g_mutex};
    if (g_contexts.size() == UDS_CONTEXT_MAX_COUNT) {
        LOG_ERROR(Lib_NpUds, "Too many contexts");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_CONTEXT_EXCEEDS_MAX;
    }
    *context = ++g_last_id;
    g_contexts.emplace(*context, Context{user_id, service_label});
    LOG_INFO(Lib_NpUds, "context = {}", *context);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemRegisterContext(s32 context, s32 handle, u64 options) {
    LOG_INFO(Lib_NpUds, "context = {}, handle = {}, options = {:#x}", context, handle, options);
    if (context == INVALID_ID) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT;
    }
    if (handle == INVALID_ID) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE;
    }
    if (options != 0) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    if (!g_handles.contains(handle)) {
        LOG_ERROR(Lib_NpUds, "There's no handle {}", handle);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE;
    }
    const auto it = g_contexts.find(context);
    if (it == g_contexts.end()) {
        LOG_ERROR(Lib_NpUds, "There's no context {}", context);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT;
    }
    if (it->second.registered) {
        LOG_ERROR(Lib_NpUds, "It's registered already");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_ALREADY_REGISTERED;
    }
    it->second.registered = true;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemCreateHandle(s32* handle) {
    if (handle == nullptr) {
        LOG_ERROR(Lib_NpUds, "handle is null");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    *handle = INVALID_ID;
    std::scoped_lock lock{g_mutex};
    if (g_handles.size() == UDS_HANDLE_MAX_COUNT) {
        LOG_ERROR(Lib_NpUds, "Too many handles");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_HANDLE_EXCEEDS_MAX;
    }
    *handle = ++g_last_id;
    g_handles.insert(*handle);
    LOG_DEBUG(Lib_NpUds, "handle = {}", *handle);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemDestroyHandle(s32 handle) {
    LOG_DEBUG(Lib_NpUds, "handle = {}", handle);
    std::scoped_lock lock{g_mutex};
    if (g_handles.erase(handle) == 0) {
        LOG_ERROR(Lib_NpUds, "There's no handle {}", handle);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemCreateEvent(const char* event_name,
                                                     const Object* properties, Event** new_event,
                                                     Object** new_properties) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    }
    if (!IsName(event_name)) {
        LOG_ERROR(Lib_NpUds, "Bad name");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT_NAME;
    }
    LOG_DEBUG(Lib_NpUds, "event_name = {}, properties = {}", event_name, fmt::ptr(properties));
    if (new_event == nullptr) {
        LOG_ERROR(Lib_NpUds, "new_event is null");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    if (properties != nullptr && !g_objects.contains(properties)) {
        LOG_ERROR(Lib_NpUds, "There's no object {}", fmt::ptr(properties));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT_PROPERTY_VALUE;
    }
    auto event = std::make_unique<Event>();
    event->name = event_name;
    if (properties != nullptr) {
        for (const auto& [key, value] : properties->values) {
            event->properties.values.emplace_back(key, Copy(value));
        }
    }
    if (DataSize(*event) > UDS_EVENT_DATA_SIZE_MAX) {
        LOG_ERROR(Lib_NpUds, "{} is too big", event->name);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_EXCEEDS_EVENT_DATA_SIZE_LIMIT;
    }
    *new_event = event.get();
    if (new_properties != nullptr) {
        *new_properties = &event->properties;
    }
    g_events.emplace(event.get(), std::move(event));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemDestroyEvent(Event* event) {
    LOG_DEBUG(Lib_NpUds, "event = {}", fmt::ptr(event));
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    }
    if (event != nullptr && g_events.erase(event) == 0) {
        LOG_ERROR(Lib_NpUds, "There's no event {}", fmt::ptr(event));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetString(Object* object,
                                                                      const char* key,
                                                                      const char* value) {
    std::scoped_lock lock{g_mutex};
    if (const s32 error = CheckObject(object, key); error != PROSPERO_OK) {
        return error;
    }
    if (!IsText(value)) {
        LOG_ERROR(Lib_NpUds, "Bad value of {}", key);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE;
    }
    object->Set(key, std::string(value));
    return PROSPERO_OK;
}

static s32 SetNumber(Object* object, const char* key, Trophies::Number::Type type, u64 value) {
    std::scoped_lock lock{g_mutex};
    if (const s32 error = CheckObject(object, key); error != PROSPERO_OK) {
        return error;
    }
    object->Set(key, Trophies::Number{type, value});
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetInt32(Object* object,
                                                                     const char* key, s32 value) {
    return SetNumber(object, key, Trophies::Number::Type::Int32, static_cast<u64>(s64{value}));
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetUInt32(Object* object,
                                                                      const char* key, u32 value) {
    return SetNumber(object, key, Trophies::Number::Type::UInt32, value);
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetInt64(Object* object,
                                                                     const char* key, s64 value) {
    return SetNumber(object, key, Trophies::Number::Type::Int64, static_cast<u64>(value));
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetUInt64(Object* object,
                                                                      const char* key, u64 value) {
    return SetNumber(object, key, Trophies::Number::Type::UInt64, value);
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyObjectSetArray(Object* object,
                                                                     const char* key,
                                                                     const Array* value,
                                                                     Array** new_value) {
    std::scoped_lock lock{g_mutex};
    if (const s32 error = CheckObject(object, key); error != PROSPERO_OK) {
        return error;
    }
    if (value != nullptr && !g_arrays.contains(value)) {
        LOG_ERROR(Lib_NpUds, "There's no array {}", fmt::ptr(value));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE;
    }
    // The object has its own array, a copy of the one it's given, for the game to add to.
    auto array = value != nullptr ? Copy(*value) : std::make_unique<Array>();
    if (new_value != nullptr) {
        *new_value = array.get();
    }
    object->Set(key, std::move(array));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyArraySetString(Array* array,
                                                                     const char* value) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    }
    if (!g_arrays.contains(array)) {
        LOG_ERROR(Lib_NpUds, "There's no array {}", fmt::ptr(array));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARRAY;
    }
    if (!IsText(value)) {
        LOG_ERROR(Lib_NpUds, "Bad value");
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE;
    }
    array->values.emplace_back(std::string(value));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemEventPropertyArraySetObject(Array* array,
                                                                     const Object* value,
                                                                     Object** new_value) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    }
    if (!g_arrays.contains(array)) {
        LOG_ERROR(Lib_NpUds, "There's no array {}", fmt::ptr(array));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARRAY;
    }
    if (value != nullptr && !g_objects.contains(value)) {
        LOG_ERROR(Lib_NpUds, "There's no object {}", fmt::ptr(value));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE;
    }
    auto object = value != nullptr ? Copy(*value) : std::make_unique<Object>();
    if (new_value != nullptr) {
        *new_value = object.get();
    }
    array->values.emplace_back(std::move(object));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNpUniversalDataSystemPostEvent(s32 context, s32 handle, const Event* event,
                                                   u64 options) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    }
    if (context == INVALID_ID) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT;
    }
    if (handle == INVALID_ID) {
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE;
    }
    if (!g_events.contains(event)) {
        LOG_ERROR(Lib_NpUds, "There's no event {}", fmt::ptr(event));
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT;
    }
    if (DataSize(*event) > UDS_EVENT_DATA_SIZE_MAX) {
        LOG_ERROR(Lib_NpUds, "{} is too big", event->name);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_EXCEEDS_EVENT_DATA_SIZE_LIMIT;
    }
    if (options > UDS_POST_EVENT_OPTION_GENERATED_BY_CODEGEN) {
        LOG_ERROR(Lib_NpUds, "options = {:#x}", options);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT;
    }
    if (!g_handles.contains(handle)) {
        LOG_ERROR(Lib_NpUds, "There's no handle {}", handle);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE;
    }
    const auto it = g_contexts.find(context);
    if (it == g_contexts.end()) {
        LOG_ERROR(Lib_NpUds, "There's no context {}", context);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT;
    }
    const auto& [user_id, service_label, registered] = it->second;
    if (!IsLoggedIn(user_id)) {
        LOG_ERROR(Lib_NpUds, "User {:#x} isn't logged in", user_id);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_USER_NOT_LOGGED_IN;
    }
    LOG_INFO(Lib_NpUds, "user_id = {:#x}, service_label = {}, {}: {}", user_id, service_label,
             event->name, ToJson(event->properties));
    if (!registered) {
        LOG_ERROR(Lib_NpUds, "Context {} isn't registered", context);
        return PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_REGISTERED;
    }
    Trophies::Numbers numbers;
    for (const auto& [key, value] : event->properties.values) {
        if (const auto* number = std::get_if<Trophies::Number>(&value)) {
            numbers.emplace(key, *number);
        }
    }
    Trophies::OnEvent(user_id, service_label, event->name, numbers);
    return PROSPERO_OK;
}

std::string EventProperties(const Event* event) {
    std::scoped_lock lock{g_mutex};
    return g_events.contains(event) ? ToJson(event->properties) : std::string{};
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_initialized = false;
    g_last_id = 0;
    g_contexts.clear();
    g_handles.clear();
    g_events.clear();
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNpUniversalDataSystem", 1, "libSceNpUniversalDataSystem");
    lib.Export<&sceNpUniversalDataSystemInitialize>("sjaobBgqeB4");
    lib.Export<&sceNpUniversalDataSystemCreateContext>("5zBnau1uIEo");
    lib.Export<&sceNpUniversalDataSystemRegisterContext>("tpFJ8LIKvPw");
    lib.Export<&sceNpUniversalDataSystemCreateHandle>("hT0IAEvN+M0");
    lib.Export<&sceNpUniversalDataSystemDestroyHandle>("AUIHb7jUX3I");
    lib.Export<&sceNpUniversalDataSystemCreateEvent>("p+GcLqwpL9M");
    lib.Export<&sceNpUniversalDataSystemDestroyEvent>("wG+84pnNIuo");
    lib.Export<&sceNpUniversalDataSystemEventPropertyObjectSetString>("MfDb+4Nln64");
    lib.Export<&sceNpUniversalDataSystemEventPropertyObjectSetInt32>("YE4dbtbz6OE");
    lib.Export<&sceNpUniversalDataSystemEventPropertyObjectSetUInt32>("AzD4irAcKE4");
    lib.Export<&sceNpUniversalDataSystemEventPropertyObjectSetInt64>("56QLTqx911s");
    lib.Export<&sceNpUniversalDataSystemEventPropertyObjectSetUInt64>("xvsP5Yz6FmY");
    lib.Export<&sceNpUniversalDataSystemEventPropertyObjectSetArray>("Wxbg5x3pTXA");
    lib.Export<&sceNpUniversalDataSystemEventPropertyArraySetString>("4llLk7YJRTE");
    lib.Export<&sceNpUniversalDataSystemEventPropertyArraySetObject>("XY14n3jNIpE");
    lib.Export<&sceNpUniversalDataSystemPostEvent>("CzkKf7ahIyU");
}

} // namespace Libraries::Np::NpUniversalDataSystem
