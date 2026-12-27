// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-27  The window of shadPS4's error_dialog.cpp, as a layer that's always there. It has
//               the gamepad while there's a dialog.

#pragma once

#include "common/types.h"
#include "imgui/imgui_layer.h"

namespace Libraries::ErrorDialog {

class ErrorDialogUi final : public ImGui::Layer {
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

} // namespace Libraries::ErrorDialog
