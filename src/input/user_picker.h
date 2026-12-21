// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  The user picker's overlay: who is using the new controller.

#pragma once

#include "imgui/imgui_layer.h"

namespace Input {

/// Shows the picker, as Input::GetPicker gives it, over the game while it is open.
class UserPickerLayer final : public ImGui::Layer {
public:
    void Draw() override;
};

} // namespace Input
