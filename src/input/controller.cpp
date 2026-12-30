// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-20  controller.cpp, for the pad's scePadOpen, scePadReadState and scePadSetLightBar:
//               GameController's connections, whole-state writes and light bar through SDL.
//               Timestamps are the kernel's process time. The first gamepad drives the pad, else
//               the keyboard. No history, motion, touch or vibration. The gamepads the window
//               opened before the pad was made connect when it's made.
//   2026-12-21  Four players' pads and the router that gives each gamepad to a player: back to the
//               user saved for it, or through the user picker, which a button on a gamepad without
//               a user opens. Picking a logged out user logs them in; the choice is saved in the
//               user's device fields. A gamepad that goes leaves its user logged in. The keyboard
//               is player 1's. A player's pad is their devices' states merged. shadPS4's add and
//               remove user hotkeys log users in without a controller and out, the last first.
//   2026-12-21  The bindings come from the input engine and its JSON files, not fixed: each
//               device's keys, buttons and axes go to the engine on its player's port, and each
//               player's pad is the engine's state for that port. A device's held inputs are let
//               go when it leaves its player. Hotkeys come from hotkeys.json.
//   2026-12-21  Port assignment: a saved device matches by GUID, a serial or path it contradicts
//               rejects it, and the most specific match wins, a tie the lower seat. The keyboard
//               is a device too ("keyboard"), player 1's unless saved for someone. Capturing the
//               next key or button saves that device for a player and moves it there; a player can
//               be signed in or out without a controller.
//   2026-12-22  A user who logs in without a controller gets the device saved for them, if it is
//               connected and free to go. The keyboard goes back to player 1 when the player it
//               was moved to is removed.
//   2026-12-24  shadPS4's SetVibration, with SDL's low frequency motor as the large one. A gamepad
//               that leaves its player stops.
//   2026-12-25  trigger effects, for a DualSense. One that leaves its player lets go of
//               its triggers.
//   2026-12-25  SetVibration for a time, and GetActiveId.
//   2026-12-30  The touchpad. A gamepad's fingers are where they are. Without one, the bound
//               regions put a finger on the left, middle or right, as shadPS4 does, and a swipe
//               moves one across half the touchpad in 200 ms, then lifts it.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_stdinc.h>

#include "common/logging/log.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/pad/pad.h"
#include "core/user_settings.h"
#include "input/controller.h"
#include "input/input_config.h"
#include "input/input_engine.h"

namespace Input {

namespace {

// A device the router knows: a gamepad, or the keyboard.
struct Device {
    DeviceInfo info;
    int player = 0; // 0 while no one has it
    // What it holds now, as the engine knows it, to let go of when it leaves its player.
    std::vector<Bindings::InputID> held;
    // The fingers on its touchpad.
    std::vector<HostFinger> fingers;
};

std::mutex g_controller_mutex;
std::array<std::unique_ptr<GameController>, MaxPlayers> g_controllers;
std::unordered_map<int, Device> g_devices;
Picker g_picker;

u64 Now() {
    return Libraries::Kernel::sceKernelGetProcessTime();
}

// A mono LED can't show the colour, and on Switch pads each write waits for the pad's reply.
void SetHostPadLED(SDL_Gamepad* pad, u8 r, u8 g, u8 b) {
    if (!SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad),
                                SDL_PROP_GAMEPAD_CAP_MONO_LED_BOOLEAN, false)) {
        (void)SDL_SetGamepadLED(pad, r, g, b);
    }
}

// The large motor is the low frequency one. SDL stops them after about a minute at most.
void SetHostPadRumble(SDL_Gamepad* pad, u8 large_motor, u8 small_motor, u32 duration_ms) {
    // 255 is SDL's 0xFFFF. A gamepad without motors refuses, which is fine.
    (void)SDL_RumbleGamepad(pad, static_cast<Uint16>(large_motor * 0x101),
                            static_cast<Uint16>(small_motor * 0x101), duration_ms);
}

// A DualSense's effects, as SDL sends them on. The enable bits say what it takes from them.
struct DualSenseEffects {
    static constexpr u8 EnableR2 = 0x04;
    static constexpr u8 EnableL2 = 0x08;

    u8 enable_bits;
    u8 others[9];
    TriggerEffect r2;
    TriggerEffect l2;
    u8 lights[15];
};
static_assert(offsetof(DualSenseEffects, r2) == 10 && offsetof(DualSenseEffects, l2) == 21);
static_assert(sizeof(DualSenseEffects) == 47);

void SetHostPadTriggers(SDL_Gamepad* pad, const std::optional<TriggerEffect>& l2,
                        const std::optional<TriggerEffect>& r2) {
    if (SDL_GetGamepadType(pad) != SDL_GAMEPAD_TYPE_PS5) {
        return;
    }
    DualSenseEffects effects{};
    if (l2) {
        effects.enable_bits |= DualSenseEffects::EnableL2;
        effects.l2 = *l2;
    }
    if (r2) {
        effects.enable_bits |= DualSenseEffects::EnableR2;
        effects.r2 = *r2;
    }
    if (!SDL_SendGamepadEffect(pad, &effects, sizeof(effects))) {
        LOG_WARNING(Input, "No trigger effects: {}", SDL_GetError());
    }
}

// The sources of the fingers no gamepad has. A gamepad's are between the two: FingerSource.
constexpr u64 RegionSource = 0x100;
constexpr u64 SwipeSource = u64{1} << 63;

u64 FingerSource(int id, int sdl_touchpad, int finger) {
    return (static_cast<u64>(static_cast<u32>(id)) + 1) << 24 |
           static_cast<u64>(sdl_touchpad & 0xFF) << 8 | static_cast<u64>(finger & 0xFF);
}

