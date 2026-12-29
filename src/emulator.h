// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-22  Started from shadPS4's emulator.h, start-up only
//   2026-11-24  The game's modules are in shadPS4's Singleton<Linker>, the emulator resets it
//               when it runs a game again or goes.
//   2026-12-13  On shadPS4's new linker: Run loads the game with execve into the process, and
//               Start runs it on its main thread, as shadPS4 does.
//   2026-12-16  Start can show the game in a window, with SDL's events on
//               its thread, as shadPS4's does; without a window, or one that can't be made, it
//               runs as before. WindowTitle, as shadPS4's window title.
//   2026-12-29  RequestStop, for the launcher.
//   2026-12-29  Start can need the window.

#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/file_format/param.h"
#include "core/kernel/exec.h"

namespace Frontend {
class WindowSDL;
}

namespace Vulkan {
class Presenter;
}

namespace Core {

struct LibraryInfo;
struct Proc;

class Emulator {
public:
    Emulator();
    ~Emulator();

    /**
     * Whether Start shows the game in a window. Closing the window ends the emulator, as the
     * game's exit does, for now. Off by default. When the window can't be opened, the game runs
     * without it, or the emulator ends if it's needed.
     */
    void SetWindowed(bool windowed, bool needed = false) {
        m_windowed = windowed;
        m_window_needed = needed;
    }

    /**
     * The window's title, as shadPS4's: the version, the branch and git description when this
     * isn't a release, the remote's owner when it isn't shadps5-emu, then
     * "<id> - <title> <<app version>>".
     */
    static std::string WindowTitle(std::string_view id, std::string_view title,
                                   std::string_view app_version);

    /**
     * Prepares a game and loads it, as execve does: its eboot, libkernel and the stack. Start
     * runs it.
     *
     * @param file        The game's eboot.bin, or its folder
     * @param args        Arguments for the game; the eboot's path when empty
     * @param game_folder The game's root folder; the eboot's folder when not given
     * @param append_log  Add to the game's log instead of replacing it
     *
     * @returns False if the game can't be started.
     */
    bool Run(std::filesystem::path file, std::vector<std::string> args,
             std::optional<std::filesystem::path> game_folder = std::nullopt,
             bool append_log = false);

    // The running game's sce_sys/param.json; empty (GameId() is "") if it has none.
    [[nodiscard]] const Param& GetParam() const {
        return m_param;
    }

    /**
     * Runs the game Run loaded: libkernel's process entry links its modules and jumps to its
     * entry, on its main thread, with the stack execve made. With a window, SDL's events are
     * handled on this thread until it's closed. Doesn't return.
     */
    [[noreturn]] void Start();

    /**
     * Makes Start end the emulator, as closing the window does, from any thread. Also before Start
     * is called.
     */
    void RequestStop();

    // The process with the game's modules, until the next Run or the emulator goes; null if the
    // game wasn't loaded.
    [[nodiscard]] Proc* GetProcess() const;

    // The loaded eboot; null if it wasn't loaded.
    [[nodiscard]] const LibraryInfo* GetEboot() const;

private:
    // Unloads the game's modules and stack from the process.
    void ReleaseGame();
    // The window and its presenter; false, with neither, if one of them can't be made.
    bool OpenWindow();
    void CloseWindow();

    Param m_param;
    bool m_loaded = false;
    ExecveImage m_image{};
    bool m_windowed = false;
    bool m_window_needed = false;
    std::atomic<bool> m_stop = false;
    // The presenter goes before its window.
    std::unique_ptr<Frontend::WindowSDL> m_window;
    std::unique_ptr<Vulkan::Presenter> m_presenter;
};

} // namespace Core
