// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <variant>
#include <vector>

#include "command_line.h"

namespace fs = std::filesystem;
using Core::CommandLine;

namespace {

constexpr auto GAME_ID = "PPSA01234";

// Parses a command line given as strings; "shadPS5" is added as argv[0].
std::variant<CommandLine, int> Parse(std::initializer_list<std::string> args) {
    std::vector<std::string> all{"shadPS5"};
    all.insert(all.end(), args);
    return Core::ParseCommandLine(all);
}

// Parses a command line that is expected to be correct.
CommandLine ParseOk(std::initializer_list<std::string> args) {
    auto result = Parse(args);
    if (const auto* code = std::get_if<int>(&result)) {
        ADD_FAILURE() << "parsing stopped with exit code " << *code;
        return {};
    }
    return std::get<CommandLine>(result);
}

// The exit code a command line stops with, or -1 if it doesn't stop.
int ExitCode(std::initializer_list<std::string> args) {
    const auto result = Parse(args);
    const auto* code = std::get_if<int>(&result);
    return code ? *code : -1;
}

void Touch(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream{path};
}

// Lays out an unpacked PS5 game: <root>/sce_sys/param.json and <root>/eboot.bin.
void MakeGame(const fs::path& root) {
    Touch(root / "sce_sys" / "param.json");
    Touch(root / "eboot.bin");
}

// Gives each test an empty folder at <temp>/shadps5_cli_tests/<test name>.
class CliDirTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root = fs::temp_directory_path() / "shadps5_cli_tests" / info->name();
        fs::remove_all(root);
        fs::create_directories(root);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    std::string Str(const fs::path& path) const {
        const auto u8 = path.u8string();
        return {u8.begin(), u8.end()};
    }

    fs::path root;
};

using ParseDirTest = CliDirTest;
using ResolveTest = CliDirTest;

} // namespace

// --- Exits -------------------------------------------------------------------

TEST(ParseTest, NoArgumentsPrintsHelpAndFails) {
    EXPECT_EQ(ExitCode({}), 1);
}

TEST(ParseTest, HelpAndVersionSucceed) {
    EXPECT_EQ(ExitCode({"--help"}), 0);
    EXPECT_EQ(ExitCode({"-h"}), 0);
    EXPECT_EQ(ExitCode({"--version"}), 0);
}

TEST(ParseTest, UnknownOptionFails) {
    EXPECT_GT(ExitCode({"game", "--no-such-option"}), 0);
}

TEST(ParseTest, ExtraPositionalFails) {
    // Arguments for the game must come after "--".
    EXPECT_GT(ExitCode({"game", "extra"}), 0);
}

TEST(ParseTest, OptionMissingValueFails) {
    EXPECT_GT(ExitCode({"--game"}), 0);
}

// --- The game ----------------------------------------------------------------

TEST(ParseTest, GameAsPositional) {
    const auto cli = ParseOk({GAME_ID});
    EXPECT_EQ(cli.game, GAME_ID);
    EXPECT_TRUE(cli.game_args.empty());
    EXPECT_FALSE(cli.log_append);
    EXPECT_FALSE(cli.headless) << "a window by default";
    EXPECT_FALSE(cli.override_root.has_value());
    EXPECT_FALSE(cli.add_game_folder.has_value());
}

TEST(ParseTest, GameAsOption) {
    EXPECT_EQ(ParseOk({"-g", GAME_ID}).game, GAME_ID);
    EXPECT_EQ(ParseOk({"--game", GAME_ID}).game, GAME_ID);
    EXPECT_EQ(ParseOk({"--game=" + std::string(GAME_ID)}).game, GAME_ID);
}

TEST(ParseTest, NoGameIsAllowed) {
    // --log-append alone parses; main reports the missing game after logging starts.
    const auto cli = ParseOk({"--log-append"});
    EXPECT_FALSE(cli.game.has_value());
    EXPECT_TRUE(cli.log_append);
}

