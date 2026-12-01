// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-22  Started from shadPS4's emulator.h, start-up only

#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/file_format/param.h"

namespace Core {

class Module;

class Emulator {
public:
    Emulator();
    ~Emulator();

    /**
     * Prepares a game, loads its eboot and logs what will run. Running it is not implemented yet.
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

    // The loaded eboot, until the next Run; null if it wasn't loaded.
    // TODO: the linker owns the modules, as in shadPS4.
    [[nodiscard]] const Module* GetEboot() const {
        return m_eboot.get();
    }

private:
    Param m_param;
    std::unique_ptr<Module> m_eboot;
};

} // namespace Core
