// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the runtime half of shadPS4's input_handler.cpp: held keys
//               to pad state, per player. An axis driven by several bindings adds them up, as
//               upstream gathers it, rather than taking the last.

#include "input/input_engine.h"

#include <algorithm>
#include <cmath>

#include <fmt/format.h>

#include "common/logging/log.h"

namespace Input::Bindings {

namespace {

// Upstream filters a change of one step as noise: an analog stick at rest
// wobbles by a unit, and without this every frame looks like a change.
constexpr int AXIS_NOISE = 1;

const char* TypeName(InputType type) {
    switch (type) {
    case InputType::Axis:
        return "axis";
    case InputType::KeyboardMouse:
        return "key";
    case InputType::Controller:
        return "pad";
    default:
        return "?";
    }
}

// An axis output takes its value from the axis that drove it; a button output
// driving an axis pushes it fully in the bound direction. Signed, -128..127,
// which is upstream's new_param -- see the note on PadState.
int AxisFromEvent(const Connection& connection, s8 axis_value) {
    if (connection.keys[0].type == InputType::Axis) {
        // Scale carries the direction the binding was written with, so a
        // stick bound "minus" reads the other way.
        return std::clamp((static_cast<int>(axis_value) * connection.output.axis_scale) / 127, -128,
                          127);
    }
    return std::clamp(connection.output.axis_scale, -128, 127);
}

// Upstream's ApplyDeadzone, on the finished value rather than per binding.
// Below min the axis reads as centred; above it the remaining travel is
// stretched back over the whole range, so the first movement past the dead
// zone is a small one rather than a jump.
//
// Do not delete the early return because "the clamp below does the same thing".
// It does, for every value except a dead zone with no travel in it (min == max),
// where the division is by zero and what saves the result is a cast of infinity
// happening to land on something the clamp turns into 0. Deleting the guard
// looks harmless and passes every test; it is only the sanitizer that says
// otherwise.
int ApplyDeadzone(int value, const Deadzone& deadzone) {
    if (std::abs(value) <= deadzone.min || deadzone.min == deadzone.max) {
        return 0;
    }
    const int sign = value >= 0 ? 1 : -1;
    const auto span = static_cast<float>(deadzone.max - deadzone.min);
    return sign *
           std::clamp(static_cast<int>(
                          (128.0F * static_cast<float>(std::abs(value) - deadzone.min)) / span),
                      0, 128);
}

} // namespace

std::string InputID::ToString() const {
    return fmt::format("({} {}: {:#x})", gamepad_id, TypeName(type), sdl_id);
}

int Connection::KeyCount() const {
    int count = 0;
    for (const auto& key : keys) {
        if (key.IsValid()) {
            count++;
        }
    }
    return count;
}

bool ResolveBinding(const Binding& binding, bool is_hotkey, Connection* out) {
    if (out == nullptr) {
        return false;
    }

    Connection connection;
    connection.output_name = binding.output;
    // Upstream's output_arrays[std::clamp(output_gamepad_id - 1, 0, 3)]: an
    // output names a player from 1, and is stored from 0. Unspecified is
    // player 1, which is also what Build() multiplies away when nothing on
    // either side named a port.
    connection.output.gamepad_id =
        static_cast<u8>(std::clamp(binding.output_gamepad.value_or(1) - 1, 0, PORT_COUNT - 1));

    if (is_hotkey) {
        // A hotkey has no pad output; it is named, and the caller acts on the
        // name. Everything else about matching is identical, which is why they
        // go through the same engine rather than a parallel one.
        connection.output.kind = OutputKind::Hotkey;
    } else if (const auto axis = AxisFromString(binding.output)) {
        connection.output.kind = OutputKind::Axis;
        connection.output.axis = axis->axis;
        connection.output.axis_scale = axis->value;
    } else if (const auto button = ControllerButtonFromString(binding.output)) {
        connection.output.kind = OutputKind::Button;
        connection.output.button = *button;
    } else {
        return false; // Validate() reports this; here it is simply skipped
    }

    const auto gamepad = static_cast<u8>(binding.input_gamepad.value_or(0));

    std::size_t slot = 0;
    for (const auto& name : binding.inputs) {
        if (slot >= BINDING_KEYS_MAX) {
            break;
        }
        InputID id;
        id.gamepad_id = gamepad;

        if (const auto axis = AxisFromString(name)) {
            id.type = InputType::Axis;
            id.sdl_id = static_cast<u32>(axis->axis);
            // An analog input carries its own direction; the output's scale is
            // what the binding asked for, and the two are combined at pass time.
            if (connection.output.axis_scale == 0) {
                connection.output.axis_scale = axis->value;
            }
        } else if (const auto button = ControllerButtonFromString(name)) {
            id.type = InputType::Controller;
            id.sdl_id = *button;
        } else if (const auto key = KeyboardKeyFromString(name)) {
            id.type = InputType::KeyboardMouse;
            id.sdl_id = *key;
        } else {
            return false;
        }

        connection.keys[slot++] = id;
    }

    if (slot == 0) {
        return false;
    }

    *out = std::move(connection);
    return true;
}

void Engine::Build(const Config& config) {
    m_connections.clear();
    m_deadzones = config.deadzones;

    const auto add = [&](const Binding& binding, bool is_hotkey) {
        Connection connection;
        if (!ResolveBinding(binding, is_hotkey, &connection)) {
            return;
        }

        // A binding whose *input* side named no port is built once per player,
        // with its keys pinned to that player's device. This is upstream's
        // CopyWithChangedGamepadId loop.
        //
        // Upstream only multiplies a binding that has a *controller* input,
        // because its keyboard is global -- a keyboard binding there is
        // player 1's by definition. That condition is dropped here for the one
        // reason this one differs: the keyboard is assigned to a port like any
        // other device, so "kp2 = cross" has to work for whichever player holds
        // it. Multiplying is safe because an event carries exactly one port, so
        // at most one copy of a binding can ever match.
        //
        // The output moves with the input only when the output named no port
        // either; a binding that named one stays pointed where it was aimed.
        // That second case is why this tests the input side alone. It used to
        // require *both* sides to be unnamed, which left "cross:2 = kp2" -- the
        // first example in docs/input-bindings.md section 5, "whoever presses
        // kp2 works player 2's cross" -- built exactly once, with its key still
        // carrying the id 0 that means "no port named". Nothing ever matched
        // it: upstream can leave a key at 0 because its keyboard events carry 0
        // too, but here every event carries a port from 1, so 0 is a value no
        // event has. The binding was silently dead -- no warning, no failing
        // test. tests/InputPortsTests.cpp now presses all five spellings, so
        // this cannot go quiet again.
        if (!binding.input_gamepad) {
            for (int port = 0; port < PORT_COUNT; port++) {
                Connection copy = connection;
                if (!binding.output_gamepad) {
                    copy.output.gamepad_id = static_cast<u8>(port);
                }
                for (auto& key : copy.keys) {
                    if (key.IsValid()) {
                        key.gamepad_id = static_cast<u8>(port + 1);
                    }
                }
                m_connections.push_back(std::move(copy));
            }
            return;
        }

        m_connections.push_back(std::move(connection));
    };

    for (const auto& binding : config.bindings) {
        add(binding, false);
    }
    for (const auto& hotkey : config.hotkeys) {
        add(hotkey, true);
    }

    // Longest first. Upstream sorts for the same reason: a three-key chord has
    // to claim its keys before a one-key binding on the same key sees them, or
    // pressing ctrl+shift+end also fires whatever "end" is bound to.
    std::stable_sort(
        m_connections.begin(), m_connections.end(),
        [](const Connection& a, const Connection& b) { return a.KeyCount() > b.KeyCount(); });

    LOG_INFO(Input, "Input engine built {} connection(s)", m_connections.size());
}

bool Engine::UpdatePressedKeys(const InputEvent& event) {
    const InputID input = event.input;
    if (!input.IsValid() || input.sdl_id == SDL_UNMAPPED) {
        return false;
    }

    const auto found =
        std::lower_bound(m_pressed.begin(), m_pressed.end(), input,
                         [](const Held& held, const InputID& id) { return held.event.input < id; });
    const bool present = found != m_pressed.end() && found->event.input == input;

    if (input.type == InputType::Axis) {
        // An axis is added the first time it says anything and then only ever
        // updated: it has no "released", it just returns to centre.
        if (!present) {
            m_pressed.insert(found, Held{event, false});
            return true;
        }
        if (std::abs(found->event.axis_value - event.axis_value) <= AXIS_NOISE) {
            return false;
        }
        found->event.axis_value = event.axis_value;
        return true;
    }

    if (event.active) {
        if (present) {
            return false; // already held; a key repeat is not a change
        }
        m_pressed.insert(found, Held{event, false});
        return true;
    }

    if (present) {
        m_pressed.erase(found);
        return true;
    }
    return false;
}

void Engine::ReleaseAll() {
    m_pressed.clear();
}

void Engine::ToggleKey(const InputID& input) {
    if (input.type == InputType::Axis) {
        LOG_ERROR(Input, "An analog input cannot be toggled");
        return;
    }
    const auto it = std::find(m_toggled.begin(), m_toggled.end(), input);
    if (it == m_toggled.end()) {
        m_toggled.push_back(input);
    } else {
        m_toggled.erase(it);
    }
}

bool Engine::IsToggled(const InputID& input) const {
    return std::find(m_toggled.begin(), m_toggled.end(), input) != m_toggled.end();
}

bool Engine::Matches(const Connection& connection, s8* axis_value_out) {
    std::vector<Held*> claimed;
    s8 axis_value = 0;
    bool any = false;

    for (const auto& key : connection.keys) {
        if (!key.IsValid()) {
            continue;
        }
        // A toggled key counts as held without being pressed -- that is what
        // toggling is -- so it is not looked for among the pressed ones.
        if (IsToggled(key)) {
            any = true;
            continue;
        }

        const auto it = std::find_if(m_pressed.begin(), m_pressed.end(), [&](const Held& held) {
            return held.event.input == key && !held.consumed;
        });
        if (it == m_pressed.end()) {
            return false;
        }
        if (key.type == InputType::Axis) {
            axis_value = it->event.axis_value;
        }
        claimed.push_back(&*it);
        any = true;
    }

    if (!any) {
        return false;
    }

    // Only mark the keys as used once the whole binding matched: a binding that
    // failed halfway must not have eaten anything.
    for (auto* held : claimed) {
        held->consumed = true;
    }
    if (axis_value_out != nullptr) {
        *axis_value_out = axis_value;
    }
    return true;
}

PadState Engine::Pass(u8 gamepad_id) {
    PadState state;

    for (auto& held : m_pressed) {
        held.consumed = false;
    }

    for (const auto& connection : m_connections) {
        if (connection.output.gamepad_id != gamepad_id) {
            continue;
        }
        if (connection.output.kind == OutputKind::Hotkey) {
            continue; // FiredHotkeysNow deals with those
        }

        s8 axis_value = 0;
        if (!Matches(connection, &axis_value)) {
            continue;
        }

        if (connection.output.IsAxis()) {
            const auto axis = connection.output.axis;
            // Added up, as upstream gathers an axis from all its inputs: a key pushing a stick
            // still moves it while a pad on the same player rests, and opposite keys cancel.
            if (axis >= 0 && axis < static_cast<int>(std::size(state.axes))) {
                state.axes[axis] =
                    std::clamp(state.axes[axis] + AxisFromEvent(connection, axis_value), -128, 127);
            }
        } else if (connection.output.button < 64) {
            state.buttons |= u64{1} << connection.output.button;
        } else {
            // A shift past the width of the mask is undefined, and what it did
            // in practice was lose the button without saying anything.
            LOG_ERROR(Input, "Output '{}' has id {}, which does not fit a pad state",
                      connection.output_name, connection.output.button);
        }
    }

    // Once, on the finished value, the way upstream applies it in
    // FinalizeUpdate -- not per binding, or two bindings driving one axis would
    // each have their own dead zone taken out of the same travel.
    static constexpr int AXIS_LEFT_X = 0;
    static constexpr int AXIS_LEFT_Y = 1;
    static constexpr int AXIS_RIGHT_X = 2;
    static constexpr int AXIS_RIGHT_Y = 3;
    static constexpr int AXIS_TRIGGER_LEFT = 4;
    static constexpr int AXIS_TRIGGER_RIGHT = 5;

    state.axes[AXIS_LEFT_X] = ApplyDeadzone(state.axes[AXIS_LEFT_X], m_deadzones.left_stick);
    state.axes[AXIS_LEFT_Y] = ApplyDeadzone(state.axes[AXIS_LEFT_Y], m_deadzones.left_stick);
    state.axes[AXIS_RIGHT_X] = ApplyDeadzone(state.axes[AXIS_RIGHT_X], m_deadzones.right_stick);
    state.axes[AXIS_RIGHT_Y] = ApplyDeadzone(state.axes[AXIS_RIGHT_Y], m_deadzones.right_stick);
    state.axes[AXIS_TRIGGER_LEFT] =
        ApplyDeadzone(state.axes[AXIS_TRIGGER_LEFT], m_deadzones.left_trigger);
    state.axes[AXIS_TRIGGER_RIGHT] =
        ApplyDeadzone(state.axes[AXIS_TRIGGER_RIGHT], m_deadzones.right_trigger);

    return state;
}

FiredHotkeys Engine::FiredHotkeysNow(u8 gamepad_id) {
    FiredHotkeys fired;

    for (auto& held : m_pressed) {
        held.consumed = false;
    }

    for (const auto& connection : m_connections) {
        if (connection.output.gamepad_id != gamepad_id) {
            continue;
        }
        if (connection.output.kind != OutputKind::Hotkey) {
            continue; // a pad binding
        }
        if (Matches(connection, nullptr)) {
            fired.push_back(connection.output_name);
        }
    }

    return fired;
}

} // namespace Input::Bindings