void ReleaseHostPadTriggers(SDL_Gamepad* pad) {
    constexpr TriggerEffect off{0x05};
    SetHostPadTriggers(pad, off, off);
}

} // namespace

void GameController::Connect(int id) {
    std::scoped_lock lock{m_mutex};
    if (std::find(m_connected_ids.begin(), m_connected_ids.end(), id) != m_connected_ids.end()) {
        return;
    }
    m_connected_ids.push_back(id);
    // SDL answers null for the keyboard's id.
    if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
        SetHostPadLED(pad, m_light_bar.r, m_light_bar.g, m_light_bar.b);
    }
    CheckActive();
}

void GameController::Disconnect(int id) {
    std::scoped_lock lock{m_mutex};
    const auto it = std::find(m_connected_ids.begin(), m_connected_ids.end(), id);
    if (it == m_connected_ids.end()) {
        return;
    }
    m_connected_ids.erase(it);
    if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
        SetHostPadRumble(pad, 0, 0, 0);
        if (m_has_trigger_effect) {
            ReleaseHostPadTriggers(pad);
        }
    }
    CheckActive();
}

// The active device is the first gamepad, or the keyboard when there is none.
void GameController::CheckActive() {
    int new_active_id = -1;
    bool new_connected = false;
    if (!m_connected_ids.empty()) {
        new_active_id = m_connected_ids[0];
        for (const auto id : m_connected_ids) {
            if (id != HOST_INPUT_CONTROLLER_ID) {
                new_active_id = id;
                break;
            }
        }
        new_connected = true;
    }
    if (m_connected == new_connected && m_active_id == new_active_id) {
        return;
    }
    if (!m_connected && new_connected) {
        m_connected_count++;
    }
    m_active_id = new_active_id;
    m_connected = new_connected;
    m_state = {};
    m_swipe = {};
    m_touches = {};
    m_touch_start = 0;
}

// The whole pad at once: the window has already merged every device.
void GameController::SetWholeState(const PadInputState& in) {
    std::scoped_lock lock{m_mutex};
    // Nothing is connected: the guest has been told the pad is gone.
    if (!m_connected) {
        return;
    }
    const u64 now = Now();
    m_state.time = now;
    m_state.buttons = in.buttons;
    std::copy_n(in.axes, std::to_underlying(Axis::AxisMax), m_state.axes);
    // At each input, as a weapon stays fired though the game asks once the trigger's on its way
    // back.
    UpdateTriggerStates();
    // One swipe for each press, however long it's held: a finger that stays isn't a swipe to most
    // games. A new one takes the place of the last.
    constexpr u32 swipes = TouchSwipeUp | TouchSwipeDown | TouchSwipeLeft | TouchSwipeRight;
    const u32 pressed = in.touch & ~m_touch_bindings & swipes;
    m_touch_bindings = in.touch;
    if (pressed != 0) {
        m_swipe = {.binding = pressed & (~pressed + 1),
                   .start = now,
                   .source = SwipeSource + m_swipe_count++};
    }
    UpdateTouches(now);
}

void GameController::SetFingers(std::span<const HostFinger> fingers) {
    std::scoped_lock lock{m_mutex};
    if (!m_connected) {
        return;
    }
    m_fingers.assign(fingers.begin(), fingers.end());
    m_state.time = Now();
    UpdateTouches(m_state.time);
}

// The fingers as they are now: the gamepads', else the bound regions', and the swipe's.
void GameController::UpdateTouches(u64 now) {
    std::vector<HostFinger> fingers = m_fingers;
    if (fingers.empty()) {
        static constexpr std::pair<TouchBinding, float> regions[] = {
            {TouchLeft, 0.25f}, {TouchCenter, 0.5f}, {TouchRight, 0.75f}};
        for (const auto& [binding, x] : regions) {
            if ((m_touch_bindings & binding) != 0) {
                fingers.push_back({RegionSource + binding, x, 0.5f});
            }
        }
    }
    if (m_swipe.binding != 0 && now - m_swipe.start >= TouchSwipeTime) {
        m_swipe = {};
    }
    if (m_swipe.binding != 0) {
        const float moved = static_cast<float>(now - m_swipe.start) / TouchSwipeTime;
        const float forward = 0.25f + 0.5f * moved;
        HostFinger finger{m_swipe.source, 0.5f, 0.5f};
        switch (m_swipe.binding) {
        case TouchSwipeUp:
            finger.y = 1.0f - forward;
            break;
        case TouchSwipeDown:
            finger.y = forward;
            break;
        case TouchSwipeLeft:
            finger.x = 1.0f - forward;
            break;
        default:
            finger.x = forward;
            break;
        }
        fingers.push_back(finger);
    }

    // The lifted ones make room first.
    for (auto& followed : m_touches) {
        if (std::none_of(fingers.begin(), fingers.end(),
                         [&](const auto& finger) { return finger.source == followed.source; })) {
            followed = {};
        }
    }
    for (const auto& finger : fingers) {
        const auto find = [this](u64 source) {
            return std::find_if(m_touches.begin(), m_touches.end(),
                                [source](const auto& t) { return t.source == source; });
        };
        auto followed = find(finger.source);
        if (followed == m_touches.end()) {
            followed = find(0);
            if (followed == m_touches.end()) {
                continue; // one more than it follows
            }
            m_last_touch_id = m_last_touch_id >= 127 ? 1 : m_last_touch_id + 1;
            followed->source = finger.source;
            followed->touch.id = m_last_touch_id;
        }
        const auto point = [](float at, int size) {
            return static_cast<u16>(std::lround(std::clamp(at, 0.0f, 1.0f) * (size - 1)));
        };
        followed->touch.x = point(finger.x, TouchpadWidth);
        followed->touch.y = point(finger.y, TouchpadHeight);
    }

    m_state.touch_count = 0;
    m_state.touches = {};
    for (const auto& followed : m_touches) {
        if (followed.source != 0) {
            m_state.touches[m_state.touch_count++] = followed.touch;
        }
    }
    if (m_state.touch_count == 0) {
        m_touch_start = 0;
        m_state.touch_duration = 0;
        return;
    }
    if (m_touch_start == 0) {
        m_touch_start = now;
    }
    m_state.touch_duration = static_cast<u32>(now - m_touch_start);
}

