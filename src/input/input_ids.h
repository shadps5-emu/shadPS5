// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the tables of shadPS4's input_handler.h: the names a
//               bindings file uses and the SDL ids they stand for.

// The vocabulary of a binding: the names a config file uses on either side of
// "output = input", and the ids they stand for.
//
// Ported from the tables in shadPS4's src/input/input_handler.h, which are in
// SDL3's names, as this emulator now links SDL3 too. input_ids.cpp holds them
// verbatim; the only change is that upstream's touchpad-region and wheel ids,
// which it defines as macros next to its tables, are constants below so this
// header needs no SDL.
//
// Three sets of ids share the u32 space, which is upstream's arrangement:
//   - SDL keycodes and gamepad buttons, which are small
//   - the touchpad regions, just past SDL's last gamepad button
//   - flag-like modes (half-mode sticks, gyro roll), high bits so they cannot
//     collide with either
//
// SDL appears nowhere in this header, on purpose. The tables are the only thing
// that needs it, so they live in input_ids.cpp and everything that merely asks
// "what does this name mean" -- input_config.cpp among them -- compiles without
// SDL on its include path.
#pragma once

#include <map>
#include <optional>
#include <string>

#include <cstdint>

#include "common/types.h"

namespace Input::Bindings {

// ── ids SDL does not have ───────────────────────────────────────────
//
// Upstream's values, kept identical so a config file means the same thing in
// both projects even for these. input_ids.cpp static_asserts each one against
// the SDL constant upstream derives it from.

// SDL3 has one touchpad button; where it was touched is a coordinate. Upstream
// names the left / middle / right of the touchpad as buttons of its own, just
// past SDL_GAMEPAD_BUTTON_COUNT (26).
constexpr u32 PAD_TOUCHPAD_LEFT = 27;   // SDL_GAMEPAD_BUTTON_COUNT + 1
constexpr u32 PAD_TOUCHPAD_CENTER = 28; // SDL_GAMEPAD_BUTTON_COUNT + 2
constexpr u32 PAD_TOUCHPAD_RIGHT = 29;  // SDL_GAMEPAD_BUTTON_COUNT + 3

// Not in upstream: touch pad swipes, as outputs next to the regions.
// Holding one is meant to move a finger across the touchpad in that direction;
// the pad reads no touch yet, so for now they do nothing.
constexpr u32 PAD_TOUCHPAD_SWIPE_UP = 30;
constexpr u32 PAD_TOUCHPAD_SWIPE_DOWN = 31;
constexpr u32 PAD_TOUCHPAD_SWIPE_LEFT = 32;
constexpr u32 PAD_TOUCHPAD_SWIPE_RIGHT = 33;

// Modes rather than buttons: holding one changes how another input behaves.
constexpr u32 LEFTJOYSTICK_HALFMODE = 0x00010000;
constexpr u32 RIGHTJOYSTICK_HALFMODE = 0x00020000;
constexpr u32 KEY_TOGGLE = 0x00200000;
constexpr u32 MOUSE_GYRO_ROLL_MODE = 0x00400000;

// Mouse wheel directions. SDL reports the wheel as one event with a signed
// delta; upstream gives each direction an id of its own so it can be bound like
// a button, and these sit just above SDL's wheel event id for the same reason.
constexpr u32 SDL_MOUSE_WHEEL_UP = 1030;    // SDL_EVENT_MOUSE_WHEEL + 3
constexpr u32 SDL_MOUSE_WHEEL_DOWN = 1031;  // SDL_EVENT_MOUSE_WHEEL + 4
constexpr u32 SDL_MOUSE_WHEEL_LEFT = 1032;  // SDL_EVENT_MOUSE_WHEEL + 5
constexpr u32 SDL_MOUSE_WHEEL_RIGHT = 1034; // SDL_EVENT_MOUSE_WHEEL + 7

// Upstream's "this name is deliberately bound to nothing".
constexpr u32 SDL_UNMAPPED = UINT32_MAX - 1;

// Where an id came from, which decides which table it is looked up in and,
// later, which SDL event can activate it.
enum class InputType { Axis, KeyboardMouse, Controller, Count };

struct AxisMapping {
    int axis;
    int value;
};

// ── lookups ─────────────────────────────────────────────────────────

// The id a name stands for, or nothing when the name is not one this build
// knows. Unknown names are the config layer's most likely mistake -- a typo, or
// a name from a newer shadPS4 -- so they are reported rather than silently
// dropped.
std::optional<u32> KeyboardKeyFromString(const std::string& name);
std::optional<u32> ControllerButtonFromString(const std::string& name);
std::optional<AxisMapping> AxisFromString(const std::string& name);

// Whether any table knows this name at all, which is what validation asks.
bool IsKnownInput(const std::string& name);
bool IsKnownOutput(const std::string& name);

} // namespace Input::Bindings
