// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#ifdef _WIN32
#include <windows.h>
#endif

#include "command_line.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/ipc/ipc.h"
#include "core/memory_patcher.h"
#include "core/user_settings.h"
#include "emulator.h"
#include "input/controller.h"
#include "sdl_window.h"

namespace {

// What the launcher's commands do. The window's and the input's are done by the main thread: this
// one has to stay free to resume the game.
Core::IPC::Commands LauncherCommands(Core::Emulator& emulator) {
    using Frontend::WindowSDL;
    return {
        .pause = [] { DebugState.PauseGuestThreads(); },
        .resume = [] { DebugState.ResumeGuestThreads(); },
        .stop =
            [&emulator] {
                // The main thread may be waiting for a paused thread's lock.
                DebugState.ResumeGuestThreads();
                emulator.RequestStop();
            },
        .toggle_fullscreen =
            [] { WindowSDL::Post([](WindowSDL& window) { window.ToggleFullscreen(); }); },
        // The audio backends look at it as they play.
        .adjust_volume =
            [](int volume, bool game_specific) {
                EmulatorSettings.SetVolumeSlider(volume, game_specific);
            },
        .reload_inputs =
            [](const std::string& game_id) {
                WindowSDL::Post([game_id](WindowSDL&) { Input::LoadBindings(game_id); });
            },
        .patch_memory = [](Core::MemoryPatch patch) { Core::MemoryPatcher::Add(std::move(patch)); },
        // No one is left to resume it.
        .closed = [] { DebugState.ResumeGuestThreads(); },
    };
}

// Ends the emulator with a launcher: its commands are still being read, and exit could wait for
// that.
[[noreturn]] void Quit(int status) {
    Common::Log::Flush();
    std::_Exit(status);
}

// Until the launcher starts the game. Ends the emulator if it's stopped instead.
void WaitForLauncher(Core::IPC& ipc) {
    if (!ipc.WaitForStart()) {
        LOG_INFO(Loader, "The launcher stopped the emulator before the game started");
        Quit(0);
    }
}

} // namespace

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
    if (Core::IPC::IsRequested()) {
        Common::SetFatalErrorListener(
            [](std::string_view error) { Core::IPC::SendError(std::cerr, error); });
    }

    EmulatorSettings.Load();
    if (cli.config_clean) {
        EmulatorSettings.SetConfigMode(ConfigMode::Clean);
    } else if (cli.config_global) {
        EmulatorSettings.SetConfigMode(ConfigMode::Global);
    }
    // Before the users, whose folders are in it.
    Common::FS::SetPs5Root(EmulatorSettings.GetSysFwDir());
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
        Common::ReportFatalError("No game given");
        return 1;
    }

    const auto eboot_path = Core::ResolveGamePath(*cli.game, EmulatorSettings.GetGameInstallDirs());
    if (!eboot_path) {
        LOG_ERROR(Loader, "Game ID or file path not found: {}", *cli.game);
        Common::ReportFatalError("Game ID or file path not found: " + *cli.game);
        return 1;
    }

    Core::Emulator emulator;
    std::optional<Core::IPC> ipc;
    if (Core::IPC::IsRequested()) {
        ipc.emplace(std::cin, std::cerr, LauncherCommands(emulator));
        if (!ipc->Connect()) {
            LOG_ERROR(Loader, "The launcher didn't answer");
            Quit(1);
        }
        // The patches come first, and the game has to be loaded with them.
        WaitForLauncher(*ipc);
    }
    // With a launcher, a game without its window would be out of sight and still run.
    emulator.SetWindowed(!cli.headless, ipc.has_value());
    if (!emulator.Run(*eboot_path, cli.game_args, cli.override_root, cli.log_append)) {
        if (ipc) {
            Quit(1);
        }
        return 1;
    }
    if (ipc) {
        // It may have been stopped while the game was loaded.
        WaitForLauncher(*ipc);
    }
    emulator.Start();
}
