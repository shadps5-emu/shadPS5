// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the tables of shadPS4's input_handler.h: the names a
//               bindings file uses and the SDL ids they stand for.

#include "input/input_ids.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>

namespace Input::Bindings {
namespace {
const std::map<std::string, u32> string_to_cbutton_map = {
    {"triangle", SDL_GAMEPAD_BUTTON_NORTH},
    {"circle", SDL_GAMEPAD_BUTTON_EAST},
    {"cross", SDL_GAMEPAD_BUTTON_SOUTH},
    {"square", SDL_GAMEPAD_BUTTON_WEST},
    {"l1", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"r1", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"l3", SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"r3", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"pad_up", SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"pad_down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"pad_left", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"pad_right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"options", SDL_GAMEPAD_BUTTON_START},

    // these are outputs only (touchpad can only be bound to itself)
    {"touchpad_left", PAD_TOUCHPAD_LEFT},
    {"touchpad_center", PAD_TOUCHPAD_CENTER},
    {"touchpad_right", PAD_TOUCHPAD_RIGHT},
    {"touchpad_swipe_up", PAD_TOUCHPAD_SWIPE_UP},
    {"touchpad_swipe_down", PAD_TOUCHPAD_SWIPE_DOWN},
    {"touchpad_swipe_left", PAD_TOUCHPAD_SWIPE_LEFT},
    {"touchpad_swipe_right", PAD_TOUCHPAD_SWIPE_RIGHT},
    {"leftjoystick_halfmode", LEFTJOYSTICK_HALFMODE},
    {"rightjoystick_halfmode", RIGHTJOYSTICK_HALFMODE},

    // this is only for input
    {"back", SDL_GAMEPAD_BUTTON_BACK},
    {"share", SDL_GAMEPAD_BUTTON_BACK},
    {"lpaddle_high", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
    {"lpaddle_low", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
    {"rpaddle_high", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1},
    {"rpaddle_low", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
    {"mouse_gyro_roll_mode", MOUSE_GYRO_ROLL_MODE},
    {"qam", SDL_GAMEPAD_BUTTON_MISC1},
    {"r4", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1},
    {"l4", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
    {"r5", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
    {"l5", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
};

const std::map<std::string, AxisMapping> string_to_axis_map = {
    {"axis_left_x_plus", {SDL_GAMEPAD_AXIS_LEFTX, 127}},
    {"axis_left_x_minus", {SDL_GAMEPAD_AXIS_LEFTX, -127}},
    {"axis_left_y_plus", {SDL_GAMEPAD_AXIS_LEFTY, 127}},
    {"axis_left_y_minus", {SDL_GAMEPAD_AXIS_LEFTY, -127}},
    {"axis_right_x_plus", {SDL_GAMEPAD_AXIS_RIGHTX, 127}},
    {"axis_right_x_minus", {SDL_GAMEPAD_AXIS_RIGHTX, -127}},
    {"axis_right_y_plus", {SDL_GAMEPAD_AXIS_RIGHTY, 127}},
    {"axis_right_y_minus", {SDL_GAMEPAD_AXIS_RIGHTY, -127}},

    {"l2", {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 127}},
    {"r2", {SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 127}},

    // should only use these to bind analog inputs to analog outputs
    {"axis_left_x", {SDL_GAMEPAD_AXIS_LEFTX, 127}},
    {"axis_left_y", {SDL_GAMEPAD_AXIS_LEFTY, 127}},
    {"axis_right_x", {SDL_GAMEPAD_AXIS_RIGHTX, 127}},
    {"axis_right_y", {SDL_GAMEPAD_AXIS_RIGHTY, 127}},
};

const std::map<std::string, u32> string_to_keyboard_key_map = {
    // alphanumeric
    {"a", SDLK_A},
    {"b", SDLK_B},
    {"c", SDLK_C},
    {"d", SDLK_D},
    {"e", SDLK_E},
    {"f", SDLK_F},
    {"g", SDLK_G},
    {"h", SDLK_H},
    {"i", SDLK_I},
    {"j", SDLK_J},
    {"k", SDLK_K},
    {"l", SDLK_L},
    {"m", SDLK_M},
    {"n", SDLK_N},
    {"o", SDLK_O},
    {"p", SDLK_P},
    {"q", SDLK_Q},
    {"r", SDLK_R},
    {"s", SDLK_S},
    {"t", SDLK_T},
    {"u", SDLK_U},
    {"v", SDLK_V},
    {"w", SDLK_W},
    {"x", SDLK_X},
    {"y", SDLK_Y},
    {"z", SDLK_Z},
    {"0", SDLK_0},
    {"1", SDLK_1},
    {"2", SDLK_2},
    {"3", SDLK_3},
    {"4", SDLK_4},
    {"5", SDLK_5},
    {"6", SDLK_6},
    {"7", SDLK_7},
    {"8", SDLK_8},
    {"9", SDLK_9},

    // F keys
    {"f1", SDLK_F1},
    {"f2", SDLK_F2},
    {"f3", SDLK_F3},
    {"f4", SDLK_F4},
    {"f5", SDLK_F5},
    {"f6", SDLK_F6},
    {"f7", SDLK_F7},
    {"f8", SDLK_F8},
    {"f9", SDLK_F9},
    {"f10", SDLK_F10},
    {"f11", SDLK_F11},
    {"f12", SDLK_F12},

    // symbols
    {"grave", SDLK_GRAVE},
    {"tilde", SDLK_TILDE},
    {"exclamation", SDLK_EXCLAIM},
    {"at", SDLK_AT},
    {"hash", SDLK_HASH},
    {"dollar", SDLK_DOLLAR},
    {"percent", SDLK_PERCENT},
    {"caret", SDLK_CARET},
    {"ampersand", SDLK_AMPERSAND},
    {"asterisk", SDLK_ASTERISK},
    {"lparen", SDLK_LEFTPAREN},
    {"rparen", SDLK_RIGHTPAREN},
    {"minus", SDLK_MINUS},
    {"underscore", SDLK_UNDERSCORE},
    {"equals", SDLK_EQUALS},
    {"plus", SDLK_PLUS},
    {"lbracket", SDLK_LEFTBRACKET},
    {"rbracket", SDLK_RIGHTBRACKET},
    {"lbrace", SDLK_LEFTBRACE},
    {"rbrace", SDLK_RIGHTBRACE},
    {"backslash", SDLK_BACKSLASH},
    {"pipe", SDLK_PIPE},
    {"semicolon", SDLK_SEMICOLON},
    {"colon", SDLK_COLON},
    {"apostrophe", SDLK_APOSTROPHE},
    {"quote", SDLK_DBLAPOSTROPHE},
    {"comma", SDLK_COMMA},
    {"less", SDLK_LESS},
    {"period", SDLK_PERIOD},
    {"greater", SDLK_GREATER},
    {"slash", SDLK_SLASH},
    {"question", SDLK_QUESTION},

    // special keys
    {"escape", SDLK_ESCAPE},
    {"printscreen", SDLK_PRINTSCREEN},
    {"scrolllock", SDLK_SCROLLLOCK},
    {"pausebreak", SDLK_PAUSE},
    {"backspace", SDLK_BACKSPACE},
    {"delete", SDLK_DELETE},
    {"insert", SDLK_INSERT},
    {"home", SDLK_HOME},
    {"end", SDLK_END},
    {"pgup", SDLK_PAGEUP},
    {"pgdown", SDLK_PAGEDOWN},
    {"tab", SDLK_TAB},
    {"capslock", SDLK_CAPSLOCK},
    {"enter", SDLK_RETURN},
    {"lshift", SDLK_LSHIFT},
    {"rshift", SDLK_RSHIFT},
    {"lctrl", SDLK_LCTRL},
    {"rctrl", SDLK_RCTRL},
    {"lalt", SDLK_LALT},
    {"ralt", SDLK_RALT},
    {"lmeta", SDLK_LGUI},
    {"rmeta", SDLK_RGUI},
    {"lwin", SDLK_LGUI},
    {"rwin", SDLK_RGUI},
    {"space", SDLK_SPACE},
    {"up", SDLK_UP},
    {"down", SDLK_DOWN},
    {"left", SDLK_LEFT},
    {"right", SDLK_RIGHT},

    // keypad
    {"kp0", SDLK_KP_0},
    {"kp1", SDLK_KP_1},
    {"kp2", SDLK_KP_2},
    {"kp3", SDLK_KP_3},
    {"kp4", SDLK_KP_4},
    {"kp5", SDLK_KP_5},
    {"kp6", SDLK_KP_6},
    {"kp7", SDLK_KP_7},
    {"kp8", SDLK_KP_8},
    {"kp9", SDLK_KP_9},
    {"kpperiod", SDLK_KP_PERIOD},
    {"kpcomma", SDLK_KP_COMMA},
    {"kpslash", SDLK_KP_DIVIDE},
    {"kpasterisk", SDLK_KP_MULTIPLY},
    {"kpminus", SDLK_KP_MINUS},
    {"kpplus", SDLK_KP_PLUS},
    {"kpequals", SDLK_KP_EQUALS},
    {"kpenter", SDLK_KP_ENTER},

    // mouse
    {"leftbutton", SDL_BUTTON_LEFT},
    {"rightbutton", SDL_BUTTON_RIGHT},
    {"middlebutton", SDL_BUTTON_MIDDLE},
    {"sidebuttonback", SDL_BUTTON_X1},
    {"sidebuttonforward", SDL_BUTTON_X2},
    {"mousewheelup", SDL_MOUSE_WHEEL_UP},
    {"mousewheeldown", SDL_MOUSE_WHEEL_DOWN},
    {"mousewheelleft", SDL_MOUSE_WHEEL_LEFT},
    {"mousewheelright", SDL_MOUSE_WHEEL_RIGHT},

    // no binding
    {"unmapped", SDL_UNMAPPED},
};

} // namespace

// The wheel and touchpad-region ids are written out in the header so it needs
// no SDL. This is the check that they still equal what upstream derives them
// from (src/input/input_handler.h).
static_assert(SDL_MOUSE_WHEEL_UP == SDL_EVENT_MOUSE_WHEEL + 3);
static_assert(SDL_MOUSE_WHEEL_DOWN == SDL_EVENT_MOUSE_WHEEL + 4);
static_assert(SDL_MOUSE_WHEEL_LEFT == SDL_EVENT_MOUSE_WHEEL + 5);
static_assert(SDL_MOUSE_WHEEL_RIGHT == SDL_EVENT_MOUSE_WHEEL + 7);
static_assert(PAD_TOUCHPAD_LEFT == SDL_GAMEPAD_BUTTON_COUNT + 1);
static_assert(PAD_TOUCHPAD_CENTER == SDL_GAMEPAD_BUTTON_COUNT + 2);
static_assert(PAD_TOUCHPAD_RIGHT == SDL_GAMEPAD_BUTTON_COUNT + 3);

namespace {

template <typename Map>
auto Lookup(const Map& map, const std::string& name) -> std::optional<typename Map::mapped_type> {
    const auto it = map.find(name);
    if (it == map.end()) {
        return std::nullopt;
    }
    return it->second;
}

} // namespace

std::optional<u32> KeyboardKeyFromString(const std::string& name) {
    return Lookup(string_to_keyboard_key_map, name);
}

std::optional<u32> ControllerButtonFromString(const std::string& name) {
    return Lookup(string_to_cbutton_map, name);
}

std::optional<AxisMapping> AxisFromString(const std::string& name) {
    return Lookup(string_to_axis_map, name);
}

bool IsKnownInput(const std::string& name) {
    return string_to_keyboard_key_map.count(name) != 0 || string_to_cbutton_map.count(name) != 0 ||
           string_to_axis_map.count(name) != 0;
}

bool IsKnownOutput(const std::string& name) {
    // An output is a pad control or an axis. Hotkeys are outputs too, but they
    // live in their own file and their own table, which the config layer knows
    // by name -- nothing here has to.
    return string_to_cbutton_map.count(name) != 0 || string_to_axis_map.count(name) != 0;
}

} // namespace Input::Bindings
