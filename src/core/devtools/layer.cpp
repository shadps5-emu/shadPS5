// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  From shadPS4's layer.cpp: the FPS counter, and with Ctrl+F10 the menu bar, the
//               frame info and the module list, with the help. No pausing, frame dumps,
//               shaders, GPU memory, memory map, display settings, options, quit window or
//               volume yet.
//   2026-12-08  shadPS4's memory map, and a disassembler and memory viewer, under Debug. They open
//               one another at an address.
//   2026-12-10  shadPS4's shader list, under GPU Tools. A shader's window opens its code in the
//               memory viewer.

#include "layer.h"

#include <SDL3/SDL_events.h>
#include <imgui.h>

#include "common/types.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "imgui/imgui_std.h"
#include "imgui_internal.h"
#include "widget/disassembler.h"
#include "widget/frame_graph.h"
#include "widget/memory_map.h"
#include "widget/memory_viewer.h"
#include "widget/module_list.h"
#include "widget/shader_list.h"

using namespace ImGui;
using namespace ::Core::Devtools;
using L = ::Core::Devtools::Layer;

static bool show_simple_fps = false;
static bool visibility_toggled = false;
static bool fps_pinned = false;

static float fps_scale = 1.0f;

static Widget::FrameGraph frame_graph;

static Widget::MemoryMapViewer memory_map;
static Widget::ModuleList module_list;
static Widget::ShaderList shader_list;
static Widget::Disassembler disassembler;
static Widget::MemoryViewer memory_viewer;

// clang-format off
static std::string help_text =
#include "help.txt"
    ;
// clang-format on

void L::DrawMenuBar() {
    bool open_popup_help = false;

    if (BeginMainMenuBar()) {
        if (BeginMenu("GPU Tools")) {
            MenuItem("Show frame info", nullptr, &frame_graph.is_open);
            MenuItem("Show shader list", nullptr, &shader_list.open);
            open_popup_help = MenuItem("Help & Tips");
            ImGui::EndMenu();
        }
        if (BeginMenu("Debug")) {
            MenuItem("Memory map", nullptr, &memory_map.open);
            MenuItem("Module list", nullptr, &module_list.open);
            MenuItem("Disassembler", nullptr, &disassembler.open);
            MenuItem("Memory viewer", nullptr, &memory_viewer.open);
            ImGui::EndMenu();
        }

        SameLine(ImGui::GetWindowWidth() - 30.0f);
        if (Button("X", ImVec2(25, 25))) {
            DebugState.IsShowingDebugMenuBar() = false;
        }

        EndMainMenuBar();
    }
    if (open_popup_help) {
        OpenPopup("HelpTips");
    }
}

void L::DrawAdvanced() {
    DrawMenuBar();

    frame_graph.Draw();

    if (BeginPopup("HelpTips", ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        CentralizeWindow();

        PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{10.0f});
        PushTextWrapPos(600.0f);

        const char* begin = help_text.data();
        TextUnformatted(begin, begin + help_text.size());

        PopTextWrapPos();
        PopStyleVar();

        EndPopup();
    }

    if (memory_map.open) {
        memory_map.Draw();
    }
    if (module_list.open) {
        module_list.Draw();
    }
    shader_list.Draw();
    disassembler.Draw();
    memory_viewer.Draw();
}

void L::DrawSimple() {
    const float frameRate = DebugState.Framerate;
    if (frameRate < 10) {
        PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.0f, 0.0f, 1.0f)); // Red
    } else if (frameRate >= 10 && frameRate < 20) {
        PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.0f, 1.0f)); // Orange
    } else {
        PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f)); // White
    }
    Text("%d FPS (%.1f ms)", static_cast<int>(std::round(frameRate)), 1000.0f / frameRate);
    PopStyleColor();
}

static void LoadSettings(const char* line) {
    int i;
    float f;
    if (sscanf(line, "fps_scale=%f", &f) == 1) {
        fps_scale = f;
        return;
    }
    if (sscanf(line, "show_advanced_debug=%d", &i) == 1) {
        DebugState.IsShowingDebugMenuBar() = i != 0;
        return;
    }
    if (sscanf(line, "show_frame_graph=%d", &i) == 1) {
        frame_graph.is_open = i != 0;
        return;
    }
    if (sscanf(line, "show_memory_map=%d", &i) == 1) {
        memory_map.open = i != 0;
        return;
    }
    if (sscanf(line, "show_module_list=%d", &i) == 1) {
        module_list.open = i != 0;
        return;
    }
    if (sscanf(line, "show_disassembler=%d", &i) == 1) {
        disassembler.open = i != 0;
        return;
    }
    if (sscanf(line, "show_memory_viewer=%d", &i) == 1) {
        memory_viewer.open = i != 0;
        return;
    }
    if (sscanf(line, "show_shader_list=%d", &i) == 1) {
        shader_list.open = i != 0;
        return;
    }
}