void GameController::UpdateTriggerStates() {
    for (std::size_t i = 0; i < m_trigger_states.size(); ++i) {
        const auto& effect = m_trigger_effects[i];
        const int value = m_state.axes[std::to_underlying(Axis::TriggerLeft) + i];
        // The zone it's pressed to: the first and the last are its ends.
        const int zone = value <= 0 ? 0 : value >= 255 ? 9 : 1 + value / 32;
        const u32 zones = effect[1] | effect[2] << 8;
        const bool is_active = (zones >> zone & 1) != 0;
        auto& state = m_trigger_states[i];
        switch (effect[0]) {
        case TriggerFeedback:
            state = is_active ? TriggerState::FeedbackActive : TriggerState::FeedbackStandby;
            break;
        case TriggerVibration:
            state = is_active ? TriggerState::VibrationActive : TriggerState::VibrationStandby;
            break;
        case TriggerWeapon: {
            // The zones where it gets hard, and where it gives.
            const int start = std::countr_zero(zones);
            const int end = std::bit_width(zones) - 1;
            if (value < start * 32) {
                state = TriggerState::WeaponStandby;
            } else if (state != TriggerState::WeaponFired) {
                state = value >= std::min(end * 32, 254) ? TriggerState::WeaponFired
                                                         : TriggerState::WeaponPulling;
            }
            break;
        }
        default:
            state = TriggerState::Off;
            break;
        }
    }
}

std::array<TriggerState, 2> GameController::GetTriggerStates() {
    std::scoped_lock lock{m_mutex};
    return m_trigger_states;
}

void GameController::ReleaseHostPads() {
    std::scoped_lock lock{m_mutex};
    for (const auto id : m_connected_ids) {
        if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
            SetHostPadLED(pad, 0, 0, 0);
            SetHostPadRumble(pad, 0, 0, 0);
            if (m_has_trigger_effect) {
                ReleaseHostPadTriggers(pad);
            }
            SDL_CloseGamepad(pad);
        }
    }
    m_has_trigger_effect = false;
    m_connected_ids.clear();
    CheckActive();
}

void GameController::SetLightBar(u8 r, u8 g, u8 b) {
    std::scoped_lock lock{m_mutex};
    m_light_bar = {r, g, b};
    for (const auto id : m_connected_ids) {
        if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
            SetHostPadLED(pad, r, g, b);
        }
    }
}

void GameController::SetVibration(u8 large_motor, u8 small_motor, u32 duration_ms) {
    std::scoped_lock lock{m_mutex};
    for (const auto id : m_connected_ids) {
        if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
            SetHostPadRumble(pad, large_motor, small_motor, duration_ms);
        }
    }
}

void GameController::SetTriggerEffect(const std::optional<TriggerEffect>& l2,
                                      const std::optional<TriggerEffect>& r2) {
    if (!l2 && !r2) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_has_trigger_effect = true;
    // Games set the same one every frame, which doesn't start it again.
    for (std::size_t i = 0; i < m_trigger_effects.size(); ++i) {
        const auto& effect = i == 0 ? l2 : r2;
        if (effect && *effect != m_trigger_effects[i]) {
            m_trigger_effects[i] = *effect;
            m_trigger_states[i] = TriggerState::Off;
        }
    }
    UpdateTriggerStates();
    for (const auto id : m_connected_ids) {
        if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
            SetHostPadTriggers(pad, l2, r2);
        }
    }
}

void GameController::ReleaseTriggers() {
    std::scoped_lock lock{m_mutex};
    if (!std::exchange(m_has_trigger_effect, false)) {
        return;
    }
    m_trigger_effects.fill({TriggerOff});
    m_trigger_states = {};
    for (const auto id : m_connected_ids) {
        if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
            ReleaseHostPadTriggers(pad);
        }
    }
}

int GameController::GetActiveId() {
    std::scoped_lock lock{m_mutex};
    return m_active_id;
}

Colour GameController::GetLightBar() {
    std::scoped_lock lock{m_mutex};
    return m_light_bar;
}

void GameController::ReadState(ControllerState* state, bool* connected, int* count) {
    std::scoped_lock lock{m_mutex};
    // Fingers go on between inputs: a swipe moves, the others stay longer.
    if (m_connected && m_state.touch_count != 0) {
        m_state.time = Now();
        UpdateTouches(m_state.time);
    }
    *connected = m_connected;
    *count = m_connected_count;
    *state = m_state;
}

