// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's msgdialog_ui.cpp: the same window, for a copy of the dialog.

#include <algorithm>
#include <imgui.h>

#include "core/libraries/dialogs/message_dialog.h"
#include "core/libraries/dialogs/message_dialog_ui.h"
#include "imgui/imgui_std.h"
#include "imgui/renderer/imgui_core.h"

namespace Libraries::MsgDialog {

using namespace ImGui;
using CommonDialog::Result;

namespace {

constexpr ImVec2 BUTTON_SIZE{100.0f, 30.0f};
constexpr float PROGRESS_BAR_WIDTH{0.8f};

struct ButtonTexts {
    int count;
    const char* first;
    const char* second;
};

ButtonTexts GetButtonTexts(const Dialog& dialog) {
    switch (dialog.buttons) {
    case ButtonType::OK:
        return {1, "OK", ""};
    case ButtonType::YESNO:
    case ButtonType::YESNO_FOCUS_NO:
        return {2, "Yes", "No"};
    case ButtonType::OK_CANCEL:
    case ButtonType::OK_CANCEL_FOCUS_CANCEL:
        return {2, "OK", "Cancel"};
    case ButtonType::WAIT:
        return {1, "Wait", ""};
    case ButtonType::WAIT_CANCEL:
        return {2, "Wait", "Cancel"};
    case ButtonType::TWO_BUTTONS:
        return {2, dialog.button1.c_str(), dialog.button2.c_str()};
    case ButtonType::NONE:
        break;
    }
    return {0, "", ""};
}

const char* GetSystemMessage(SystemMessageType type) {
    switch (type) {
    case SystemMessageType::TRC_EMPTY_STORE:
        return "No product available in the store.";
    case SystemMessageType::CAMERA_NOT_CONNECTED:
        return "Camera not connected.";
    case SystemMessageType::PROSPERO_6:
    case SystemMessageType::PROSPERO_7:
    case SystemMessageType::PROSPERO_100:
        return "The game shows a message of the system's.";
    }
    return "";
}

void DrawUser(const Dialog& dialog, bool first_frame) {
    const auto ws = GetWindowSize();
    if (!dialog.msg.empty()) {
        DrawCenteredText(dialog.msg.data(), dialog.msg.data() + dialog.msg.size(),
                         GetContentRegionAvail() - ImVec2{0.0f, 15.0f + BUTTON_SIZE.y});
    }
    const auto [count, first, second] = GetButtonTexts(dialog);
    if (count == 0) {
        return;
    }
    const bool focus_first = dialog.buttons != ButtonType::YESNO_FOCUS_NO &&
                             dialog.buttons != ButtonType::OK_CANCEL_FOCUS_CANCEL;
    const bool refocus = first_frame || IsKeyPressed(ImGuiKey_GamepadFaceRight);
    SetCursorPos({
        ws.x / 2.0f - BUTTON_SIZE.x / 2.0f * static_cast<float>(count),
        ws.y - 10.0f - BUTTON_SIZE.y,
    });
    BeginGroup();
    // First button at the right, so we render the second button first
    if (count == 2) {
        PushID(2);
        if (Button(second, BUTTON_SIZE)) {
            switch (dialog.buttons) {
            case ButtonType::OK_CANCEL:
            case ButtonType::WAIT_CANCEL:
            case ButtonType::OK_CANCEL_FOCUS_CANCEL:
                Answer(dialog.id, ButtonId::INVALID, Result::USER_CANCELED);
                break;
            default:
                Answer(dialog.id, ButtonId::BUTTON2);
                break;
            }
        }
        if (refocus && !focus_first) {
            SetItemCurrentNavFocus();
        }
        PopID();
        SameLine();
    }
    PushID(1);
    if (Button(first, BUTTON_SIZE)) {
        Answer(dialog.id, ButtonId::BUTTON1);
    }
    if (refocus && focus_first) {
        SetItemCurrentNavFocus();
    }
    PopID();
    EndGroup();
}

void DrawProgressBar(const Dialog& dialog, bool first_frame) {
    DrawCenteredText(dialog.msg.c_str());
    const auto ws = GetWindowSize();
    SetCursorPos({
        ws.x * ((1 - PROGRESS_BAR_WIDTH) / 2.0f),
        ws.y - 10.0f - BUTTON_SIZE.y,
    });
    const bool has_cancel = dialog.bar == ProgressBarType::PERCENTAGE_CANCEL;
    float bar_width = PROGRESS_BAR_WIDTH * ws.x;
    if (has_cancel) {
        bar_width -= BUTTON_SIZE.x - 10.0f;
    }
    BeginGroup();
    ProgressBar(static_cast<float>(dialog.progress) / 100.0f, {bar_width, BUTTON_SIZE.y});
    if (has_cancel) {
        SameLine();
        if (Button("Cancel", BUTTON_SIZE)) {
            Answer(dialog.id, ButtonId::INVALID, Result::USER_CANCELED);
        }
        if (first_frame) {
            SetItemCurrentNavFocus();
        }
    }
    EndGroup();
}

void DrawSystemMessage(const Dialog& dialog, bool first_frame) {
    // TODO: Implement go to settings & user profile
    DrawCenteredText(GetSystemMessage(dialog.system));
    const auto ws = GetWindowSize();
    SetCursorPos({
        ws.x / 2.0f - BUTTON_SIZE.x / 2.0f,
        ws.y - 10.0f - BUTTON_SIZE.y,
    });
    if (Button("OK", BUTTON_SIZE)) {
        Answer(dialog.id, ButtonId::OK);
    }
    if (first_frame) {
        SetItemCurrentNavFocus();
    }
}

} // namespace

bool MsgDialogUi::ShouldKeepDrawing() {
    // Once more after it closes.
    return has_gamepad || IsDialogOpen();
}

void MsgDialogUi::OnShutdown() {
    TakeGamepad(false);
    // The next window starts with the focus where the dialog has it.
    drawn_id = 0;
}

void MsgDialogUi::TakeGamepad(bool take) {
    if (take && !has_gamepad) {
        Core::AcquireGamepadInputCapture();
    } else if (!take && has_gamepad) {
        Core::ReleaseGamepadInputCapture();
    }
    has_gamepad = take;
}

void MsgDialogUi::Draw() {
    const auto dialog = GetOpenDialog();
    TakeGamepad(dialog.has_value());
    if (!dialog) {
        return;
    }
    const bool first_frame = dialog->id != drawn_id;
    drawn_id = dialog->id;

    const auto& io = GetIO();
    const ImVec2 window_size{
        std::min(io.DisplaySize.x, 500.0f),
        std::min(io.DisplaySize.y, 300.0f),
    };
    CentralizeNextWindow();
    SetNextWindowSize(window_size);
    SetNextWindowCollapsed(false);
    if (first_frame || !io.NavActive) {
        SetNextWindowFocus();
    }
    KeepNavHighlight();
    if (Begin("Message Dialog##MessageDialog", nullptr,
              ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings)) {
        switch (dialog->mode) {
        case MsgDialogMode::USER_MSG:
            DrawUser(*dialog, first_frame);
            break;
        case MsgDialogMode::PROGRESS_BAR:
            DrawProgressBar(*dialog, first_frame);
            break;
        case MsgDialogMode::SYSTEM_MSG:
            DrawSystemMessage(*dialog, first_frame);
            break;
        }
    }
    End();
}

} // namespace Libraries::MsgDialog
