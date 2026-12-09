// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  scePadInit, scePadOpen, scePadReadState
//               and scePadSetLightBar, for one player through the controller. Other players and
//               the special and remote control ports get a pad no device drives. Opening a pad
//               gives it the user's colour, as scePadResetLightBar does. The pad doesn't read as
//               intercepted while ImGui has the gamepad: the window keeps ImGui's events from
//               the pad instead. No motion or touch: the pad lies still and isn't touched.

#include <algorithm>
#include <unordered_map>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/pad/pad_errors.h"
#include "core/user_settings.h"
#include "input/controller.h"

namespace Libraries::Pad {

using Input::GameController;
using namespace Libraries::UserService;

namespace {

struct HandleKey {
    ProsperoUserServiceUserId id;
    s32 device_class;
    s32 index;

    bool operator==(const HandleKey&) const = default;
};

struct HandleKeyHash {
    std::size_t operator()(const HandleKey& k) const {
        std::size_t h1 = std::hash<ProsperoUserServiceUserId>{}(k.id);
        std::size_t h2 = std::hash<s32>{}(k.device_class);
        std::size_t h3 = std::hash<s32>{}(k.index);
        return h1 ^ (h2 << 1) ^ (h3 << 2);
    }
};

bool g_initialized = false;
s32 g_next_handle = 1;
std::unordered_map<HandleKey, s32, HandleKeyHash> g_handles;
std::unordered_map<s32, GameController*> g_controllers;

// The pad behind the special and remote control ports and other players' handles: no device
// drives it, so it reads as disconnected.
GameController g_unconnected_controller;

// The colour of player 1's user, as scePadResetLightBar gives it.
void ResetLightBar(GameController& controller) {
    const auto* u = UserManagement.GetUserByPlayerIndex(1);
    const s32 colour_index = u ? static_cast<s32>(u->user_color) - 1 : 0;
    Input::Colour colour{255, 0, 0};
    if (colour_index >= 0 && colour_index <= 3) {
        colour = Input::g_user_colours[colour_index];
    } else {
        LOG_ERROR(Lib_Pad, "Invalid user colour value {}", colour_index);
    }
    controller.SetLightBar(colour.r, colour.g, colour.b);
}

void FillData(ProsperoPadData* data, const Input::ControllerState& state, bool connected,
              int connected_count) {
    *data = {};
    data->connected = connected;
    data->timestamp = state.time;
    data->connectedCount = static_cast<u8>(std::min(connected_count, 255));
    data->deviceUniqueDataLen = 0;
    data->orientation = {0.0f, 0.0f, 0.0f, 1.0f};
    if (!connected) {
        data->leftStick = {128, 128};
        data->rightStick = {128, 128};
        return;
    }

    data->buttons = static_cast<ProsperoPadButtonDataOffset>(state.buttons);
    data->leftStick.x = static_cast<u8>(state.axes[static_cast<int>(Input::Axis::LeftX)]);
    data->leftStick.y = static_cast<u8>(state.axes[static_cast<int>(Input::Axis::LeftY)]);
    data->rightStick.x = static_cast<u8>(state.axes[static_cast<int>(Input::Axis::RightX)]);
    data->rightStick.y = static_cast<u8>(state.axes[static_cast<int>(Input::Axis::RightY)]);
    data->analogButtons.l2 =
        static_cast<u8>(state.axes[static_cast<int>(Input::Axis::TriggerLeft)]);
    data->analogButtons.r2 =
        static_cast<u8>(state.axes[static_cast<int>(Input::Axis::TriggerRight)]);
    // Lying face up: one G along Y.
    data->acceleration = {0.0f, 1.0f, 0.0f};
}

} // namespace

int PS5_SYSV_ABI scePadInit() {
    LOG_INFO(Lib_Pad, "called");
    g_initialized = true;
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadOpen(ProsperoUserServiceUserId userId, s32 type, s32 index,
                            [[maybe_unused]] const ProsperoPadOpenParam* pParam) {
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (userId < 0) {
        return PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER;
    }
    if (g_handles.contains({userId, type, index})) {
        return PROSPERO_PAD_ERROR_ALREADY_OPENED;
    }
    if (userId == PROSPERO_USER_SERVICE_USER_ID_SYSTEM) {
        if (type == PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL) {
            const s32 new_handle = g_next_handle++;
            g_handles[{userId, type, index}] = new_handle;
            g_controllers[new_handle] = &g_unconnected_controller;
            LOG_INFO(Lib_Pad, "Opened a TV remote device, out handle: {}", new_handle);
            return new_handle;
        }
        return PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER;
    }
    if (type == PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const auto* u = UserManagement.GetUserByID(userId);
    if (u == nullptr) {
        return PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN;
    }
    const s32 new_handle = g_next_handle++;
    g_handles[{userId, type, index}] = new_handle;

    // One player: the standard port of the user on player 1's seat.
    auto* controller = Input::GetController();
    auto& pad =
        type == PROSPERO_PAD_PORT_TYPE_STANDARD && u->player_index == 1 && controller != nullptr
            ? *controller
            : g_unconnected_controller;
    g_controllers[new_handle] = &pad;
    LOG_INFO(Lib_Pad,
             "called user_id = {}, type = {}, index = {}, player index = {}, out handle = {}",
             userId, type, index, u->player_index, new_handle);
    ResetLightBar(pad);
    return new_handle;
}

int PS5_SYSV_ABI scePadReadState(s32 handle, ProsperoPadData* pData) {
    LOG_TRACE(Lib_Pad, "handle: {}", handle);
    // The pad as it is now. (KytyPS5's PadReadState)
    const auto it = g_controllers.find(handle);
    if (it == g_controllers.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    if (pData == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    Input::ControllerState state;
    bool connected = false;
    int connected_count = 0;
    it->second->ReadState(&state, &connected, &connected_count);
    FillData(pData, state, connected, connected_count);
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadSetLightBar(s32 handle, const ProsperoPadLightBarParam* pParam) {
    const auto it = g_controllers.find(handle);
    if (it == g_controllers.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    if (pParam == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    LOG_DEBUG(Lib_Pad, "called handle = {} rgb = {} {} {}", handle, pParam->r, pParam->g,
              pParam->b);
    if (pParam->r < 0xD && pParam->g < 0xD && pParam->b < 0xD) {
        LOG_TRACE(Lib_Pad, "Invalid lightbar setting");
        return PROSPERO_PAD_ERROR_INVALID_LIGHTBAR_SETTING;
    }
    it->second->SetLightBar(pParam->r, pParam->g, pParam->b);
    return PROSPERO_OK;
}

void Reset() {
    g_initialized = false;
    g_next_handle = 1;
    g_handles.clear();
    g_controllers.clear();
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("hv1luiJrqQM", "libScePad", 1, "libScePad", scePadInit);
    LIB_FUNCTION("xk0AcarP3V4", "libScePad", 1, "libScePad", scePadOpen);
    LIB_FUNCTION("YndgXqQVV7c", "libScePad", 1, "libScePad", scePadReadState);
    LIB_FUNCTION("RR4novUEENY", "libScePad", 1, "libScePad", scePadSetLightBar);
}

} // namespace Libraries::Pad
