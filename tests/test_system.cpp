// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <gtest/gtest.h>

#include "core/emulator_settings.h"
#include "core/kernel/dynlib.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "core/libraries/system_service/system_service.h"
#include "core/libraries/system_service/system_service_error.h"

using namespace Libraries;
using SystemService::ProsperoSystemServiceParamId;

namespace {

constexpr s32 UNSET = 0x55555555;

class SystemTest : public ::testing::Test {
protected:
    void SetUp() override {
        EmulatorSettingsImpl::SetInstance(std::make_shared<EmulatorSettingsImpl>());
        SystemService::Reset();
        CommonDialog::Reset();
    }

    void TearDown() override {
        SystemService::Reset();
        CommonDialog::Reset();
        EmulatorSettingsImpl::SetInstance(nullptr);
    }

    static s32 Param(s32 id) {
        s32 value = UNSET;
        EXPECT_EQ(
            SystemService::sceSystemServiceParamGetInt(ProsperoSystemServiceParamId{id}, &value),
            PROSPERO_OK)
            << id;
        return value;
    }
};

} // namespace

TEST_F(SystemTest, NothingHasHappenedToTheGame) {
    // As the game passes it: whatever was on its stack.
    u8 bytes[sizeof(SystemService::ProsperoSystemServiceStatus)];
    std::memset(bytes, 0xFF, sizeof(bytes));
    auto* status = reinterpret_cast<SystemService::ProsperoSystemServiceStatus*>(bytes);
    EXPECT_EQ(SystemService::sceSystemServiceGetStatus(status), PROSPERO_OK);
    // Nothing over the game, and no VR play area's boundary at 6. The reserved bytes too.
    ASSERT_EQ(sizeof(bytes), 136u);
    for (size_t i = 0; i < sizeof(bytes); i++) {
        EXPECT_EQ(bytes[i], 0) << i;
    }
    EXPECT_EQ(SystemService::sceSystemServiceGetStatus(nullptr),
              PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);
    // Nor an event to receive, which isn't written.
    bytes[0] = 0x55;
    EXPECT_EQ(SystemService::sceSystemServiceReceiveEvent(
                  reinterpret_cast<SystemService::ProsperoSystemServiceEvent*>(bytes)),
              PROSPERO_SYSTEM_SERVICE_ERROR_NO_EVENT);
    EXPECT_EQ(bytes[0], 0x55);
}

TEST_F(SystemTest, TheLanguageIsTheSettings) {
    EXPECT_EQ(Param(1), 1);
    EmulatorSettings.SetConsoleLanguage(4);
    EXPECT_EQ(Param(1), 4);
    EXPECT_EQ(Param(400), 4);
}

TEST_F(SystemTest, TheDateAndTimeFormatsAreTheSettings) {
    for (const s32 format : {0, 1, 2}) {
        EmulatorSettings.SetDateFormat(format);
        EXPECT_EQ(Param(2), format);
    }
    for (const s32 format : {0, 1}) {
        EmulatorSettings.SetTimeFormat(format);
        EXPECT_EQ(Param(3), format);
    }
    // The default for one that a game wouldn't know.
    for (const s32 format : {-1, 3}) {
        EmulatorSettings.SetDateFormat(format);
        EmulatorSettings.SetTimeFormat(format);
        EXPECT_EQ(Param(2), 1);
        EXPECT_EQ(Param(3), 1);
    }
}

