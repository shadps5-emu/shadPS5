// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's msgdialog_ui.h: a layer that's always there, and draws the open
//               dialog. It has the gamepad while there's one.

#pragma once

#include "common/types.h"
#include "imgui/imgui_layer.h"

namespace Libraries::MsgDialog {

class MsgDialogUi final : public ImGui::Layer {
public:
    void Draw() override;
    bool ShouldKeepDrawing() override;
    void OnShutdown() override;

private:
    // Takes the gamepad for the dialog, or gives it back.
    void TakeGamepad(bool take);

    u64 drawn_id = 0; // the dialog in the last frame
    bool has_gamepad = false;
};

} // namespace Libraries::MsgDialog
