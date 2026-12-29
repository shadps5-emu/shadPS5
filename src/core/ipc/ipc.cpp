// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-29  shadPS4's protocol, as shadLauncher5 speaks it: see ipc.h.
//   2026-12-29  PATCH_MEMORY.
//   2026-12-29  ERROR.

#include <array>
#include <charconv>
#include <condition_variable>
#include <cstdlib>
#include <istream>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/ipc/ipc.h"

namespace Core {

// Shared with the reading thread, which may outlast the IPC: nothing can stop its read.
struct IPC::State {
    State(std::istream& in_, std::ostream& out_, Commands commands_)
        : in{in_}, out{out_}, commands{std::move(commands_)} {}

    std::istream& in;
    std::ostream& out;
    Commands commands;

    std::mutex mutex;
    std::condition_variable changed;
    bool run = false;
    bool start = false;
    bool stopped = false; // by the launcher, or because it's gone

    void Set(bool State::* flag) {
        {
            std::scoped_lock lock{mutex};
            this->*flag = true;
        }
        changed.notify_all();
    }
};

namespace {

std::optional<int> ParseInt(std::string_view text) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

template <typename Func, typename... Args>
void Call(const Func& func, Args&&... args) {
    if (func) {
        func(std::forward<Args>(args)...);
    }
}

} // namespace

bool IPC::IsRequested() {
    const char* value = std::getenv("SHADPS5_ENABLE_IPC");
    return value != nullptr && std::string_view{value} == "true";
}

void IPC::SendError(std::ostream& out, std::string_view error) {
    std::string line = ";ERROR ";
    for (const char c : error) {
        // It's one line.
        line += c == '\n' || c == '\r' ? ' ' : c;
    }
    line += '\n';
    // In one piece, as other threads may write too.
    out << line << std::flush;
}

IPC::IPC(std::istream& in, std::ostream& out, Commands commands)
    : m_state{std::make_shared<State>(in, out, std::move(commands))} {
    std::thread{[state = m_state] {
        Common::SetCurrentThreadName("shadPS5:IPC");
        ReadCommands(*state);
    }}.detach();
}

IPC::~IPC() = default;

bool IPC::Connect(std::chrono::milliseconds timeout) {
    m_state->out << ";#IPC_ENABLED\n;ENABLE_MEMORY_PATCH\n;ENABLE_EMU_CONTROL\n;#IPC_END\n"
                 << std::flush;
    std::unique_lock lock{m_state->mutex};
    m_state->changed.wait_for(lock, timeout, [&] { return m_state->run || m_state->stopped; });
    return m_state->run && !m_state->stopped;
}

bool IPC::WaitForStart() {
    std::unique_lock lock{m_state->mutex};
    m_state->changed.wait(lock, [&] { return m_state->start || m_state->stopped; });
    return !m_state->stopped;
}

void IPC::ReadCommands(State& state) {
    const auto& commands = state.commands;
    std::string line;
    // A command may have to be read while the game's threads are paused, one of them maybe in the
    // allocator.
    line.reserve(1024);
    // False at the end of the input.
    const auto read = [&] {
        if (!std::getline(state.in, line)) {
            return false;
        }
        if (line.ends_with('\r')) {
            line.pop_back();
        }
        return true;
    };
    bool paused = false;

    while (read()) {
        if (line.empty()) {
            continue;
        }
        if (line == "RUN") {
            state.Set(&State::run);
        } else if (line == "START") {
            state.Set(&State::start);
        } else if (line == "PAUSE") {
            paused = true;
            Call(commands.pause);
        } else if (line == "RESUME") {
            Call(commands.resume);
            paused = false;
        } else if (line == "STOP") {
            state.Set(&State::stopped);
            Call(commands.stop);
        } else if (line == "TOGGLE_FULLSCREEN") {
            Call(commands.toggle_fullscreen);
        } else if (line == "ADJUST_VOLUME") {
            const auto volume = read() ? ParseInt(line) : std::nullopt;
            const auto game_specific = read() ? ParseInt(line) : std::nullopt;
            if (volume && *volume >= 0 && game_specific) {
                Call(commands.adjust_volume, *volume, *game_specific != 0);
            }
        } else if (line == "RELOAD_INPUTS") {
            // The game's ID, which may be empty.
            if (read()) {
                Call(commands.reload_inputs, line);
            }
        } else if (line == "PATCH_MEMORY") {
            // Its text may need the allocator, and applying it the log: neither can be counted on
            // while the game is paused.
            if (paused) {
                Call(commands.resume);
            }
            // All of the arguments are read, whatever they are: they aren't commands.
            MemoryPatch patch;
            for (auto* text :
                 {&patch.name, &patch.address, &patch.value, &patch.target, &patch.size}) {
                read();
                *text = line;
            }
            std::array<std::optional<int>, 4> numbers;
            for (auto& number : numbers) {
                number = read() ? ParseInt(line) : std::nullopt;
            }
            const auto [is_offset, little_endian, mask, mask_offset] = numbers;
            if (is_offset && little_endian && mask && mask_offset && *mask >= 0 &&
                *mask <= static_cast<int>(MemoryPatch::Mask::PatternJump)) {
                patch.is_offset = *is_offset != 0;
                patch.little_endian = *little_endian != 0;
                patch.mask = static_cast<MemoryPatch::Mask>(*mask);
                patch.mask_offset = *mask_offset;
                Call(commands.patch_memory, std::move(patch));
            } else {
                LOG_ERROR(Core, "The launcher sent a patch that isn't one: \"{}\"", patch.name);
            }
            if (paused) {
                Call(commands.pause);
            }
        } else {
            state.out << ";UNKNOWN CMD: " << line << std::endl;
        }
    }
    state.Set(&State::stopped);
    Call(commands.closed);
}

} // namespace Core
