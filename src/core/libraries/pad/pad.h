// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-20  scePadInit, scePadOpen, scePadReadState
//               and scePadSetLightBar, with the structs they take, named Prospero.
//   2026-12-20  scePadResetLightBar.
//   2026-12-20  shadPS4's scePadGetControllerInformation and scePadSetMotionSensorState, with
//               the controller information's structs. RegisterLib takes the HLE module.
//   2026-12-23  scePadClose.
//   2026-12-24  shadPS4's scePadSetVibration, and scePadSetVibrationMode.
//   2026-12-25  shadPS4's scePadGetHandle.
//   2026-12-25  scePadSetTriggerEffect.
//   2026-12-27  scePadGetTriggerEffectState.
//   2026-12-29  shadPS4's scePadRead.

#pragma once

#include "common/enum.h"
#include "common/types.h"
#include "core/libraries/user_service/user_service.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Pad {

constexpr int PROSPERO_PAD_MAX_TOUCH_NUM = 2;
constexpr int PROSPERO_PAD_MAX_DATA_NUM = 64;
constexpr int PROSPERO_PAD_MAX_DEVICE_UNIQUE_DATA_SIZE = 12;

constexpr int PROSPERO_PAD_PORT_TYPE_STANDARD = 0;
constexpr int PROSPERO_PAD_PORT_TYPE_SPECIAL = 2;
constexpr int PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL = 16;

constexpr int PROSPERO_PAD_CONNECTION_TYPE_LOCAL = 0;

enum class ProsperoPadDeviceClass : s32 {
    Invalid = -1,
    Standard = 0,
    Guitar = 1,
    Drum = 2,
    DjTurntable = 3,
    Dancemat = 4,
    Navigation = 5,
    SteeringWheel = 6,
    Stick = 7,
    FightStick = 8,
    Gun = 9,
};

struct ProsperoPadAnalogButtons {
    u8 l2;
    u8 r2;
    u8 padding[2];
};

struct ProsperoPadAnalogStick {
    u8 x;
    u8 y;
};

enum class ProsperoPadButtonDataOffset : u32 {
    None = 0,
    L3 = 0x2,
    R3 = 0x4,
    Options = 0x8,
    Up = 0x10,
    Right = 0x20,
    Down = 0x40,
    Left = 0x80,
    L2 = 0x100,
    R2 = 0x200,
    L1 = 0x400,
    R1 = 0x800,
    Triangle = 0x1000,
    Circle = 0x2000,
    Cross = 0x4000,
    Square = 0x8000,
    TouchPad = 0x100000,
    Intercepted = 0x80000000,
};
DECLARE_ENUM_FLAG_OPERATORS(ProsperoPadButtonDataOffset)

struct ProsperoFQuaternion {
    float x, y, z, w;
};

struct ProsperoFVector3 {
    float x, y, z;
};

struct ProsperoPadTouch {
    u16 x;
    u16 y;
    u8 id;
    u8 reserve[3];
};

struct ProsperoPadTouchData {
    u8 touchNum;
    u8 reserve[3];
    u32 time_since_touch_held_down;
    ProsperoPadTouch touch[PROSPERO_PAD_MAX_TOUCH_NUM];
};

struct ProsperoPadExtensionUnitData {
    u32 extensionUnitId;
    u8 reserve[1];
    u8 dataLength;
    u8 data[10];
};

struct ProsperoPadData {
    ProsperoPadButtonDataOffset buttons;
    ProsperoPadAnalogStick leftStick;
    ProsperoPadAnalogStick rightStick;
    ProsperoPadAnalogButtons analogButtons;
    ProsperoFQuaternion orientation;
    ProsperoFVector3 acceleration;
    ProsperoFVector3 angularVelocity;
    ProsperoPadTouchData touchData;
    bool connected;
    u64 timestamp;
    ProsperoPadExtensionUnitData extensionUnitData;
    u8 connectedCount;
    u8 reserve[2];
    u8 deviceUniqueDataLen;
    u8 deviceUniqueData[PROSPERO_PAD_MAX_DEVICE_UNIQUE_DATA_SIZE];
};