namespace {

// Everything below holds g_controller_mutex.

Colour UserColour(const User* user) {
    const s32 colour = user != nullptr ? static_cast<s32>(user->user_color) - 1 : 0;
    return g_user_colours[colour >= 0 && colour < MaxPlayers ? colour : 0];
}

// How well a user's saved device fits this one: -1 when it doesn't. The GUID must be equal; a
// serial or path the user saved and the device reports differently is another unit; one the device
// doesn't report contradicts nothing. Each one that agrees counts.
int MatchScore(const User& user, const DeviceInfo& info) {
    if (user.device_guid.empty() || user.device_guid != info.guid) {
        return -1;
    }
    int score = 0;
    for (const auto& [saved, reported] :
         {std::pair{&user.device_serial, &info.serial}, std::pair{&user.device_path, &info.path}}) {
        if (saved->empty() || reported->empty()) {
            continue;
        }
        if (*saved != *reported) {
            return -1;
        }
        score++;
    }
    return score;
}

bool IsUsersDevice(const User& user, const DeviceInfo& info) {
    return MatchScore(user, info) >= 0;
}

// The user the device is saved for: the most specific match, a tie the lower seat.
User* SavedUser(const DeviceInfo& info) {
    User* best = nullptr;
    int best_score = -1;
    for (auto& user : UserManagement.GetUsers().user) {
        const int score = MatchScore(user, info);
        if (score < 0) {
            continue;
        }
        if (score > best_score || (score == best_score && user.player_index < best->player_index)) {
            if (score == best_score) {
                LOG_WARNING(Input, "{} is saved for {} and {} alike: {} has it", info.name,
                            best->user_name, user.user_name, user.user_name);
            }
            best = &user;
            best_score = score;
        }
    }
    return best;
}

const DeviceInfo& KeyboardInfo() {
    static const DeviceInfo keyboard{
        .name = "Keyboard", .guid = "keyboard", .serial = "", .path = ""};
    return keyboard;
}

// Saves the device for the user, and takes it off anyone else it was saved for.
void SaveDevice(User& user, const DeviceInfo& info) {
    for (auto& other : UserManagement.GetUsers().user) {
        if (&other != &user && IsUsersDevice(other, info)) {
            other.device_guid.clear();
            other.device_serial.clear();
            other.device_path.clear();
        }
    }
    user.device_guid = info.guid;
    user.device_serial = info.serial;
    user.device_path = info.path;
    UserManagement.Save();
    if (info.serial.empty() && info.path.empty()) {
        LOG_WARNING(Input,
                    "{} reports no serial and no device path, so this saves the model rather "
                    "than this particular unit",
                    info.name);
    }
}

bool IsSlotFree(int player) {
    return UserManagement.GetLoggedInUsers()[player - 1] == nullptr;
}

int FreeSlot(const User& user) {
    if (user.player_index >= 1 && user.player_index <= MaxPlayers &&
        IsSlotFree(user.player_index)) {
        return user.player_index;
    }
    for (int player = 1; player <= MaxPlayers; player++) {
        if (IsSlotFree(player)) {
            return player;
        }
    }
    return 0;
}

bool HasGamepad(int player) {
    return std::any_of(g_devices.begin(), g_devices.end(), [player](const auto& d) {
        return d.first != HOST_INPUT_CONTROLLER_ID && d.second.player == player;
    });
}

// The engine's pad for a player, as the pad library wants it: sticks 0..255 centred on 128,
// triggers 0..255 from 0, and the digital L2 and R2 down while their triggers are pressed.
PadInputState ToPadInputState(const Bindings::PadState& state) {
    using Button = Libraries::Pad::ProsperoPadButtonDataOffset;
    static constexpr std::pair<int, Button> buttons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, Button::Cross},
        {SDL_GAMEPAD_BUTTON_EAST, Button::Circle},
        {SDL_GAMEPAD_BUTTON_WEST, Button::Square},
        {SDL_GAMEPAD_BUTTON_NORTH, Button::Triangle},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, Button::L1},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, Button::R1},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, Button::L3},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, Button::R3},
        {SDL_GAMEPAD_BUTTON_START, Button::Options},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, Button::Up},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, Button::Down},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, Button::Left},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, Button::Right},
        // The touchpad's regions press it as they touch it. Swipes only touch it.
        {Bindings::PAD_TOUCHPAD_LEFT, Button::TouchPad},
        {Bindings::PAD_TOUCHPAD_CENTER, Button::TouchPad},
        {Bindings::PAD_TOUCHPAD_RIGHT, Button::TouchPad},
    };
    static constexpr std::pair<u32, TouchBinding> touch[] = {
        {Bindings::PAD_TOUCHPAD_LEFT, TouchLeft},
        {Bindings::PAD_TOUCHPAD_CENTER, TouchCenter},
        {Bindings::PAD_TOUCHPAD_RIGHT, TouchRight},
        {Bindings::PAD_TOUCHPAD_SWIPE_UP, TouchSwipeUp},
        {Bindings::PAD_TOUCHPAD_SWIPE_DOWN, TouchSwipeDown},
        {Bindings::PAD_TOUCHPAD_SWIPE_LEFT, TouchSwipeLeft},
        {Bindings::PAD_TOUCHPAD_SWIPE_RIGHT, TouchSwipeRight},
    };
    PadInputState out;
    for (const auto& [id, button] : buttons) {
        if ((state.buttons >> id) & 1) {
            out.buttons |= static_cast<u32>(button);
        }
    }
    for (const auto& [id, binding] : touch) {
        if ((state.buttons >> id) & 1) {
            out.touch |= binding;
        }
    }
    for (int axis = 0; axis < std::to_underlying(Axis::AxisMax); axis++) {
        const bool trigger = axis >= std::to_underlying(Axis::TriggerLeft);
        out.axes[axis] = trigger ? std::clamp(255 * state.axes[axis] / 127, 0, 255)
                                 : std::clamp(255 * (state.axes[axis] + 128) / 255, 0, 255);
    }
    if (out.axes[std::to_underlying(Axis::TriggerLeft)] > 0) {
        out.buttons |= static_cast<u32>(Button::L2);
    }
    if (out.axes[std::to_underlying(Axis::TriggerRight)] > 0) {
        out.buttons |= static_cast<u32>(Button::R2);
    }
    return out;
}

