// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <gtest/gtest.h>

#include "core/emulator_settings.h"
#include "core/libraries/libs.h"
#include "core/libraries/system/commondialog.h"
#include "core/libraries/system/systemservice.h"
#include "core/libraries/system/systemservice_error.h"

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
    // The number of events, then the system's UI over the game, the background and the VR play
    // area's boundary.
    for (size_t i = 0; i < 7; i++) {
        EXPECT_EQ(bytes[i], 0) << i;
    }
    EXPECT_EQ(SystemService::sceSystemServiceGetStatus(nullptr),
              PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);
}

TEST_F(SystemTest, TheLanguageIsTheSettings) {
    EXPECT_EQ(Param(1), 1);
    EmulatorSettings.SetConsoleLanguage(25);
    EXPECT_EQ(Param(1), 25);
}

TEST_F(SystemTest, Parameters) {
    EXPECT_EQ(Param(2), 1); // DD/MM/YYYY
    EXPECT_EQ(Param(3), 1); // 24 hours
    // The captions are off, but their text can be seen: white and opaque, at the normal size.
    EXPECT_EQ(Param(103), 100);
    EXPECT_EQ(Param(104), 0x020202);
    EXPECT_EQ(Param(107), 100);
    EXPECT_EQ(Param(109), 100);
    for (const s32 id : {100, 101, 102, 105, 106, 108, 110, 111}) {
        EXPECT_EQ(Param(id), 0) << id;
    }
    // Accessibility is off, and the screen reader's volume, 1 to 100, is full.
    for (s32 id = 201; id <= 213; id++) {
        EXPECT_EQ(Param(id), id == 210 ? 100 : 0) << id;
    }
    // One it doesn't have.
    EXPECT_EQ(Param(9999), 0);
    EXPECT_EQ(
        SystemService::sceSystemServiceParamGetInt(ProsperoSystemServiceParamId::Lang, nullptr),
        PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);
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
    EXPECT_EQ(find("libSceSystemService", "rPo6tV8D9bM"),
              HleFunctionAddress<&sceSystemServiceGetStatus>());
    EXPECT_EQ(find("libSceSystemService", "Vo5V8KAwCmk"),
              HleFunctionAddress<&sceSystemServiceHideSplashScreen>());
    EXPECT_EQ(find("libSceSystemService", "fZo48un7LK4"),
              HleFunctionAddress<&sceSystemServiceParamGetInt>());
    EXPECT_EQ(find("libSceCommonDialog", "uoUpLGNkygk"),
              HleFunctionAddress<&CommonDialog::sceCommonDialogInitialize>());
}
