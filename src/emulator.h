// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-22  Started from shadPS4's emulator.h, start-up only
//   2026-11-24  The game's modules are in shadPS4's Singleton<Linker>, the emulator resets it
//               when it runs a game again or goes.

#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/file_format/param.h"

namespace Core {

class Linker;
class Module;

class Emulator {
public:
    Emulator();
    ~Emulator();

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

    Param m_param;
    std::vector<std::string> m_args;
    bool m_loaded = false;
};

} // namespace Core
