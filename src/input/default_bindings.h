// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The shadPS4  default bindings, fixed: its default.json's keys and
//               gamepad controls, without the config files, the bindings engine, the touch pad
//               or hotkeys.

// The window's keys and gamepads, as the pad.
//
// Keyboard: N, or keypad 2, is cross; B or keypad 6 circle; V or keypad 4 square; C or
// keypad 8 triangle. Q and U are L1 and R1, E and O L2 and R2, X and M L3 and R3. Enter is
// options. The arrows are the d-pad, WASD the left stick and IJKL the right stick.
// Gamepads: their buttons, d-pad, sticks and triggers as they are, start being options.
//
// Called from the one thread that reads SDL's events; not thread-safe on its own.
#pragma once

#include <array>

#include "input/controller.h"

namespace Input {

class DefaultBindings {
public:
    // Each returns whether the pad changed. A key repeat isn't a change.
    bool KeyEvent(int sdl_keycode, bool down);
    bool PadButtonEvent(int sdl_button, bool down);
    /// `value` as SDL gives it, -32768..32767; the triggers 0..32767.
    bool PadAxisEvent(int sdl_axis, int value);

    /// Lets go of everything, for a window that loses the focus and won't see a release.
    void ReleaseAll();

    /// The keyboard's and the gamepads' pad together.
    [[nodiscard]] PadInputState GetPadState() const;

private:
    // The keyboard's stick keys: minus and plus for each stick axis, and the triggers.
    enum KeyAxis {
        LeftXMinus,
        LeftXPlus,
        LeftYMinus,
        LeftYPlus,
        RightXMinus,
        RightXPlus,
        RightYMinus,
        RightYPlus,
        KeyAxisCount
    };

    u32 m_key_buttons = 0;
    std::array<bool, KeyAxisCount> m_key_axes{};
    u32 m_pad_buttons = 0;
    int m_pad_axes[std::to_underlying(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
};

} // namespace Input
