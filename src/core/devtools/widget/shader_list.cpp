// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's shader_list.cpp; see shader_list.h. A shader's window shows its
//               code's address and size, and its program as hex dwords, made once, or its
//               header, as shadPS4 shows its ISA or patch. The list is read under its lock, as
//               the game adds to it from its own threads.

#include <algorithm>
#include <cinttypes>
#include <iterator>
#include <mutex>
#include <fmt/format.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "imgui/imgui_std.h"
#include "shader_list.h"

using namespace ImGui;

namespace Core::Devtools::Widget {

// The program as hex dwords, four to a line after the line's byte offset.
std::string ProgramText(std::span<const u32> isa) {
    std::string text;
    auto out = std::back_inserter(text);
    for (size_t i = 0; i < isa.size(); i++) {
        if (i % 4 == 0) {
            fmt::format_to(out, "{}{:06x}:", i == 0 ? "" : "\n", i * sizeof(u32));
        }
        fmt::format_to(out, " {:08x}", isa[i]);
    }
    return text;
}

ShaderList::Selection::Selection(int index) : index(index) {}

bool ShaderList::Selection::DrawShader(DebugStateType::ShaderDump& value,
                                       const std::function<void(u64, u32)>& on_show_memory) {
    char name[64];
    snprintf(name, sizeof(name), "Shader %s", value.name.c_str());
    SetNextWindowSize({450.0f, 600.0f}, ImGuiCond_FirstUseEver);
    if (!Begin(name, &open, ImGuiWindowFlags_NoNav)) {
        End();
        return open;
    }

    Text("%s", value.name.c_str());
    SameLine();
    if (Button("Copy name")) {
        SetClipboardText(value.name.c_str());
    }
    Text("Code at %016" PRIx64 ", %u bytes", value.address, value.size);
    if (on_show_memory) {
        SameLine();
        if (Button("Show in memory viewer")) {
            on_show_memory(value.address, value.size);
        }
    }
    if (value.cache_isa_text.empty()) {
        value.cache_isa_text = ProgramText(value.isa);
    }
    const std::string& text = showing_header ? value.header : value.cache_isa_text;
    if (Button(showing_header ? "Show program" : "Show header")) {
        showing_header = !showing_header;
    }
    SameLine();
    if (Button("Copy")) {
        SetClipboardText(text.c_str());
    }
    Separator();

    if (BeginChild("##text", GetContentRegionAvail(), ImGuiChildFlags_None,
                   ImGuiWindowFlags_HorizontalScrollbar)) {
        TextUnformatted(text.data(), text.data() + text.size());
    }
    EndChild();

    End();
    return open;
}

void ShaderList::Draw() {
    std::scoped_lock lock{DebugState.shader_dump_list_mutex};
    for (auto it = open_shaders.begin(); it != open_shaders.end();) {
        auto& selection = *it;
        auto& shader = DebugState.shader_dump_list[selection.index];
        if (!selection.DrawShader(shader, on_show_memory)) {
            it = open_shaders.erase(it);
        } else {
            ++it;
        }
    }

    if (!open) {
        return;
    }
    SetNextWindowSize({500.0f, 600.0f}, ImGuiCond_FirstUseEver);
    if (!Begin("Shader list", &open)) {
        End();
        return;
    }

    if (!EmulatorSettings.IsShaderCollect()) {
        DrawCenteredText("Enable 'shader_collect' in config to see shaders");
        End();
        return;
    }

    InputTextEx("##search_shader", "Search by name", search_box, sizeof(search_box), {},
                ImGuiInputTextFlags_None);

    auto width = GetContentRegionAvail().x;
    int i = 0;
    for (const auto& shader : DebugState.shader_dump_list) {
        if (search_box[0] != '\0' && !shader.name.contains(search_box)) {
            i++;
            continue;
        }
        if (ButtonEx(shader.name.c_str(), {width, 20.0f}, ImGuiButtonFlags_NoHoveredOnFocus)) {
            if (std::find_if(open_shaders.begin(), open_shaders.end(),
                             [i](auto& v) { return v.index == i; }) == open_shaders.end()) {
                open_shaders.emplace_back(i);
            }
        }
        i++;
    }

    End();
}

} // namespace Core::Devtools::Widget
