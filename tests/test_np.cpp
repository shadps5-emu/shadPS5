// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <gtest/gtest.h>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/app_content/addcont.h"
#include "core/libraries/app_content/app_content.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_entitlement_access.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_game_intent.h"
#include "core/libraries/np/np_manager.h"
#include "core/libraries/np/np_trophy2.h"
#include "core/libraries/np/np_universal_data_system.h"
#include "core/user_settings.h"

using namespace Libraries::Np::NpUniversalDataSystem;
namespace GameIntent = Libraries::Np::NpGameIntent;
namespace Trophy2 = Libraries::Np::NpTrophy2;

using Event = ProsperoNpUniversalDataSystemEvent;
using Object = ProsperoNpUniversalDataSystemEventPropertyObject;
using Array = ProsperoNpUniversalDataSystemEventPropertyArray;

namespace {

constexpr auto SetString = sceNpUniversalDataSystemEventPropertyObjectSetString;
constexpr auto SetInt32 = sceNpUniversalDataSystemEventPropertyObjectSetInt32;
constexpr auto SetUInt32 = sceNpUniversalDataSystemEventPropertyObjectSetUInt32;
constexpr auto SetInt64 = sceNpUniversalDataSystemEventPropertyObjectSetInt64;
constexpr auto SetUInt64 = sceNpUniversalDataSystemEventPropertyObjectSetUInt64;
constexpr auto SetArray = sceNpUniversalDataSystemEventPropertyObjectSetArray;
constexpr auto AddString = sceNpUniversalDataSystemEventPropertyArraySetString;
constexpr auto AddObject = sceNpUniversalDataSystemEventPropertyArraySetObject;

// What's wrong with a text for the library, and what isn't.
constexpr const char* BAD_TEXTS[] = {
    "\x80",         "\xC1\x80",         "\xC2",  "\xC2g", "\xC2\xC2", "\xE2\x82", "\xE2g\x82",
    "\xF0\x9F\x98", "\xF8\x80\x80\x80", "ok\xFF"};
constexpr const char* GOOD_TEXTS[] = {"a", "\xC2\x80", "\xDF\xBF", "\xE2\x82\xAC",
                                      "\xF0\x9F\x98\x80!"};

class NpTest : public ::testing::Test {
protected:
    void SetUp() override {
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
        user = UserManagement.GetUserByPlayerIndex(1)->user_id;
        other_user = UserManagement.GetUserByPlayerIndex(2)->user_id;
        Reset();
        Trophy2::Reset();
    }

    void TearDown() override {
        Reset();
        Trophy2::Reset();
        UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(1));
        UserSettingsImpl::SetInstance(nullptr);
    }

    static s32 Initialize(u64 pool_size = 0x20000) {
        const ProsperoNpUniversalDataSystemInitParam param{sizeof(param), pool_size};
        return sceNpUniversalDataSystemInitialize(&param);
    }

    // A context the game can post with, and a handle.
    void Register() {
        ASSERT_EQ(sceNpUniversalDataSystemCreateHandle(&handle), PROSPERO_OK);
        ASSERT_EQ(sceNpUniversalDataSystemCreateContext(&context, user, 0, 0), PROSPERO_OK);
        ASSERT_EQ(sceNpUniversalDataSystemRegisterContext(context, handle, 0), PROSPERO_OK);
    }

    void Create(const char* name = "event") {
        ASSERT_EQ(sceNpUniversalDataSystemCreateEvent(name, nullptr, &event, &properties),
                  PROSPERO_OK);
        ASSERT_NE(event, nullptr);
        ASSERT_NE(properties, nullptr);
    }

    s32 Post(u64 options = 0) const {
        return sceNpUniversalDataSystemPostEvent(context, handle, event, options);
    }

    s32 user{};
    s32 other_user{};
    s32 context{};
    s32 handle{};
    Event* event{};
    Object* properties{};
};

void PS5_SYSV_ABI OnUnlock(s32, s32, void*) {}

} // namespace

// The calls Dreaming Sarah makes, in its order: as it starts, and when it enters its first level.
TEST_F(NpTest, AsDreamingSarahDoes) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    Register();
    EXPECT_EQ(Trophy2::sceNpTrophy2RegisterUnlockCallback(OnUnlock, this), PROSPERO_OK);
    s32 trophy_context = 0;
    EXPECT_EQ(Trophy2::sceNpTrophy2CreateContext(&trophy_context, user, 0, 0), PROSPERO_OK);
    EXPECT_GT(trophy_context, 0);

    // More times than there can be handles at once.
    for (size_t i = 0; i < UDS_HANDLE_MAX_COUNT * 2; i++) {
        s32 event_handle = 0;
        ASSERT_EQ(sceNpUniversalDataSystemCreateHandle(&event_handle), PROSPERO_OK);
        Create("activityAvailabilityChange");
        ASSERT_EQ(SetString(properties, "mode", "full"), PROSPERO_OK);
        Array* available = nullptr;
        ASSERT_EQ(SetArray(properties, "availableActivities", nullptr, &available), PROSPERO_OK);
        ASSERT_NE(available, nullptr);
        ASSERT_EQ(AddString(available, "one"), PROSPERO_OK);
        Array* unavailable = nullptr;
        ASSERT_EQ(SetArray(properties, "unavailableActivities", nullptr, &unavailable),
                  PROSPERO_OK);
        // The first is still there, with the others set after it.
        ASSERT_EQ(AddString(available, "two"), PROSPERO_OK);
        EXPECT_EQ(EventProperties(event), R"({"mode":"full","availableActivities":["one","two"],)"
                                          R"("unavailableActivities":[]})");
        EXPECT_EQ(sceNpUniversalDataSystemPostEvent(context, event_handle, event, 0), PROSPERO_OK);
        EXPECT_EQ(sceNpUniversalDataSystemDestroyEvent(event), PROSPERO_OK);
        EXPECT_EQ(sceNpUniversalDataSystemDestroyHandle(event_handle), PROSPERO_OK);
    }
}