// A game gets another language in place of one its SDK is older than.
TEST_F(SystemTest, TheLanguagesTheSdkKnows) {
    auto& dynlib = Core::CurProc().p_dynlib;
    const auto language = [&](s32 lang, u32 ps4_sdk, u32 sdk) {
        EmulatorSettings.SetConsoleLanguage(lang);
        dynlib.ps4_sdk_version = ps4_sdk;
        dynlib.sdk_version = sdk;
        // The console's own is as it is.
        EXPECT_EQ(Param(400), lang);
        return Param(1);
    };
    struct Case {
        s32 lang;
        u32 since;
        s32 before;
    };
    for (const auto& [lang, since, before] :
         {Case{21, 0x2000000, 18}, Case{22, 0x2500000, 2}, Case{23, 0x5000000, 18},
          Case{24, 0x5000000, 18}, Case{25, 0x5000000, 18}, Case{26, 0x5000000, 18},
          Case{27, 0x5000000, 1}, Case{28, 0x5000000, 1}, Case{29, 0x5000000, 1}}) {
        EXPECT_EQ(language(lang, since, 0), lang) << lang;
        EXPECT_EQ(language(lang, since - 1, 0x9000000), before) << lang;
    }
    EXPECT_EQ(language(20, 0, 0), 20);
    // Ukrainian is by the PS5's SDK. The second is Dreaming Sarah's.
    EXPECT_EQ(language(30, 0, 0x6000000), 30);
    EXPECT_EQ(language(30, 0x8050001, 0x2000009), 18);
    EXPECT_EQ(language(30, 0x12000000, 0x5FFFFFF), 18);
    dynlib.ps4_sdk_version = 0;
    dynlib.sdk_version = 0;
}

TEST_F(SystemTest, Parameters) {
    const std::map<s32, s32> expected{
        {2, 1}, // DD/MM/YYYY
        {3, 1}, // 24 hours
        // The captions are off, with white text on black in a window that isn't drawn.
        {100, 0},
        {101, 1},
        {102, 2},
        {103, 100},
        {104, 0x020202},
        {105, 0},
        {106, 0},
        {107, 100},
        {108, 0},
        {109, 100},
        {110, 0x020202},
        {111, 0},
        // Accessibility is off, and the screen reader's settings are its middle ones.
        {200, 0},
        {201, 0},
        {202, 0},
        {203, 0},
        {204, 0},
        {205, 0},
        {206, 0},
        {207, 0},
        {208, 0},
        {209, 1},
        {210, 71},
        {211, 1},
        {212, 0},
        {213, 0},
        {300, 0},
    };
    for (const auto& [id, value] : expected) {
        EXPECT_EQ(Param(id), value) << id;
    }
    EXPECT_EQ(
        SystemService::sceSystemServiceParamGetInt(ProsperoSystemServiceParamId::Lang, nullptr),
        PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);
}

// Those it doesn't have, two of the PS4's among them, leave the value as it was.
TEST_F(SystemTest, UnknownParameters) {
    for (const s32 id : {-1, 0, 6, 7, 99, 112, 199, 214, 299, 301, 399, 401, 1000, 9999}) {
        s32 value = UNSET;
        EXPECT_EQ(
            SystemService::sceSystemServiceParamGetInt(ProsperoSystemServiceParamId{id}, &value),
            PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER)
            << id;
        EXPECT_EQ(value, UNSET) << id;
    }
}

#ifndef _WIN32
TEST_F(SystemTest, TimeZoneAndSummertime) {
    const char* old = std::getenv("TZ");
    const std::string saved = old != nullptr ? old : "";
    const auto set = [](const char* zone) {
        setenv("TZ", zone, 1);
        tzset();
    };
    set("EET-2");
    EXPECT_EQ(Param(4), 120);
    EXPECT_EQ(Param(5), 0);
    // West of UTC, by half an hour more than three.
    set("NST3:30");
    EXPECT_EQ(Param(4), -210);
    // Summer time all year: the zone's offset is still the standard one.
    set("EET-2EEST,0/0,J365/25");
    EXPECT_EQ(Param(4), 120);
    EXPECT_EQ(Param(5), 1);
    if (old != nullptr) {
        set(saved.c_str());
    } else {
        unsetenv("TZ");
        tzset();
    }
}
#endif