Bindings::Engine g_engine;
std::vector<std::string> g_fired_before;
std::vector<std::string> g_hotkeys;

void UpdatePlayer(int player) {
    if (player < 1 || player > MaxPlayers || !g_controllers[player - 1]) {
        return;
    }
    g_controllers[player - 1]->SetWholeState(
        ToPadInputState(g_engine.Pass(static_cast<u8>(player - 1))));
}

// Every player: a binding can drive another player's pad than its key's, as "cross:2" does.
void UpdatePlayers() {
    for (int player = 1; player <= MaxPlayers; player++) {
        UpdatePlayer(player);
    }
}

// Upstream's hotkeys fire once when their keys come down, not on every look while held.
void RefreshHotkeys() {
    std::vector<std::string> now;
    for (int port = 0; port < MaxPlayers; port++) {
        for (auto& name : g_engine.FiredHotkeysNow(static_cast<u8>(port))) {
            if (std::find(now.begin(), now.end(), name) == now.end()) {
                now.push_back(std::move(name));
            }
        }
    }
    for (const auto& name : now) {
        if (std::find(g_fired_before.begin(), g_fired_before.end(), name) == g_fired_before.end()) {
            g_hotkeys.push_back(name);
        }
    }
    g_fired_before = std::move(now);
}

// Something happened on a device: to the engine on its player's port.
void Feed(Device& device, Bindings::InputType type, u32 id, bool active, int axis_value = 0) {
    if (device.player == 0) {
        return;
    }
    Bindings::InputEvent event;
    event.input.type = type;
    event.input.sdl_id = id;
    event.input.gamepad_id = static_cast<u8>(device.player);
    event.active = active;
    event.axis_value = static_cast<s8>(std::clamp(axis_value, -127, 127));
    if (!g_engine.UpdatePressedKeys(event)) {
        return;
    }
    auto held = std::find(device.held.begin(), device.held.end(), event.input);
    const bool holding = type == Bindings::InputType::Axis ? axis_value != 0 : active;
    if (holding && held == device.held.end()) {
        device.held.push_back(event.input);
    } else if (!holding && held != device.held.end()) {
        device.held.erase(held);
    }
    UpdatePlayers();
    RefreshHotkeys();
}

// The fingers on all of a player's gamepads.
void UpdateFingers(int player) {
    if (player < 1 || player > MaxPlayers || !g_controllers[player - 1]) {
        return;
    }
    std::vector<HostFinger> fingers;
    for (const auto& [id, device] : g_devices) {
        if (device.player == player) {
            fingers.insert(fingers.end(), device.fingers.begin(), device.fingers.end());
        }
    }
    g_controllers[player - 1]->SetFingers(fingers);
}

// The device leaves its player: what it holds is let go, or it would stay down.
void LetGo(Device& device) {
    if (!device.fingers.empty()) {
        device.fingers.clear();
        UpdateFingers(device.player);
    }
    for (const auto& input : device.held) {
        Bindings::InputEvent release;
        release.input = input;
        g_engine.UpdatePressedKeys(release);
    }
    device.held.clear();
    UpdatePlayers();
    RefreshHotkeys();
}

void Assign(int id, int player) {
    auto& device = g_devices[id];
    device.player = player;
    auto& controller = *g_controllers[player - 1];
    const auto colour = UserColour(UserManagement.GetLoggedInUsers()[player - 1]);
    controller.SetLightBar(colour.r, colour.g, colour.b);
    controller.Connect(id);
    UpdatePlayer(player);
    LOG_INFO(Lib_Pad, "Controller {} ({}) is player {}'s", id, device.info.name, player);
}

// The users who can take a gamepad: those logged in without one, and those logged out while
// a slot is free.
std::vector<PickerUser> PickerUsers() {
    std::vector<PickerUser> users;
    bool slot_free = false;
    for (int player = 1; player <= MaxPlayers; player++) {
        slot_free |= IsSlotFree(player);
    }
    for (const auto& user : UserManagement.GetAllUsers()) {
        const bool can_take = user.logged_in ? !HasGamepad(user.player_index) : slot_free;
        if (can_take) {
            users.push_back({user.user_id, user.user_name, user.user_color, user.logged_in});
        }
    }
    return users;
}

void OpenPicker(int id) {
    g_picker = {};
    g_picker.open = true;
    g_picker.device = id;
    g_picker.device_name = g_devices[id].info.name;
    g_picker.users = PickerUsers();
}

// The gamepad is the picked user's from now on, and next time.
void Pick(int id) {
    const auto picked = g_picker.users[g_picker.selected].user_id;
    g_picker = {};
    User* user = UserManagement.GetUserByID(picked);
    if (user == nullptr) {
        return;
    }
    if (!user->logged_in) {
        const int slot = FreeSlot(*user);
        if (slot == 0) {
            return;
        }
        UserManagement.LoginUser(user, slot);
    }
    SaveDevice(*user, g_devices[id].info);
    Assign(id, user->player_index);
}

