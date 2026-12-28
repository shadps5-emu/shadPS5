// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  --headless: the game runs without a window.
//   2026-12-29  shadPS4's --config-global and --config-clean.

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace Core {

struct CommandLine {
    std::optional<std::string> game; // Path to a game file or folder, or a game ID (UTF-8)
    std::optional<std::filesystem::path> override_root;   // --override-root
    std::optional<std::filesystem::path> add_game_folder; // --add-game-folder
    bool log_append = false;                              // --log-append
    bool headless = false;                                // --headless
    bool config_global = false;                           // --config-global
    bool config_clean = false;                            // --config-clean
    std::vector<std::string> game_args;                   // Everything after "--"
    std::string full_line; // The whole command line in UTF-8, for the log
};
[[nodiscard]] std::vector<std::string> GetUTF8Arguments(int argc, char** argv);
[[nodiscard]] std::variant<CommandLine, int> ParseCommandLine(const std::vector<std::string>& args);
[[nodiscard]] std::optional<std::filesystem::path> ResolveGamePath(
    const std::string& game, const std::vector<std::filesystem::path>& install_dirs);
[[nodiscard]] std::filesystem::path PathFromUTF8(const std::string& utf8);

} // namespace Core
