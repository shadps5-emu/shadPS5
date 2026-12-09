// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From the shadPS4 controller.h, for the pad's scePadOpen,
//               scePadReadState and scePadSetLightBar: one player's GameController with its
//               connections, whole-state writes and light bar through SDL. No history, motion,
//               touch or vibration.

#pragma once

#include <mutex>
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

/// Makes the pad and connects the keyboard to it. Player 1 should be logged in first: the light
/// bar starts in their colour.
void Initialize();
void Shutdown();

/// The one player's pad, or null before Initialize.
GameController* GetController();

void Connect(int id);
void Disconnect(int id);
void SetPadState(const PadInputState& state);

} // namespace Input
