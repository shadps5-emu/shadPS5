// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include "core/file_format/param.h"

namespace fs = std::filesystem;

namespace {

// Two made-up param.json files laid out like real PS5 ones, in tests/data/param.
const fs::path DATA_DIR = fs::path(SHADPS5_TEST_DATA_DIR) / "param";

// UTF-8 text from a u8"" literal, which is UTF-8 whatever the compiler's settings.
std::string U8(std::u8string_view text) {
    return {text.begin(), text.end()};
}

std::string ReadText(const fs::path& path) {
    std::ifstream in{path, std::ios::binary};
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

Param ParseOk(std::string_view text) {
    Param p;
    EXPECT_TRUE(p.Parse(text));
    return p;
}

} // namespace

// --- Sample games --------------------------------------------------------------

TEST(ParamTest, ClockworkLanterns) {
    Param p;
    ASSERT_TRUE(p.Open(DATA_DIR / "PPSA99901.json"));
    EXPECT_TRUE(p.IsValid());

    EXPECT_EQ(p.title_id, "PPSA99901");
    EXPECT_EQ(p.content_id, "XX0000-PPSA99901_00-CLOCKWORKLANTERN");
    EXPECT_EQ(p.concept_id, "99990001");
    EXPECT_EQ(p.default_language, "en-US");
    EXPECT_EQ(p.title, U8(u8"Clockwork Lanterns™ 2"));
    EXPECT_EQ(p.app_ver, "01.320.000");
    EXPECT_EQ(p.master_version, "01.00");
    EXPECT_EQ(p.application_category_type, 0);
    EXPECT_EQ(p.category, "Native Game");
    EXPECT_EQ(p.drm_type, "upgradable");

    // "0x0320000000000000" and "0x0100000000000000"
    EXPECT_EQ(p.system_ver, 0x03200000u);
    EXPECT_EQ(p.system_ver_string, "3.20");
    EXPECT_EQ(p.sdk_ver, 0x01000000u);
    EXPECT_EQ(p.sdk_ver_string, "1.00");

    // ja-JP, en-US, ko-KR, zh-Hant, zh-Hans
    EXPECT_EQ(p.localized_titles.size(), 5u);
    EXPECT_EQ(p.LocalizedTitle(0), U8(u8"時計仕掛けのランタン™２"));
    EXPECT_EQ(p.LocalizedTitle(9), U8(u8"시계태엽 랜턴™ 2"));
    EXPECT_EQ(p.LocalizedTitle(10), U8(u8"發條燈籠™ 2"));
    EXPECT_EQ(p.LocalizedTitle(11), U8(u8"发条灯笼™ 2"));
    // French isn't shipped: falls back to the default title.
    EXPECT_EQ(p.LocalizedTitle(Param::LanguageFromLocale("fr-FR")), p.title);

    EXPECT_EQ(p.attribute, 0x20000000u);
    EXPECT_EQ(p.attribute3, 0x00400004u);
    EXPECT_TRUE(p.AllowsHdr());
    EXPECT_TRUE(p.SupportsPs5Pro());
    EXPECT_TRUE(p.DetectsResolution());
    EXPECT_EQ(p.user_defined_params, (std::array<s32, 4>{7, 0, 0, -3}));
    EXPECT_EQ(p.memory.flexible_size, 512ULL * 1024 * 1024);
    EXPECT_EQ(p.memory.cpu_table_memory, 32ULL * 1024 * 1024);
    EXPECT_EQ(p.memory.gpu_table_memory, 64ULL * 1024 * 1024);
    EXPECT_EQ(p.memory.amm_table_memory, 16ULL * 1024 * 1024);
    EXPECT_EQ(p.GameId(), "PPSA99901");

    EXPECT_NE(p.last_write, std::chrono::system_clock::time_point{});
    EXPECT_FALSE(p.GetEntries().empty());
}

TEST(ParamTest, PaperMoonGarden) {
    // This file is indented with 4 spaces instead of 2.
    const auto p = ParseOk(ReadText(DATA_DIR / "PPSA99902.json"));
    EXPECT_EQ(p.title_id, "PPSA99902");
    EXPECT_EQ(p.content_id, "ZZ9999-PPSA99902_00-PAPERMOONGARDEN0");
    EXPECT_EQ(p.title, "Paper Moon Garden");
    EXPECT_EQ(p.app_ver, "01.000.000");
    EXPECT_EQ(p.master_version, "01.01");
    EXPECT_EQ(p.drm_type, "standard");
    EXPECT_EQ(p.system_ver, 0x02000000u);
    EXPECT_EQ(p.sdk_ver, 0x02000000u);
    EXPECT_EQ(p.system_ver_string, "2.00");
    EXPECT_EQ(p.localized_titles.size(), 2u);

    EXPECT_EQ(p.attribute, 0u);
    EXPECT_EQ(p.attribute3, 0u);
    EXPECT_FALSE(p.AllowsHdr());
    EXPECT_FALSE(p.SupportsPs5Pro());
    EXPECT_FALSE(p.DetectsResolution());
    EXPECT_EQ(p.user_defined_params, (std::array<s32, 4>{}));
    EXPECT_EQ(p.memory.flexible_size, 0u);
    EXPECT_EQ(p.memory.cpu_table_memory, 0u);
    EXPECT_EQ(p.memory.gpu_table_memory, 0u);
    EXPECT_EQ(p.memory.amm_table_memory, 0u);
}

TEST(ParamTest, ContentIdHoldsTheTitleId) {
    // Run takes the ID from contentId the way shadPS4 does from CONTENT_ID.
    for (const auto* file : {"PPSA99901.json", "PPSA99902.json"}) {
        const auto p = ParseOk(ReadText(DATA_DIR / file));
        EXPECT_EQ(p.content_id.substr(7, 9), p.title_id) << file;
    }
}

TEST(ParamTest, RawAndPrettyJson) {
    const auto text = ReadText(DATA_DIR / "PPSA99902.json");
    const auto p = ParseOk(text);
    EXPECT_EQ(p.RawJson(), text);
    EXPECT_NE(p.PrettyJson().find("\"titleId\": \"PPSA99902\""), std::string::npos);
}

// --- Bad and missing data ----------------------------------------------------

TEST(ParamTest, MissingFileFails) {
    Param p;
    EXPECT_FALSE(p.Open(DATA_DIR / "missing.json"));
    EXPECT_FALSE(p.IsValid());
}

TEST(ParamTest, NotJsonFails) {
    Param p;
    EXPECT_FALSE(p.Parse("not json"));
    EXPECT_FALSE(p.Parse(""));
    EXPECT_FALSE(p.Parse("[1, 2]"));
    EXPECT_FALSE(p.IsValid());
    EXPECT_TRUE(p.RawJson().empty());
}

TEST(ParamTest, WrongTypesDoNotThrow) {
    // These threw out of Parse() in shadLauncher5's version.
    Param p;
    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"titleId": "PPSA01234",
		"localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": 42}}})")));
    EXPECT_EQ(p.title_id, "PPSA01234");
    EXPECT_EQ(p.title, "");

    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"titleId": "PPSA01234",
		"localizedParameters": {"defaultLanguage": 5, "en-US": {"titleName": "Game"}}})")));
    EXPECT_EQ(p.default_language, "en-US");
    EXPECT_EQ(p.title, "Game");

    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"titleId": 1, "contentId": [],
		"contentVersion": 2, "sdkVersion": 3, "localizedParameters": "x"})")));
    EXPECT_FALSE(p.IsValid());
    EXPECT_EQ(p.sdk_ver, 0u);

    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"titleId": "PPSA01234",
		"localizedParameters": {"en-US": "x", "ja-JP": {"titleName": null}}})")));
    EXPECT_TRUE(p.localized_titles.empty());
}

