// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  --headless: the game runs without a window.
//   2026-12-29  shadPS4's --config-global and --config-clean.

#include <iostream>
#include <CLI/CLI.hpp>

#ifdef _WIN32
#include <memory>
#include <shellapi.h>
#include <windows.h>
#endif

#include "command_line.h"
#include "common/path_util.h"
#include "common/scm_rev.h"

namespace Core {

namespace fs = std::filesystem;

std::filesystem::path PathFromUTF8(const std::string& utf8) {
    return fs::path{std::u8string{utf8.begin(), utf8.end()}};
}

std::vector<std::string> GetUTF8Arguments([[maybe_unused]] int argc, char** argv) {
#ifdef _WIN32
    int wargc = 0;
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> wargv{
        CommandLineToArgvW(GetCommandLineW(), &wargc), &LocalFree};
    if (wargv) {
        std::vector<std::string> args;
        args.reserve(wargc);
        for (int i = 0; i < wargc; ++i) {
            const wchar_t* warg = wargv.get()[i];
            const int size =
                WideCharToMultiByte(CP_UTF8, 0, warg, -1, nullptr, 0, nullptr, nullptr);
            std::string arg(size > 0 ? size - 1 : 0, '\0');
            if (size > 1) {
                WideCharToMultiByte(CP_UTF8, 0, warg, -1, arg.data(), size, nullptr, nullptr);
            }
            args.push_back(std::move(arg));
        }
        return args;
    }
    // Falls back to argv if Windows can't split its command line.
#endif
    return {argv, argv + argc};
}

std::variant<CommandLine, int> ParseCommandLine(const std::vector<std::string>& args) {
    CommandLine result;

    CLI::App app{"shadPS5 - PlayStation 5 emulator", "shadPS5"};

    const int argc = static_cast<int>(args.size());
    std::vector<const char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& arg : args) {
        argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);

    std::string override_root;
    std::string add_game_folder;

    app.add_option("guest_arg", result.game, "Game path or ID");
    app.add_option("-g,--game", result.game, "Game path or ID");
    app.add_option("--override-root", override_root, "Use this folder as the game's root folder")
        ->check(CLI::ExistingDirectory);
    app.add_flag("--log-append", result.log_append,
                 "Add to the game's log instead of replacing it");
    app.add_flag("--headless", result.headless, "Run the game without a window");
    auto* config_global =
        app.add_flag("--config-global", result.config_global, "Ignore the game's own settings");
    app.add_flag("--config-clean", result.config_clean,
                 "Ignore all saved settings and use the defaults")
        ->excludes(config_global);
    app.add_option("--add-game-folder", add_game_folder,
                   "Add a folder to search when a game is given by ID, then exit")
        ->check(CLI::ExistingDirectory);
    app.set_version_flag("--version", std::string{"shadPS5 "} + Common::g_version);
    app.footer("Arguments after -- are passed to the game.");

    for (int i = 0; i < argc; ++i) {
        const std::string& arg = args[i];
        if (i > 0) {
            result.full_line += ' ';
        }
        result.full_line += arg.find(' ') == std::string::npos ? arg : '"' + arg + '"';
    }

    if (argc <= 1) {
        std::cout << app.help();
        return 1;
    }

    // Arguments after the first "--" go to the game, only those before it are parsed.
    int parse_argc = argc;
    for (int i = 1; i < argc; ++i) {
        if (args[i] == "--") {
            parse_argc = i;
            result.game_args.assign(args.begin() + i + 1, args.end());
            break;
        }
    }

    try {
        app.parse(parse_argc, argv.data());
    } catch (const CLI::ParseError& e) {
        return app.exit(e);
    }

    if (!override_root.empty()) {
        result.override_root = PathFromUTF8(override_root);
    }
    if (!add_game_folder.empty()) {
        result.add_game_folder = PathFromUTF8(add_game_folder);
    }

    // shadPS5 -- <game> <args...>
    if (!result.game && !result.game_args.empty()) {
        result.game = result.game_args.front();
        result.game_args.erase(result.game_args.begin());
    }

    return result;
}

std::optional<fs::path> ResolveGamePath(const std::string& game,
                                        const std::vector<fs::path>& install_dirs) {
    const auto path = PathFromUTF8(game);

    // True if a folder in the path is really a .zar archive file, e.g. game.zar/eboot.bin.
    const auto archive_component_exists = [](const fs::path& p) {
        fs::path accum;
        for (const auto& comp : p) {
            accum /= comp;
            if (comp.extension() == ".zar") {
                std::error_code ec;
                return fs::is_regular_file(accum, ec);
            }
        }
        return false;
    };

    std::error_code ec;
    if (fs::exists(path, ec) || archive_component_exists(path)) {
        return path;
    }

    for (const int max_depth : {0, 5}) {
        for (const auto& install_dir : install_dirs) {
            if (auto found = Common::FS::FindGameByID(install_dir, game, max_depth)) {
                return found;
            }
        }
    }
    return std::nullopt;
}

} // namespace Core
