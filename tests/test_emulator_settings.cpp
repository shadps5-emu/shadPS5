// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

#include "common/path_util.h"
#include "common/scm_rev.h"
#include "core/emulator_settings.h"

namespace fs = std::filesystem;
using json = nlohmann::json;
using Common::FS::PathType;

namespace {

constexpr const char* GAME_ID = "PPSA01234";

// Points the user folder (where config.json lives) at an empty temporary folder, and gives
// each test fresh settings.
class SettingsTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root = fs::temp_directory_path() / "shadps5_settings_tests" / info->name();
        fs::remove_all(root);
        fs::create_directories(root);

        saved_user = Common::FS::GetUserPath(PathType::UserDir);
        Common::FS::SetUserPath(PathType::UserDir, root);
        config = root / "config.json";

        saved_custom = Common::FS::GetUserPath(PathType::CustomConfigs);
        fs::create_directories(root / "custom_configs");
        Common::FS::SetUserPath(PathType::CustomConfigs, root / "custom_configs");
        game_config = root / "custom_configs" / (std::string{GAME_ID} + ".json");
    }

    void TearDown() override {
        Common::FS::SetUserPath(PathType::UserDir, saved_user);
        Common::FS::SetUserPath(PathType::CustomConfigs, saved_custom);
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void WriteConfigText(const std::string& text) const {
        std::ofstream{config} << text;
    }

    void WriteConfig(const json& j) const {
        WriteConfigText(j.dump(2));
    }

    std::string ReadConfigText() const {
        std::ifstream in{config};
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    json ReadConfig() const {
        return json::parse(ReadConfigText());
    }

    void WriteGameConfig(const json& j) const {
        std::ofstream{game_config} << j.dump(2);
    }

    json ReadGameConfig() const {
        std::ifstream in{game_config};
        return json::parse(in);
    }

    // A config.json with the current version, so Load doesn't rewrite it.
    json CurrentConfig(json content = json::object()) const {
        content["Debug"]["config_version"] = std::string{Common::g_scm_rev};
        return content;
    }

    fs::path root;
    fs::path config;
    fs::path saved_user;
    fs::path game_config;
    fs::path saved_custom;
    EmulatorSettingsImpl settings;
};

void ExpectDefaultLogSettings(const EmulatorSettingsImpl& s) {
    EXPECT_FALSE(s.IsLogAppend());
    EXPECT_TRUE(s.IsLogEnable());
    EXPECT_EQ(s.GetLogFilter(), "");
    EXPECT_EQ(s.GetLogFlushLevel(), "");
    EXPECT_EQ(s.GetLogMaxSkipDuration(), 5'000u);
    EXPECT_FALSE(s.IsLogSeparate());
    EXPECT_EQ(s.GetLogSizeLimit(), 100ULL * 1024 * 1024);
    EXPECT_TRUE(s.IsLogSkipDuplicate());
    EXPECT_TRUE(s.IsLogSync());
#ifdef _WIN32
    EXPECT_EQ(s.GetLogType(), "wincolor");
#endif
}

} // namespace

// --- Defaults ----------------------------------------------------------------

TEST_F(SettingsTest, Defaults) {
    ExpectDefaultLogSettings(settings);
    EXPECT_TRUE(settings.GetAllGameInstallDirs().empty());
    EXPECT_TRUE(settings.GetGameInstallDirs().empty());
    EXPECT_EQ(settings.GetConfigMode(), ConfigMode::Default);
}

TEST_F(SettingsTest, SetDefaultValues) {
    settings.SetLogSync(false);
    settings.SetLogFilter("*:Error");
    settings.AddGameInstallDir(root);
    settings.SetDefaultValues();
    ExpectDefaultLogSettings(settings);
    EXPECT_TRUE(settings.GetAllGameInstallDirs().empty());
}

TEST_F(SettingsTest, GpuAndVulkanDefaults) {
    EXPECT_EQ(settings.GetWindowWidth(), 1280u);
    EXPECT_EQ(settings.GetWindowHeight(), 720u);
    EXPECT_FALSE(settings.IsNullGPU()) << "off by default, as in shadPS4";
    EXPECT_FALSE(settings.IsFullScreen());
    EXPECT_EQ(settings.GetFullScreenMode(), "Windowed");
    EXPECT_EQ(settings.GetPresentMode(), "Mailbox");
    EXPECT_EQ(settings.GetGpuId(), -1);
    EXPECT_FALSE(settings.IsVkValidationEnabled());
    EXPECT_FALSE(settings.IsVkCrashDiagnosticEnabled());
}

TEST_F(SettingsTest, Aslr) {
    EXPECT_FALSE(settings.IsAslr()) << "off by default: the same addresses in every run";
    EXPECT_EQ(settings.GetAslrSeed(), 0u) << "a new one each run";
    WriteConfig(CurrentConfig({{"Debug", {{"aslr", true}, {"aslr_seed", 0xFFFFFFFFu}}}}));
    ASSERT_TRUE(settings.Load());
    EXPECT_TRUE(settings.IsAslr());
    EXPECT_EQ(settings.GetAslrSeed(), 0xFFFFFFFFu);
    ASSERT_TRUE(settings.Save());
    EXPECT_EQ(ReadConfig().at("Debug").at("aslr"), true);
    EXPECT_EQ(ReadConfig().at("Debug").at("aslr_seed"), 0xFFFFFFFFu);
    settings.SetDefaultValues();
    EXPECT_FALSE(settings.IsAslr());
    settings.SetAslr(true, true);
    settings.SetAslrSeed(3, true);
    settings.ClearGameSpecificOverrides();
    EXPECT_FALSE(settings.IsAslr());
    EXPECT_EQ(settings.GetAslrSeed(), 0u);
}

TEST_F(SettingsTest, OverlayDefaults) {
    EXPECT_FALSE(settings.IsShowFpsCounter());
    EXPECT_EQ(settings.GetConsoleLanguage(), 1) << "English (US)";
    EXPECT_EQ(settings.GetDateFormat(), 1) << "DD/MM/YYYY";
    EXPECT_EQ(settings.GetTimeFormat(), 1) << "24 hours";
    EXPECT_EQ(settings.GetTimeZone(), "") << "the host's";
    EXPECT_TRUE(settings.IsSummertimeAuto());
    EXPECT_FALSE(settings.IsTrophyPopupDisabled());
    EXPECT_EQ(settings.GetTrophyNotificationDuration(), 6.0);
    EXPECT_EQ(settings.GetTrophyNotificationSide(), "right");
    EXPECT_TRUE(settings.IsRedZonePatchingEnabled());
    EXPECT_EQ(settings.GetCursorState(), HideCursorState::Idle);
    EXPECT_EQ(settings.GetCursorHideTimeout(), 5);
    EXPECT_FALSE(settings.IsCircleEnter());
    EXPECT_FALSE(settings.IsVkHostMarkersEnabled());
}

TEST_F(SettingsTest, OverlayLoadAndSave) {
    WriteConfig(CurrentConfig({
        {"General",
         {{"show_fps_counter", true},
          {"console_language", 0},
          {"date_format", 2},
          {"time_format", 0},
          {"time_zone", "Asia/Tokyo"},
          {"summertime_auto", false},
          {"trophy_popup_disabled", true},
          {"trophy_notification_duration", 2.5},
          {"trophy_notification_side", "top"},
          {"redzone_patches", false}}},
        {"Input", {{"cursor_state", 2}, {"cursor_hide_timeout", 9}, {"is_circle_enter", true}}},
        {"Vulkan", {{"vkhost_markers", true}}},
    }));
    ASSERT_TRUE(settings.Load());
    EXPECT_TRUE(settings.IsShowFpsCounter());
    EXPECT_EQ(settings.GetConsoleLanguage(), 0);
    EXPECT_EQ(settings.GetDateFormat(), 2);
    EXPECT_EQ(settings.GetTimeFormat(), 0);
    EXPECT_EQ(settings.GetTimeZone(), "Asia/Tokyo");
    EXPECT_FALSE(settings.IsSummertimeAuto());
    EXPECT_TRUE(settings.IsTrophyPopupDisabled());
    EXPECT_EQ(settings.GetTrophyNotificationDuration(), 2.5);
    EXPECT_EQ(settings.GetTrophyNotificationSide(), "top");
    EXPECT_FALSE(settings.IsRedZonePatchingEnabled());
    EXPECT_EQ(settings.GetCursorState(), HideCursorState::Always);
    EXPECT_EQ(settings.GetCursorHideTimeout(), 9);
    EXPECT_TRUE(settings.IsCircleEnter());
    EXPECT_TRUE(settings.IsVkHostMarkersEnabled());

    settings.SetCursorHideTimeout(3);
    settings.SetShowFpsCounter(false);
    ASSERT_TRUE(settings.Save());
    const auto j = ReadConfig();
    EXPECT_EQ(j.at("Input").at("cursor_hide_timeout"), 3);
    EXPECT_EQ(j.at("Input").at("is_circle_enter"), true);
    EXPECT_EQ(j.at("General").at("show_fps_counter"), false);
    EXPECT_EQ(j.at("General").at("console_language"), 0);
    EXPECT_EQ(j.at("General").at("date_format"), 2);
    EXPECT_EQ(j.at("General").at("time_format"), 0);
    EXPECT_EQ(j.at("General").at("time_zone"), "Asia/Tokyo");
    EXPECT_EQ(j.at("General").at("summertime_auto"), false);
    EXPECT_EQ(j.at("General").at("trophy_notification_side"), "top");
    EXPECT_EQ(j.at("General").at("redzone_patches"), false);
    EXPECT_EQ(j.at("Vulkan").at("vkhost_markers"), true);

    settings.SetDefaultValues();
    EXPECT_EQ(settings.GetCursorHideTimeout(), 5);
    EXPECT_FALSE(settings.IsCircleEnter());

    // A game's own value is dropped.
    settings.SetCursorState(HideCursorState::Never, true);
    settings.SetConsoleLanguage(9, true);
    settings.SetDateFormat(0, true);
    settings.SetTimeFormat(0, true);
    settings.SetTimeZone("Asia/Tokyo", true);
    settings.SetSummertimeAuto(false, true);
    settings.SetCircleEnter(true, true);
    settings.SetVkHostMarkersEnabled(true, true);
    settings.SetShowFpsCounter(true, true);
    settings.SetCursorHideTimeout(1, true);
    settings.ClearGameSpecificOverrides();
    EXPECT_EQ(settings.GetCursorState(), HideCursorState::Idle);
    EXPECT_EQ(settings.GetConsoleLanguage(), 1);
    EXPECT_EQ(settings.GetDateFormat(), 1);
    EXPECT_EQ(settings.GetTimeFormat(), 1);
    EXPECT_EQ(settings.GetTimeZone(), "");
    EXPECT_TRUE(settings.IsSummertimeAuto());
    EXPECT_FALSE(settings.IsCircleEnter());
    EXPECT_FALSE(settings.IsVkHostMarkersEnabled());
    EXPECT_FALSE(settings.IsShowFpsCounter());
    EXPECT_EQ(settings.GetCursorHideTimeout(), 5);
}

TEST_F(SettingsTest, GpuAndVulkanLoadAndSave) {
    WriteConfig(CurrentConfig({
        {"GPU",
         {{"window_width", 1920},
          {"window_height", 1080},
          {"null_gpu", true},
          {"full_screen", true},
          {"full_screen_mode", "Fullscreen"},
          {"present_mode", "Fifo"}}},
        {"Vulkan", {{"gpu_id", 1}, {"vkvalidation_enabled", true}}},
    }));
    ASSERT_TRUE(settings.Load());
    EXPECT_EQ(settings.GetWindowWidth(), 1920u);
    EXPECT_EQ(settings.GetWindowHeight(), 1080u);
    EXPECT_TRUE(settings.IsNullGPU()) << "not the default, so it was read";
    EXPECT_TRUE(settings.IsFullScreen());
    EXPECT_EQ(settings.GetFullScreenMode(), "Fullscreen");
    EXPECT_EQ(settings.GetPresentMode(), "Fifo");
    EXPECT_EQ(settings.GetGpuId(), 1);
    EXPECT_TRUE(settings.IsVkValidationEnabled());

    settings.SetPresentMode("Immediate");
    settings.SetGpuId(2);
    ASSERT_TRUE(settings.Save());
    const auto j = ReadConfig();
    EXPECT_EQ(j.at("GPU").at("present_mode"), "Immediate");
    EXPECT_EQ(j.at("GPU").at("window_width"), 1920);
    EXPECT_EQ(j.at("Vulkan").at("gpu_id"), 2);

    settings.SetDefaultValues();
    EXPECT_EQ(settings.GetGpuId(), -1);
    EXPECT_FALSE(settings.IsNullGPU());

    // A game's own value is dropped.
    settings.SetWindowWidth(640, true);
    settings.SetVkValidationEnabled(true, true);
    settings.ClearGameSpecificOverrides();
    EXPECT_EQ(settings.GetWindowWidth(), 1280u);
    EXPECT_FALSE(settings.IsVkValidationEnabled());
}

// --- Load --------------------------------------------------------------------

TEST_F(SettingsTest, LoadCreatesMissingConfigWithDefaults) {
    ASSERT_TRUE(settings.Load());
    ASSERT_TRUE(fs::exists(config));

    const auto j = ReadConfig();
    EXPECT_EQ(j.at("Debug").at("config_version"), std::string{Common::g_scm_rev});
    EXPECT_EQ(j.at("General").at("install_dirs"), json::array());
    EXPECT_EQ(j.at("Log").at("enable"), true);
    EXPECT_EQ(j.at("Log").at("size_limit"), 100ULL * 1024 * 1024);
    ExpectDefaultLogSettings(settings);
}

TEST_F(SettingsTest, LoadReadsValues) {
    WriteConfig(CurrentConfig({
        {"General", {{"install_dirs", {{{"path", "/games"}, {"enabled", true}}}}}},
        {"Log",
         {{"append", true},
          {"enable", false},
          {"filter", "*:Error"},
          {"flush_level", "warning"},
          {"max_skip_duration", 250},
          {"separate", true},
          {"size_limit", 1024},
          {"skip_duplicate", false},
          {"sync", false}}},
    }));
    ASSERT_TRUE(settings.Load());

    EXPECT_TRUE(settings.IsLogAppend());
    EXPECT_FALSE(settings.IsLogEnable());
    EXPECT_EQ(settings.GetLogFilter(), "*:Error");
    EXPECT_EQ(settings.GetLogFlushLevel(), "warning");
    EXPECT_EQ(settings.GetLogMaxSkipDuration(), 250u);
    EXPECT_TRUE(settings.IsLogSeparate());
    EXPECT_EQ(settings.GetLogSizeLimit(), 1024u);
    EXPECT_FALSE(settings.IsLogSkipDuplicate());
    EXPECT_FALSE(settings.IsLogSync());
    ASSERT_EQ(settings.GetGameInstallDirs().size(), 1u);
    EXPECT_EQ(settings.GetGameInstallDirs()[0], fs::path("/games"));
}

TEST_F(SettingsTest, MissingKeysKeepDefaults) {
    WriteConfig(CurrentConfig({{"Log", {{"sync", false}}}}));
    ASSERT_TRUE(settings.Load());
    EXPECT_FALSE(settings.IsLogSync());
    EXPECT_TRUE(settings.IsLogEnable());
    EXPECT_TRUE(settings.IsLogSkipDuplicate());
    EXPECT_EQ(settings.GetLogSizeLimit(), 100ULL * 1024 * 1024);
    EXPECT_TRUE(settings.GetAllGameInstallDirs().empty());
}

TEST_F(SettingsTest, BrokenJsonFailsAndChangesNothing) {
    WriteConfigText("{ \"Log\": { \"sync\": false, ");
    const auto before = ReadConfigText();
    EXPECT_FALSE(settings.Load());
    ExpectDefaultLogSettings(settings);
    EXPECT_EQ(ReadConfigText(), before);
}

TEST_F(SettingsTest, NotAnObjectFails) {
    WriteConfigText("[1, 2, 3]");
    EXPECT_FALSE(settings.Load());
    ExpectDefaultLogSettings(settings);
}

TEST_F(SettingsTest, WrongTypeLeavesThatGroupUnchanged) {
    // "enable" should be a bool: the whole Log group is rejected, not just that key, while the
    // General group read before it is kept.
    WriteConfig(CurrentConfig({
        {"General", {{"install_dirs", {{{"path", "/games"}, {"enabled", true}}}}}},
        {"Log", {{"sync", false}, {"enable", "yes"}}},
    }));
    EXPECT_FALSE(settings.Load());
    ExpectDefaultLogSettings(settings);
    EXPECT_EQ(settings.GetGameInstallDirs().size(), 1u);
}

TEST_F(SettingsTest, GroupThatIsNotAnObjectIsIgnored) {
    WriteConfig(CurrentConfig({{"Log", 42}, {"General", {{"install_dirs", json::array()}}}}));
    EXPECT_TRUE(settings.Load());
    ExpectDefaultLogSettings(settings);
}

TEST_F(SettingsTest, OlderVersionIsRewritten) {
    WriteConfig(json{{"Debug", {{"config_version", "old"}}}, {"Log", {{"sync", false}}}});
    ASSERT_TRUE(settings.Load());
    const auto j = ReadConfig();
    EXPECT_EQ(j.at("Debug").at("config_version"), std::string{Common::g_scm_rev});
    // The rewrite lists every setting, and keeps the values that were read.
    EXPECT_TRUE(j.at("Log").contains("skip_duplicate"));
    EXPECT_TRUE(j.contains("General"));
    EXPECT_EQ(j.at("Log").at("sync"), false);
}

TEST_F(SettingsTest, MissingVersionIsRewritten) {
    WriteConfig(json{{"Log", {{"sync", false}}}});
    ASSERT_TRUE(settings.Load());
    EXPECT_EQ(settings.GetConfigVersion(), std::string{Common::g_scm_rev});
    EXPECT_EQ(ReadConfig().at("Debug").at("config_version"), std::string{Common::g_scm_rev});
}

TEST_F(SettingsTest, NoTopLevelVersionKey) {
    // shadPS4 keeps the version inside Debug; config.json has no top-level "Version".
    ASSERT_TRUE(settings.Save());
    EXPECT_FALSE(ReadConfig().contains("Version"));
}

TEST_F(SettingsTest, CurrentVersionIsNotRewritten) {
    WriteConfig(CurrentConfig({{"Log", {{"sync", false}}}}));
    const auto before = ReadConfigText();
    ASSERT_TRUE(settings.Load());
    EXPECT_EQ(ReadConfigText(), before);
}

// --- Save --------------------------------------------------------------------

TEST_F(SettingsTest, SaveAndLoadRoundTrip) {
    // "παιχνίδια" (Greek), written as UTF-8 bytes.
    const std::string greek =
        "\xCF\x80\xCE\xB1\xCE\xB9\xCF\x87\xCE\xBD\xCE\xAF\xCE\xB4\xCE\xB9\xCE\xB1";
    const auto non_ascii = root / fs::path{std::u8string{greek.begin(), greek.end()}};

    settings.SetLogAppend(true);
    settings.SetLogEnable(false);
    settings.SetLogFilter("Loader:Debug");
    settings.SetLogFlushLevel("error");
    settings.SetLogMaxSkipDuration(10);
    settings.SetLogSeparate(true);
    settings.SetLogSizeLimit(4096);
    settings.SetLogSkipDuplicate(false);
    settings.SetLogSync(false);
    settings.AddGameInstallDir(root / "a");
    settings.AddGameInstallDir(non_ascii, false);
    ASSERT_TRUE(settings.Save());

    EmulatorSettingsImpl loaded;
    ASSERT_TRUE(loaded.Load());
    EXPECT_TRUE(loaded.IsLogAppend());
    EXPECT_FALSE(loaded.IsLogEnable());
    EXPECT_EQ(loaded.GetLogFilter(), "Loader:Debug");
    EXPECT_EQ(loaded.GetLogFlushLevel(), "error");
    EXPECT_EQ(loaded.GetLogMaxSkipDuration(), 10u);
    EXPECT_TRUE(loaded.IsLogSeparate());
    EXPECT_EQ(loaded.GetLogSizeLimit(), 4096u);
    EXPECT_FALSE(loaded.IsLogSkipDuplicate());
    EXPECT_FALSE(loaded.IsLogSync());

    const auto& dirs = loaded.GetAllGameInstallDirs();
    ASSERT_EQ(dirs.size(), 2u);
    EXPECT_EQ(dirs[0].path, root / "a");
    EXPECT_TRUE(dirs[0].enabled);
    EXPECT_EQ(dirs[1].path, non_ascii);
    EXPECT_FALSE(dirs[1].enabled);

    // Paths are stored as UTF-8 on every platform.
    const auto saved = ReadConfig().at("General").at("install_dirs").at(1).at("path");
    EXPECT_NE(saved.get<std::string>().find(greek), std::string::npos);
}

TEST_F(SettingsTest, TheDlcFolder) {
    ASSERT_TRUE(settings.Load());
    EXPECT_EQ(settings.GetAddonInstallDir(),
              Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "addcont");
    settings.SetAddonInstallDir(root / "dlc");
    ASSERT_TRUE(settings.Save());
    EmulatorSettingsImpl loaded;
    ASSERT_TRUE(loaded.Load());
    EXPECT_EQ(loaded.GetAddonInstallDir(), root / "dlc");
}

TEST_F(SettingsTest, TheSystemFirmwareFolder) {
    const auto default_dir =
        Common::FS::GetUserPath(Common::FS::PathType::UserDir) / Common::FS::PS5_DIR;
    ASSERT_TRUE(settings.Load());
    EXPECT_EQ(ReadConfig().at("General").at("sys_fw_dir"), "");
    EXPECT_EQ(settings.GetSysFwDir(), default_dir);

    const auto dir = root / fs::path{u8"\u03c3\u03cd\u03c3\u03c4\u03b7\u03bc\u03b1"};
    settings.SetSysFwDir(dir);
    ASSERT_TRUE(settings.Save());
    EmulatorSettingsImpl loaded;
    ASSERT_TRUE(loaded.Load());
    EXPECT_EQ(loaded.GetSysFwDir(), default_dir) << "it isn't there";
    fs::create_directories(dir);
    EXPECT_EQ(loaded.GetSysFwDir(), dir);
}

TEST_F(SettingsTest, SaveKeepsUnknownKeys) {
    WriteConfig(CurrentConfig({
        {"Future", {{"setting", 1}}},
        {"Log", {{"sync", false}, {"future_log_setting", "x"}}},
    }));
    ASSERT_TRUE(settings.Load());
    settings.SetLogFilter("*:Info");
    ASSERT_TRUE(settings.Save());

    const auto j = ReadConfig();
    EXPECT_EQ(j.at("Future").at("setting"), 1);
    EXPECT_EQ(j.at("Log").at("future_log_setting"), "x");
    EXPECT_EQ(j.at("Log").at("sync"), false);
    EXPECT_EQ(j.at("Log").at("filter"), "*:Info");
}

TEST_F(SettingsTest, SaveReplacesBrokenFile) {
    WriteConfigText("not json");
    ASSERT_TRUE(settings.Save());
    EXPECT_EQ(ReadConfig().at("Debug").at("config_version"), std::string{Common::g_scm_rev});
}

TEST_F(SettingsTest, SaveCreatesUserFolder) {
    // SetUserPath only accepts a folder that exists, so remove it afterwards.
    const auto nested = root / "new" / "user";
    fs::create_directories(nested);
    Common::FS::SetUserPath(PathType::UserDir, nested);
    fs::remove_all(root / "new");
    ASSERT_TRUE(settings.Save());
    EXPECT_TRUE(fs::exists(nested / "config.json"));
}

// --- Game folders ------------------------------------------------------------

TEST_F(SettingsTest, AddGameInstallDirSkipsDuplicates) {
    EXPECT_TRUE(settings.AddGameInstallDir(root / "a"));
    EXPECT_FALSE(settings.AddGameInstallDir(root / "a"));
    EXPECT_FALSE(settings.AddGameInstallDir(root / "a", false));
    EXPECT_TRUE(settings.AddGameInstallDir(root / "b"));
    EXPECT_EQ(settings.GetAllGameInstallDirs().size(), 2u);
}

TEST_F(SettingsTest, OnlyEnabledFoldersAreSearched) {
    settings.AddGameInstallDir(root / "a");
    settings.AddGameInstallDir(root / "b", false);
    settings.AddGameInstallDir(root / "c");
    EXPECT_EQ(settings.GetGameInstallDirs(), (std::vector<fs::path>{root / "a", root / "c"}));

    settings.SetGameInstallDirEnabled(root / "b", true);
    settings.SetGameInstallDirEnabled(root / "a", false);
    EXPECT_EQ(settings.GetGameInstallDirs(), (std::vector<fs::path>{root / "b", root / "c"}));
}

TEST_F(SettingsTest, RemoveGameInstallDir) {
    settings.AddGameInstallDir(root / "a");
    settings.AddGameInstallDir(root / "b");
    settings.RemoveGameInstallDir(root / "a");
    settings.RemoveGameInstallDir(root / "missing");
    EXPECT_EQ(settings.GetGameInstallDirs(), (std::vector<fs::path>{root / "b"}));
}

TEST_F(SettingsTest, SetGameInstallDirsReplacesAll) {
    settings.AddGameInstallDir(root / "old", false);
    settings.SetGameInstallDirs({root / "a", root / "b", root / "a"});
    const auto& dirs = settings.GetAllGameInstallDirs();
    ASSERT_EQ(dirs.size(), 2u);
    EXPECT_EQ(dirs[0].path, root / "a");
    EXPECT_EQ(dirs[1].path, root / "b");
    EXPECT_TRUE(dirs[0].enabled && dirs[1].enabled);

    settings.SetAllGameInstallDirs({{root / "x", false}});
    EXPECT_TRUE(settings.GetGameInstallDirs().empty());
    EXPECT_EQ(settings.GetAllGameInstallDirs().size(), 1u);
}

// --- Game's own values and config modes --------------------------------------

TEST_F(SettingsTest, ConfigModes) {
    settings.SetLogFilter("global");
    settings.SetLogFilter("game", /*specific=*/true);

    EXPECT_EQ(settings.GetLogFilter(), "game");
    settings.SetConfigMode(ConfigMode::Global);
    EXPECT_EQ(settings.GetLogFilter(), "global");
    settings.SetConfigMode(ConfigMode::Clean);
    EXPECT_EQ(settings.GetLogFilter(), "");
    settings.SetConfigMode(ConfigMode::Default);

    settings.ClearGameSpecificOverrides();
    EXPECT_EQ(settings.GetLogFilter(), "global");
}

TEST_F(SettingsTest, CleanModeIgnoresConfigFile) {
    WriteConfig(CurrentConfig({{"Log", {{"sync", false}}}}));
    ASSERT_TRUE(settings.Load());
    settings.SetConfigMode(ConfigMode::Clean);
    EXPECT_TRUE(settings.IsLogSync());
}

TEST_F(SettingsTest, GameValuesAreNotSavedAndLoadClearsThem) {
    settings.SetLogSync(false, /*specific=*/true);
    ASSERT_TRUE(settings.Save());
    EXPECT_EQ(ReadConfig().at("Log").at("sync"), true);

    ASSERT_TRUE(settings.Load());
    EXPECT_TRUE(settings.IsLogSync());
}

TEST_F(SettingsTest, GameSettingsOverTheGlobalOnes) {
    settings.SetLogFilter("global");
    settings.SetWindowWidth(1920);
    WriteGameConfig(
        {{"General", {{"trophy_notification_duration", 2.5}, {"time_zone", "Asia/Tokyo"}}},
         {"Log", {{"filter", "game"}, {"size_limit", 5'000'000'000ULL}}},
         {"Debug", {{"aslr", true}}},
         {"Input", {{"cursor_state", 2}}},
         {"Audio", {{"audio_backend", 1}}},
         {"GPU", {{"null_gpu", true}}},
         {"Vulkan", {{"gpu_id", 1}}}});
    ASSERT_TRUE(settings.LoadGameSettings(GAME_ID));
    EXPECT_EQ(settings.GetTrophyNotificationDuration(), 2.5);
    EXPECT_EQ(settings.GetTimeZone(), "Asia/Tokyo");
    EXPECT_EQ(settings.GetLogFilter(), "game");
    EXPECT_EQ(settings.GetLogSizeLimit(), 5'000'000'000ULL);
    EXPECT_TRUE(settings.IsAslr());
    EXPECT_EQ(settings.GetCursorState(), HideCursorState::Always);
    EXPECT_EQ(settings.GetAudioBackend(), AudioBackend::OpenAL);
    EXPECT_TRUE(settings.IsNullGPU());
    EXPECT_EQ(settings.GetGpuId(), 1);
    EXPECT_EQ(settings.GetWindowWidth(), 1920u) << "not in the game's file";

    settings.SetConfigMode(ConfigMode::Global);
    EXPECT_EQ(settings.GetLogFilter(), "global");
    EXPECT_FALSE(settings.IsNullGPU());
}

TEST_F(SettingsTest, GameWithoutSettingsDropsTheLastGames) {
    settings.SetNullGPU(true, /*specific=*/true);
    EXPECT_FALSE(settings.LoadGameSettings(GAME_ID)) << "no file";
    EXPECT_FALSE(settings.IsNullGPU());
    EXPECT_FALSE(fs::exists(game_config)) << "not made by loading";
    settings.SetNullGPU(true, /*specific=*/true);
    EXPECT_FALSE(settings.LoadGameSettings("")) << "no title ID";
    EXPECT_FALSE(settings.IsNullGPU());
}

TEST_F(SettingsTest, BadGameSettingsAreIgnored) {
    std::ofstream{game_config} << "{ broken";
    EXPECT_FALSE(settings.LoadGameSettings(GAME_ID));
    WriteGameConfig(json::array({1}));
    EXPECT_FALSE(settings.LoadGameSettings(GAME_ID));

    // Only the bad values are.
    WriteGameConfig({{"GPU", {{"window_width", "wide"}, {"window_height", 1080}}}, {"Log", 5}});
    EXPECT_TRUE(settings.LoadGameSettings(GAME_ID));
    EXPECT_EQ(settings.GetWindowWidth(), 1280u);
    EXPECT_EQ(settings.GetWindowHeight(), 1080u);
}

TEST_F(SettingsTest, GameSettingsLeaveOutTheEmulatorsOwn) {
    settings.AddGameInstallDir(root);
    settings.SetConfigVersion("global");
    WriteGameConfig(
        {{"General", {{"install_dirs", json::array()}}}, {"Debug", {{"config_version", "game"}}}});
    ASSERT_TRUE(settings.LoadGameSettings(GAME_ID));
    EXPECT_EQ(settings.GetGameInstallDirs().size(), 1u);
    EXPECT_EQ(settings.GetConfigVersion(), "global");
}

TEST_F(SettingsTest, SaveGameSettingsWritesOnlyTheGames) {
    settings.SetWindowWidth(1920);
    settings.SetNullGPU(true, /*specific=*/true);
    ASSERT_TRUE(settings.SaveGameSettings(GAME_ID));
    EXPECT_EQ(ReadGameConfig(), (json{{"GPU", {{"null_gpu", true}}}}));
    EXPECT_FALSE(fs::exists(config)) << "the global settings aren't saved";

    // So a later change of a global setting reaches the game.
    settings.SetWindowWidth(2560);
    ASSERT_TRUE(settings.LoadGameSettings(GAME_ID));
    EXPECT_TRUE(settings.IsNullGPU());
    EXPECT_EQ(settings.GetWindowWidth(), 2560u);

    // A game's value that's the same as the global one is still the game's.
    settings.SetWindowWidth(2560, /*specific=*/true);
    ASSERT_TRUE(settings.SaveGameSettings(GAME_ID));
    EXPECT_EQ(ReadGameConfig().at("GPU").at("window_width"), 2560);
}

TEST_F(SettingsTest, SaveGameSettingsRemovesWhatIsLeftOut) {
    WriteGameConfig({{"GPU", {{"null_gpu", true}, {"future", 1}}}, {"Log", {{"sync", false}}}});
    ASSERT_TRUE(settings.LoadGameSettings(GAME_ID));
    settings.ClearGameSpecificOverrides();
    ASSERT_TRUE(settings.SaveGameSettings(GAME_ID));
    EXPECT_EQ(ReadGameConfig(), (json{{"GPU", {{"future", 1}}}})) << "unknown keys are kept";

    WriteGameConfig({{"GPU", {{"null_gpu", true}}}});
    ASSERT_TRUE(settings.SaveGameSettings(GAME_ID));
    EXPECT_FALSE(fs::exists(game_config)) << "nothing left";
    EXPECT_TRUE(settings.SaveGameSettings(GAME_ID)) << "and nothing to remove";
}

TEST_F(SettingsTest, TitleIdIsNotAPath) {
    settings.SetNullGPU(true, /*specific=*/true);
    for (const char* id : {"", "..", "../config", "a/b", "a\\b", "C:x", "a.b"}) {
        EXPECT_FALSE(settings.SaveGameSettings(id)) << id;
    }
    EXPECT_TRUE(fs::is_empty(root / "custom_configs"));
    // config.json is there to be found by "../config".
    WriteConfig({{"GPU", {{"null_gpu", true}}}});
    EXPECT_FALSE(settings.LoadGameSettings("../config"));
    EXPECT_FALSE(settings.IsNullGPU());
}

// --- The shared instance -----------------------------------------------------

TEST(SettingsInstanceTest, GetAndSetInstance) {
    const auto original = EmulatorSettingsImpl::GetInstance();
    EXPECT_EQ(EmulatorSettingsImpl::GetInstance(), original);
    EXPECT_EQ(&EmulatorSettings, original.get());

    const auto replacement = std::make_shared<EmulatorSettingsImpl>();
    EmulatorSettingsImpl::SetInstance(replacement);
    EXPECT_EQ(&EmulatorSettings, replacement.get());

    EmulatorSettingsImpl::SetInstance(original);
    EXPECT_EQ(&EmulatorSettings, original.get());
}
