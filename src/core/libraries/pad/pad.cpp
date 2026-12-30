// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-20  scePadInit, scePadOpen, scePadReadState
//               and scePadSetLightBar, for one player through the controller. Other players and
//               the special and remote control ports get a pad no device drives. Opening a pad
//               gives it the user's colour, as scePadResetLightBar does. The pad doesn't read as
//               intercepted while ImGui has the gamepad: the window keeps ImGui's events from
//               the pad instead. No motion or touch: the pad lies still and isn't touched.
//   2026-12-20  As libScePad.sprx: one lock over the pads, and the checks in its order.
//               scePadOpen takes the port types 0, 2, 3, 4 and 16 (16 for SYSTEM only), at
//               most 24 handles, and a logged in user with a user's ID. scePadReadState and
//               scePadSetLightBar check their pointer first; a pad no device drives reads its
//               sticks centred and lies still. Any colour lights the bar: only a PS4 process
//               gets INVALID_LIGHTBAR_SETTING for a dark one. scePadResetLightBar, and the
//               colour is the handle's user's.
//   2026-12-20  shadPS4's scePadGetControllerInformation: a DualShock 4's touch pad, the
//               stick dead zones and whether the pad is connected, always a standard pad.
//               scePadSetMotionSensorState accepts any handle, as shadPS4's: no motion is read.
//               Registered in the HLE module.
//   2026-12-21  A user's standard port is the pad of their player, 1 to 4, not only player 1's.
//   2026-12-23  shadPS4's scePadClose.
//   2026-12-23  The pads read as intercepted while a dialog is open.
//   2026-12-24  scePadSetVibration, at the intensity the user set, and scePadSetVibrationMode: the
//               two motors work in every mode. They stop when the game closes the pad or ends.
//   2026-12-24  scePadOpen logs why it refuses.
//   2026-12-25  shadPS4's scePadGetHandle, for games that open a pad again and take the handle
//               that it has.
//   2026-12-25  scePadSetTriggerEffect, for a DualSense's triggers. They're let go when the
//               game closes the pad or ends. scePadOpen logs a pad that's open already as Debug:
//               Dead Cells opens it again every frame.
//   2026-12-29  shadPS4's scePadRead, which Unity reads its pads with. The reports between two
//               reads aren't kept, so it gives one: the pad as it is now.
//   2026-12-30  The fingers on the touchpad.

#include <algorithm>
#include <array>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

#include <fmt/ranges.h>

#include "common/logging/log.h"
#include "core/libraries/dialogs/common_dialog.h"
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

struct OpenPad {
    ProsperoUserServiceUserId user_id;
    GameController* controller;
};

// The pads libScePad has room for.
constexpr std::size_t MaxHandles = 24;

std::mutex g_mutex;
bool g_initialized = false;
s32 g_next_handle = 1;
std::unordered_map<HandleKey, s32, HandleKeyHash> g_handles;
std::unordered_map<s32, OpenPad> g_pads;

// The pad behind the special and remote control ports and other players' handles: no device
// drives it, so it reads as disconnected.
GameController g_unconnected_controller;

// The colour of the handle's user, as scePadResetLightBar gives it.
void ResetLightBar(const OpenPad& pad) {
    const auto* u = UserManagement.GetUserByID(pad.user_id);
    const s32 colour_index = u ? static_cast<s32>(u->user_color) - 1 : 0;
    Input::Colour colour{255, 0, 0};
    if (colour_index >= 0 && colour_index <= 3) {
        colour = Input::g_user_colours[colour_index];
    } else {
        LOG_ERROR(Lib_Pad, "Invalid user colour value {}", colour_index);
    }
    pad.controller->SetLightBar(colour.r, colour.g, colour.b);
}

// How strong a motor is at the intensity the user set.
u8 AtIntensity(u8 motor, s32 intensity) {
    switch (intensity) {
    case PROSPERO_USER_SERVICE_INTENSITY_OFF:
        return 0;
    case PROSPERO_USER_SERVICE_INTENSITY_MEDIUM:
        return static_cast<u8>(motor * 2 / 3);
    case PROSPERO_USER_SERVICE_INTENSITY_WEAK:
        return static_cast<u8>(motor / 3);
    default:
        return motor;
    }
}