#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L
TEST_F(SystemTest, TheTimeZoneIsTheSettings) {
    EmulatorSettings.SetTimeZone("Asia/Kolkata");
    EXPECT_EQ(Param(4), 330);
    EXPECT_EQ(Param(5), 0);
    // The same in summer and in winter.
    EmulatorSettings.SetTimeZone("America/New_York");
    EXPECT_EQ(Param(4), -300);
    EmulatorSettings.SetSummertimeAuto(false);
    EXPECT_EQ(Param(4), -300);
    EXPECT_EQ(Param(5), 0);
}

// The time zone of the settings, whatever the host's is.
TEST_F(SystemTest, ConvertsWithTheSettingsTimeZone) {
    using namespace Kernel;
    s64 local = 0;
    s64 utc = 0;
    s32 dst = 0;
    ProsperoKernelTimesec st{};
    const auto expect = [&](s64 time, s32 standard, s32 summer, s32 saving) {
        SCOPED_TRACE(time);
        EXPECT_EQ(sceKernelConvertUtcToLocaltime(time, &local, &st, &dst), PROSPERO_OK);
        EXPECT_EQ(local, time + standard + summer);
        EXPECT_EQ(static_cast<s32>(st.west_sec), standard);
        EXPECT_EQ(static_cast<s32>(st.dst_sec), summer);
        EXPECT_EQ(dst, saving);
        EXPECT_EQ(sceKernelConvertLocaltimeToUtc(local, -1, &utc, &st, &dst), PROSPERO_OK);
        EXPECT_EQ(utc, time);
        EXPECT_EQ(static_cast<s32>(st.dst_sec), summer);
        EXPECT_EQ(dst, saving);
    };
    EmulatorSettings.SetTimeZone("Europe/Athens");
    expect(1700000000, 2 * 3600, 0, 3600);
    expect(1690000000, 2 * 3600, 3600, 3600);
    // One whose summer time is half an hour, in the other half of the year.
    EmulatorSettings.SetTimeZone("Australia/Lord_Howe");
    expect(1700000000, 37800, 1800, 1800);
    expect(1690000000, 37800, 0, 1800);
    // Switched off, summer is as winter.
    EmulatorSettings.SetTimeZone("Europe/Athens");
    EmulatorSettings.SetSummertimeAuto(false);
    expect(1690000000, 2 * 3600, 0, 0);
    ProsperoKernelTimezone tz{};
    EXPECT_EQ(sceKernelGettimezone(&tz), PROSPERO_OK);
    EXPECT_EQ(tz.tz_minuteswest, 120);
    EXPECT_EQ(tz.tz_dsttime, 0);
    // The host's for one that isn't there.
    EmulatorSettings.SetSummertimeAuto(true);
    EmulatorSettings.SetTimeZone("");
    ASSERT_EQ(sceKernelConvertUtcToLocaltime(1690000000, &local, nullptr, nullptr), PROSPERO_OK);
    const s64 host = local;
    EmulatorSettings.SetTimeZone("Europe/Atlantis");
    ASSERT_EQ(sceKernelConvertUtcToLocaltime(1690000000, &local, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(local, host);
}
#endif

TEST_F(SystemTest, TheWholeDisplayIsSafe) {
    SystemService::ProsperoSystemServiceDisplaySafeAreaInfo info{};
    EXPECT_EQ(SystemService::sceSystemServiceGetDisplaySafeAreaInfo(&info), PROSPERO_OK);
    EXPECT_EQ(info.ratio, 1.0f);
    EXPECT_EQ(SystemService::sceSystemServiceGetDisplaySafeAreaInfo(nullptr),
              PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);
}

TEST_F(SystemTest, TheGameHidesItsSplashScreen) {
    EXPECT_TRUE(SystemService::IsSplashVisible());
    EXPECT_EQ(SystemService::sceSystemServiceHideSplashScreen(), PROSPERO_OK);
    EXPECT_FALSE(SystemService::IsSplashVisible());
    // The next game has its own.
    SystemService::Reset();
    EXPECT_TRUE(SystemService::IsSplashVisible());
}

TEST_F(SystemTest, TheDialogsInitializeOnce) {
    EXPECT_EQ(CommonDialog::sceCommonDialogInitialize(), CommonDialog::Error::OK);
    EXPECT_EQ(CommonDialog::sceCommonDialogInitialize(),
              CommonDialog::Error::ALREADY_SYSTEM_INITIALIZED);
    CommonDialog::Reset();
    EXPECT_EQ(CommonDialog::sceCommonDialogInitialize(), CommonDialog::Error::OK);

    // One is used at a time.
    EXPECT_FALSE(CommonDialog::sceCommonDialogIsUsed());
    EXPECT_TRUE(CommonDialog::Use());
    EXPECT_FALSE(CommonDialog::Use());
    EXPECT_TRUE(CommonDialog::sceCommonDialogIsUsed());
    CommonDialog::StopUsing();
    EXPECT_TRUE(CommonDialog::Use());
    CommonDialog::SetOpen(true);
    CommonDialog::Reset();
    EXPECT_FALSE(CommonDialog::sceCommonDialogIsUsed());
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_FALSE(CommonDialog::IsInitialized());
}

TEST_F(SystemTest, TheConsolesName) {
    using SystemService::sceSystemServiceParamGetString;
    constexpr auto name = ProsperoSystemServiceParamId::SystemName;
    constexpr s32 BAD = PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER;
    char buf[70];
    std::memset(buf, 0x55, sizeof(buf));
    EXPECT_EQ(sceSystemServiceParamGetString(name, nullptr, 65), BAD);
    EXPECT_EQ(sceSystemServiceParamGetString(name, buf, 64), BAD);
    EXPECT_EQ(sceSystemServiceParamGetString(ProsperoSystemServiceParamId::Lang, buf, 65), BAD);
    EXPECT_EQ(buf[0], 0x55);
    EXPECT_EQ(sceSystemServiceParamGetString(name, buf, 65), PROSPERO_OK);
    EXPECT_STREQ(buf, "shadPS5");
    EXPECT_EQ(buf[64], '\0');
    EXPECT_EQ(buf[65], 0x55) << "no further";
    s32 value = UNSET;
    EXPECT_EQ(SystemService::sceSystemServiceParamGetInt(name, &value), BAD) << "it isn't a number";
}

// By the NIDs Dreaming Sarah asks for them by.
TEST_F(SystemTest, Exports) {
    HleModuleRegistry registry;
    InitHLELibs(registry);
    const auto find = [&](std::string_view name, std::string_view nid) -> u64 {
        const auto* module = registry.FindModule(name);
        if (module == nullptr) {
            return 0;
        }
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == name && entry.nid == nid) {
                    return entry.address;
                }
            }
        }
        return 0;
    };
    using namespace SystemService;
    EXPECT_EQ(find("libSceSystemService", "1n37q1Bvc5Y"),
              HleFunctionAddress<&sceSystemServiceGetDisplaySafeAreaInfo>());
    EXPECT_EQ(find("libSceSystemService", "rPo6tV8D9bM"),
              HleFunctionAddress<&sceSystemServiceGetStatus>());
    EXPECT_EQ(find("libSceSystemService", "Vo5V8KAwCmk"),
              HleFunctionAddress<&sceSystemServiceHideSplashScreen>());
    EXPECT_EQ(find("libSceSystemService", "fZo48un7LK4"),
              HleFunctionAddress<&sceSystemServiceParamGetInt>());
    EXPECT_EQ(find("libSceSystemService", "656LMQSrg6U"),
              HleFunctionAddress<&sceSystemServiceReceiveEvent>());
    EXPECT_EQ(find("libSceCommonDialog", "uoUpLGNkygk"),
              HleFunctionAddress<&CommonDialog::sceCommonDialogInitialize>());
    EXPECT_EQ(find("libSceCommonDialog", "BQ3tey0JmQM"),
              HleFunctionAddress<&CommonDialog::sceCommonDialogIsUsed>());
}
