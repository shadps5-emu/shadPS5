// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-20  From the shadPS4 controller.h, for the pad's scePadOpen, scePadReadState and
//               scePadSetLightBar: one player's GameController with its connections, whole-state
//               writes and light bar through SDL. No history, motion, touch or vibration.
//   2026-12-21  Four players' pads, one per login slot. Each gamepad belongs to a player, or to
//               none until a button on it opens the user picker; the choice is saved in the user's
//               device fields, which give the gamepad back to its user when it comes back. The
//               keyboard is player 1's. Each device's own state, merged per player.
//   2026-12-21  shadPS4's add and remove user hotkeys: AddUser and RemoveUser.
//   2026-12-21  The bindings from JSON files: the window gives the router each key, button and
//               axis, and the router's engine gives each player's pad its state and the hotkeys
//               that fired.
//   2026-12-21  Port assignment for the F3 overlay: each player's view, capturing the next key or
//               button for a player, clearing it, and signing a player in or out without a
//               controller. The keyboard can be any player's.
//   2026-12-22  AddUser and SignIn bring the user's saved device to them. RemoveUser gives the
//               keyboard back to player 1.
//   2026-12-24  shadPS4's SetVibration.
//   2026-12-25  SetTriggerEffect and ReleaseTriggers, for a DualSense.
//   2026-12-25  SetVibration for a time, and GetActiveId, for the audio library's vibration ports.
//   2026-12-27  GetTriggerStates.
//   2026-12-30  The touchpad: the gamepads' own fingers, a finger where a bound region is, and
//               one that swipes.

#pragma once

#include <array>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/types.h"