using Input::TriggerFeedback;
using Input::TriggerOff;
using Input::TriggerVibration;
using Input::TriggerWeapon;

// How far a trigger is pressed is in ten zones, each with a strength of 0, none, to 8.
constexpr std::size_t TriggerZones = 10;
constexpr u8 MaxTriggerStrength = 8;

// Kyty's: an effect with a strength for each zone.
std::optional<Input::TriggerEffect> ZonesEffect(u8 type, std::span<const u8, TriggerZones> zones,
                                                u8 frequency = 0) {
    u16 active = 0;
    u32 strengths = 0;
    for (u32 i = 0; i < TriggerZones; ++i) {
        if (zones[i] > MaxTriggerStrength) {
            return std::nullopt;
        }
        if (zones[i] != 0) {
            active |= static_cast<u16>(1u << i);
            strengths |= (zones[i] - 1u) << (3 * i);
        }
    }
    if (active == 0 || (type == TriggerVibration && frequency == 0)) {
        return Input::TriggerEffect{TriggerOff};
    }
    return Input::TriggerEffect{type,
                                static_cast<u8>(active),
                                static_cast<u8>(active >> 8),
                                static_cast<u8>(strengths),
                                static_cast<u8>(strengths >> 8),
                                static_cast<u8>(strengths >> 16),
                                static_cast<u8>(strengths >> 24),
                                0,
                                0,
                                frequency};
}

// Kyty's: the DualSense's effect for the game's, or none if its values are out of range.
std::optional<Input::TriggerEffect> ToTriggerEffect(
    const ProsperoPadTriggerEffectCommand& command) {
    const u8* data = command.data;
    std::array<u8, TriggerZones> zones{};
    switch (command.mode) {
    case ProsperoPadTriggerEffectMode::Off:
        return Input::TriggerEffect{TriggerOff};
    case ProsperoPadTriggerEffectMode::Feedback:
    case ProsperoPadTriggerEffectMode::Vibration: {
        const u8 position = data[0];
        if (position >= TriggerZones) {
            return std::nullopt;
        }
        std::fill(zones.begin() + position, zones.end(), data[1]);
        return command.mode == ProsperoPadTriggerEffectMode::Feedback
                   ? ZonesEffect(TriggerFeedback, zones)
                   : ZonesEffect(TriggerVibration, zones, data[2]);
    }
    case ProsperoPadTriggerEffectMode::Weapon: {
        const u8 start = data[0];
        const u8 end = data[1];
        const u8 strength = data[2];
        if (start < 2 || start > 7 || end <= start || end > 8 || strength > MaxTriggerStrength) {
            return std::nullopt;
        }
        if (strength == 0) {
            return Input::TriggerEffect{TriggerOff};
        }
        const u32 active = (1u << start) | (1u << end);
        return Input::TriggerEffect{TriggerWeapon, static_cast<u8>(active),
                                    static_cast<u8>(active >> 8), static_cast<u8>(strength - 1)};
    }
    case ProsperoPadTriggerEffectMode::MultiplePositionFeedback:
        return ZonesEffect(TriggerFeedback, std::span<const u8, TriggerZones>{data, TriggerZones});
    case ProsperoPadTriggerEffectMode::SlopeFeedback: {
        const s32 start = data[0];
        const s32 end = data[1];
        const s32 from = data[2];
        const s32 to = data[3];
        if (end <= start || end >= static_cast<s32>(TriggerZones) || from < 1 ||
            from > MaxTriggerStrength || to < 1 || to > MaxTriggerStrength) {
            return std::nullopt;
        }
        // From one strength to the other, rounded, and the last one after the end.
        const s32 length = end - start;
        for (s32 i = start; i < static_cast<s32>(TriggerZones); ++i) {
            const s32 delta = (to - from) * (std::min(i, end) - start);
            zones[i] =
                static_cast<u8>(from + (delta + (delta < 0 ? -length : length) / 2) / length);
        }
        return ZonesEffect(TriggerFeedback, zones);
    }
    case ProsperoPadTriggerEffectMode::MultiplePositionVibration:
        return ZonesEffect(TriggerVibration,
                           std::span<const u8, TriggerZones>{data + 1, TriggerZones}, data[0]);
    default:
        return std::nullopt;
    }
}

