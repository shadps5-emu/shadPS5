// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-29  From shadPS4's Emulator::UpdatePlayTime: see play_time.h.

#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/thread.h"
#include "core/libraries/kernel/time.h"
#include "core/play_time.h"

namespace Core::PlayTime {

namespace {

constexpr u64 MicrosecondsPerSecond = 1'000'000;

std::mutex mutex;
std::string game;
// The process time up to which it's saved.
u64 saved_until{};
bool has_failed{};

// The seconds of "<hours>:<minutes>:<seconds>", or 0.
u64 ParseTime(const std::string& text) {
    std::istringstream in{text};
    u64 hours{}, minutes{}, seconds{};
    char first{}, second{};
    if (!(in >> hours >> first >> minutes >> second >> seconds) || first != ':' || second != ':') {
        return 0;
    }
    return hours * 3600 + minutes * 60 + seconds;
}

} // namespace

bool Add(const std::filesystem::path& file, std::string_view title_id, u64 seconds,
         s64 last_played) {
    std::vector<std::string> lines;
    size_t own_line = 0;
    bool found = false;
    if (std::ifstream in{file}; in) {
        for (std::string line; std::getline(in, line);) {
            if (line.ends_with('\r')) {
                line.pop_back();
            }
            std::istringstream words{line};
            std::string id, time;
            words >> id >> time;
            if (!found && id == title_id) {
                found = true;
                own_line = lines.size();
                seconds += ParseTime(time);
            }
            lines.push_back(std::move(line));
        }
    }
    if (!found) {
        own_line = lines.size();
        lines.emplace_back();
    }
    lines[own_line] = fmt::format("{} {}:{:02}:{:02} {}", title_id, seconds / 3600,
                                  seconds / 60 % 60, seconds % 60, last_played);

    // Beside it first, so the emulator's end meanwhile doesn't lose the other games' times.
    auto temporary = file;
    temporary += ".tmp";
    std::ofstream out{temporary, std::ios::trunc};
    for (const auto& line : lines) {
        out << line << '\n';
    }
    out.close();
    std::error_code error;
    if (!out.fail()) {
        std::filesystem::rename(temporary, file, error);
    }
    return !out.fail() && !error;
}

void Start(std::string_view title_id) {
    // It's a word of the file's.
    if (title_id.empty() || title_id.find_first_of(" \t\r\n") != std::string_view::npos) {
        return;
    }
    {
        std::scoped_lock lock{mutex};
        game = title_id;
        saved_until = Libraries::Kernel::sceKernelGetProcessTime();
    }
    // When it was last played, already.
    Save();
    // Until the emulator ends, as the game does.
    static std::once_flag started;
    std::call_once(started, [] {
        std::thread{[] {
            Common::SetCurrentThreadName("shadPS5:PlayTime");
            for (;;) {
                std::this_thread::sleep_for(std::chrono::minutes{1});
                Save();
            }
        }}.detach();
    });
}

void Save() {
    std::scoped_lock lock{mutex};
    if (game.empty()) {
        return;
    }
    // It stands still while the game is paused.
    const u64 now = Libraries::Kernel::sceKernelGetProcessTime();
    const u64 seconds = now > saved_until ? (now - saved_until) / MicrosecondsPerSecond : 0;
    const auto file = Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "play_time.txt";
    const auto unix_time = std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
    if (Add(file, game, seconds, unix_time)) {
        // What's left of a second counts the next time.
        saved_until += seconds * MicrosecondsPerSecond;
        has_failed = false;
    } else if (!has_failed) {
        // It's tried again with the next, as the launcher may be reading it.
        has_failed = true;
        LOG_WARNING(Loader, "Can't write {}", Common::FS::PathToUTF8String(file));
    }
}

} // namespace Core::PlayTime
