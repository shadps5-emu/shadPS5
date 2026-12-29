// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Cut down from shadPS4's debug_state.h to what the overlay shows so far: the menu
//               bar's flag, the frame rate and the flip count, and the output resolution. No
//               pausing, frame dumps, shader list or draw counts yet.
//   2026-12-18  ShadPS4's shader dump list and CollectShader, for the shader list: the shaders the
//               game creates, with their header as text and their program. The list has a lock, as
//               games create shaders on any thread.
//   2026-12-18  shadPS4's draw call count, which the command processor counts, and its average,
//               taken at each flip. No dispatch count yet.
//   2026-12-18  A shader dump keeps its instructions as text, once shown, for the shader list.
//   2026-12-26  The frame rate is the game's flips of the last second, instead of an average of 60
//               frames, which a single long one held down for seconds.
//   2026-12-29  shadPS4's pause of the game's threads. A paused thread waits for a flag, not for a
//               second signal, which could come before it sleeps.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <pthread.h>
#endif

#include "common/types.h"

namespace Core::Devtools {
class Layer;
namespace Widget {
class FrameGraph;
} // namespace Widget
} // namespace Core::Devtools

namespace DebugStateType {

extern bool showing_debug_menu_bar;

struct ShaderDump {
    std::string name; // "ps_0x0123456789abcdef"
    u64 address = 0;  // its code
    u32 size = 0;     // the binary's, in bytes
    std::string header;
    std::vector<u32> isa;           // the program, without the data after it
    std::string cache_isa_disasm{}; // its instructions as text, once shown
};

// The rate of the game's flips, over about the last second.
class FlipRate {
public:
    using Clock = std::chrono::steady_clock;

    void Add(Clock::time_point now) {
        std::scoped_lock lock{mutex};
        flips.push_back(now);
        // The last two stay however old they are, for a game that flips less than once a second.
        while (flips.size() > 2 && now - flips.front() > std::chrono::seconds{1}) {
            flips.pop_front();
        }
    }

    // 0 before the second flip. Goes down while the game doesn't flip.
    float Get(Clock::time_point now) {
        std::scoped_lock lock{mutex};
        if (flips.size() < 2) {
            return 0.0f;
        }
        using Seconds = std::chrono::duration<float>;
        const float frames = static_cast<float>(flips.size() - 1);
        const float rate = frames / std::max(Seconds{flips.back() - flips.front()}.count(), 1e-6f);
        const float since_last = Seconds{now - flips.back()}.count();
        // A late frame counts once it's later than half a second.
        return since_last > 0.5f ? std::min(rate, 1.0f / since_last) : rate;
    }

private:
    std::mutex mutex;
    std::deque<Clock::time_point> flips;
};

class DebugStateImpl {
    friend class Core::Devtools::Layer;
    friend class Core::Devtools::Widget::FrameGraph;

    std::atomic_int32_t flip_frame_count = 0;
    // Counted during the frame, then folded into a running average when the frame flips. The raw
    // per frame count changes too fast to read while playing, so only the average is shown.
    std::atomic_int32_t draw_call_count = 0;
    std::atomic<float> draw_call_count_avg = 0.0f;
    FlipRate flip_rate;

#ifdef _WIN32
    using ThreadID = unsigned long;
    std::vector<void*> suspended_threads; // their handles
#else
    using ThreadID = pthread_t;
#endif
    std::mutex guest_threads_mutex;
    std::vector<ThreadID> guest_threads;
    // 1 while they're paused. An int, which the host can wait for without a lock of its own.
    std::atomic<int> guest_threads_paused = 0;
    std::atomic<int> guest_threads_waiting = 0;
    std::atomic<u32> guest_pause_count = 0;

public:
    float FrameDeltaTime;

    std::pair<u32, u32> output_resolution{};

    std::mutex shader_dump_list_mutex;
    std::vector<ShaderDump> shader_dump_list{};

    // Adds a shader to the list, unless one of the same name is there.
    void CollectShader(ShaderDump shader);

    // A game's thread, from when it starts to run the game's code until it exits. One that starts
    // while the game is paused waits here.
    void AddCurrentThreadToGuestList();
    void RemoveCurrentThreadFromGuestList();

    // Stops the game's threads where they are, and its process time. Not for one of them to call.
    // They may hold locks of the emulator's, so until they're resumed the caller can't count on
    // any, as the log's.
    void PauseGuestThreads();
    void ResumeGuestThreads();

    [[nodiscard]] bool IsGuestThreadsPaused() const {
        return guest_threads_paused.load() != 0;
    }

    // How many times they've been paused: a sleep that ended early with another count was
    // interrupted by that.
    [[nodiscard]] u32 GetGuestPauseCount() const {
        return guest_pause_count.load();
    }

    // Where a paused thread is.
    void WaitWhilePaused();

    bool& IsShowingDebugMenuBar() {
        return showing_debug_menu_bar;
    }

    void IncFlipFrameNum() {
        // Low weight on the newest frame, so the average settles instead of jumping around.
        static constexpr float smoothing = 0.05f;
        const auto draws = draw_call_count.exchange(0, std::memory_order_relaxed);
        const auto draws_avg = draw_call_count_avg.load(std::memory_order_relaxed);
        draw_call_count_avg.store(draws_avg + (float(draws) - draws_avg) * smoothing,
                                  std::memory_order_relaxed);
        ++flip_frame_count;
        flip_rate.Add(FlipRate::Clock::now());
    }

    [[nodiscard]] float GetFramerate() {
        return flip_rate.Get(FlipRate::Clock::now());
    }

    void IncDrawCall() noexcept {
        draw_call_count.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] float GetDrawCallsAvg() const noexcept {
        return draw_call_count_avg.load(std::memory_order_relaxed);
    }

    u32 GetFrameNum() const {
        return flip_frame_count;
    }
};
} // namespace DebugStateType

extern DebugStateType::DebugStateImpl& DebugState;