// The port types libScePad opens: standard, special, 3, 4 and remote control.
bool IsPortType(s32 type) {
    return type == PROSPERO_PAD_PORT_TYPE_STANDARD || type == PROSPERO_PAD_PORT_TYPE_SPECIAL ||
           type == 3 || type == 4 || type == PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL;
}

// What libScePad gives before reading: no buttons, the sticks centred and the pad lying still,
// face up with one G along Y.
void ClearData(ProsperoPadData* data) {
    *data = {};
    data->leftStick = {128, 128};
    data->rightStick = {128, 128};
    data->orientation = {0.0f, 0.0f, 0.0f, 1.0f};
    data->acceleration = {0.0f, 1.0f, 0.0f};
}

void FillData(ProsperoPadData* data, const Input::ControllerState& state, bool connected,
              int connected_count) {
    data->connected = connected;
    data->timestamp = state.time;
    data->connectedCount = static_cast<u8>(std::min(connected_count, 255));
    if (!connected) {
        return;
    }
    // The player is answering a dialog, not playing.
    if (CommonDialog::IsOpen()) {
        data->buttons = ProsperoPadButtonDataOffset::Intercepted;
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
    data->touchData.touchNum = static_cast<u8>(state.touch_count);
    data->touchData.time_since_touch_held_down = state.touch_duration;
    for (std::size_t i = 0; i < state.touch_count; ++i) {
        auto& touch = data->touchData.touch[i];
        touch.x = state.touches[i].x;
        touch.y = state.touches[i].y;
        touch.id = state.touches[i].id;
    }
}

} // namespace