TEST(ParseTest, Headless) {
    EXPECT_TRUE(ParseOk({GAME_ID, "--headless"}).headless);
    EXPECT_FALSE(ParseOk({GAME_ID, "--", "--headless"}).headless) << "the game's";
}

TEST(ParseTest, ConfigModes) {
    const auto none = ParseOk({GAME_ID});
    EXPECT_FALSE(none.config_global);
    EXPECT_FALSE(none.config_clean);
    EXPECT_TRUE(ParseOk({GAME_ID, "--config-global"}).config_global);
    EXPECT_TRUE(ParseOk({GAME_ID, "--config-clean"}).config_clean);
    EXPECT_FALSE(ParseOk({GAME_ID, "--", "--config-clean"}).config_clean) << "the game's";
    EXPECT_GT(ExitCode({GAME_ID, "--config-global", "--config-clean"}), 0) << "one or the other";
}

// --- Arguments after "--" ----------------------------------------------------

TEST(ParseTest, ArgumentsAfterDoubleDashGoToTheGame) {
    const auto cli = ParseOk({GAME_ID, "--", "a", "b c"});
    EXPECT_EQ(cli.game, GAME_ID);
    EXPECT_EQ(cli.game_args, (std::vector<std::string>{"a", "b c"}));
}

TEST(ParseTest, OptionsAfterDoubleDashAreNotParsed) {
    const auto cli = ParseOk({GAME_ID, "--", "--log-append", "-g", "other", "--"});
    EXPECT_FALSE(cli.log_append);
    EXPECT_EQ(cli.game, GAME_ID);
    EXPECT_EQ(cli.game_args, (std::vector<std::string>{"--log-append", "-g", "other", "--"}));
}

TEST(ParseTest, GameAfterDoubleDash) {
    // shadPS5 -- <game> <args...>
    const auto cli = ParseOk({"--log-append", "--", GAME_ID, "a"});
    EXPECT_EQ(cli.game, GAME_ID);
    EXPECT_EQ(cli.game_args, (std::vector<std::string>{"a"}));
    EXPECT_TRUE(cli.log_append);
}

TEST(ParseTest, EmptyArgumentsAfterDoubleDash) {
    const auto cli = ParseOk({GAME_ID, "--"});
    EXPECT_EQ(cli.game, GAME_ID);
    EXPECT_TRUE(cli.game_args.empty());
}

// --- Other options -----------------------------------------------------------

TEST(ParseTest, FullLineForTheLog) {
    EXPECT_EQ(ParseOk({GAME_ID, "--", "two words"}).full_line,
              std::string("shadPS5 ") + GAME_ID + " -- \"two words\"");
}

TEST_F(ParseDirTest, OverrideRootMustExist) {
    const auto cli = ParseOk({GAME_ID, "--override-root", Str(root)});
    ASSERT_TRUE(cli.override_root.has_value());
    EXPECT_EQ(*cli.override_root, root);

    EXPECT_GT(ExitCode({GAME_ID, "--override-root", Str(root / "missing")}), 0);
}

TEST_F(ParseDirTest, AddGameFolderMustExist) {
    const auto cli = ParseOk({"--add-game-folder", Str(root)});
    ASSERT_TRUE(cli.add_game_folder.has_value());
    EXPECT_EQ(*cli.add_game_folder, root);
    EXPECT_FALSE(cli.game.has_value());

    EXPECT_GT(ExitCode({"--add-game-folder", Str(root / "missing")}), 0);
    Touch(root / "file");
    EXPECT_GT(ExitCode({"--add-game-folder", Str(root / "file")}), 0);
}

TEST_F(ParseDirTest, NonAsciiPath) {
    // "παιχνίδι" (Greek), written as UTF-8 bytes.
    const std::string name = "\xCF\x80\xCE\xB1\xCE\xB9\xCF\x87\xCE\xBD\xCE\xAF\xCE\xB4\xCE\xB9";
    const auto dir = root / Core::PathFromUTF8(name);
    fs::create_directories(dir);
    const auto cli = ParseOk({"--override-root", Str(dir), Str(dir)});
    ASSERT_TRUE(cli.override_root.has_value());
    EXPECT_EQ(*cli.override_root, dir);
    EXPECT_EQ(Core::PathFromUTF8(*cli.game), dir);
}