// The seat of the user the device is saved for, logging them in on it if need be: 0 when it is
// saved for no one, or they can't log in.
int SeatForSaved(const DeviceInfo& info) {
    User* user = SavedUser(info);
    if (user == nullptr) {
        return 0;
    }
    if (!user->logged_in) {
        const int slot = FreeSlot(*user);
        if (slot == 0) {
            return 0;
        }
        UserManagement.LoginUser(user, slot);
    }
    return user->player_index;
}

// The device leaves its player for another.
void Move(int id, int player) {
    auto& device = g_devices[id];
    if (device.player == player) {
        return;
    }
    LetGo(device);
    if (device.player != 0) {
        g_controllers[device.player - 1]->Disconnect(id);
    }
    device.player = 0;
    Assign(id, player);
}

// The user of a seat: who is logged in on it, else whose seat it is.
User* SeatUser(int player) {
    if (User* user = UserManagement.GetLoggedInUsers()[player - 1]; user != nullptr) {
        return user;
    }
    return UserManagement.GetUserByPlayerIndex(player);
}

int g_capture_player = 0;

// The captured device is saved for the seat's user, and goes there if they are logged in.
void Captured(int id) {
    const int player = std::exchange(g_capture_player, 0);
    User* user = SeatUser(player);
    if (user == nullptr) {
        LOG_ERROR(Input, "No user for player {} to save the device for", player);
        return;
    }
    if (g_picker.device == id) {
        g_picker = {};
    }
    const auto& info = g_devices[id].info;
    SaveDevice(*user, info);
    LOG_INFO(Input, "{} saved for {}, player {}", info.name, user->user_name, player);
    if (user->logged_in) {
        Move(id, player);
    }
}

// A user just logged in: the device saved for them goes to them, if it is connected. Another
// player's gamepad stays where it is; the keyboard goes, unless that player has it saved too.
void BringSavedDevice(const User& user) {
    int best = 0;
    int best_score = -1;
    for (const auto& [id, device] : g_devices) {
        if (SavedUser(device.info) != &user) {
            continue;
        }
        if (device.player != 0) {
            const User* holder = UserManagement.GetLoggedInUsers()[device.player - 1];
            if (id != HOST_INPUT_CONTROLLER_ID ||
                (holder != nullptr && IsUsersDevice(*holder, device.info))) {
                continue;
            }
        }
        if (const int score = MatchScore(user, device.info); score > best_score) {
            best = id;
            best_score = score;
        }
    }
    if (best_score < 0) {
        return;
    }
    if (g_picker.device == best) {
        g_picker = {};
    }
    Move(best, user.player_index);
}

// Logs the seat's own user in on it, else the first logged out user: false when all are in.
bool LogInOn(int seat) {
    User* user = UserManagement.GetUserByPlayerIndex(seat);
    if (user == nullptr || user->logged_in) {
        user = nullptr;
        for (auto& other : UserManagement.GetUsers().user) {
            if (!other.logged_in) {
                user = &other;
                break;
            }
        }
    }
    if (user == nullptr) {
        return false;
    }
    UserManagement.LoginUser(user, seat);
    const auto colour = UserColour(user);
    g_controllers[seat - 1]->SetLightBar(colour.r, colour.g, colour.b);
    BringSavedDevice(*user);
    if (g_picker.open) {
        g_picker.users = PickerUsers();
        g_picker.selected = 0;
    }
    LOG_INFO(Lib_Pad, "{} logged in as player {}", user->user_name, seat);
    return true;
}

} // namespace

void Initialize() {
    {
        std::scoped_lock lock{g_controller_mutex};
        // Made once and kept, so the pad library's handles stay valid from game to game.
        for (auto& controller : g_controllers) {
            if (!controller) {
                controller = std::make_unique<GameController>();
            }
        }
        for (int player = 1; player <= MaxPlayers; player++) {
            const auto colour = UserColour(UserManagement.GetUserByPlayerIndex(player));
            g_controllers[player - 1]->SetLightBar(colour.r, colour.g, colour.b);
        }
        // The keyboard is player 1's, unless it is saved for someone.
        Device keyboard;
        keyboard.info = KeyboardInfo();
        g_devices[HOST_INPUT_CONTROLLER_ID] = keyboard;
        const int player = SeatForSaved(KeyboardInfo());
        Assign(HOST_INPUT_CONTROLLER_ID, player != 0 ? player : 1);
        g_capture_player = 0;
    }
    // The default bindings until a game's are loaded.
    LoadBindings("");
    // The gamepads the window opened before there were pads to connect them to.
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count); ids != nullptr) {
        for (int i = 0; i < count; i++) {
            if (SDL_GetGamepadFromID(ids[i]) != nullptr) {
                Connect(static_cast<int>(ids[i]), DescribeGamepad(static_cast<int>(ids[i])));
            }
        }
        SDL_free(ids);
    }
}

void Shutdown() {
    std::scoped_lock lock{g_controller_mutex};
    for (auto& controller : g_controllers) {
        if (controller) {
            controller->ReleaseHostPads();
        }
    }
    g_devices.clear();
    g_picker = {};
}

GameController* GetController(int player_index) {
    std::scoped_lock lock{g_controller_mutex};
    if (player_index < 1 || player_index > MaxPlayers) {
        return nullptr;
    }
    return g_controllers[player_index - 1].get();
}

void Connect(int id, const DeviceInfo& info) {
    std::scoped_lock lock{g_controller_mutex};
    if (!g_controllers[0] || g_devices.contains(id)) {
        return;
    }
    Device device;
    device.info = info;
    g_devices[id] = device;
    if (const int player = SeatForSaved(info); player != 0) {
        Assign(id, player);
        return;
    }
    LOG_INFO(Lib_Pad, "Controller {} ({}) has no user: a button on it picks one", id, info.name);
}