TEST(ParamTest, TitleFallsBackToAnyLanguage) {
    const auto p = ParseOk(R"({"titleId": "PPSA01234",
		"localizedParameters": {"defaultLanguage": "de-DE", "ja-JP": {"titleName": "Gemu"}}})");
    EXPECT_EQ(p.title, "Gemu");
}

TEST(ParamTest, MissingFieldsKeepDefaults) {
    const auto p = ParseOk(R"({"titleId": "  PPSA01234  "})");
    EXPECT_EQ(p.title_id, "PPSA01234"); // padding trimmed
    EXPECT_TRUE(p.IsValid());
    EXPECT_EQ(p.title, "");
    EXPECT_EQ(p.app_ver, "");
    EXPECT_EQ(p.system_ver, 0u);
    EXPECT_EQ(p.system_ver_string, "0.00");
    EXPECT_EQ(p.application_category_type, -1);
}

TEST(ParamTest, ParseResetsPreviousValues) {
    Param p;
    ASSERT_TRUE(p.Parse(ReadText(DATA_DIR / "PPSA99901.json")));
    ASSERT_TRUE(p.Parse(R"({"titleId": "PPSA09999"})"));
    EXPECT_EQ(p.title_id, "PPSA09999");
    EXPECT_EQ(p.title, "");
    EXPECT_TRUE(p.localized_titles.empty());
    EXPECT_EQ(p.sdk_ver, 0u);
    EXPECT_EQ(p.attribute3, 0u);
    EXPECT_EQ(p.user_defined_params[0], 0);
    EXPECT_EQ(p.memory.flexible_size, 0u);
}

