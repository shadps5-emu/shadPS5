// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "common/elf_info.h"

namespace Core {

// Stands in for the emulator, which gives the running game's info, in the tests without it.
class Emulator {
public:
    static void SetRunningGame(const std::string& title_id) {
        auto& info = Common::ElfInfo::Instance();
        info.game_serial = title_id;
        info.initialized = !title_id.empty();
    }
};

} // namespace Core

// The game with this title ID runs while this is there.
class RunningGame {
public:
    explicit RunningGame(const std::string& title_id) {
        Core::Emulator::SetRunningGame(title_id);
    }
    ~RunningGame() {
        Core::Emulator::SetRunningGame("");
    }
    RunningGame(const RunningGame&) = delete;
    RunningGame& operator=(const RunningGame&) = delete;
};
