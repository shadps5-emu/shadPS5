// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's savedatadialog_ui.h: one layer, for whichever dialog is open.

#pragma once

#include <memory>
#include <vector>

#include "core/libraries/dialogs/save_data_dialog.h"
#include "imgui/imgui_layer.h"
#include "imgui/imgui_texture.h"

namespace Libraries::SaveDataDialog {

// Draws the open dialog over the game, and gives it the player's answer.
class SaveDataDialogLayer final : public ImGui::Layer {
public:
    void Draw() override;
    bool ShouldKeepDrawing() override;
    void OnShutdown() override;

private:
    // Changes to another dialog, or to none.
    void Show(std::shared_ptr<const Dialog> dialog);
    void DrawItem(size_t index, bool clickable);
    void DrawList(bool is_new);
    void DrawMessage(bool is_new);

    // All the presenter's thread's own.
    std::shared_ptr<const Dialog> m_dialog;
    std::vector<ImGui::Picture> m_icons; // the items'
};

} // namespace Libraries::SaveDataDialog