void Disconnect(int id) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(id);
    if (it == g_devices.end()) {
        return;
    }
    const int player = it->second.player;
    LetGo(it->second);
    g_devices.erase(it);
    if (g_picker.device == id) {
        g_picker = {};
    }
    if (player != 0) {
        g_controllers[player - 1]->Disconnect(id);
        UpdatePlayer(player);
    }
}

bool PadButton(int id, int sdl_button, bool down) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(id);
    if (it == g_devices.end()) {
        return false;
    }
    // The port overlay is waiting for a button: this gamepad is the one.
    if (g_capture_player != 0) {
        if (down) {
            Captured(id);
        }
        return true;
    }
    if (it->second.player != 0) {
        // The touchpad's click is the touchpad's centre, as upstream reads it.
        const u32 button = sdl_button == SDL_GAMEPAD_BUTTON_TOUCHPAD ? Bindings::PAD_TOUCHPAD_CENTER
                                                                     : static_cast<u32>(sdl_button);
        Feed(it->second, Bindings::InputType::Controller, button, down);
        return false;
    }
    if (!down) {
        return true;
    }
    if (!g_picker.open) {
        OpenPicker(id);
        return true;
    }
    // Another gamepad has the picker: this one waits.
    if (g_picker.device != id) {
        return true;
    }
    const int count = static_cast<int>(g_picker.users.size());
    switch (sdl_button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
        if (count > 0) {
            g_picker.selected = (g_picker.selected + count - 1) % count;
        }
        break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        if (count > 0) {
            g_picker.selected = (g_picker.selected + 1) % count;
        }
        break;
    case SDL_GAMEPAD_BUTTON_SOUTH:
        if (count > 0) {
            Pick(id);
        } else {
            g_picker = {};
        }
        break;
    case SDL_GAMEPAD_BUTTON_EAST:
        g_picker = {};
        break;
    default:
        break;
    }
    return true;
}

void PadAxis(int id, int sdl_axis, int value) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(id);
    if (it == g_devices.end()) {
        return;
    }
    // SDL's -32768..32767 as upstream's -127..127; a trigger's half of it only.
    Feed(it->second, Bindings::InputType::Axis, static_cast<u32>(sdl_axis), true,
         std::clamp(value * 127 / 32767, -127, 127));
}

void PadTouch(int id, int sdl_touchpad, int finger, bool down, float x, float y) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(id);
    if (it == g_devices.end() || it->second.player == 0) {
        return;
    }
    auto& fingers = it->second.fingers;
    const u64 source = FingerSource(id, sdl_touchpad, finger);
    const auto known = std::find_if(fingers.begin(), fingers.end(),
                                    [source](const auto& f) { return f.source == source; });
    if (down && known != fingers.end()) {
        *known = {source, x, y};
    } else if (down) {
        fingers.push_back({source, x, y});
    } else if (known != fingers.end()) {
        fingers.erase(known);
    } else {
        return;
    }
    UpdateFingers(it->second.player);
}

void KeyEvent(int sdl_key, bool down) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(HOST_INPUT_CONTROLLER_ID);
    // The port overlay is waiting for a key: the keyboard is the device.
    if (it != g_devices.end() && g_capture_player != 0 && down) {
        Captured(HOST_INPUT_CONTROLLER_ID);
        return;
    }
    if (it != g_devices.end()) {
        Feed(it->second, Bindings::InputType::KeyboardMouse, static_cast<u32>(sdl_key), down);
    }
}

void MouseButtonEvent(int sdl_button, bool down) {
    std::scoped_lock lock{g_controller_mutex};
    // Not captured: the mouse is what presses the port overlay's buttons.
    const auto it = g_devices.find(HOST_INPUT_CONTROLLER_ID);
    if (it != g_devices.end()) {
        Feed(it->second, Bindings::InputType::KeyboardMouse, static_cast<u32>(sdl_button), down);
    }
}

// A turn of the wheel is a press and a release at once, as upstream has it.
void MouseWheelEvent(int x, int y) {
    u32 wheel = 0;
    if (y > 0) {
        wheel = Bindings::SDL_MOUSE_WHEEL_UP;
    } else if (y < 0) {
        wheel = Bindings::SDL_MOUSE_WHEEL_DOWN;
    } else if (x < 0) {
        wheel = Bindings::SDL_MOUSE_WHEEL_LEFT;
    } else if (x > 0) {
        wheel = Bindings::SDL_MOUSE_WHEEL_RIGHT;
    } else {
        return;
    }
    KeyEvent(static_cast<int>(wheel), true);
    KeyEvent(static_cast<int>(wheel), false);
}

void ReleaseAll() {
    std::scoped_lock lock{g_controller_mutex};
    for (auto& [id, device] : g_devices) {
        device.held.clear();
        device.fingers.clear();
    }
    g_engine.ReleaseAll();
    g_fired_before.clear();
    for (int player = 1; player <= MaxPlayers; player++) {
        UpdateFingers(player);
        UpdatePlayer(player);
    }
}

void LoadBindings(const std::string& game_id) {
    const auto config = Bindings::Load(game_id);
    Bindings::ReportProblems(Bindings::Validate(config));
    std::scoped_lock lock{g_controller_mutex};
    g_engine.Build(config);
    g_engine.ReleaseAll();
    for (auto& [id, device] : g_devices) {
        device.held.clear();
    }
    g_fired_before.clear();
    g_hotkeys.clear();
    if (g_engine.ConnectionCount() == 0) {
        LOG_ERROR(Input, "No usable input bindings: no key or pad will do anything");
    }
    for (int player = 1; player <= MaxPlayers; player++) {
        UpdatePlayer(player);
    }
}

