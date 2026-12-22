// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the runtime half of shadPS4's input_handler.cpp: held keys
//               to pad state, per player.

// Turning held keys into pad state.
//
// The runtime half of shadPS4's src/input/input_handler.cpp: the part that
// keeps a list of what is currently pressed, and once per frame walks the
// bindings to work out what the emulated pad should look like.
//
// It knows nothing about SDL events, devices, or files. Events arrive already
// decoded as an InputEvent -- some caller turns an SDL_EVENT_KEY_DOWN into one -- and
// the result is a plain PadState the caller applies. That keeps the whole thing
// testable without a window, a device, or a game.
//
// ── what a binding is ────────────────────────────────────────────────
//
// One output driven by up to three inputs held together. "cross = kp2" is one
// key; "hotkey_quit = lctrl, lshift, end" is three. A binding fires when every
// one of its keys is currently pressed.
//
// Several bindings can name the same output -- that is how "triangle" is both
// kp8 and c and the pad's own triangle -- and they are simply OR-ed together.
//
// ── why bindings are sorted ──────────────────────────────────────────
//
// Upstream sorts connections so that bindings with more keys are considered
// first, and marks the keys it consumed. Without that, binding ctrl+s while s
// is also bound means pressing ctrl+s fires both. The same order is kept here,
// for the same reason.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/types.h"
#include "input/input_config.h"
#include "input/input_ids.h"

namespace Input::Bindings {

// How many players a config can address. Derived rather than repeated: the
// range a file may name lives in input_config.h, which is where it is enforced.
inline constexpr int PORT_COUNT = PORT_MAX - PORT_MIN + 1;

// ── what gamepad_id means ────────────────────────────────────────────
//
// Upstream's numbering, kept: an *input* carries 1..4 for the pad it came from
// and 0 for "unspecified", while an *output* carries 0..3, the player it
// drives. The asymmetry is upstream's (output_arrays[output_gamepad_id - 1]
// against GetGamepadIndexFromJoystickId(...) + 1) and there is no gain in
// renumbering one of them here.
//
// What is different is what the number *means*. Upstream counts pads, because
// its keyboard is global and always player 1's. Here every device -- keyboard
// included -- is assigned to a port, so the number is the port, and a keyboard
// assigned to port 3 drives player 3 like anything else would.

// Which device an id came from. The same number means different things in
// different tables -- 4 is a keyboard key, a gamepad button and an axis -- so
// the type travels with it.
struct InputID {
    InputType type = InputType::Count;
    u32 sdl_id = static_cast<u32>(-1);
    u8 gamepad_id = 0;

    bool operator==(const InputID&) const = default;
    auto operator<=>(const InputID&) const = default;

    [[nodiscard]] bool IsValid() const {
        return *this != InputID{};
    }
    [[nodiscard]] std::string ToString() const;
};

// An id plus what just happened to it. `axis_value` is -127..127 and only
// meaningful for InputType::Axis.
struct InputEvent {
    InputID input;
    bool active = false;
    s8 axis_value = 0;
};

// What a binding drives.
//
// The kind is explicit rather than inferred from the fields, and that is not
// fussiness: SDL_GAMEPAD_BUTTON_SOUTH is 0, so "button == 0 means this is not a
// button" silently swallowed every binding of cross -- the most common button
// there is. Upstream can get away with a zero-means-nothing field because its
// own button ids start at 1 under a different enum; ours do not.
enum class OutputKind { Button, Axis, Hotkey };

struct Output {
    OutputKind kind = OutputKind::Hotkey;
    u32 button = 0;     // an SDL_GAMEPAD_BUTTON_*, when kind is Button
    int axis = -1;      // an SDL_GAMEPAD_AXIS_*, when kind is Axis
    int axis_scale = 0; // the direction and magnitude an axis binding applies
    u8 gamepad_id = 0;

    [[nodiscard]] bool IsAxis() const {
        return kind == OutputKind::Axis;
    }
};

// One resolved "output = input" line.
struct Connection {
    InputID keys[BINDING_KEYS_MAX];
    Output output;
    std::string output_name; // for messages, and for hotkeys

    // How many of the three keys are real. Bindings with more keys are tried
    // first, so that ctrl+s does not also fire s.
    [[nodiscard]] int KeyCount() const;
};

// What the emulated pad looks like after a pass.
//
// Buttons are a bitmask indexed by SDL_GAMEPAD_BUTTON_*. Axes are upstream's
// `new_param`: signed, -128..127, **0 at rest for every axis including the
// triggers** -- not the 0..255-with-128-centred form PadData wants.
//
// The difference matters and cost a bug. A trigger's resting value is 0, not
// half; storing every axis already centred on 128 meant a trigger that had ever
// moved read as half-pressed for the rest of the session, and the pad sets L2
// whenever the axis is above zero -- so L2 would have stuck down the first time
// anyone touched it. Upstream converts per axis at the very end (GetAxis(-0x80,
// 0x7f, …) for a stick, GetAxis(0x0, 0x7f, …) for a trigger), and so does this:
// see ToPadInputState in controller.cpp.
struct PadState {
    // One bit per output button id. 64 wide: SDL's buttons and the three
    // touchpad regions fill 0..29, and the four touchpad swipes need 30..33.
    u64 buttons = 0;
    int axes[6] = {};

    bool operator==(const PadState&) const = default;
};

// Which hotkeys fired this pass, by name.
using FiredHotkeys = std::vector<std::string>;

class Engine {
public:
    // Builds the connections from a loaded config. Names that no table knows
    // are skipped -- Validate() is what reports them, so that a caller can show
    // them once rather than on every rebuild.
    void Build(const Config& config);

    [[nodiscard]] std::size_t ConnectionCount() const {
        return m_connections.size();
    }

    // Records that something happened. Returns whether the pressed-key list
    // actually changed, which is upstream's signal that a pass is worth doing.
    //
    // Axes are special twice over: they are added on their first event and
    // thereafter only updated, and a change of one step is treated as noise.
    bool UpdatePressedKeys(const InputEvent& event);

    // Forgets everything held. For when focus is lost, or a game exits -- a key
    // whose release was never seen would otherwise stay down forever.
    void ReleaseAll();

    // Walks every binding and produces the pad state for one gamepad.
    [[nodiscard]] PadState Pass(u8 gamepad_id = 0);

    // The hotkeys whose bindings are satisfied right now.
    [[nodiscard]] FiredHotkeys FiredHotkeysNow(u8 gamepad_id = 0);

    // Toggled keys: a key bound to "key_toggle" stays logically held after it
    // is released, until it is pressed again. Upstream's KEY_TOGGLE.
    void ToggleKey(const InputID& input);
    [[nodiscard]] bool IsToggled(const InputID& input) const;

private:
    // Whether every key of a connection is held, and what axis value came with
    // it. `consumed` marks the keys this connection used, so a longer binding
    // can take them before a shorter one sees them.
    struct Held {
        InputEvent event;
        bool consumed = false;
    };

    bool Matches(const Connection& connection, s8* axis_value_out);

    std::vector<Connection> m_connections;
    std::vector<Held> m_pressed; // sorted, so lookups are ordered like upstream's
    std::vector<InputID> m_toggled;
    Deadzones m_deadzones; // taken from the config at Build, applied in Pass
};

// Turns one config binding into a connection. Nothing when a name is unknown.
// Exposed for the harness, and because the remapping UI will want it.
bool ResolveBinding(const Binding& binding, bool is_hotkey, Connection* out);

} // namespace Input::Bindings
