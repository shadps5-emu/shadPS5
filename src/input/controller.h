// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-20  From the shadPS4 controller.h, for the pad's scePadOpen,
//               scePadReadState and scePadSetLightBar: one player's GameController with its
//               connections, whole-state writes and light bar through SDL. No history, motion,
//               touch or vibration.
//   2026-12-21  Four players' pads, one per login slot. Each gamepad belongs to a player, or
//               to none until a button on it opens the user picker; the choice is saved in the
//               user's device fields, which give the gamepad back to its user when it comes back.
//               The keyboard is player 1's. Each device's own state, merged per player.
//   2026-12-21  shadPS4's add and remove user hotkeys: AddUser and RemoveUser.

#pragma once

#include <mutex>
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

/// The pad, as the guest reads it.
struct ControllerState {
    u64 time = 0;
    u32 buttons = 0;
    int axes[std::to_underlying(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
};

/// The whole pad as the window's keys and gamepads make it, written in one go. Buttons are the
/// ProsperoPadButtonDataOffset mask, axes 0..255 with the sticks centred on 128.
struct PadInputState {
    u32 buttons = 0;
    int axes[std::to_underlying(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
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

    void SetLightBar(u8 r, u8 g, u8 b);
    Colour GetLightBar();
    /// Turns off the SDL gamepads' light bars and closes them.
    void ReleaseHostPads();

    void ReadState(ControllerState* state, bool* connected, int* count);

private:
    void CheckActive();

    std::mutex m_mutex;
    std::vector<int> m_connected_ids;
    int m_active_id = -1;
    bool m_connected = false;
    int m_connected_count = 0;
    Colour m_light_bar = g_user_colours[0];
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
/// bottom face button and cancels with the right one.
bool PadButton(int id, int sdl_button, bool down);
/// A device's whole state, from its own bindings. Each player's pad is their devices' merged.
void SetDeviceState(int id, const PadInputState& state);
/// shadPS4's add user hotkey: the user on the first free seat logs in, without a controller,
/// or another logged out user when that seat's isn't there.
void AddUser();
/// shadPS4's remove user hotkey: the last logged in user, player 1 last, logs out. Their
/// controllers belong to no one again; the keyboard stays player 1's.
void RemoveUser();
/// The player a device drives, 0 for none.
int PlayerOfDevice(int id);
/// The picker as it is now.
Picker GetPicker();
/// SDL's description of an open gamepad.
DeviceInfo DescribeGamepad(int id);

} // namespace Input
