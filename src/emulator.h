// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-22  Started from shadPS4's emulator.h, start-up only
//   2026-11-24  The game's modules are in shadPS4's Singleton<Linker>, the emulator resets it
//               when it runs a game again or goes.
//   2026-12-13  On shadPS4's new linker: Run loads the game with execve into the process, and
//               Start runs it on its main thread, as shadPS4 does.

#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/file_format/param.h"
#include "core/kernel/exec.h"

namespace Core {

struct LibraryInfo;
struct Proc;

class Emulator {
public:
    Emulator();
    ~Emulator();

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
     * entry, on its main thread, with the stack execve made. Doesn't return.
     */
    [[noreturn]] void Start();

    // The process with the game's modules, until the next Run or the emulator goes; null if the
    // game wasn't loaded.
    [[nodiscard]] Proc* GetProcess() const;

    // The loaded eboot; null if it wasn't loaded.
    [[nodiscard]] const LibraryInfo* GetEboot() const;

private:
    // Unloads the game's modules and stack from the process.
    void ReleaseGame();

    Param m_param;
    bool m_loaded = false;
    ExecveImage m_image{};
};

} // namespace Core
