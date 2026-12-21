// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  The user picker's overlay: who is using the new controller, the users who can
//               take it in their colours, and the controller's buttons for choosing.

#include <imgui.h>

#include "input/controller.h"
#include "input/user_picker.h"

namespace Input {

void UserPickerLayer::Draw() {
    const Picker picker = GetPicker();
    if (!picker.open) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2{0.5f, 0.5f});
    ImGui::SetNextWindowBgAlpha(0.9f);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    if (!ImGui::Begin("##UserPicker", nullptr, flags)) {
        ImGui::End();
        return;
    }
    ImGui::TextUnformatted("Who is using this controller?");
    ImGui::TextDisabled("%s", picker.device_name.c_str());
    ImGui::Separator();
    if (picker.users.empty()) {
        ImGui::TextUnformatted("Every user has a controller, and no one else can log in.");
    }
    for (int i = 0; i < static_cast<int>(picker.users.size()); i++) {
        const auto& user = picker.users[i];
        const int colour = user.colour >= 1 && user.colour <= MaxPlayers ? user.colour - 1 : 0;
        const auto c = g_user_colours[colour];
        ImGui::PushID(i);
        ImGui::ColorButton("##colour", ImVec4{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, 1.0f},
                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder);
        ImGui::SameLine();
        ImGui::Selectable(user.name.c_str(), i == picker.selected);
        ImGui::PopID();
        if (!user.logged_in) {
            ImGui::SameLine();
            ImGui::TextDisabled("(logs in)");
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("D-pad: choose    Cross: confirm    Circle: cancel");
    ImGui::End();
}

} // namespace Input
