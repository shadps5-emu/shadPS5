// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <filesystem>
#include <variant>

#ifdef _WIN32
#include <windows.h>
#endif

#include "command_line.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "core/user_settings.h"
#include "emulator.h"

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    auto parsed = Core::ParseCommandLine(Core::GetUTF8Arguments(argc, argv));
    if (const auto* exit_code = std::get_if<int>(&parsed)) {
        return *exit_code;
    }
    const auto& cli = std::get<Core::CommandLine>(parsed);

    Common::Log::Setup("shadps5.txt");
    LOG_INFO(Loader, "Command line: {}", cli.full_line);

    EmulatorSettings.Load();
    if (cli.config_clean) {
        EmulatorSettings.SetConfigMode(ConfigMode::Clean);
    } else if (cli.config_global) {
        EmulatorSettings.SetConfigMode(ConfigMode::Global);
    }
    UserSettings.Load();
    Common::Log::ApplySettings();

    if (cli.add_game_folder) {
        // Stored absolute, so it still works when shadPS5 runs from another folder.
        const auto dir = std::filesystem::absolute(*cli.add_game_folder);
        const auto folder = Common::FS::PathToUTF8String(dir);
        if (!EmulatorSettings.AddGameInstallDir(dir)) {
            LOG_INFO(Config, "Game folder already added: {}", folder);
            return 0;
        }
        if (!EmulatorSettings.Save()) {
            LOG_ERROR(Config, "Could not save the game folder: {}", folder);
            return 1;
        }
        LOG_INFO(Config, "Game folder successfully saved: {}", folder);
        return 0;
    }

    if (!cli.game) {
        LOG_ERROR(Loader, "No game given. Run shadPS5 --help for usage.");
        return 1;
    }

    const auto eboot_path = Core::ResolveGamePath(*cli.game, EmulatorSettings.GetGameInstallDirs());
    if (!eboot_path) {
        LOG_ERROR(Loader, "Game ID or file path not found: {}", *cli.game);
        return 1;
    }

    Core::Emulator emulator;
    emulator.SetWindowed(!cli.headless);
    if (!emulator.Run(*eboot_path, cli.game_args, cli.override_root, cli.log_append)) {
        return 1;
    }
    emulator.Start();
}