TEST_F(NpTest, Initialize) {
    EXPECT_EQ(sceNpUniversalDataSystemInitialize(nullptr),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    const ProsperoNpUniversalDataSystemInitParam bad{0x18, 0x20000};
    EXPECT_EQ(sceNpUniversalDataSystemInitialize(&bad),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_SIZE);
    EXPECT_EQ(Initialize(0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);

    // The events need it.
    constexpr s32 error = PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED;
    EXPECT_EQ(sceNpUniversalDataSystemCreateEvent("event", nullptr, &event, &properties), error);
    EXPECT_EQ(sceNpUniversalDataSystemDestroyEvent(nullptr), error);
    EXPECT_EQ(SetString(nullptr, "key", ""), error);
    EXPECT_EQ(SetInt32(nullptr, "key", 1), error);
    EXPECT_EQ(SetUInt32(nullptr, "key", 1), error);
    EXPECT_EQ(SetInt64(nullptr, "key", 1), error);
    EXPECT_EQ(SetUInt64(nullptr, "key", 1), error);
    EXPECT_EQ(SetArray(nullptr, "key", nullptr, nullptr), error);
    EXPECT_EQ(AddString(nullptr, ""), error);
    EXPECT_EQ(Post(), error);
    // The contexts and handles don't.
    Register();

    EXPECT_EQ(Initialize(), PROSPERO_OK);
    EXPECT_EQ(Initialize(), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_ALREADY_INITIALIZED);
    EXPECT_EQ(sceNpUniversalDataSystemInitialize(nullptr),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_ALREADY_INITIALIZED);
    Reset();
    EXPECT_EQ(Initialize(), PROSPERO_OK);
}

TEST_F(NpTest, Contexts) {
    const auto create = [&](s32 user_id, u32 label, u64 options = 0) {
        return sceNpUniversalDataSystemCreateContext(&context, user_id, label, options);
    };
    context = 77;
    EXPECT_EQ(sceNpUniversalDataSystemCreateContext(nullptr, user, 0, 0),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(create(-1, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_USER);
    EXPECT_EQ(create(user, 100), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_NP_SERVICE_LABEL);
    EXPECT_EQ(create(user, 0, 1), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(create(0x1234, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_USER);
    EXPECT_EQ(create(other_user, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_USER_NOT_LOGGED_IN);
    EXPECT_EQ(context, 77) << "left as it was";

    std::vector<s32> contexts;
    for (size_t i = 0; i < UDS_CONTEXT_MAX_COUNT; i++) {
        ASSERT_EQ(create(user, 99), PROSPERO_OK);
        EXPECT_GT(context, 0);
        EXPECT_EQ(std::ranges::count(contexts, context), 0);
        contexts.push_back(context);
    }
    EXPECT_EQ(create(user, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_CONTEXT_EXCEEDS_MAX);
    Reset();
    EXPECT_EQ(create(user, 0), PROSPERO_OK);
}

TEST_F(NpTest, Registering) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    ASSERT_EQ(sceNpUniversalDataSystemCreateContext(&context, user, 0, 0), PROSPERO_OK);
    ASSERT_EQ(sceNpUniversalDataSystemCreateHandle(&handle), PROSPERO_OK);
    Create();
    EXPECT_EQ(Post(), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_REGISTERED);

    constexpr auto Do = sceNpUniversalDataSystemRegisterContext;
    EXPECT_EQ(Do(-1, -1, 1), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(Do(context, -1, 1), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Do(context, handle, 1), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    // The one isn't the other.
    EXPECT_EQ(Do(context, context, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Do(handle, handle, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(Do(context, handle, 0), PROSPERO_OK);
    EXPECT_EQ(Do(context, handle, 0), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_ALREADY_REGISTERED);
    EXPECT_EQ(Post(), PROSPERO_OK);
}

TEST_F(NpTest, Handles) {
    EXPECT_EQ(sceNpUniversalDataSystemCreateHandle(nullptr),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    std::vector<s32> handles;
    for (size_t i = 0; i < UDS_HANDLE_MAX_COUNT; i++) {
        ASSERT_EQ(sceNpUniversalDataSystemCreateHandle(&handle), PROSPERO_OK);
        EXPECT_GT(handle, 0);
        EXPECT_EQ(std::ranges::count(handles, handle), 0);
        handles.push_back(handle);
    }
    EXPECT_EQ(sceNpUniversalDataSystemCreateHandle(&handle),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_HANDLE_EXCEEDS_MAX);
    EXPECT_EQ(handle, -1);
    EXPECT_EQ(sceNpUniversalDataSystemDestroyHandle(handles[3]), PROSPERO_OK);
    EXPECT_EQ(sceNpUniversalDataSystemDestroyHandle(handles[3]),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
    EXPECT_EQ(sceNpUniversalDataSystemDestroyHandle(-1),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
    EXPECT_EQ(sceNpUniversalDataSystemCreateHandle(&handle), PROSPERO_OK);
    Reset();
    EXPECT_EQ(sceNpUniversalDataSystemDestroyHandle(handle),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
}

TEST_F(NpTest, CreatingEvents) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    const auto create = [&](const char* name, const Object* from = nullptr) {
        return sceNpUniversalDataSystemCreateEvent(name, from, &event, &properties);
    };
    EXPECT_EQ(create(nullptr), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT_NAME);
    EXPECT_EQ(create(""), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT_NAME);
    for (const char* text : BAD_TEXTS) {
        EXPECT_EQ(create(text), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT_NAME) << text;
    }
    EXPECT_EQ(sceNpUniversalDataSystemCreateEvent("event", nullptr, nullptr, &properties),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(create("event", reinterpret_cast<const Object*>(this)),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT_PROPERTY_VALUE);
    EXPECT_EQ(event, nullptr);
    for (const char* text : GOOD_TEXTS) {
        EXPECT_EQ(create(text), PROSPERO_OK) << text;
    }

    // One made from another's properties has its own, and may not ask for them.
    ASSERT_EQ(create("event"), PROSPERO_OK);
    Array* array = nullptr;
    ASSERT_EQ(SetInt32(properties, "number", -5), PROSPERO_OK);
    ASSERT_EQ(SetArray(properties, "array", nullptr, &array), PROSPERO_OK);
    ASSERT_EQ(AddString(array, "text"), PROSPERO_OK);
    Event* copy = nullptr;
    ASSERT_EQ(sceNpUniversalDataSystemCreateEvent("copy", properties, &copy, nullptr), PROSPERO_OK);
    ASSERT_NE(copy, event);
    ASSERT_EQ(AddString(array, "more"), PROSPERO_OK);
    ASSERT_EQ(sceNpUniversalDataSystemDestroyEvent(event), PROSPERO_OK);
    EXPECT_EQ(EventProperties(copy), R"({"number":-5,"array":["text"]})");

    // Nothing's left of the first.
    EXPECT_EQ(sceNpUniversalDataSystemDestroyEvent(event),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT);
    EXPECT_EQ(EventProperties(event), "");
    EXPECT_EQ(SetInt32(properties, "number", 1),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_OBJECT);
    EXPECT_EQ(AddString(array, "text"), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARRAY);
    EXPECT_EQ(sceNpUniversalDataSystemDestroyEvent(nullptr), PROSPERO_OK);
}

TEST_F(NpTest, Properties) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    Create();
    Array* array = nullptr;
    EXPECT_EQ(SetString(nullptr, nullptr, nullptr),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_OBJECT);
    EXPECT_EQ(SetInt32(nullptr, nullptr, 0),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_OBJECT);
    EXPECT_EQ(SetArray(nullptr, nullptr, nullptr, &array),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_OBJECT);
    for (const char* key : {static_cast<const char*>(nullptr), "", "\xFF"}) {
        constexpr s32 error = PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_KEY;
        EXPECT_EQ(SetString(properties, key, nullptr), error);
        EXPECT_EQ(SetInt32(properties, key, 0), error);
        EXPECT_EQ(SetArray(properties, key, nullptr, &array), error);
    }
    EXPECT_EQ(SetString(properties, "key", nullptr),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE);
    EXPECT_EQ(SetArray(properties, "key", reinterpret_cast<const Array*>(this), &array),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE);
    EXPECT_EQ(array, nullptr);
    EXPECT_EQ(EventProperties(event), "{}");

    ASSERT_EQ(SetArray(properties, "array", nullptr, &array), PROSPERO_OK);
    EXPECT_EQ(AddString(nullptr, nullptr), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARRAY);
    EXPECT_EQ(AddString(array, nullptr), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE);
    for (const char* text : BAD_TEXTS) {
        EXPECT_EQ(SetString(properties, "key", text),
                  PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE);
        EXPECT_EQ(AddString(array, text), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE);
    }
    // A value may be empty, where a name may not.
    EXPECT_EQ(AddString(array, ""), PROSPERO_OK);
    EXPECT_EQ(SetString(properties, "text", ""), PROSPERO_OK);
    EXPECT_EQ(SetInt32(properties, "number", 1), PROSPERO_OK);
    EXPECT_EQ(EventProperties(event), R"({"array":[""],"text":"","number":1})");
    // Set again, it's replaced where it was.
    EXPECT_EQ(SetInt32(properties, "text", 2), PROSPERO_OK);
    EXPECT_EQ(EventProperties(event), R"({"array":[""],"text":2,"number":1})");

    // The other numbers, in an event of their own.
    Event* others = nullptr;
    Object* other_properties = nullptr;
    ASSERT_EQ(sceNpUniversalDataSystemCreateEvent("others", nullptr, &others, &other_properties),
              PROSPERO_OK);
    EXPECT_EQ(SetInt32(other_properties, "a", -1), PROSPERO_OK);
    EXPECT_EQ(SetUInt32(other_properties, "b", 0xFFFFFFFF), PROSPERO_OK);
    EXPECT_EQ(SetInt64(other_properties, "c", -0x7FFFFFFFFFFFFFFF), PROSPERO_OK);
    EXPECT_EQ(SetUInt64(other_properties, "d", 0xFFFFFFFFFFFFFFFF), PROSPERO_OK);
    EXPECT_EQ(EventProperties(others),
              R"({"a":-1,"b":4294967295,"c":-9223372036854775807,"d":18446744073709551615})");

    // An array that's given is copied, also in the place of itself.
    Array* again = nullptr;
    EXPECT_EQ(SetArray(properties, "array", array, &again), PROSPERO_OK);
    EXPECT_EQ(AddString(array, "x"), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARRAY);
    EXPECT_EQ(SetArray(properties, "copy", again, nullptr), PROSPERO_OK);
    EXPECT_EQ(AddString(again, "x"), PROSPERO_OK);
    EXPECT_EQ(EventProperties(event), R"({"array":["","x"],"text":2,"number":1,"copy":[""]})");
    // What the library lets through and JSON doesn't, an overlong form, can be logged.
    EXPECT_EQ(SetString(properties, "text", "\xE0\x80\x80"), PROSPERO_OK);
    EXPECT_NE(EventProperties(event), "");
}

TEST_F(NpTest, Posting) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    Register();
    Create();
    const auto post = sceNpUniversalDataSystemPostEvent;
    const auto* none = reinterpret_cast<const Event*>(this);
    EXPECT_EQ(post(-1, -1, nullptr, 2), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(post(context, -1, nullptr, 2),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
    EXPECT_EQ(post(context, handle, nullptr, 2),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT);
    EXPECT_EQ(post(context, handle, none, 0),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_EVENT);
    EXPECT_EQ(post(context, context, event, 2),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(post(handle, context, event, 0),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_HANDLE);
    EXPECT_EQ(post(handle, handle, event, 0),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(Post(1), PROSPERO_OK);
    EXPECT_EQ(Post(), PROSPERO_OK) << "again";

    UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(1));
    EXPECT_EQ(Post(), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_USER_NOT_LOGGED_IN);
}

// An event is at most 20 KB as MessagePack.
TEST_F(NpTest, EventSize) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    Register();
    constexpr s32 too_big = PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_EXCEEDS_EVENT_DATA_SIZE_LIMIT;
    // A map of two, "eventName", "event", "properties" and a map.
    constexpr u64 empty = 1 + 10 + 6 + 11 + 1;
    // What's left once a text with a one letter key takes the rest: its key and its size.
    constexpr u64 text = 2 + 3;
    const auto fits = [&](u64 others) {
        const std::string longest(UDS_EVENT_DATA_SIZE_MAX - empty - text - others, 'x');
        EXPECT_EQ(SetString(properties, "z", (longest + 'x').c_str()), PROSPERO_OK);
        EXPECT_EQ(Post(), too_big) << others;
        Event* copy = nullptr;
        EXPECT_EQ(sceNpUniversalDataSystemCreateEvent("event", properties, &copy, nullptr),
                  too_big);
        EXPECT_EQ(copy, nullptr);
        EXPECT_EQ(SetString(properties, "z", longest.c_str()), PROSPERO_OK);
        EXPECT_EQ(Post(), PROSPERO_OK) << others;
        EXPECT_EQ(sceNpUniversalDataSystemCreateEvent("event", properties, &copy, nullptr),
                  PROSPERO_OK);
    };
    Create();
    fits(0);

    const std::pair<s64, u64> numbers[] = {{0, 1},
                                           {127, 1},
                                           {128, 2},
                                           {255, 2},
                                           {256, 3},
                                           {65535, 3},
                                           {65536, 5},
                                           {-32, 1},
                                           {-33, 2},
                                           {-128, 2},
                                           {-129, 3},
                                           {-32768, 3},
                                           {-32769, 5},
                                           {0xFFFFFFFF, 5},
                                           {0x100000000, 9},
                                           {-0x80000000LL, 5},
                                           {-0x80000001LL, 9}};
    for (const auto& [number, size] : numbers) {
        ASSERT_EQ(SetInt64(properties, "n", number), PROSPERO_OK);
        fits(2 + size);
    }
    for (const auto& [length, size] : {std::pair<u64, u64>{31, 1}, {32, 2}, {255, 2}, {256, 3}}) {
        ASSERT_EQ(SetString(properties, "n", std::string(length, 'y').c_str()), PROSPERO_OK);
        fits(2 + size + length);
    }
    Array* array = nullptr;
    ASSERT_EQ(SetArray(properties, "n", nullptr, &array), PROSPERO_OK);
    for (u64 count = 1; count <= 16; count++) {
        ASSERT_EQ(AddString(array, "yy"), PROSPERO_OK);
        fits(2 + (count < 16 ? 1 : 3) + count * 3);
    }
    // With the array and the text, 15 values, then 16.
    for (char key = 'a'; key < 'a' + 13; key++) {
        ASSERT_EQ(SetInt32(properties, std::string(1, key).c_str(), 0), PROSPERO_OK);
    }
    fits(2 + 3 + 16 * 3 + 13 * 3);
    ASSERT_EQ(SetInt32(properties, "o", 0), PROSPERO_OK);
    fits(2 + 3 + 16 * 3 + 14 * 3 + 2);
}

TEST_F(NpTest, Trophies) {
    const auto create = [&](s32 user_id, u32 label, u64 options = 0) {
        return Trophy2::sceNpTrophy2CreateContext(&context, user_id, label, options);
    };
    context = 77;
    EXPECT_EQ(Trophy2::sceNpTrophy2CreateContext(nullptr, user, 0, 0),
              PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(create(-1, 100, 1), PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(create(-1, 100), PROSPERO_NP_TROPHY2_ERROR_INVALID_USER_ID);
    EXPECT_EQ(create(user, 100), PROSPERO_NP_TROPHY2_ERROR_INVALID_NP_SERVICE_LABEL);
    EXPECT_EQ(context, 77) << "left as it was";
    EXPECT_EQ(create(0x1234, 0), PROSPERO_NP_TROPHY2_ERROR_USER_NOT_FOUND);
    EXPECT_EQ(context, -1);
    EXPECT_EQ(create(other_user, 0), PROSPERO_NP_TROPHY2_ERROR_USER_NOT_LOGGED_IN);
    for (u32 i = 0; i < Trophy2::TROPHY2_CONTEXT_MAX_COUNT; i++) {
        ASSERT_EQ(create(user, 99 - i), PROSPERO_OK);
        EXPECT_EQ(context, static_cast<s32>(i + 1));
    }
    EXPECT_EQ(create(user, 99), PROSPERO_NP_TROPHY2_ERROR_CONTEXT_ALREADY_EXISTS);
    EXPECT_EQ(context, -1);
    EXPECT_EQ(create(user, 0), PROSPERO_NP_TROPHY2_ERROR_CONTEXT_EXCEEDS_MAX);

    EXPECT_EQ(Trophy2::sceNpTrophy2RegisterUnlockCallback(OnUnlock, this), PROSPERO_OK);
    EXPECT_EQ(Trophy2::sceNpTrophy2RegisterUnlockCallback(nullptr, nullptr),
              PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(Trophy2::GetUnlockCallback().function, OnUnlock);
    EXPECT_EQ(Trophy2::GetUnlockCallback().userdata, this);

    // Room for another, with an id of its own.
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyContext(-1), PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyContext(3), PROSPERO_OK);
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyContext(3), PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(create(user, 97), PROSPERO_OK);
    EXPECT_EQ(context, 9);

    Trophy2::Reset();
    EXPECT_EQ(Trophy2::GetUnlockCallback().function, nullptr);
    EXPECT_EQ(create(user, 99), PROSPERO_OK);
}

TEST_F(NpTest, TrophyHandles) {
    s32 handle = 77;
    EXPECT_EQ(Trophy2::sceNpTrophy2CreateHandle(nullptr),
              PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT);
    for (s32 i = 1; i <= 4; i++) {
        ASSERT_EQ(Trophy2::sceNpTrophy2CreateHandle(&handle), PROSPERO_OK);
        EXPECT_EQ(handle, i);
    }
    EXPECT_EQ(Trophy2::sceNpTrophy2CreateHandle(&handle),
              PROSPERO_NP_TROPHY2_ERROR_HANDLE_EXCEEDS_MAX);
    EXPECT_EQ(handle, -1);
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyHandle(-1), PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyHandle(2), PROSPERO_OK);
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyHandle(2), PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Trophy2::sceNpTrophy2CreateHandle(&handle), PROSPERO_OK);
    EXPECT_EQ(handle, 5);
    Trophy2::Reset();
    EXPECT_EQ(Trophy2::sceNpTrophy2DestroyHandle(5), PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Trophy2::sceNpTrophy2CreateHandle(&handle), PROSPERO_OK);
    EXPECT_EQ(handle, 1);
}

TEST_F(NpTest, GameIntents) {
    using namespace GameIntent;
    GameIntent::Reset();
    auto info = std::make_unique<ProsperoNpGameIntentInfo>();
    info->size = sizeof(*info);
    char value[8];
    const auto get = [&](const char* json, const char* key, u64 size = sizeof(value)) {
        std::memset(value, 'x', sizeof(value));
        std::strcpy(info->intent_data.data, json);
        return sceNpGameIntentGetPropertyValueString(&info->intent_data, key, value, size);
    };
    constexpr s32 NOT = PROSPERO_NP_GAME_INTENT_ERROR_NOT_INITIALIZED;
    constexpr s32 BAD = PROSPERO_NP_GAME_INTENT_ERROR_INVALID_ARGUMENT;
    constexpr s32 NONE = PROSPERO_NP_GAME_INTENT_ERROR_VALUE_NOT_FOUND;
    EXPECT_EQ(sceNpGameIntentReceiveIntent(info.get()), NOT);
    EXPECT_EQ(get("{}", "a"), NOT);
    EXPECT_EQ(sceNpGameIntentTerminate(), NOT);

    ProsperoNpGameIntentInitParam param{};
    EXPECT_EQ(sceNpGameIntentInitialize(nullptr), BAD);
    EXPECT_EQ(sceNpGameIntentInitialize(&param), BAD);
    param.size = sizeof(param);
    EXPECT_EQ(sceNpGameIntentInitialize(&param), PROSPERO_OK);
    EXPECT_EQ(sceNpGameIntentInitialize(nullptr),
              PROSPERO_NP_GAME_INTENT_ERROR_ALREADY_INITIALIZED);

    EXPECT_EQ(sceNpGameIntentReceiveIntent(info.get()),
              PROSPERO_NP_GAME_INTENT_ERROR_INTENT_NOT_FOUND);
    EXPECT_EQ(sceNpGameIntentReceiveIntent(nullptr), BAD);
    info->size--;
    EXPECT_EQ(sceNpGameIntentReceiveIntent(info.get()), BAD);

    constexpr const char* JSON = R"({"id":"seven77","n":1,"e":"","o":{"in":"x"}})";
    EXPECT_EQ(get(JSON, "id"), PROSPERO_OK);
    EXPECT_STREQ(value, "seven77");
    // It has no room for the null.
    EXPECT_EQ(get(JSON, "id", 7), PROSPERO_NP_GAME_INTENT_ERROR_INSUFFICIENT_BUFFER);
    EXPECT_EQ(value[0], 0);
    EXPECT_EQ(value[7], 'x');
    for (const char* key : {"n", "e", "o", "in", "other"}) {
        EXPECT_EQ(get(JSON, key), NONE) << key;
    }
    EXPECT_EQ(get("[1]", "id"), NONE);
    EXPECT_EQ(get("{\"id\":", "id"), PROSPERO_NP_GAME_INTENT_ERROR_UNKNOWN);
    EXPECT_EQ(get(JSON, ""), BAD);
    EXPECT_EQ(get(JSON, nullptr), BAD);
    EXPECT_EQ(get(JSON, "id", 0), BAD);
    EXPECT_EQ(sceNpGameIntentGetPropertyValueString(nullptr, "id", value, 8), BAD);
    EXPECT_EQ(sceNpGameIntentGetPropertyValueString(&info->intent_data, "id", nullptr, 8), BAD);

    EXPECT_EQ(sceNpGameIntentTerminate(), PROSPERO_OK);
    EXPECT_EQ(sceNpGameIntentTerminate(), NOT);
    EXPECT_EQ(sceNpGameIntentInitialize(&param), PROSPERO_OK);
    GameIntent::Reset();
    EXPECT_EQ(sceNpGameIntentTerminate(), NOT);
}

TEST_F(NpTest, ObjectsInArrays) {
    Object* object = nullptr;
    EXPECT_EQ(AddObject(nullptr, nullptr, &object),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    Create();
    Array* array = nullptr;
    ASSERT_EQ(SetArray(properties, "a", nullptr, &array), PROSPERO_OK);
    EXPECT_EQ(AddObject(nullptr, nullptr, &object),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_ARRAY);
    EXPECT_EQ(AddObject(array, reinterpret_cast<Object*>(array), &object),
              PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_VALUE);
    EXPECT_EQ(object, nullptr);

    // Its values are set after it's in, with others added around it.
    ASSERT_EQ(AddObject(array, nullptr, &object), PROSPERO_OK);
    ASSERT_NE(object, nullptr);
    ASSERT_EQ(AddString(array, "text"), PROSPERO_OK);
    ASSERT_EQ(SetString(object, "id", "one"), PROSPERO_OK);
    ASSERT_EQ(SetInt32(object, "n", -5), PROSPERO_OK);
    Array* inner = nullptr;
    ASSERT_EQ(SetArray(object, "in", nullptr, &inner), PROSPERO_OK);
    ASSERT_EQ(AddString(inner, "deep"), PROSPERO_OK);
    // A copy of one, with its own values from then on.
    Object* copy = nullptr;
    ASSERT_EQ(AddObject(array, object, &copy), PROSPERO_OK);
    ASSERT_NE(copy, object);
    ASSERT_EQ(SetString(copy, "id", "two"), PROSPERO_OK);
    ASSERT_EQ(AddObject(array, nullptr, nullptr), PROSPERO_OK);
    constexpr const char* JSON = R"({"a":[{"id":"one","n":-5,"in":["deep"]},"text",)"
                                 R"({"id":"two","n":-5,"in":["deep"]},{}]})";
    EXPECT_EQ(EventProperties(event), JSON);

    // An event made of another's properties has copies of them all.
    Event* second = nullptr;
    ASSERT_EQ(sceNpUniversalDataSystemCreateEvent("event", properties, &second, nullptr),
              PROSPERO_OK);
    EXPECT_EQ(sceNpUniversalDataSystemDestroyEvent(event), PROSPERO_OK);
    EXPECT_EQ(EventProperties(second), JSON);
    EXPECT_EQ(SetInt32(object, "n", 1), PROSPERO_NP_UNIVERSAL_DATA_SYSTEM_ERROR_INVALID_OBJECT)
        << "it went with its event";
}

// The most text that fits beside an object in an array: the object takes its header, and each key
// and value.
TEST_F(NpTest, SizeOfObjectsInArrays) {
    ASSERT_EQ(Initialize(), PROSPERO_OK);
    Register();
    const auto most_text = [&](auto&& add) {
        u64 least = 0;
        u64 most = UDS_EVENT_DATA_SIZE_MAX;
        while (least < most) {
            const u64 middle = (least + most + 1) / 2;
            Create();
            Array* array = nullptr;
            EXPECT_EQ(SetArray(properties, "a", nullptr, &array), PROSPERO_OK);
            add(array);
            EXPECT_EQ(SetString(properties, "t", std::string(middle, 'x').c_str()), PROSPERO_OK);
            const bool fits = Post() == PROSPERO_OK;
            EXPECT_EQ(sceNpUniversalDataSystemDestroyEvent(event), PROSPERO_OK);
            (fits ? least : most) = fits ? middle : middle - 1;
        }
        return least;
    };
    const u64 empty = most_text([](Array*) {});
    EXPECT_EQ(empty - most_text([](Array* array) { AddObject(array, nullptr, nullptr); }), 1u);
    EXPECT_EQ(empty - most_text([](Array* array) {
                  Object* object = nullptr;
                  AddObject(array, nullptr, &object);
                  SetString(object, "key", "value");
              }),
              1u + 4u + 6u);
}

// What Puyo Puyo Tetris 2 asks as it starts.
TEST(AppContentTest, Parameters) {
    using namespace Libraries::AppContent;
    ProsperoAppContentInitParam init{};
    ProsperoAppContentBootParam boot;
    std::memset(&boot, 0x55, sizeof(boot));
    EXPECT_EQ(sceAppContentInitialize(&init, &boot), PROSPERO_OK);
    EXPECT_EQ(boot.attr, 0u);
    EXPECT_EQ(boot.reserved2[31], 0u);
    EXPECT_EQ(sceAppContentInitialize(nullptr, nullptr), PROSPERO_OK);

    SetUserDefinedParams({10, -20, 30, 40});
    constexpr s32 VALUES[] = {3, 10, -20, 30, 40};
    for (u32 id = 0; id < std::size(VALUES); id++) {
        s32 value = 0x55555555;
        EXPECT_EQ(sceAppContentAppParamGetInt(id, &value), PROSPERO_OK);
        EXPECT_EQ(value, VALUES[id]) << id;
    }
    s32 value = 77;
    EXPECT_EQ(sceAppContentAppParamGetInt(5, &value), PROSPERO_APP_CONTENT_ERROR_PARAMETER);
    EXPECT_EQ(value, 77);
    EXPECT_EQ(sceAppContentAppParamGetInt(0, nullptr), PROSPERO_APP_CONTENT_ERROR_PARAMETER);
    SetUserDefinedParams({});
}

// What A Game About Digging A Hole keeps its settings in.
TEST(AppContentTest, DataFolders) {
    using namespace Libraries::AppContent;
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto root = std::filesystem::path{testing::TempDir()} / "shadps5_app_content";
    std::filesystem::remove_all(root);
    ProsperoAppContentMountPoint point{"/none"};
    EXPECT_EQ(sceAppContentTemporaryDataMount2(0, &point), PROSPERO_APP_CONTENT_ERROR_INTERNAL);
    EXPECT_STREQ(point.data, "/none");

    SetDataFolders(root / "download", root / "temp");
    EXPECT_TRUE(mnt->IsDirectory("/download0"));
    EXPECT_FALSE(mnt->Exists("/temp0"));
    bool read_only = true;
    EXPECT_EQ(mnt->GetHostPath("/download0/a.ini", &read_only), root / "download" / "a.ini");
    EXPECT_FALSE(read_only);

    EXPECT_EQ(sceAppContentTemporaryDataMount2(0, nullptr), PROSPERO_APP_CONTENT_ERROR_PARAMETER);
    EXPECT_EQ(sceAppContentTemporaryDataMount2(0, &point), PROSPERO_OK);
    EXPECT_STREQ(point.data, "/temp0");
    EXPECT_TRUE(mnt->IsDirectory("/temp0"));
    // Formatting it leaves the download data alone.
    std::ofstream{root / "temp" / "kept"} << 1;
    std::ofstream{root / "download" / "kept"} << 1;
    EXPECT_EQ(sceAppContentTemporaryDataMount2(0, &point), PROSPERO_OK);
    EXPECT_TRUE(std::filesystem::exists(root / "temp" / "kept"));
    EXPECT_EQ(
        sceAppContentTemporaryDataMount2(PROSPERO_APP_CONTENT_TEMPORARY_DATA_OPTION_FORMAT, &point),
        PROSPERO_OK);
    EXPECT_FALSE(std::filesystem::exists(root / "temp" / "kept"));
    EXPECT_TRUE(mnt->IsDirectory("/temp0"));
    EXPECT_TRUE(std::filesystem::exists(root / "download" / "kept"));

    u64 space = 0;
    EXPECT_EQ(sceAppContentDownloadDataGetAvailableSpaceKb(&point, &space), PROSPERO_OK);
    EXPECT_EQ(space, 1048576u);
    EXPECT_EQ(sceAppContentTemporaryDataGetAvailableSpaceKb(&point, nullptr),
              PROSPERO_APP_CONTENT_ERROR_PARAMETER);
    mnt->UnmountAll();
    std::filesystem::remove_all(root);
}

TEST(EntitlementTest, NoAdditionalContent) {
    using namespace Libraries::Np::NpEntitlementAccess;
    constexpr s32 BAD = PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER;
    ProsperoNpEntitlementAccessInitParam init{};
    ProsperoNpEntitlementAccessBootParam boot;
    std::memset(&boot, 0x55, sizeof(boot));
    EXPECT_EQ(sceNpEntitlementAccessInitialize(nullptr, &boot), BAD);
    EXPECT_EQ(sceNpEntitlementAccessInitialize(&init, nullptr), BAD);
    EXPECT_EQ(sceNpEntitlementAccessInitialize(&init, &boot), PROSPERO_OK);
    EXPECT_EQ(boot.reserved[31], 0u);

    ProsperoNpEntitlementAccessAddcontEntitlementInfo list[2]{};
    u32 count = 77;
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoList(0, list, 2, &count), PROSPERO_OK);
    EXPECT_EQ(count, 0u);
    count = 77;
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoList(0, nullptr, 0, &count),
              PROSPERO_OK);
    EXPECT_EQ(count, 0u);
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoList(0, list, 2, nullptr), BAD);

    // Dead Cells asks for each of its own by name.
    const ProsperoNpUnifiedEntitlementLabel label{.data = "DEADCELLSDLC0001"};
    ProsperoNpEntitlementAccessAddcontEntitlementInfo info;
    std::memset(&info, 0x55, sizeof(info));
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfo(0, nullptr, &info), BAD);
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfo(0, &label, nullptr), BAD);
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfo(0, &label, &info),
              PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_NO_ENTITLEMENT);
    EXPECT_EQ(info.download_status, 0u);
}

// Additional content as shadLauncher5 installs it: a folder for each, in the game's.
class AddcontTest : public testing::Test {
protected:
    using Label = Libraries::Np::NpEntitlementAccess::ProsperoNpUnifiedEntitlementLabel;
    using MountPoint = Libraries::AppContent::ProsperoAppContentMountPoint;

    void SetUp() override {
        std::filesystem::remove_all(root);
        Add("b", "UP0000-PPSA01234_00-LICENSEONLY00001");
        Add("a", "UP0000-PPSA01234_00-WITHFILES0000001");
        std::ofstream{root / "a" / "data.bin"} << "data";
        // Not usable: the same one again, no param.json, and no label.
        Add("c", "UP0000-PPSA01234_00-WITHFILES0000001");
        std::filesystem::create_directories(root / "d");
        Add("e", "UP0000-PPSA01234_00");
        std::ofstream{root / "file.txt"} << 1;
        Libraries::AppContent::LoadAddcont(root);
    }
    void TearDown() override {
        Libraries::AppContent::ResetAddcont();
        std::filesystem::remove_all(root);
    }
    void Add(const std::string& folder, const std::string& content_id) {
        std::filesystem::create_directories(root / folder / "sce_sys");
        std::ofstream{root / folder / "sce_sys" / "param.json"} << "{\"contentId\":\"" << content_id
                                                                << "\"}";
    }

    const std::filesystem::path root =
        std::filesystem::path{testing::TempDir()} / "shadps5_addcont" / "PPSA01234";
    const Label files{.data = "WITHFILES0000001"};
    const Label license{.data = "LICENSEONLY00001"};
    const Label missing{.data = "MISSING000000001"};
    Core::FileSys::MntPoints* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
};

TEST_F(AddcontTest, Entitlements) {
    using namespace Libraries::Np::NpEntitlementAccess;
    std::array<ProsperoNpEntitlementAccessAddcontEntitlementInfo, 3> list{};
    u32 count = 0;
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoList(0, nullptr, 0, &count),
              PROSPERO_OK);
    EXPECT_EQ(count, 2u);
    // Less room than there are.
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoList(0, list.data(), 1, &count),
              PROSPERO_OK);
    EXPECT_EQ(count, 2u);
    EXPECT_STREQ(list[0].entitlement_label.data, files.data);
    EXPECT_STREQ(list[1].entitlement_label.data, "");
    EXPECT_EQ(
        sceNpEntitlementAccessGetAddcontEntitlementInfoListIndividual(1, 0, list.data(), 3, &count),
        PROSPERO_OK);
    EXPECT_EQ(count, 2u);
    EXPECT_EQ(list[0].package_type, 2u);
    EXPECT_EQ(list[0].download_status, 4u);
    EXPECT_STREQ(list[1].entitlement_label.data, license.data);
    EXPECT_EQ(list[1].package_type, 3u);
    EXPECT_EQ(list[1].download_status, 0u);
    EXPECT_STREQ(list[2].entitlement_label.data, "");
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoList(1, list.data(), 3, &count),
              PROSPERO_OK);
    EXPECT_EQ(count, 0u) << "another service's";

    ProsperoNpEntitlementAccessAddcontEntitlementInfo info{};
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfo(0, &license, &info), PROSPERO_OK);
    EXPECT_STREQ(info.entitlement_label.data, license.data);
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoIndividual(1, 0, &files, &info),
              PROSPERO_OK);
    EXPECT_EQ(info.package_type, 2u);
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfoIndividual(-1, 0, &files, &info),
              PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_PARAMETER);
    constexpr s32 NOT_THERE = PROSPERO_NP_ENTITLEMENT_ACCESS_ERROR_NO_ENTITLEMENT;
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfo(0, &missing, &info), NOT_THERE);
    EXPECT_EQ(sceNpEntitlementAccessGetAddcontEntitlementInfo(1, &files, &info), NOT_THERE);
    ProsperoNpEntitlementAccessEntitlementKey key{};
    EXPECT_EQ(sceNpEntitlementAccessGetEntitlementKey(0, &files, &key), NOT_THERE);
}

TEST_F(AddcontTest, Mount) {
    using namespace Libraries::AppContent;
    std::array<ProsperoAppContentAddcontInfo, 2> list{};
    u32 count = 0;
    EXPECT_EQ(sceAppContentGetAddcontInfoList(0, nullptr, 0, nullptr),
              PROSPERO_APP_CONTENT_ERROR_PARAMETER);
    EXPECT_EQ(sceAppContentGetAddcontInfoList(0, nullptr, 0, &count), PROSPERO_OK);
    EXPECT_EQ(count, 2u);
    EXPECT_EQ(sceAppContentGetAddcontInfoList(0, list.data(), 2, nullptr), PROSPERO_OK);
    EXPECT_EQ(list[0].status, 4u);
    EXPECT_EQ(list[1].status, 0u);
    ProsperoAppContentAddcontInfo info{};
    EXPECT_EQ(sceAppContentGetAddcontInfo(0, &files, &info), PROSPERO_OK);
    EXPECT_STREQ(info.entitlement_label.data, files.data);
    EXPECT_EQ(sceAppContentGetAddcontInfo(0, &missing, &info),
              PROSPERO_APP_CONTENT_ERROR_DRM_NO_ENTITLEMENT);

    MountPoint point{"/none"};
    EXPECT_EQ(sceAppContentAddcontMount(0, nullptr, &point), PROSPERO_APP_CONTENT_ERROR_PARAMETER);
    EXPECT_EQ(sceAppContentAddcontMount(0, &missing, &point), PROSPERO_APP_CONTENT_ERROR_NOT_FOUND);
    EXPECT_EQ(sceAppContentAddcontMount(0, &license, &point), PROSPERO_APP_CONTENT_ERROR_NOT_FOUND);
    EXPECT_STREQ(point.data, "/none");
    EXPECT_EQ(sceAppContentAddcontUnmount(&point), PROSPERO_APP_CONTENT_ERROR_NOT_MOUNTED);

    ASSERT_EQ(sceAppContentAddcontMount(0, &files, &point), PROSPERO_OK);
    EXPECT_STREQ(point.data, "/addcont0");
    const auto data = mnt->ReadFile("/addcont0/data.bin");
    ASSERT_TRUE(data);
    EXPECT_EQ(std::string(data->begin(), data->end()), "data");
    EXPECT_EQ(mnt->Open("/addcont0/data.bin", true), nullptr) << "it's read-only";
    EXPECT_EQ(sceAppContentAddcontMount(0, &files, &point), PROSPERO_OK) << "again";
    EXPECT_EQ(sceAppContentAddcontUnmount(&point), PROSPERO_OK);
    EXPECT_FALSE(mnt->Exists("/addcont0"));
    EXPECT_EQ(sceAppContentAddcontUnmount(&point), PROSPERO_APP_CONTENT_ERROR_NOT_MOUNTED);

    // The next game has none of it.
    ASSERT_EQ(sceAppContentAddcontMount(0, &files, &point), PROSPERO_OK);
    LoadAddcont(root / "nothing");
    EXPECT_FALSE(mnt->Exists("/addcont0"));
    EXPECT_TRUE(GetAddcont().empty());

    // It went while the game ran.
    LoadAddcont(root);
    std::filesystem::remove_all(root / "a");
    EXPECT_EQ(sceAppContentAddcontMount(0, &files, &point), PROSPERO_APP_CONTENT_ERROR_NOT_FOUND);
}

// By the NIDs the games ask for them by, from the modules they name.
TEST_F(NpTest, Exports) {
    Libraries::HleModuleRegistry registry;
    Libraries::InitHLELibs(registry);
    const auto find = [&](std::string_view name, std::string_view nid,
                          std::string_view own_name = {}) -> u64 {
        const auto* module = registry.FindModule(std::string(name) + ".prx");
        if (module == nullptr || module->libraries.size() != 1 ||
            module->libraries.front().name != name ||
            module->libraries.front().module != (own_name.empty() ? name : own_name)) {
            return 0;
        }
        const auto& exports = module->libraries.front().exports;
        const auto it = std::ranges::find_if(
            exports, [&](const auto& entry) { return std::string_view{entry.nid} == nid; });
        return it != exports.end() ? it->address : 0;
    };
    const auto uds = [&](std::string_view nid) { return find("libSceNpUniversalDataSystem", nid); };
    EXPECT_EQ(uds("sjaobBgqeB4"), HleFunctionAddress<&sceNpUniversalDataSystemInitialize>());
    EXPECT_EQ(uds("5zBnau1uIEo"), HleFunctionAddress<&sceNpUniversalDataSystemCreateContext>());
    EXPECT_EQ(uds("tpFJ8LIKvPw"), HleFunctionAddress<&sceNpUniversalDataSystemRegisterContext>());
    EXPECT_EQ(uds("hT0IAEvN+M0"), HleFunctionAddress<&sceNpUniversalDataSystemCreateHandle>());
    EXPECT_EQ(uds("AUIHb7jUX3I"), HleFunctionAddress<&sceNpUniversalDataSystemDestroyHandle>());
    EXPECT_EQ(uds("p+GcLqwpL9M"), HleFunctionAddress<&sceNpUniversalDataSystemCreateEvent>());
    EXPECT_EQ(uds("wG+84pnNIuo"), HleFunctionAddress<&sceNpUniversalDataSystemDestroyEvent>());
    EXPECT_EQ(uds("MfDb+4Nln64"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyObjectSetString>());
    EXPECT_EQ(uds("YE4dbtbz6OE"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyObjectSetInt32>());
    EXPECT_EQ(uds("AzD4irAcKE4"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyObjectSetUInt32>());
    EXPECT_EQ(uds("56QLTqx911s"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyObjectSetInt64>());
    EXPECT_EQ(uds("xvsP5Yz6FmY"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyObjectSetUInt64>());
    EXPECT_EQ(uds("Wxbg5x3pTXA"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyObjectSetArray>());
    EXPECT_EQ(uds("4llLk7YJRTE"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyArraySetString>());
    EXPECT_EQ(uds("CzkKf7ahIyU"), HleFunctionAddress<&sceNpUniversalDataSystemPostEvent>());
    const auto intent = [&](std::string_view nid) { return find("libSceNpGameIntent", nid); };
    EXPECT_EQ(intent("m87BHxt-H60"), HleFunctionAddress<&GameIntent::sceNpGameIntentInitialize>());
    EXPECT_EQ(intent("jEIXUAr9XE8"),
              HleFunctionAddress<&GameIntent::sceNpGameIntentReceiveIntent>());
    EXPECT_EQ(intent("rPl0INNc-M8"),
              HleFunctionAddress<&GameIntent::sceNpGameIntentGetPropertyValueString>());
    EXPECT_EQ(find("libSceNpTrophy2", "Bagshr7OQ6Q"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2CreateContext>());
    EXPECT_EQ(find("libSceNpTrophy2", "sUXGfNMalIo"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2RegisterUnlockCallback>());
    EXPECT_EQ(find("libSceNpTrophy2", "Gz1rmUZpROM"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2CreateHandle>());
    EXPECT_EQ(find("libSceNpTrophy2", "d8P11CI40KE"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2DestroyHandle>());
    EXPECT_EQ(find("libSceNpTrophy2", "sysY2FHYff4"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2DestroyContext>());
    EXPECT_EQ(find("libSceNpTrophy2", "bIDov3wBu5Q"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2RegisterContext>());
    EXPECT_EQ(find("libSceNpTrophy2", "4IzqhhUQ3nk"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2GetGameInfo>());
    EXPECT_EQ(find("libSceNpTrophy2", "EwNylPdWUTM"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2GetTrophyInfo>());
    EXPECT_EQ(find("libSceNpTrophy2", "y3zHpdZO6ME"),
              HleFunctionAddress<&Trophy2::sceNpTrophy2GetTrophyInfoArray>());
    EXPECT_EQ(uds("XY14n3jNIpE"),
              HleFunctionAddress<&sceNpUniversalDataSystemEventPropertyArraySetObject>());
    EXPECT_EQ(find("libSceNpManager", "3Zl8BePTh9Y"),
              HleFunctionAddress<&Libraries::Np::NpManager::sceNpCheckCallback>());
    namespace Entitlement = Libraries::Np::NpEntitlementAccess;
    EXPECT_EQ(find("libSceNpEntitlementAccess", "jO8DM8oyego"),
              HleFunctionAddress<&Entitlement::sceNpEntitlementAccessInitialize>());
    EXPECT_EQ(
        find("libSceNpEntitlementAccess", "TFyU+KFBv54"),
        HleFunctionAddress<&Entitlement::sceNpEntitlementAccessGetAddcontEntitlementInfoList>());
    EXPECT_EQ(find("libSceNpEntitlementAccess", "xddD23+8TfQ"),
              HleFunctionAddress<&Entitlement::sceNpEntitlementAccessGetAddcontEntitlementInfo>());
    // Its own name isn't its library's.
    EXPECT_EQ(find("libSceAppContent", "R9lA82OraNs", "libSceAppContentUtil"),
              HleFunctionAddress<&Libraries::AppContent::sceAppContentInitialize>());
    EXPECT_EQ(find("libSceAppContent", "99b82IKXpH4", "libSceAppContentUtil"),
              HleFunctionAddress<&Libraries::AppContent::sceAppContentAppParamGetInt>());
}
