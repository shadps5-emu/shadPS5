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

#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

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

class DebugStateImpl {
    friend class Core::Devtools::Layer;
    friend class Core::Devtools::Widget::FrameGraph;

    std::atomic_int32_t flip_frame_count = 0;
    // Counted during the frame, then folded into a running average when the frame flips. The raw
    // per frame count changes too fast to read while playing, so only the average is shown.
    std::atomic_int32_t draw_call_count = 0;
    std::atomic<float> draw_call_count_avg = 0.0f;

public:
    float Framerate = 1.0f / 60.0f;
    float FrameDeltaTime;

    std::pair<u32, u32> output_resolution{};

    std::mutex shader_dump_list_mutex;
    std::vector<ShaderDump> shader_dump_list{};

    // Adds a shader to the list, unless one of the same name is there.
    void CollectShader(ShaderDump shader);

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