std::array<PlayerView, MaxPlayers> GetPlayers() {
    std::scoped_lock lock{g_controller_mutex};
    std::array<PlayerView, MaxPlayers> players{};
    for (int player = 1; player <= MaxPlayers; player++) {
        auto& view = players[player - 1];
        const User* user = SeatUser(player);
        if (user == nullptr) {
            continue;
        }
        view.user_id = user->user_id;
        view.user_name = user->user_name;
        view.logged_in = user->logged_in && user->player_index == player;
        if (user->device_guid == KeyboardInfo().guid) {
            view.saved = "keyboard";
        } else if (!user->device_guid.empty()) {
            view.saved = user->device_guid;
            if (!user->device_serial.empty()) {
                view.saved += " (serial " + user->device_serial + ")";
            }
        }
        for (const auto& [id, device] : g_devices) {
            if (device.player == player) {
                (id == HOST_INPUT_CONTROLLER_ID ? view.has_keyboard : view.has_pad) = true;
            }
        }
    }
    return players;
}

void BeginCapture(int player) {
    std::scoped_lock lock{g_controller_mutex};
    g_capture_player = player >= 1 && player <= MaxPlayers ? player : 0;
}

void CancelCapture() {
    std::scoped_lock lock{g_controller_mutex};
    g_capture_player = 0;
}

int CapturingPlayer() {
    std::scoped_lock lock{g_controller_mutex};
    return g_capture_player;
}

bool Unassign(int player) {
    std::scoped_lock lock{g_controller_mutex};
    if (player < 1 || player > MaxPlayers) {
        return false;
    }
    User* user = SeatUser(player);
    if (user == nullptr || user->device_guid.empty()) {
        return true;
    }
    user->device_guid.clear();
    user->device_serial.clear();
    user->device_path.clear();
    UserManagement.Save();
    return true;
}

bool SignIn(int player) {
    std::scoped_lock lock{g_controller_mutex};
    return player >= 1 && player <= MaxPlayers && IsSlotFree(player) && g_controllers[0] &&
           LogInOn(player);
}

bool SignOut(int player) {
    std::scoped_lock lock{g_controller_mutex};
    if (player < 1 || player > MaxPlayers) {
        return false;
    }
    User* user = UserManagement.GetLoggedInUsers()[player - 1];
    // Only a player with nothing driving them: one with a device is somebody playing.
    const bool driven = std::any_of(g_devices.begin(), g_devices.end(),
                                    [player](const auto& d) { return d.second.player == player; });
    if (user == nullptr || driven) {
        return false;
    }
    UserManagement.LogoutUser(user);
    UpdatePlayer(player);
    if (g_picker.open) {
        g_picker.users = PickerUsers();
        g_picker.selected = 0;
    }
    LOG_INFO(Lib_Pad, "{} signed out of player {}", user->user_name, player);
    return true;
}

std::vector<std::string> TakeHotkeys() {
    std::scoped_lock lock{g_controller_mutex};
    return std::exchange(g_hotkeys, {});
}

void AddUser() {
    std::scoped_lock lock{g_controller_mutex};
    int seat = 0;
    for (int player = 1; player <= MaxPlayers && seat == 0; player++) {
        if (IsSlotFree(player)) {
            seat = player;
        }
    }
    if (seat != 0 && g_controllers[0]) {
        LogInOn(seat);
    }
}

void RemoveUser() {
    std::scoped_lock lock{g_controller_mutex};
    const auto logged_in = UserManagement.GetLoggedInUsers();
    for (int player = MaxPlayers; player >= 1; player--) {
        User* user = logged_in[player - 1];
        if (user == nullptr) {
            continue;
        }
        UserManagement.LogoutUser(user);
        for (auto& [id, device] : g_devices) {
            if (device.player == player && id != HOST_INPUT_CONTROLLER_ID) {
                LetGo(device);
                device.player = 0;
                g_controllers[player - 1]->Disconnect(id);
            }
        }
        // The keyboard always has a player: 1 when nobody else does.
        if (const auto it = g_devices.find(HOST_INPUT_CONTROLLER_ID);
            it != g_devices.end() && it->second.player == player) {
            Move(HOST_INPUT_CONTROLLER_ID, 1);
        }
        UpdatePlayer(player);
        if (g_picker.open) {
            g_picker.users = PickerUsers();
            g_picker.selected = 0;
        }
        LOG_INFO(Lib_Pad, "{}, player {}, logged out", user->user_name, player);
        return;
    }
}

int PlayerOfDevice(int id) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(id);
    return it == g_devices.end() ? 0 : it->second.player;
}

Picker GetPicker() {
    std::scoped_lock lock{g_controller_mutex};
    return g_picker;
}

DeviceInfo DescribeGamepad(int id) {
    DeviceInfo info;
    const auto sdl_id = static_cast<SDL_JoystickID>(id);
    if (const char* name = SDL_GetGamepadNameForID(sdl_id); name != nullptr) {
        info.name = name;
    }
    char guid[33]{};
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(sdl_id), guid, sizeof(guid));
    info.guid = guid;
    if (const char* path = SDL_GetGamepadPathForID(sdl_id); path != nullptr) {
        info.path = path;
    }
    if (auto* pad = SDL_GetGamepadFromID(sdl_id); pad != nullptr) {
        if (const char* serial = SDL_GetGamepadSerial(pad); serial != nullptr) {
            info.serial = serial;
        }
    }
    return info;
}

} // namespace Input
