// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-22  Started from shadPS4's emulator.h, start-up only
//   2026-11-24  The game's modules are in shadPS4's Singleton<Linker>, the emulator resets it
//               when it runs a game again or goes.
//   2026-12-07  Run can show the game in a window, with SDL's event loop on the calling thread,
//               as shadPS4's does; without a window, or one that can't be made, it runs as
//               before.
//   2026-12-08  WindowTitle, as shadPS4's window title.

#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/file_format/param.h"

namespace Frontend {
class WindowSDL;
}

namespace Vulkan {
class Presenter;
}

namespace Core {

class Linker;
class Module;

class Emulator {
public:
    Emulator();
    ~Emulator();

    /**
     * Whether Run shows the game in a window. Closing the window ends the emulator, as the
     * game's exit does, for now. Off by default.
     */
    void SetWindowed(bool windowed) {
        m_windowed = windowed;
    }

    /**
     * The window's title, as shadPS4's: the version, the branch and git description when this
     * isn't a release, the remote's owner when it isn't shadps5-emu, then
     * "<id> - <title> <<app version>>".
     */
    static std::string WindowTitle(std::string_view id, std::string_view title,
                                   std::string_view app_version);

    /**
     * Prepares a game and loads its eboot and dependent modules.
     *
     * @param file        The game's eboot.bin, or its folder
     * @param args        Arguments for the game; the eboot's path when empty
     * @param game_folder The game's root folder; the eboot's folder when not given
     * @param append_log  Add to the game's log instead of replacing it
     *
     * @returns False if the game can't be started.
     */
    bool Load(std::filesystem::path file, std::vector<std::string> args,
              std::optional<std::filesystem::path> game_folder = std::nullopt,
              bool append_log = false);

    // Loads and executes a game. Guest exit terminates the emulator process.
    bool Run(std::filesystem::path file, std::vector<std::string> args,
             std::optional<std::filesystem::path> game_folder = std::nullopt,
             bool append_log = false);

    // The running game's sce_sys/param.json; empty (GameId() is "") if it has none.
    [[nodiscard]] const Param& GetParam() const {
        return m_param;
    }

    // The linker with the game's modules, until the next Load or Run or the emulator goes; null if
    // the game wasn't loaded.
    [[nodiscard]] Linker* GetLinker() const;

    // The loaded eboot, module 0; null if it wasn't loaded.
    [[nodiscard]] const Module* GetEboot() const;

private:
    // Unloads the game's modules from the linker.
    void ReleaseGame();
    // The window and its presenter; false, with neither, if one of them can't be made.
    bool OpenWindow();
    void CloseWindow();

    Param m_param;
    std::vector<std::string> m_args;
    bool m_loaded = false;
    bool m_windowed = false;
    // The presenter goes before its window.
    std::unique_ptr<Frontend::WindowSDL> m_window;
    std::unique_ptr<Vulkan::Presenter> m_presenter;
};

} // namespace Core