struct ProsperoPadTouchPadInformation {
    float pixelDensity;
    struct {
        u16 x;
        u16 y;
    } resolution;
};

struct ProsperoPadStickInformation {
    u8 deadZoneLeft;
    u8 deadZoneRight;
};

struct ProsperoPadControllerInformation {
    ProsperoPadTouchPadInformation touchPadInfo;
    ProsperoPadStickInformation stickInfo;
    u8 connectionType;
    u8 connectedCount;
    bool connected;
    ProsperoPadDeviceClass deviceClass;
    u8 reserve[8];
};
static_assert(sizeof(ProsperoPadControllerInformation) == 28);

struct ProsperoPadOpenParam {
    u8 reserve[8];
};

struct ProsperoPadLightBarParam {
    u8 r;
    u8 g;
    u8 b;
    u8 reserve[1];
};

struct ProsperoPadVibrationParam {
    u8 largeMotor;
    u8 smallMotor;
};

enum class ProsperoPadTriggerEffectMode : u32 {
    Off = 0,
    Feedback = 1,                 // position, strength
    Weapon = 2,                   // start, end, strength
    Vibration = 3,                // position, amplitude, frequency
    MultiplePositionFeedback = 4, // strength[10]
    SlopeFeedback = 5,            // start, end, start strength, end strength
    MultiplePositionVibration = 6 // frequency, amplitude[10]
};

struct ProsperoPadTriggerEffectCommand {
    ProsperoPadTriggerEffectMode mode;
    u8 reserve[4];
    u8 data[48];
};
static_assert(sizeof(ProsperoPadTriggerEffectCommand) == 56);

constexpr u8 PROSPERO_PAD_TRIGGER_EFFECT_MASK_L2 = 1;
constexpr u8 PROSPERO_PAD_TRIGGER_EFFECT_MASK_R2 = 2;

struct ProsperoPadTriggerEffectParam {
    u8 triggerMask;
    u8 reserve[7];
    ProsperoPadTriggerEffectCommand command[2]; // L2, R2
};
static_assert(sizeof(ProsperoPadTriggerEffectParam) == 120);

struct ProsperoPadTriggerEffectState {
    s32 state[2]; // L2, R2: an Input::TriggerState
};
static_assert(sizeof(ProsperoPadTriggerEffectState) == 8);

int PS5_SYSV_ABI scePadInit();
int PS5_SYSV_ABI scePadOpen(UserService::ProsperoUserServiceUserId userId, s32 type, s32 index,
                            const ProsperoPadOpenParam* pParam);
int PS5_SYSV_ABI scePadClose(s32 handle);
int PS5_SYSV_ABI scePadGetHandle(UserService::ProsperoUserServiceUserId userId, s32 type,
                                 s32 index);
// How many reports there were, up to num. There's always one, the pad as it is now.
int PS5_SYSV_ABI scePadRead(s32 handle, ProsperoPadData* pData, s32 num);
int PS5_SYSV_ABI scePadReadState(s32 handle, ProsperoPadData* pData);
int PS5_SYSV_ABI scePadSetLightBar(s32 handle, const ProsperoPadLightBarParam* pParam);
int PS5_SYSV_ABI scePadResetLightBar(s32 handle);
int PS5_SYSV_ABI scePadGetControllerInformation(s32 handle,
                                                ProsperoPadControllerInformation* pInfo);
int PS5_SYSV_ABI scePadSetMotionSensorState(s32 handle, bool bEnable);
int PS5_SYSV_ABI scePadSetVibration(s32 handle, const ProsperoPadVibrationParam* pParam);
int PS5_SYSV_ABI scePadSetVibrationMode(s32 handle, s32 mode);
int PS5_SYSV_ABI scePadSetTriggerEffect(s32 handle, const ProsperoPadTriggerEffectParam* pParam);
int PS5_SYSV_ABI scePadGetTriggerEffectState(s32 handle, ProsperoPadTriggerEffectState* pState);

/// Forgets the open handles and the initialisation, for a game that ends.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Pad
