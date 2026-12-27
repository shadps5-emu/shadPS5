// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-27  The window of shadPS4's error_dialog.cpp.

#include <algorithm>
#include <string>
#include <fmt/format.h>
#include <imgui.h>

#include "core/libraries/dialogs/error_dialog.h"
#include "core/libraries/dialogs/error_dialog_ui.h"
#include "imgui/imgui_std.h"
#include "imgui/renderer/imgui_core.h"

namespace Libraries::ErrorDialog {

using namespace ImGui;

static constexpr ImVec2 BUTTON_SIZE{100.0f, 30.0f};

bool ErrorDialogUi::ShouldKeepDrawing() {
    // Once more after it closes.
    return has_gamepad || GetOpenDialog().has_value();
}

void ErrorDialogUi::OnShutdown() {
    TakeGamepad(false);
    drawn_id = 0;
}

void ErrorDialogUi::TakeGamepad(bool take) {
    if (take && !has_gamepad) {
        Core::AcquireGamepadInputCapture();
    } else if (!take && has_gamepad) {
        Core::ReleaseGamepadInputCapture();
    }
    has_gamepad = take;
}

void ErrorDialogUi::Draw() {
    const auto dialog = GetOpenDialog();
    TakeGamepad(dialog.has_value());
    if (!dialog) {
        return;
    }
    const bool first_frame = dialog->id != drawn_id;
    drawn_id = dialog->id;

    const auto& io = GetIO();
    CentralizeNextWindow();
    SetNextWindowSize({std::min(io.DisplaySize.x, 500.0f), std::min(io.DisplaySize.y, 300.0f)});
    SetNextWindowCollapsed(false);
    if (first_frame || !io.NavActive) {
        SetNextWindowFocus();
    }
    KeepNavHighlight();
    if (Begin("Error Dialog##ErrorDialog", nullptr,
              ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings)) {
        const auto message =
            fmt::format("An error has occurred.\nCode: {:#010X}", dialog->error_code);
        DrawCenteredText(message.data(), message.data() + message.size(),
                         GetContentRegionAvail() - ImVec2{0.0f, 15.0f + BUTTON_SIZE.y});
        const auto ws = GetWindowSize();
        SetCursorPos({ws.x / 2.0f - BUTTON_SIZE.x / 2.0f, ws.y - 10.0f - BUTTON_SIZE.y});
        if (Button("OK", BUTTON_SIZE)) {
            Dismiss(dialog->id);
        }
        if (first_frame) {
            SetItemCurrentNavFocus();
        }
    }
    End();
}

} // namespace Libraries::ErrorDialog
