// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The text an ImGui widget draws, in a frame of its own ImGui context, for tests that don't
// present. Not while a presenter has ImGui started.

#pragma once

#include <string>
#include <imgui.h>
#include <imgui_internal.h>

namespace TestImGui {

template <typename Draw>
std::string DrawnText(Draw draw) {
    ImGuiContext* context = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2{1280.0f, 720.0f};
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    draw();
    std::string text = GImGui->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::EndFrame();
    ImGui::DestroyContext(context);
    return text;
}

} // namespace TestImGui
