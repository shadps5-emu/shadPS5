// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's shader_list.h: the list of the shaders the game created, searched
//               by name, each opened in a window of its own. There's no recompiler or decoder
//               yet, so a shader's window shows its program as hex dwords, or its header, not
//               its ISA, SPIR-V or GLSL, and has no patching.

#pragma once

#include <functional>
#include <span>
#include <string>
#include <vector>

#include "common/types.h"
#include "core/debug_state.h"

namespace Core::Devtools::Widget {

// The program as hex dwords, four to a line after the line's byte offset.
std::string ProgramText(std::span<const u32> isa);

class ShaderList {
    struct Selection {
        explicit Selection(int index);

        bool DrawShader(DebugStateType::ShaderDump& value,
                        const std::function<void(u64, u32)>& on_show_memory);

        int index{-1};
        bool open = true;
        bool showing_header = false;
    };

    std::vector<Selection> open_shaders{};

    char search_box[128]{};

public:
    bool open = false;

    // Called with a shader's code and size by its window's "Show in memory viewer".
    std::function<void(u64 address, u32 size)> on_show_memory;

    void Draw();
};

} // namespace Core::Devtools::Widget
