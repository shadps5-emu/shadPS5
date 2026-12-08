// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Cut down from shadPS4's debug_state.h to what the overlay shows so far: the menu
//               bar's flag, the frame rate and the flip count, and the output resolution. No
//               pausing, frame dumps, shader list or draw counts yet.

#pragma once

#include <atomic>
#include <utility>

#include "common/types.h"

namespace Core::Devtools {
class Layer;
namespace Widget {
class FrameGraph;
} // namespace Widget
} // namespace Core::Devtools

namespace DebugStateType {

extern bool showing_debug_menu_bar;

class DebugStateImpl {
    friend class Core::Devtools::Layer;
    friend class Core::Devtools::Widget::FrameGraph;

    std::atomic_int32_t flip_frame_count = 0;

public:
    float Framerate = 1.0f / 60.0f;
    float FrameDeltaTime;

    std::pair<u32, u32> output_resolution{};

    bool& IsShowingDebugMenuBar() {
        return showing_debug_menu_bar;
    }

    void IncFlipFrameNum() {
        ++flip_frame_count;
    }

    u32 GetFrameNum() const {
        return flip_frame_count;
    }
};
} // namespace DebugStateType

extern DebugStateType::DebugStateImpl& DebugState;