TEST(ParamTest, GameIdPrefersTitleId) {
    EXPECT_EQ(
        ParseOk(R"({"titleId": "PPSA00011", "contentId": "XX0000-PPSA00022_00-ABCDEFGHIJKLMNOP"})")
            .GameId(),
        "PPSA00011");
}

TEST(ParamTest, GameIdFromWellFormedContentId) {
    EXPECT_EQ(ParseOk(R"({"contentId": "XX0000-PPSA00022_00-ABCDEFGHIJKLMNOP"})").GameId(),
              "PPSA00022");
    // Too short, or the separators in the wrong place: no ID.
    EXPECT_EQ(ParseOk(R"({"contentId": "XX0000-PPSA00022"})").GameId(), "");
    EXPECT_EQ(ParseOk(R"({"contentId": "XX0000_PPSA00022-00-ABCDEFGHIJKLMNOP"})").GameId(), "");
    EXPECT_EQ(ParseOk(R"({})").GameId(), "");
}

TEST(ParamTest, AppVersionWinsOverContentVersion) {
    EXPECT_EQ(ParseOk(R"({"contentVersion": "01.000.000", "appVersion": "01.050.000"})").app_ver,
              "01.050.000");
    EXPECT_EQ(ParseOk(R"({"appVersion": "02.000.000"})").app_ver, "02.000.000");
    // A non-string appVersion doesn't hide contentVersion.
    EXPECT_EQ(ParseOk(R"({"contentVersion": "01.000.000", "appVersion": 5})").app_ver,
              "01.000.000");
}

TEST(ParamTest, TitlePrefersEnUsOverFirstListed) {
    // The default language has no title: en-US comes before the first one in the file.
    const auto p = ParseOk(R"({"localizedParameters": {"defaultLanguage": "de-DE",
		"ja-JP": {"titleName": "Japanese"}, "en-US": {"titleName": "English"}}})");
    EXPECT_EQ(p.title, "English");
}

TEST(ParamTest, TitleFallbackUsesFileOrder) {
    // Without default or en-US titles, the first title in the file wins, not the
    // alphabetically first language.
    const auto p = ParseOk(R"({"localizedParameters": {
		"zh-Hant": {"titleName": "Traditional"}, "fr-FR": {"titleName": "French"}}})");
    EXPECT_EQ(p.title, "Traditional");
}