namespace Input {

enum class Axis {
    LeftX = 0,
    LeftY = 1,
    RightX = 2,
    RightY = 3,
    TriggerLeft = 4,
    TriggerRight = 5,
    AxisMax
};

struct Colour {
    u8 r, g, b;
};

static constexpr Input::Colour g_user_colours[4]{
    {0, 0, 255},   // blue
    {255, 0, 0},   // red
    {0, 255, 0},   // green
    {255, 0, 255}, // pink
};

/// The id the keyboard connects with. SDL's joystick ids are never negative.
constexpr int HOST_INPUT_CONTROLLER_ID = -1000;

/// The touchpad's size, in the guest's points.
constexpr int TouchpadWidth = 1920;
constexpr int TouchpadHeight = 942;
/// The fingers it follows.
constexpr std::size_t MaxTouches = 2;

/// A finger on the touchpad. It keeps its id until it's lifted.
struct Touch {
    u16 x = 0;
    u16 y = 0;
    u8 id = 0;
};

/// The pad, as the guest reads it.
struct ControllerState {
    u64 time = 0;
    u32 buttons = 0;
    int axes[std::to_underlying(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
    std::size_t touch_count = 0;
    std::array<Touch, MaxTouches> touches{};
    /// How long there has been a finger, in microseconds: 0 without one.
    u32 touch_duration = 0;
};

/// What the bindings do on the touchpad: a finger that rests on a region while its key is down,
/// and one that swipes once for each press.
enum TouchBinding : u32 {
    TouchLeft = 1 << 0,
    TouchCenter = 1 << 1,
    TouchRight = 1 << 2,
    TouchSwipeUp = 1 << 3,
    TouchSwipeDown = 1 << 4,
    TouchSwipeLeft = 1 << 5,
    TouchSwipeRight = 1 << 6,
};

/// How long a swipe takes, in microseconds.
constexpr u64 TouchSwipeTime = 200'000;

/// A finger on a gamepad's own touchpad: 0 to 1 from its left and its top. The source tells it
/// from the others.
struct HostFinger {
    u64 source = 0;
    float x = 0.0f;
    float y = 0.0f;
};

/// The whole pad as the window's keys and gamepads make it, written in one go. Buttons are the
/// ProsperoPadButtonDataOffset mask, axes 0..255 with the sticks centred on 128.
struct PadInputState {
    u32 buttons = 0;
    u32 touch = 0; // of TouchBinding
    int axes[std::to_underlying(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
};

/// What a DualSense's trigger does, as its reports have it: the effect, then its values.
using TriggerEffect = std::array<u8, 11>;

/// The effects.
constexpr u8 TriggerOff = 0x05;
constexpr u8 TriggerFeedback = 0x21;
constexpr u8 TriggerWeapon = 0x25;
constexpr u8 TriggerVibration = 0x26;

/// How far a trigger is into its effect, as the guest reads it.
enum class TriggerState : s32 {
    Off = 0,
    FeedbackStandby = 1,
    FeedbackActive = 2,
    WeaponStandby = 3,
    WeaponPulling = 4,
    WeaponFired = 5,
    VibrationStandby = 6,
    VibrationActive = 7,
};

class GameController {
public:
    GameController() = default;
    GameController(const GameController&) = delete;
    GameController& operator=(const GameController&) = delete;

    /// A device starts driving the pad: an SDL joystick id, or HOST_INPUT_CONTROLLER_ID.
    void Connect(int id);
    void Disconnect(int id);

    void SetWholeState(const PadInputState& in);
    /// All the fingers on the gamepads' touchpads. While there is one, the bindings' regions press
    /// the touchpad where it is.
    void SetFingers(std::span<const HostFinger> fingers);

    void SetLightBar(u8 r, u8 g, u8 b);
    Colour GetLightBar();
    /// The gamepads' two motors, 0 to 255 each, until the next call or the time is up: 0 stops one.
    void SetVibration(u8 large_motor, u8 small_motor, u32 duration_ms = 0xFFFF);
    /// The DualSenses' adaptive triggers, until the next call. None leaves a trigger as it is;
    /// other gamepads have no such triggers.
    void SetTriggerEffect(const std::optional<TriggerEffect>& l2,
                          const std::optional<TriggerEffect>& r2);
    /// Where L2 and R2 are in their effects. Any gamepad's, or the keyboard's, triggers have them.
    std::array<TriggerState, 2> GetTriggerStates();
    /// Lets go of the triggers, if they have an effect.
    void ReleaseTriggers();
    /// Turns off the SDL gamepads' light bars and closes them.
    void ReleaseHostPads();

    /// The device that drives the pad: an SDL joystick id, HOST_INPUT_CONTROLLER_ID, or -1.
    int GetActiveId();

    void ReadState(ControllerState* state, bool* connected, int* count);

private:
    void CheckActive();
    void UpdateTriggerStates();
    void UpdateTouches(u64 now);

    /// What a followed finger is.
    struct FollowedTouch {
        u64 source = 0; // 0 for none
        Touch touch;
    };
    struct Swipe {
        u32 binding = 0; // 0 for none
        u64 start = 0;
        u64 source = 0;
    };

    std::mutex m_mutex;
    std::vector<int> m_connected_ids;
    int m_active_id = -1;
    bool m_connected = false;
    int m_connected_count = 0;
    Colour m_light_bar = g_user_colours[0];
    bool m_has_trigger_effect = false;
    std::array<TriggerEffect, 2> m_trigger_effects{{{TriggerOff}, {TriggerOff}}};
    std::array<TriggerState, 2> m_trigger_states{};
    std::vector<HostFinger> m_fingers;
    u32 m_touch_bindings = 0;
    Swipe m_swipe;
    u64 m_swipe_count = 0;
    std::array<FollowedTouch, MaxTouches> m_touches{};
    u64 m_touch_start = 0;
    u8 m_last_touch_id = 0;
    ControllerState m_state;
};

/// The players a console has pads for, one per login slot.
constexpr int MaxPlayers = 4;

/// What tells one gamepad from another, as SDL gives it and users.json keeps it.
struct DeviceInfo {
    std::string name;
    std::string guid;
    std::string serial;
    std::string path;
};

/// A user the picker offers for a new controller.
struct PickerUser {
    s32 user_id;
    std::string name;
    u32 colour;
    bool logged_in;
};

/// The user picker: open while an unassigned gamepad chooses its user.
struct Picker {
    bool open = false;
    int device = -1;
    std::string device_name;
    std::vector<PickerUser> users;
    int selected = 0;
};

/// Makes the players' pads and gives the keyboard to player 1, who should be logged in first:
/// the light bar starts in their colour. The gamepads SDL has open connect as they would.
void Initialize();
void Shutdown();

/// A player's pad, 1 to MaxPlayers, or null before Initialize or for another number.
GameController* GetController(int player_index = 1);

/// A gamepad comes: back to the user it is saved for, else to no one until it picks its user.
void Connect(int id, const DeviceInfo& info);
/// A gamepad goes: its user stays logged in, and their pad reads disconnected.
void Disconnect(int id);
/// A gamepad's button, as SDL numbers them. True when it was the picker's: a gamepad without a
/// user opens the picker with any button, then chooses with the d-pad, confirms with the
/// bottom face button and cancels with the right one. Otherwise it goes to its player.
bool PadButton(int id, int sdl_button, bool down);
/// A gamepad's axis, as SDL gives it, -32768 to 32767.
void PadAxis(int id, int sdl_axis, int value);
/// A finger on a gamepad's touchpad, as SDL gives it: put down or moved, or lifted. Does nothing
/// for a gamepad without a user.
void PadTouch(int id, int sdl_touchpad, int finger, bool down, float x, float y);
/// A key, mouse button or turn of the wheel, as SDL numbers them: the keyboard's player's.
void KeyEvent(int sdl_key, bool down);
void MouseButtonEvent(int sdl_button, bool down);
void MouseWheelEvent(int x, int y);
/// Lets go of everything held, as when the window loses focus.
void ReleaseAll();
/// The bindings for a game: custom_input_configs/<game id>.json, or default.json when it has
/// none, with global.json and hotkeys.json. "" for the default ones, which Initialize loads.
void LoadBindings(const std::string& game_id);
/// The hotkeys pressed since the last call, by their names in hotkeys.json, oldest first.
std::vector<std::string> TakeHotkeys();

/// A player, as the port overlay shows them.
struct PlayerView {
    s32 user_id = -1; // -1 when no user has this seat
    std::string user_name;
    bool logged_in = false;
    std::string saved; // the device saved for them, "" for none
    bool has_keyboard = false;
    bool has_pad = false;
};

std::array<PlayerView, MaxPlayers> GetPlayers();
/// The next key or gamepad button pressed, not a mouse button, is saved for the player's user
/// and moves their device there; it doesn't reach the game.
void BeginCapture(int player);
void CancelCapture();
/// The player waiting for a key or button, 0 for none.
int CapturingPlayer();
/// Forgets the device saved for the player's user. The device stays where it is this session.
bool Unassign(int player);
/// A player without a controller: their seat's user, or another logged out one, logs in.
/// The device saved for them comes to them if it is connected, the keyboard from another player
/// too unless it is saved for them, a gamepad only when no one has it.
bool SignIn(int player);
/// Logs the player out, if nothing drives them.
bool SignOut(int player);
/// shadPS4's add user hotkey: the user on the first free seat logs in, without a controller,
/// or another logged out user when that seat's isn't there. Their saved device as for SignIn.
void AddUser();
/// shadPS4's remove user hotkey: the last logged in user, player 1 last, logs out. Their
/// controllers belong to no one again; the keyboard is player 1's again.
void RemoveUser();
/// The player a device drives, 0 for none.
int PlayerOfDevice(int id);
/// The picker as it is now.
Picker GetPicker();
/// SDL's description of an open gamepad.
DeviceInfo DescribeGamepad(int id);

} // namespace Input
