// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Who has the gamepad, for the tests of a window without the overlay's core.

#include "imgui/renderer/imgui_core.h"

namespace ImGui::Core {

static int g_captures = 0;

void AcquireGamepadInputCapture() {
    g_captures++;
}

void ReleaseGamepadInputCapture() {
    g_captures--;
}

bool IsGamepadInputCaptured() {
    return g_captures != 0;
}

} // namespace ImGui::Core