int PS5_SYSV_ABI scePadInit() {
    LOG_INFO(Lib_Pad, "called");
    std::scoped_lock lock{g_mutex};
    g_initialized = true;
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadOpen(ProsperoUserServiceUserId userId, s32 type, s32 index,
                            [[maybe_unused]] const ProsperoPadOpenParam* pParam) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        LOG_ERROR(Lib_Pad, "Not initialized");
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (!IsPortType(type) || (type == PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL &&
                              userId != PROSPERO_USER_SERVICE_USER_ID_SYSTEM)) {
        LOG_ERROR(Lib_Pad, "Invalid port: user_id = {}, type = {}, index = {}", userId, type,
                  index);
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    if (g_handles.contains({userId, type, index})) {
        LOG_DEBUG(Lib_Pad, "Opened already: user_id = {}, type = {}, index = {}", userId, type,
                  index);
        return PROSPERO_PAD_ERROR_ALREADY_OPENED;
    }
    if (g_handles.size() >= MaxHandles) {
        LOG_ERROR(Lib_Pad, "No room: user_id = {}, type = {}, index = {}", userId, type, index);
        return PROSPERO_PAD_ERROR_ALREADY_OPENED;
    }

    // The TV remote has no user; every other port belongs to a logged in user.
    const User* u = nullptr;
    if (type != PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL) {
        if (!IsValidUserId(userId)) {
            LOG_ERROR(Lib_Pad, "Invalid user_id = {}", userId);
            return PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER;
        }
        u = UserManagement.GetUserByID(userId);
        if (u == nullptr || !u->logged_in) {
            LOG_ERROR(Lib_Pad, "user_id = {} is not logged in", userId);
            return PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN;
        }
    }
    const s32 new_handle = g_next_handle++;
    g_handles[{userId, type, index}] = new_handle;

    // The standard port is the user's player's pad; it reads disconnected while no device drives
    // it.
    auto* controller = u != nullptr && type == PROSPERO_PAD_PORT_TYPE_STANDARD
                           ? Input::GetController(u->player_index)
                           : nullptr;
    auto& pad = g_pads[new_handle];
    pad.user_id = userId;
    pad.controller = controller != nullptr ? controller : &g_unconnected_controller;
    LOG_INFO(Lib_Pad,
             "called user_id = {}, type = {}, index = {}, player index = {}, out handle = {}",
             userId, type, index, u != nullptr ? u->player_index : 0, new_handle);
    ResetLightBar(pad);
    return new_handle;
}

int PS5_SYSV_ABI scePadClose(s32 handle) {
    LOG_INFO(Lib_Pad, "handle = {}", handle);
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    it->second.controller->SetVibration(0, 0);
    it->second.controller->ReleaseTriggers();
    g_pads.erase(it);
    std::erase_if(g_handles, [&](const auto& open) { return open.second == handle; });
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadGetHandle(ProsperoUserServiceUserId userId, s32 type, s32 index) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    const auto it = g_handles.find({userId, type, index});
    if (it == g_handles.end()) {
        LOG_DEBUG(Lib_Pad, "Not open: user_id = {}, type = {}, index = {}", userId, type, index);
        return PROSPERO_PAD_ERROR_NO_HANDLE;
    }
    LOG_TRACE(Lib_Pad, "user_id = {}, type = {}, index = {}, handle = {}", userId, type, index,
              it->second);
    return it->second;
}

int PS5_SYSV_ABI scePadReadState(s32 handle, ProsperoPadData* pData) {
    LOG_TRACE(Lib_Pad, "handle: {}", handle);
    if (pData == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    ClearData(pData);
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    // The pad as it is now.
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    Input::ControllerState state;
    bool connected = false;
    int connected_count = 0;
    it->second.controller->ReadState(&state, &connected, &connected_count);
    FillData(pData, state, connected, connected_count);
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadRead(s32 handle, ProsperoPadData* pData, s32 num) {
    if (pData == nullptr || num < 1 || num > PROSPERO_PAD_MAX_DATA_NUM) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const int result = scePadReadState(handle, pData);
    return result == PROSPERO_OK ? 1 : result;
}

int PS5_SYSV_ABI scePadSetLightBar(s32 handle, const ProsperoPadLightBarParam* pParam) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (pParam == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    LOG_DEBUG(Lib_Pad, "called handle = {} rgb = {} {} {}", handle, pParam->r, pParam->g,
              pParam->b);
    it->second.controller->SetLightBar(pParam->r, pParam->g, pParam->b);
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadResetLightBar(s32 handle) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    LOG_DEBUG(Lib_Pad, "called handle = {}", handle);
    ResetLightBar(it->second);
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadGetControllerInformation(s32 handle,
                                                ProsperoPadControllerInformation* pInfo) {
    LOG_DEBUG(Lib_Pad, "called handle = {}", handle);
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (pInfo == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    Input::ControllerState state;
    bool connected = false;
    int connected_count = 0;
    it->second.controller->ReadState(&state, &connected, &connected_count);

    *pInfo = {};
    pInfo->touchPadInfo.pixelDensity = 1;
    pInfo->touchPadInfo.resolution.x = 1920;
    pInfo->touchPadInfo.resolution.y = 942; // DualShock 4; touch y is sent as 0..941
    pInfo->stickInfo.deadZoneLeft = 1;
    pInfo->stickInfo.deadZoneRight = 1;
    pInfo->connectionType = PROSPERO_PAD_CONNECTION_TYPE_LOCAL;
    pInfo->connectedCount = static_cast<u8>(std::min(connected_count, 255));
    pInfo->deviceClass = ProsperoPadDeviceClass::Standard;
    pInfo->connected = connected;
    LOG_DEBUG(Lib_Pad, "c: {} cc: {}, ct: {}, dc: {}", pInfo->connected, pInfo->connectedCount,
              pInfo->connectionType, std::to_underlying(pInfo->deviceClass));
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadSetMotionSensorState(s32 handle, bool bEnable) {
    LOG_DEBUG(Lib_Pad, "called handle = {} enable = {}", handle, bEnable);
    // No motion is read: the pad lies still either way.
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadSetVibration(s32 handle, const ProsperoPadVibrationParam* pParam) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (pParam == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    LOG_DEBUG(Lib_Pad, "called handle = {} large motor = {} small motor = {}", handle,
              pParam->largeMotor, pParam->smallMotor);
    const auto* u = UserManagement.GetUserByID(it->second.user_id);
    const s32 intensity =
        u != nullptr ? u->accessibility.vibration : PROSPERO_USER_SERVICE_INTENSITY_STRONG;
    it->second.controller->SetVibration(AtIntensity(pParam->largeMotor, intensity),
                                        AtIntensity(pParam->smallMotor, intensity));
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadSetVibrationMode(s32 handle, s32 mode) {
    LOG_DEBUG(Lib_Pad, "called handle = {} mode = {}", handle, mode);
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    // TODO: haptics, which the audio library's vibration ports give the pad.
    return g_pads.contains(handle) ? PROSPERO_OK : PROSPERO_PAD_ERROR_INVALID_HANDLE;
}

int PS5_SYSV_ABI scePadSetTriggerEffect(s32 handle, const ProsperoPadTriggerEffectParam* pParam) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (pParam == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    const u32 mask = pParam->triggerMask;
    LOG_DEBUG(Lib_Pad, "called handle = {} mask = {} L2 mode = {} R2 mode = {}", handle, mask,
              static_cast<u32>(pParam->command[0].mode), static_cast<u32>(pParam->command[1].mode));
    if ((mask & ~(PROSPERO_PAD_TRIGGER_EFFECT_MASK_L2 | PROSPERO_PAD_TRIGGER_EFFECT_MASK_R2)) !=
        0) {
        LOG_ERROR(Lib_Pad, "Unknown trigger mask {:#x}", mask);
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    // TODO: the medium and weak intensities, which are played as strong.
    const auto* u = UserManagement.GetUserByID(it->second.user_id);
    const bool is_off =
        u != nullptr && u->accessibility.trigger_effect == PROSPERO_USER_SERVICE_INTENSITY_OFF;
    // L2, then R2: none for one the mask leaves as it is.
    std::array<std::optional<Input::TriggerEffect>, 2> effects;
    for (u32 i = 0; i < effects.size(); ++i) {
        if ((mask & (1u << i)) == 0) {
            continue;
        }
        effects[i] = ToTriggerEffect(pParam->command[i]);
        if (!effects[i]) {
            LOG_ERROR(Lib_Pad, "Invalid effect for {}: mode {}, {}", i == 0 ? "L2" : "R2",
                      static_cast<u32>(pParam->command[i].mode),
                      fmt::join(std::span{pParam->command[i].data, 11}, " "));
            return PROSPERO_PAD_ERROR_INVALID_ARG;
        }
        if (is_off) {
            effects[i] = Input::TriggerEffect{TriggerOff};
        }
    }
    it->second.controller->SetTriggerEffect(effects[0], effects[1]);
    return PROSPERO_OK;
}

int PS5_SYSV_ABI scePadGetTriggerEffectState(s32 handle, ProsperoPadTriggerEffectState* pState) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return PROSPERO_PAD_ERROR_NOT_INITIALIZED;
    }
    if (pState == nullptr) {
        return PROSPERO_PAD_ERROR_INVALID_ARG;
    }
    const auto it = g_pads.find(handle);
    if (it == g_pads.end()) {
        return PROSPERO_PAD_ERROR_INVALID_HANDLE;
    }
    const auto states = it->second.controller->GetTriggerStates();
    for (u32 i = 0; i < states.size(); ++i) {
        pState->state[i] = static_cast<s32>(states[i]);
    }
    return PROSPERO_OK;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    // The pads' controllers may be gone already.
    for (int player = 1; player <= Input::MaxPlayers; ++player) {
        if (auto* controller = Input::GetController(player); controller != nullptr) {
            controller->SetVibration(0, 0);
            controller->ReleaseTriggers();
        }
    }
    g_initialized = false;
    g_next_handle = 1;
    g_handles.clear();
    g_pads.clear();
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libScePad", 1, "libScePad");
    lib.Export<&scePadInit>("hv1luiJrqQM");
    lib.Export<&scePadOpen>("xk0AcarP3V4");
    lib.Export<&scePadClose>("6ncge5+l5Qs");
    lib.Export<&scePadGetHandle>("u1GRHp+oWoY");
    lib.Export<&scePadRead>("q1cHNfGycLI");
    lib.Export<&scePadReadState>("YndgXqQVV7c");
    lib.Export<&scePadSetLightBar>("RR4novUEENY");
    lib.Export<&scePadResetLightBar>("DscD1i9HX1w");
    lib.Export<&scePadGetControllerInformation>("gjP9-KQzoUk");
    lib.Export<&scePadSetMotionSensorState>("clVvL4ZDntw");
    lib.Export<&scePadSetVibration>("yFVnOdGxvZY");
    lib.Export<&scePadSetVibrationMode>("W2G-yoyMF5U");
    lib.Export<&scePadSetTriggerEffect>("2JgFB2n9oUM");
    lib.Export<&scePadGetTriggerEffectState>("znaWI0gpuo8");
}

} // namespace Libraries::Pad