TEST(GetUTF8ArgumentsTest, ReturnsTheProgramsArguments) {
    // On Windows the arguments come from the real command line, so only check that the
    // program's own name is there; elsewhere argv is copied.
    char name[] = "shadPS5";
    char game[] = "PPSA01234";
    char* argv[] = {name, game, nullptr};
    const auto args = Core::GetUTF8Arguments(2, argv);
    ASSERT_FALSE(args.empty());
#ifndef _WIN32
    EXPECT_EQ(args, (std::vector<std::string>{"shadPS5", "PPSA01234"}));
#endif
}

// --- ResolveGamePath ---------------------------------------------------------

TEST_F(ResolveTest, ExistingFileIsUsedAsIs) {
    MakeGame(root / "game");
    const auto eboot = root / "game" / "eboot.bin";
    EXPECT_EQ(Core::ResolveGamePath(Str(eboot), {}), eboot);
}

TEST_F(ResolveTest, ExistingFolderIsUsedAsIs) {
    // Run adds eboot.bin to a folder.
    MakeGame(root / "game");
    EXPECT_EQ(Core::ResolveGamePath(Str(root / "game"), {}), root / "game");
}

TEST_F(ResolveTest, PathInsideArchive) {
    Touch(root / "game.zar");
    const auto inside = root / "game.zar" / "eboot.bin";
    EXPECT_EQ(Core::ResolveGamePath(Str(inside), {}), inside);
}

TEST_F(ResolveTest, IdIsSearchedInInstallFolders) {
    MakeGame(root / "second" / "nested" / GAME_ID);
    fs::create_directories(root / "first");
    const auto found = Core::ResolveGamePath(GAME_ID, {root / "first", root / "second"});
    EXPECT_EQ(found, root / "second" / "nested" / GAME_ID / "eboot.bin");
}

TEST_F(ResolveTest, FirstInstallFolderWins) {
    MakeGame(root / "first" / GAME_ID);
    MakeGame(root / "second" / GAME_ID);
    const auto found = Core::ResolveGamePath(GAME_ID, {root / "first", root / "second"});
    EXPECT_EQ(found, root / "first" / GAME_ID / "eboot.bin");
}

TEST_F(ResolveTest, GameDirectlyInAnyFolderWinsOverDeeperOne) {
    // Every folder is checked at the top level before any is searched deeper.
    MakeGame(root / "first" / "nested" / GAME_ID);
    MakeGame(root / "second" / GAME_ID);
    const auto found = Core::ResolveGamePath(GAME_ID, {root / "first", root / "second"});
    EXPECT_EQ(found, root / "second" / GAME_ID / "eboot.bin");
}

TEST_F(ResolveTest, SearchStopsAtDepthFive) {
    // The game folder is checked from the folder above it, so depth 5 reaches
    // <install>/1/2/3/4/5/<id>, but not one level deeper.
    MakeGame(root / "ok" / "1" / "2" / "3" / "4" / "5" / GAME_ID);
    MakeGame(root / "deep" / "1" / "2" / "3" / "4" / "5" / "6" / GAME_ID);
    EXPECT_TRUE(Core::ResolveGamePath(GAME_ID, {root / "ok"}).has_value());
    EXPECT_FALSE(Core::ResolveGamePath(GAME_ID, {root / "deep"}).has_value());
}

TEST_F(ResolveTest, NotFound) {
    MakeGame(root / "PPSA09999");
    EXPECT_FALSE(Core::ResolveGamePath(GAME_ID, {root}).has_value());
    EXPECT_FALSE(Core::ResolveGamePath(GAME_ID, {}).has_value());
    EXPECT_FALSE(Core::ResolveGamePath(Str(root / "missing" / "eboot.bin"), {root}).has_value());
}
