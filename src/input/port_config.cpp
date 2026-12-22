// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the F3 overlay, on shadPS5's input router.

#include <imgui.h>

#include "common/logging/log.h"
#include "input/controller.h"
#include "input/port_config.h"

namespace Input {

namespace {

void TextGrey(const char* text) {
    ImGui::TextColored(ImVec4{0.6f, 0.6f, 0.6f, 1.0f}, "%s", text);
}

} // namespace

PortConfig& PortConfig::Instance() {
    static PortConfig instance;
    return instance;
}

void PortConfig::Toggle() {
    auto& self = Instance();
    if (self.m_open) {
        // Cancel before closing: an armed capture with no window to show for it would go on
        // swallowing the first press of whatever the player did next.
        CancelCapture();
        self.m_open = false;
        RemoveLayer(&self);
        return;
    }
    self.m_open = true;
    AddLayer(&self);
}

bool PortConfig::IsOpen() {
    return Instance().m_open;
}

bool PortConfig::ShouldKeepDrawing() {
    return m_open;
}

void PortConfig::DrawPlayerRow(int player) {
    const auto view = GetPlayers()[player - 1];
    ImGui::PushID(player);
    ImGui::Text("Player %d", player);
    ImGui::SameLine(80.0f);
    if (view.user_id < 0) {
        // The saved device lives on the user, so with nobody on this seat there is nowhere to
        // put it. Say so rather than offering a button that would refuse.
        TextGrey("no user - give one this seat in the launcher's user manager");
        ImGui::PopID();
        return;
    }
    ImGui::Text("%s%s", view.user_name.c_str(), view.logged_in ? "" : " (signed out)");
    ImGui::SameLine(250.0f);
    if (!view.saved.empty()) {
        ImGui::TextUnformatted(view.saved.c_str());
    } else {
        TextGrey("no device saved");
    }
    // What drives it right now, which is not the same question as what is saved for it.
    ImGui::SameLine(570.0f);
    const bool driven = view.has_keyboard || view.has_pad;
    if (!driven) {
        TextGrey(view.logged_in ? "no controller" : "nothing connected");
    } else {
        ImGui::Text("%s%s%s", view.has_keyboard ? "keyboard" : "",
                    view.has_keyboard && view.has_pad ? " + " : "", view.has_pad ? "pad" : "");
    }
    // Signing a player in without a controller, for a game that won't start until a second
    // user is signed in, or out again. Only a seat nothing drives: one with a device in it is
    // somebody playing.
    ImGui::SameLine(710.0f);
    if (view.logged_in && !driven) {
        if (ImGui::SmallButton("sign out") && !SignOut(player)) {
            LOG_ERROR(Input, "Could not sign player {} out", player);
        }
    } else if (!view.logged_in && !driven) {
        if (ImGui::SmallButton("sign in") && !SignIn(player)) {
            LOG_ERROR(Input, "Could not sign player {} in", player);
        }
    }
    ImGui::SameLine(800.0f);
    if (CapturingPlayer() == player) {
        ImGui::TextColored(ImVec4{1.0f, 0.8f, 0.2f, 1.0f}, "press a key or button...");
        ImGui::SameLine();
        if (ImGui::SmallButton("cancel")) {
            CancelCapture();
        }
    } else {
        if (ImGui::SmallButton("assign")) {
            BeginCapture(player);
        }
        if (!view.saved.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("clear") && !Unassign(player)) {
                LOG_ERROR(Input, "Could not clear the device saved for player {}", player);
            }
        }
    }
    ImGui::PopID();
}

void PortConfig::Draw() {
    if (!m_open) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2{1000.0f, 0.0f}, ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Controller ports", &m_open)) {
        TextGrey("Which device drives which player. A pad nobody has claimed asks who is "
                 "holding it the first time you press a button on it.");
        TextGrey("\"Sign in\" seats a player with no controller, for a game that will not "
                 "start until a second user is signed in.");
        ImGui::Separator();
        for (int player = 1; player <= MaxPlayers; player++) {
            DrawPlayerRow(player);
        }
        ImGui::Separator();
        // The one caveat worth showing here rather than in the log, because it is the case
        // someone will hit and not understand.
        TextGrey("A pad that reports no serial can only be told apart by the USB socket it is "
                 "in, so moving it to another socket loses the assignment.");
    }
    ImGui::End();
    // Begin's close button writes through &m_open, so a window closed that way tidies up the
    // same things Toggle does.
    if (!m_open) {
        CancelCapture();
        RemoveLayer(this);
    }
}

} // namespace Input
