// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the F3 overlay of the four players, who is in each, what
//               drives them, and saving a device for one by pressing a key or button on it.

// Not a port of shadPS4: it has no per-player device assignment. It reads the players through
// Input::GetPlayers and changes them through the router; it owns no state of its own beyond
// whether it is open.

#pragma once

#include "imgui/imgui_layer.h"

namespace Input {

class PortConfig final : public ImGui::Layer {
public:
    static PortConfig& Instance();

    // Shows or hides the overlay. Hiding it cancels a capture in progress, so that a
    // half-finished assignment can't be left armed and swallowing presses after it is gone.
    static void Toggle();
    [[nodiscard]] static bool IsOpen();

    void Draw() override;
    bool ShouldKeepDrawing() override;

private:
    void DrawPlayerRow(int player);

    bool m_open = false;
};

} // namespace Input
