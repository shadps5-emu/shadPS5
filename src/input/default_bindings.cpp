// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The shadPS4 default bindings, fixed: its default.json's keys and
//               gamepad controls, without the config files, the bindings engine, the touch pad
//               or hotkeys.

#include <algorithm>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keycode.h>

#include "core/libraries/pad/pad.h"
#include "input/default_bindings.h"

namespace Input {

namespace {

using Button = Libraries::Pad::ProsperoPadButtonDataOffset;

constexpr u32 Bit(Button button) {
    return static_cast<u32>(button);
}

u32 KeyButton(int key) {
    switch (key) {
    case SDLK_KP_2:
    case SDLK_N:
        return Bit(Button::Cross);
    case SDLK_KP_6:
    case SDLK_B:
        return Bit(Button::Circle);
    case SDLK_KP_4:
    case SDLK_V:
        return Bit(Button::Square);
    case SDLK_KP_8:
    case SDLK_C:
        return Bit(Button::Triangle);
    case SDLK_Q:
        return Bit(Button::L1);
    case SDLK_U:
        return Bit(Button::R1);
    case SDLK_E:
        return Bit(Button::L2);
    case SDLK_O:
        return Bit(Button::R2);
    case SDLK_X:
        return Bit(Button::L3);
    case SDLK_M:
        return Bit(Button::R3);
    case SDLK_RETURN:
        return Bit(Button::Options);
    case SDLK_UP:
        return Bit(Button::Up);
    case SDLK_DOWN:
        return Bit(Button::Down);
    case SDLK_LEFT:
        return Bit(Button::Left);
    case SDLK_RIGHT:
        return Bit(Button::Right);
    default:
        return 0;
    }
}

int KeyStickAxis(int key) {
    switch (key) {
    case SDLK_A:
        return 0;
    case SDLK_D:
        return 1;
    case SDLK_W:
        return 2;
    case SDLK_S:
        return 3;
    case SDLK_J:
        return 4;
    case SDLK_L:
        return 5;
    case SDLK_I:
        return 6;
    case SDLK_K:
        return 7;
    default:
        return -1;
    }
}

u32 PadButton(int button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH:
        return Bit(Button::Cross);
    case SDL_GAMEPAD_BUTTON_EAST:
        return Bit(Button::Circle);
    case SDL_GAMEPAD_BUTTON_WEST:
        return Bit(Button::Square);
    case SDL_GAMEPAD_BUTTON_NORTH:
        return Bit(Button::Triangle);
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
        return Bit(Button::L1);
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        return Bit(Button::R1);
    case SDL_GAMEPAD_BUTTON_LEFT_STICK:
        return Bit(Button::L3);
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
        return Bit(Button::R3);
    case SDL_GAMEPAD_BUTTON_START:
        return Bit(Button::Options);
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
        return Bit(Button::Up);
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        return Bit(Button::Down);
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
        return Bit(Button::Left);
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
        return Bit(Button::Right);
    default:
        return 0;
    }
}

bool Set(u32& mask, u32 bits, bool down) {
    const u32 old = mask;
    mask = down ? mask | bits : mask & ~bits;
    return mask != old;
}

// A stick from its two keys: one pushes it all the way, both or neither leave it centred.
int KeyStick(bool minus, bool plus) {
    return minus == plus ? 128 : minus ? 0 : 255;
}

} // namespace

bool DefaultBindings::KeyEvent(int sdl_keycode, bool down) {
    if (const u32 bits = KeyButton(sdl_keycode); bits != 0) {
        return Set(m_key_buttons, bits, down);
    }
    if (const int axis = KeyStickAxis(sdl_keycode); axis >= 0) {
        const bool changed = m_key_axes[axis] != down;
        m_key_axes[axis] = down;
        return changed;
    }
    return false;
}

bool DefaultBindings::PadButtonEvent(int sdl_button, bool down) {
    const u32 bits = PadButton(sdl_button);
    return bits != 0 && Set(m_pad_buttons, bits, down);
}

bool DefaultBindings::PadAxisEvent(int sdl_axis, int value) {
    int axis = -1;
    int out = 0;
    switch (sdl_axis) {
    case SDL_GAMEPAD_AXIS_LEFTX:
    case SDL_GAMEPAD_AXIS_LEFTY:
    case SDL_GAMEPAD_AXIS_RIGHTX:
    case SDL_GAMEPAD_AXIS_RIGHTY:
        // SDL's axes are in the pad's order: left x and y, right x and y.
        axis = sdl_axis - SDL_GAMEPAD_AXIS_LEFTX;
        out = std::clamp(value / 256 + 128, 0, 255);
        break;
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: {
        const bool left = sdl_axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
        axis = std::to_underlying(left ? Axis::TriggerLeft : Axis::TriggerRight);
        out = std::clamp(value / 128, 0, 255);
        // The digital L2 and R2 are down while the trigger is pressed at all.
        Set(m_pad_buttons, Bit(left ? Button::L2 : Button::R2), out > 0);
        break;
    }
    default:
        return false;
    }
    const bool changed = m_pad_axes[axis] != out;
    m_pad_axes[axis] = out;
    return changed;
}

void DefaultBindings::ReleaseAll() {
    *this = {};
}

PadInputState DefaultBindings::GetPadState() const {
    PadInputState state;
    state.buttons = m_key_buttons | m_pad_buttons;
    std::copy_n(m_pad_axes, std::to_underlying(Axis::AxisMax), state.axes);
    // A stick key held wins over the gamepad's stick on its axis.
    for (int axis = 0; axis < 4; axis++) {
        const bool minus = m_key_axes[axis * 2];
        const bool plus = m_key_axes[axis * 2 + 1];
        if (minus || plus) {
            state.axes[axis] = KeyStick(minus, plus);
        }
    }
    // The L2 and R2 keys press their triggers all the way.
    if (m_key_buttons & Bit(Button::L2)) {
        state.axes[std::to_underlying(Axis::TriggerLeft)] = 255;
    }
    if (m_key_buttons & Bit(Button::R2)) {
        state.axes[std::to_underlying(Axis::TriggerRight)] = 255;
    }
    return state;
}

} // namespace Input
