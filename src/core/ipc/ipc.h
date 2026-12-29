// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-29  shadPS4's protocol, as shadLauncher5 speaks it. The commands are given to it, the
//               end of the input ends it, and a bad number doesn't stop the emulator.
//   2026-12-29  PATCH_MEMORY. The game is loaded once START comes, after its patches.
//   2026-12-29  ERROR.

#pragma once

#include <chrono>
#include <functional>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>

#include "core/memory_patcher.h"

namespace Core {

/**
 * The launcher's control of the emulator, over its standard streams.
 *
 * It's on when the launcher sets the environment variable SHADPS5_ENABLE_IPC to "true". Everything
 * is UTF-8 lines. The emulator's start with ';', on stderr:
 *   #IPC_ENABLED, its capabilities, #IPC_END
 * ENABLE_EMU_CONTROL is PAUSE, RESUME, STOP and TOGGLE_FULLSCREEN. ENABLE_MEMORY_PATCH is
 * PATCH_MEMORY.
 *   ERROR text               the emulator is about to end because of this. It can also come before
 *                            #IPC_ENABLED, as when there's no such game.
 *
 * The launcher's come on stdin, each argument on its own line:
 *   RUN                      sent after #IPC_END: the launcher is there
 *   START                    load the game, with the patches sent before, and run it
 *   PAUSE, RESUME
 *   STOP                     end the emulator
 *   TOGGLE_FULLSCREEN
 *   ADJUST_VOLUME volume is_game_specific
 *   RELOAD_INPUTS game_id
 *   PATCH_MEMORY name address value target size is_offset little_endian mask mask_offset
 *                            see MemoryPatch
 */
class IPC {
public:
    // What the launcher's commands do. Called on the thread that reads them, which has to be able
    // to read RESUME while the game is paused: so they can't wait for a lock that a game's thread
    // may have been paused with, as the log's.
    struct Commands {
        std::function<void()> pause;
        std::function<void()> resume;
        std::function<void()> stop;
        std::function<void()> toggle_fullscreen;
        std::function<void(int volume, bool game_specific)> adjust_volume;
        std::function<void(const std::string& game_id)> reload_inputs;
        // Not called while the game is paused: it's resumed for that.
        std::function<void(MemoryPatch patch)> patch_memory;
        // The launcher is gone, or closed its end: no command comes after it.
        std::function<void()> closed;
    };

    /// Whether the launcher that started the emulator asked for it.
    [[nodiscard]] static bool IsRequested();

    /// Tells the launcher why the emulator ends.
    static void SendError(std::ostream& out, std::string_view error);

    /// The streams have to outlast the thread that reads the commands, which only ends with the
    /// input.
    IPC(std::istream& in, std::ostream& out, Commands commands);
    ~IPC();

    IPC(const IPC&) = delete;
    IPC& operator=(const IPC&) = delete;

    /// Says what the emulator can do and waits for RUN. False if the launcher doesn't answer in
    /// time, stops the emulator or is gone.
    [[nodiscard]] bool Connect(std::chrono::milliseconds timeout = std::chrono::seconds{5});

    /// Waits for START. False if the launcher stops the emulator first, or is gone.
    [[nodiscard]] bool WaitForStart();

private:
    struct State;
    static void ReadCommands(State& state);

    std::shared_ptr<State> m_state;
};

} // namespace Core
