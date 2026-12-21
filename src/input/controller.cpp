// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-20  controller.cpp, for the pad's scePadOpen,
//               scePadReadState and scePadSetLightBar: GameController's connections, whole-state
//               writes and light bar through SDL. Timestamps are the kernel's process time. The
//               first gamepad drives the pad, else the keyboard. No history, motion, touch or
//               vibration. The gamepads the window opened before the pad was made connect
//               when it's made.
//   2026-12-21  Four players' pads and the router that gives each gamepad to a player: back to
//               the user saved for it, or through the user picker, which a button on a gamepad
//               without a user opens. Picking a logged out user logs them in; the choice is
//               saved in the user's device fields. A gamepad that goes leaves its user logged in.
//               The keyboard is player 1's. A player's pad is their devices' states merged.
//               shadPS4's add and remove user hotkeys log users in without a controller and
//               out, the last first.

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_stdinc.h>

#include "common/logging/log.h"
#include "core/libraries/kernel/time.h"
#include "core/user_settings.h"
#include "input/controller.h"

namespace Input {

namespace {

// A device the router knows: a gamepad, or the keyboard.
struct Device {
    DeviceInfo info;
    int player = 0; // 0 while no one has it
    PadInputState state;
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

namespace {

// Everything below holds g_controller_mutex.

Colour UserColour(const User* user) {
    const s32 colour = user != nullptr ? static_cast<s32>(user->user_color) - 1 : 0;
    return g_user_colours[colour >= 0 && colour < MaxPlayers ? colour : 0];
}

// One gamepad, as users.json saved it: by serial when both have one, else by model and path.
bool IsUsersDevice(const User& user, const DeviceInfo& info) {
    if (user.device_guid.empty() || user.device_guid != info.guid) {
        return false;
    }
    if (!user.device_serial.empty() || !info.serial.empty()) {
        return user.device_serial == info.serial;
    }
    return user.device_path == info.path;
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

// The player's devices together: buttons held on any, each stick as far as any pushes it.
void UpdatePlayer(int player) {
    if (player < 1 || player > MaxPlayers || !g_controllers[player - 1]) {
        return;
    }
    PadInputState merged;
    for (const auto& [id, device] : g_devices) {
        if (device.player != player) {
            continue;
        }
        merged.buttons |= device.state.buttons;
        for (int axis = 0; axis < std::to_underlying(Axis::AxisMax); axis++) {
            const int rest = axis < 4 ? 128 : 0;
            if (std::abs(device.state.axes[axis] - rest) > std::abs(merged.axes[axis] - rest)) {
                merged.axes[axis] = device.state.axes[axis];
            }
        }
    }
    g_controllers[player - 1]->SetWholeState(merged);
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
    const auto& info = g_devices[id].info;
    for (auto& other : UserManagement.GetUsers().user) {
        if (IsUsersDevice(other, info)) {
            other.device_guid.clear();
            other.device_serial.clear();
            other.device_path.clear();
        }
    }
    user->device_guid = info.guid;
    user->device_serial = info.serial;
    user->device_path = info.path;
    UserManagement.Save();
    Assign(id, user->player_index);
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
        Device keyboard;
        keyboard.info.name = "Keyboard";
        keyboard.player = 1;
        g_devices[HOST_INPUT_CONTROLLER_ID] = keyboard;
        g_controllers[0]->Connect(HOST_INPUT_CONTROLLER_ID);
    }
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
    for (auto& user : UserManagement.GetUsers().user) {
        if (!IsUsersDevice(user, info)) {
            continue;
        }
        if (!user.logged_in) {
            const int slot = FreeSlot(user);
            if (slot == 0) {
                break;
            }
            UserManagement.LoginUser(&user, slot);
        }
        Assign(id, user.player_index);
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
    if (it == g_devices.end() || it->second.player != 0) {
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

void SetDeviceState(int id, const PadInputState& state) {
    std::scoped_lock lock{g_controller_mutex};
    const auto it = g_devices.find(id);
    if (it == g_devices.end()) {
        return;
    }
    it->second.state = state;
    UpdatePlayer(it->second.player);
}

void AddUser() {
    std::scoped_lock lock{g_controller_mutex};
    int seat = 0;
    for (int player = 1; player <= MaxPlayers && seat == 0; player++) {
        if (IsSlotFree(player)) {
            seat = player;
        }
    }
    if (seat == 0 || !g_controllers[0]) {
        return;
    }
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
        return;
    }
    UserManagement.LoginUser(user, seat);
    const auto colour = UserColour(user);
    g_controllers[seat - 1]->SetLightBar(colour.r, colour.g, colour.b);
    if (g_picker.open) {
        g_picker.users = PickerUsers();
        g_picker.selected = 0;
    }
    LOG_INFO(Lib_Pad, "{} logged in as player {}", user->user_name, seat);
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
                device.player = 0;
                g_controllers[player - 1]->Disconnect(id);
            }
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
