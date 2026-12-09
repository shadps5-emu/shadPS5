// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  controller.cpp, for the pad's scePadOpen,
//               scePadReadState and scePadSetLightBar: GameController's connections, whole-state
//               writes and light bar through SDL. Timestamps are the kernel's process time. The
//               first gamepad drives the pad, else the keyboard. No history, motion, touch or
//               vibration. The gamepads the window opened before the pad was made connect
//               when it's made.

#include <algorithm>
#include <memory>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_stdinc.h>

#include "common/logging/log.h"
#include "core/libraries/kernel/time.h"
#include "core/user_settings.h"
#include "input/controller.h"

namespace Input {

namespace {

std::mutex g_controller_mutex;
std::unique_ptr<GameController> g_controller;

u64 Now() {
    return Libraries::Kernel::sceKernelGetProcessTime();
}

// A mono LED can't show the colour, and on Switch pads each write waits for the pad's reply.
// (KytyPS5 4c890e90)
void SetHostPadLED(SDL_Gamepad* pad, u8 r, u8 g, u8 b) {
    if (!SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad),
                                SDL_PROP_GAMEPAD_CAP_MONO_LED_BOOLEAN, false)) {
        (void)SDL_SetGamepadLED(pad, r, g, b);
    }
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
}

// The whole pad at once: the window has already merged every device.
void GameController::SetWholeState(const PadInputState& in) {
    std::scoped_lock lock{m_mutex};
    // Nothing is connected: the guest has been told the pad is gone.
    if (!m_connected) {
        return;
    }
    m_state.time = Now();
    m_state.buttons = in.buttons;
    std::copy_n(in.axes, std::to_underlying(Axis::AxisMax), m_state.axes);
}

void GameController::ReleaseHostPads() {
    std::scoped_lock lock{m_mutex};
    for (const auto id : m_connected_ids) {
        if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
            SetHostPadLED(pad, 0, 0, 0);
            SDL_CloseGamepad(pad);
        }
    }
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

Colour GameController::GetLightBar() {
    std::scoped_lock lock{m_mutex};
    return m_light_bar;
}

void GameController::ReadState(ControllerState* state, bool* connected, int* count) {
    std::scoped_lock lock{m_mutex};
    *connected = m_connected;
    *count = m_connected_count;
    *state = m_state;
}

void Initialize() {
    GameController* controller = nullptr;
    {
        std::scoped_lock lock{g_controller_mutex};
        // Made once and kept, so the pad library's handles stay valid from game to game.
        if (!g_controller) {
            g_controller = std::make_unique<GameController>();
        }
        controller = g_controller.get();
    }
    if (const auto* user = UserManagement.GetUserByPlayerIndex(1); user != nullptr) {
        const s32 colour = static_cast<s32>(user->user_color) - 1;
        if (colour >= 0 && colour <= 3) {
            const auto c = g_user_colours[colour];
            controller->SetLightBar(c.r, c.g, c.b);
        }
    }
    controller->Connect(HOST_INPUT_CONTROLLER_ID);
    // The gamepads the window opened before there was a pad to connect them to.
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count); ids != nullptr) {
        for (int i = 0; i < count; i++) {
            if (SDL_GetGamepadFromID(ids[i]) != nullptr) {
                controller->Connect(static_cast<int>(ids[i]));
            }
        }
        SDL_free(ids);
    }
}

void Shutdown() {
    std::scoped_lock lock{g_controller_mutex};
    if (g_controller) {
        g_controller->ReleaseHostPads();
    }
}

GameController* GetController() {
    std::scoped_lock lock{g_controller_mutex};
    return g_controller.get();
}

void Connect(int id) {
    if (auto* controller = GetController(); controller != nullptr) {
        controller->Connect(id);
    }
}

void Disconnect(int id) {
    if (auto* controller = GetController(); controller != nullptr) {
        controller->Disconnect(id);
    }
}

void SetPadState(const PadInputState& state) {
    if (auto* controller = GetController(); controller != nullptr) {
        controller->SetWholeState(state);
    }
}

} // namespace Input
