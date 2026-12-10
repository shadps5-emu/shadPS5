// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Cut down from shadPS4's debug_state.h to what the overlay shows so far: the menu
//               bar's flag, the frame rate and the flip count, and the output resolution. No
//               pausing, frame dumps, shader list or draw counts yet.
//   2026-12-10  shadPS4's shader dump list and CollectShader, for the shader list: the shaders the
//               game creates, with their header as text and their program. The list has a lock,
//               as games create shaders on any thread.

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
    std::vector<u32> isa;         // the program, without the data after it
    std::string cache_isa_text{}; // its dwords as text, once shown
};

class DebugStateImpl {
    friend class Core::Devtools::Layer;
    friend class Core::Devtools::Widget::FrameGraph;

    std::atomic_int32_t flip_frame_count = 0;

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
        ++flip_frame_count;
    }

    u32 GetFrameNum() const {
        return flip_frame_count;
    }
};
} // namespace DebugStateType

extern DebugStateType::DebugStateImpl& DebugState;