void L::SetupSettings() {
    // The windows open one another at an address.
    memory_map.on_open_address = [](u64 address) { memory_viewer.GoTo(address); };
    shader_list.on_show_memory = [](u64 address, u32 size) { memory_viewer.GoTo(address, size); };
    disassembler.on_show_memory = [](u64 address) { memory_viewer.GoTo(address); };
    memory_viewer.on_disassemble = [](u64 address) {
        disassembler.open = true;
        disassembler.GoTo(address);
    };

    frame_graph.is_open = true;
    show_simple_fps = EmulatorSettings.IsShowFpsCounter();
    visibility_toggled = show_simple_fps;

    using SettingLoader = void (*)(const char*);

    ImGuiSettingsHandler handler{};
    handler.TypeName = "DevtoolsLayer";
    handler.TypeHash = ImHashStr(handler.TypeName);
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
        if (std::string_view("Data") == name) {
            static_assert(std::is_same_v<decltype(&LoadSettings), SettingLoader>);
            return (void*)&LoadSettings;
        }
        return (void*)nullptr;
    };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* handle, const char* line) {
        if (handle != nullptr) {
            reinterpret_cast<SettingLoader>(handle)(line);
        }
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* buf) {
        buf->appendf("[%s][Data]\n", handler->TypeName);
        buf->appendf("fps_scale=%f\n", fps_scale);
        buf->appendf("show_advanced_debug=%d\n", DebugState.IsShowingDebugMenuBar());
        buf->appendf("show_frame_graph=%d\n", frame_graph.is_open);
        buf->appendf("show_memory_map=%d\n", memory_map.open);
        buf->appendf("show_module_list=%d\n", module_list.open);
        buf->appendf("show_disassembler=%d\n", disassembler.open);
        buf->appendf("show_memory_viewer=%d\n", memory_viewer.open);
        buf->appendf("show_shader_list=%d\n", shader_list.open);
        buf->append("\n");
    };
    AddSettingsHandler(&handler);
}

bool L::ShouldKeepDrawing() {
    return DebugState.IsShowingDebugMenuBar();
}

void L::Draw() {
    const auto io = GetIO();
    PushID("DevtoolsLayer");

    {
        const auto fn = DebugState.flip_frame_count.load();
        frame_graph.AddFrame(fn, DebugState.FrameDeltaTime);
    }

    if (IsKeyPressed(ImGuiKey_F10, false)) {
        if (io.KeyCtrl) {
            DebugState.IsShowingDebugMenuBar() ^= true;
        }
        visibility_toggled = true;
    }

    if (show_simple_fps) {
        if (Begin("Video Info", nullptr,
                  ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDecoration |
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking)) {
            if (visibility_toggled) {
                fps_pinned = true;
                visibility_toggled = false;
            }
            if (GetCurrentContext()->MovingWindow == GetCurrentWindowRead() &&
                IsMouseDragging(ImGuiMouseButton_Left)) {
                fps_pinned = false;
            }
            if (fps_pinned) {
                SetWindowPos({GetIO().DisplaySize.x - GetCurrentWindowRead()->SizeFull.x, 0.0f});
            }
            if (BeginPopupContextWindow()) {
#define M(label, value)                                                                            \
    if (MenuItem(label, nullptr, fps_scale == value))                                              \
    fps_scale = value
                M("0.5x", 0.5f);
                M("1.0x", 1.0f);
                M("1.5x", 1.5f);
                M("2.0x", 2.0f);
                M("2.5x", 2.5f);
                EndPopup();
#undef M
            }
            KeepWindowInside();
            SetWindowFontScale(fps_scale);
            DrawSimple();
        }
        End();
    }

    if (DebugState.IsShowingDebugMenuBar()) {
        PushFont(io.Fonts->Fonts[IMGUI_FONT_MONO]);
        PushID("DevtoolsLayer");
        DrawAdvanced();
        PopID();
        PopFont();
    }

    PopID();
}

namespace Overlay {

void TextCentered(const std::string& text) {
    float window_width = GetContentRegionAvail().x;
    float text_width = CalcTextSize(text.c_str()).x;
    float text_indentation = (window_width - text_width) * 0.5f;

    SetCursorPosX(text_indentation);
    Text("%s", text.c_str());
}

void ToggleSimpleFps() {
    show_simple_fps = !show_simple_fps;
    visibility_toggled = true;
}

void SetSimpleFps(bool enabled) {
    show_simple_fps = enabled;
    visibility_toggled = true;
}

} // namespace Overlay