TEST(ParamTest, AttributesKeepTheirBits) {
    EXPECT_EQ(ParseOk(R"({"attribute": 4294967295})").attribute, 0xFFFFFFFFu);
    EXPECT_EQ(ParseOk(R"({"attribute": -1})").attribute, 0xFFFFFFFFu);
    // Only the low 32 bits are kept
    EXPECT_EQ(ParseOk(R"({"attribute3": 4294967297})").attribute3, 1u);
    // Not an integer: 0.
    EXPECT_EQ(ParseOk(R"({"attribute": "536870912"})").attribute, 0u);
    EXPECT_EQ(ParseOk(R"({"attribute": 1.5})").attribute, 0u);
}

TEST(ParamTest, UserDefinedParams) {
    const auto p = ParseOk(R"({"userDefinedParam1": 1, "userDefinedParam2": 4294967295,
		"userDefinedParam3": "x", "userDefinedParam4": -7})");
    EXPECT_EQ(p.user_defined_params, (std::array<s32, 4>{1, -1, 0, -7}));
}

TEST(ParamTest, MemorySizes) {
    const auto p = ParseOk(R"({"kernel": {"flexibleMemorySize": 1024, "cpuPageTableSize": 2048,
		"gpuPageTableSize": 4096}, "amm": {"pagetableMemorySizeInMib": 3}})");
    EXPECT_EQ(p.memory.flexible_size, 1024u);
    EXPECT_EQ(p.memory.cpu_table_memory, 2048u);
    EXPECT_EQ(p.memory.gpu_table_memory, 4096u);
    EXPECT_EQ(p.memory.amm_table_memory, 3ULL * 1024 * 1024);
}

TEST(ParamTest, BadMemorySizesAreIgnored) {
    Param p;
    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"kernel": {"flexibleMemorySize": "512",
		"cpuPageTableSize": -1, "gpuPageTableSize": 2.5}})")));
    EXPECT_EQ(p.memory.flexible_size, 0u);
    EXPECT_EQ(p.memory.cpu_table_memory, 0u);
    EXPECT_EQ(p.memory.gpu_table_memory, 0u);

    // Too large to convert from MiB to bytes.
    EXPECT_NO_THROW(
        EXPECT_TRUE(p.Parse(R"({"amm": {"pagetableMemorySizeInMib": 18446744073709551615}})")));
    EXPECT_EQ(p.memory.amm_table_memory, 0u);

    // One bad value doesn't stop the others being read.
    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"kernel": {"flexibleMemorySize": null,
		"gpuPageTableSize": 8}})")));
    EXPECT_EQ(p.memory.gpu_table_memory, 8u);

    // Groups that aren't objects are ignored.
    EXPECT_NO_THROW(EXPECT_TRUE(p.Parse(R"({"kernel": 5, "amm": []})")));
    EXPECT_EQ(p.memory.flexible_size, 0u);
    EXPECT_EQ(p.memory.amm_table_memory, 0u);
}

// --- Helpers -----------------------------------------------------------------

TEST(ParamTest, VersionHelpers) {
    EXPECT_EQ(Param::TopU32FromHexU64String("0x0320000000000000"), 0x03200000u);
    EXPECT_EQ(Param::TopU32FromHexU64String("0X0114000000000000"), 0x01140000u);
    EXPECT_EQ(Param::TopU32FromHexU64String("nonsense"), 0u);
    EXPECT_EQ(Param::FormatBcdVersion(0x03200000), "3.20");
    EXPECT_EQ(Param::FormatBcdVersion(0x10500000), "10.50");
    EXPECT_EQ(Param::FormatBcdVersion(0), "0.00");
}

TEST(ParamTest, LanguageAndCategoryHelpers) {
    EXPECT_EQ(Param::LocaleFromLanguage(1), "en-US");
    EXPECT_EQ(Param::LanguageFromLocale("el-GR"), 25);
    EXPECT_EQ(Param::LanguageFromLocale("xx-XX"), -1);
    EXPECT_EQ(Param::LocaleFromLanguage(99), "");
    EXPECT_EQ(Param::CategoryName(0), "Native Game");
    EXPECT_EQ(Param::CategoryName(12345), "");
}
