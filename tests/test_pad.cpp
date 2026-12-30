// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_keycode.h>

#include "common/path_util.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/audio/audioout2.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/libs.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/pad/pad_errors.h"
#include "core/libraries/user_service/user_service_error.h"
#include "core/user_settings.h"
#include "input/controller.h"
#include "input/input_config.h"
#include "input/input_engine.h"

using namespace Libraries::Pad;
using Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_SYSTEM;

namespace {

// The HLE modules, once for all the exports: InitHLELibs starts the process clock again, which must
// not happen in the middle of a test. A static in Pad would be one for each type of function.
const Libraries::HleModuleRegistry& Registry() {
    static const auto registry = [] {
        auto r = std::make_unique<Libraries::HleModuleRegistry>();
        Libraries::InitHLELibs(*r);
        return r;
    }();
    return *registry;
}

// libScePad's export, as the game calls it.
template <typename F>
F Pad(const char* nid) {
    const auto* module = Registry().FindModule("libScePad");
    if (module == nullptr) {
        return nullptr;
    }
    for (const auto& lib : module->libraries) {
        for (const auto& entry : lib.exports) {
            if (lib.name == "libScePad" && std::strcmp(entry.nid, nid) == 0) {
                return reinterpret_cast<F>(entry.address);
            }
        }
    }
    return nullptr;
}

using InitFn = int(PS5_SYSV_ABI*)();
using OpenFn = int(PS5_SYSV_ABI*)(s32, s32, s32, const ProsperoPadOpenParam*);
using ReadStateFn = int(PS5_SYSV_ABI*)(s32, ProsperoPadData*);
using SetLightBarFn = int(PS5_SYSV_ABI*)(s32, const ProsperoPadLightBarParam*);
using ResetLightBarFn = int(PS5_SYSV_ABI*)(s32);
using ControllerInformationFn = int(PS5_SYSV_ABI*)(s32, ProsperoPadControllerInformation*);
using GetHandleFn = int(PS5_SYSV_ABI*)(s32, s32, s32);
using MotionSensorStateFn = int(PS5_SYSV_ABI*)(s32, bool);

InitFn Init() {
    return Pad<InitFn>("hv1luiJrqQM");
}
OpenFn Open() {
    return Pad<OpenFn>("xk0AcarP3V4");
}
ReadStateFn ReadState() {
    return Pad<ReadStateFn>("YndgXqQVV7c");
}
SetLightBarFn SetLightBar() {
    return Pad<SetLightBarFn>("RR4novUEENY");
}
ResetLightBarFn ResetLightBar() {
    return Pad<ResetLightBarFn>("DscD1i9HX1w");
}
ControllerInformationFn ControllerInformation() {
    return Pad<ControllerInformationFn>("gjP9-KQzoUk");
}
MotionSensorStateFn MotionSensorState() {
    return Pad<MotionSensorStateFn>("clVvL4ZDntw");
}

u32 Bit(ProsperoPadButtonDataOffset button) {
    return static_cast<u32>(button);
}

// Player 1 logged in with their pad, as the emulator does when a game loads.
class PadTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Each test its own folder: ctest runs them side by side.
        root = std::filesystem::temp_directory_path() / "shadps5_pad_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        std::filesystem::remove_all(root);
        saved_home = Common::FS::GetUserPath(Common::FS::PathType::HomeDir);
        saved_user_dir = Common::FS::GetUserPath(Common::FS::PathType::UserDir);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "ps5" / "user" / "home");
        // Picking a controller's user saves users.json here.
        std::filesystem::create_directories(root);
        Common::FS::SetUserPath(Common::FS::PathType::UserDir, root);
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(Player1(), 1);
        Input::Initialize();
    }

    void TearDown() override {
        Input::Shutdown();
        UserManagement.LogoutUser(Player1());
        Libraries::Pad::Reset();
        Libraries::UserService::Reset();
        UserSettingsImpl::SetInstance(nullptr);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, saved_home);
        Common::FS::SetUserPath(Common::FS::PathType::UserDir, saved_user_dir);
        std::filesystem::remove_all(root);
    }

    std::filesystem::path root;
    std::filesystem::path saved_home;
    std::filesystem::path saved_user_dir;

    static User* Player1() {
        return UserManagement.GetUserByPlayerIndex(1);
    }
};

} // namespace

// As the SharpEmu demo does: open player 1's pad, light it and read it.
TEST_F(PadTest, OpensReadsAndLightsPlayer1sPad) {
    const s32 user = Player1()->user_id;
    const ProsperoPadLightBarParam orange{0x00, 0x47, 0xEF, {}};
    ProsperoPadData data{};
    EXPECT_EQ(Open()(user, 0, 0, nullptr), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(ReadState()(1, &data), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(SetLightBar()(1, &orange), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(ResetLightBar()(1), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(user, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(Open()(user, 0, 0, nullptr), PROSPERO_PAD_ERROR_ALREADY_OPENED);

    // The user's colour, until the game sets its own.
    const auto colour = Input::GetController()->GetLightBar();
    const auto user_colour = Input::g_user_colours[Player1()->user_color - 1];
    EXPECT_EQ(colour.r, user_colour.r);
    EXPECT_EQ(colour.g, user_colour.g);
    EXPECT_EQ(colour.b, user_colour.b);
    EXPECT_EQ(SetLightBar()(handle, &orange), PROSPERO_OK);
    EXPECT_EQ(Input::GetController()->GetLightBar().g, 0x47);
    // Only a PS4 process is refused a dark colour.
    const ProsperoPadLightBarParam dark{1, 2, 3, {}};
    EXPECT_EQ(SetLightBar()(handle, &dark), PROSPERO_OK);
    EXPECT_EQ(Input::GetController()->GetLightBar().b, 3);
    EXPECT_EQ(SetLightBar()(handle + 1, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG)
        << "the pointer first";
    EXPECT_EQ(SetLightBar()(handle + 1, &orange), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    EXPECT_EQ(ResetLightBar()(handle), PROSPERO_OK);
    EXPECT_EQ(Input::GetController()->GetLightBar().b, user_colour.b);
    EXPECT_EQ(ResetLightBar()(handle + 1), PROSPERO_PAD_ERROR_INVALID_HANDLE);

    // The keyboard is connected; nothing is held.
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_TRUE(data.connected);
    // Each start of the input connects the keyboard again, and the count goes on.
    EXPECT_GE(data.connectedCount, 1);
    EXPECT_EQ(Bit(data.buttons), 0u);
    EXPECT_EQ(data.leftStick.x, 128);
    EXPECT_FLOAT_EQ(data.orientation.w, 1.0f);

    // n is cross, a pushes the left stick left and e pulls L2, in default.json.
    Input::KeyEvent(SDLK_N, true);
    Input::KeyEvent(SDLK_A, true);
    Input::KeyEvent(SDLK_E, true);
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_EQ(Bit(data.buttons),
              Bit(ProsperoPadButtonDataOffset::Cross) | Bit(ProsperoPadButtonDataOffset::L2));
    EXPECT_EQ(data.leftStick.x, 0);
    EXPECT_EQ(data.analogButtons.l2, 255);
    EXPECT_NE(data.timestamp, 0u);

    // The same as reports, for a game that reads several.
    std::array<ProsperoPadData, 3> reports{};
    EXPECT_EQ(scePadRead(handle, reports.data(), 3), 1);
    EXPECT_EQ(Bit(reports[0].buttons), Bit(data.buttons));
    EXPECT_EQ(reports[0].leftStick.x, 0);
    EXPECT_TRUE(reports[0].connected);
    EXPECT_FALSE(reports[1].connected) << "untouched";
    EXPECT_EQ(scePadRead(handle, nullptr, 1), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(scePadRead(handle, reports.data(), 0), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(scePadRead(handle, reports.data(), 65), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(scePadRead(handle + 1, reports.data(), 1), PROSPERO_PAD_ERROR_INVALID_HANDLE);

    EXPECT_EQ(ReadState()(handle, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(ReadState()(handle + 1, &data), PROSPERO_PAD_ERROR_INVALID_HANDLE);
}

// As Dead Cells does: open a pad that is open, and read it by the handle that it has.
TEST_F(PadTest, GivesAnOpenPadsHandle) {
    const auto get_handle = Pad<GetHandleFn>("u1GRHp+oWoY");
    const s32 user = Player1()->user_id;
    EXPECT_EQ(get_handle(user, 0, 0), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Init()(), PROSPERO_OK);
    EXPECT_EQ(get_handle(user, 0, 0), PROSPERO_PAD_ERROR_NO_HANDLE);
    const int opened = Open()(user, 0, 0, nullptr);
    ASSERT_GT(opened, 0);
    ASSERT_EQ(Open()(user, 0, 0, nullptr), PROSPERO_PAD_ERROR_ALREADY_OPENED);
    const int handle = get_handle(user, 0, 0);
    EXPECT_EQ(handle, opened);
    EXPECT_EQ(get_handle(user, 2, 0), PROSPERO_PAD_ERROR_NO_HANDLE) << "another port";
    EXPECT_EQ(get_handle(-1, 0, 0), PROSPERO_PAD_ERROR_NO_HANDLE);

    Input::KeyEvent(SDLK_N, true);
    ProsperoPadData data{};
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_EQ(Bit(data.buttons), Bit(ProsperoPadButtonDataOffset::Cross));
}

// Only player 1's standard port is the controller: other ports read as disconnected.
// The player answers it with the same buttons.
TEST_F(PadTest, ADialogTakesThePads) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    Input::KeyEvent(SDLK_N, true);
    Input::KeyEvent(SDLK_A, true);
    ProsperoPadData data{};
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    const u32 cross = Bit(ProsperoPadButtonDataOffset::Cross);
    EXPECT_EQ(Bit(data.buttons), cross);
    EXPECT_EQ(data.leftStick.x, 0);

    Libraries::CommonDialog::SetOpen(true);
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_EQ(Bit(data.buttons), 0x80000000u);
    EXPECT_TRUE(data.connected);
    EXPECT_NE(data.timestamp, 0u);
    EXPECT_EQ(data.leftStick.x, 128);
    Libraries::CommonDialog::SetOpen(false);
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_EQ(Bit(data.buttons), cross);
    EXPECT_EQ(data.leftStick.x, 0);
}

TEST_F(PadTest, OtherPortsAreUnconnected) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 user = Player1()->user_id;
    const int special = Open()(user, PROSPERO_PAD_PORT_TYPE_SPECIAL, 0, nullptr);
    ASSERT_GT(special, 0);
    ProsperoPadData data{};
    ASSERT_EQ(ReadState()(special, &data), PROSPERO_OK);
    EXPECT_FALSE(data.connected);
    EXPECT_EQ(data.leftStick.x, 128);
    EXPECT_FLOAT_EQ(data.orientation.w, 1.0f);
    EXPECT_FLOAT_EQ(data.acceleration.y, 1.0f) << "lying still";
    EXPECT_GT(Open()(user, 3, 0, nullptr), 0);
    EXPECT_GT(Open()(user, 4, 0, nullptr), 0);

    EXPECT_EQ(Open()(user, 1, 0, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(Open()(user, 17, 0, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(Open()(user, PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL, 0, nullptr),
              PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_GT(Open()(PROSPERO_USER_SERVICE_USER_ID_SYSTEM, PROSPERO_PAD_PORT_TYPE_REMOTE_CONTROL, 0,
                     nullptr),
              0);
    EXPECT_EQ(Open()(PROSPERO_USER_SERVICE_USER_ID_SYSTEM, 0, 0, nullptr),
              PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER);
    EXPECT_EQ(Open()(-1, 0, 0, nullptr), PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER);
    EXPECT_EQ(Open()(12345, 0, 0, nullptr), PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER)
        << "not a user's ID";
    EXPECT_EQ(Open()(0x10000005, 0, 0, nullptr), PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN);
    UserManagement.LogoutUser(Player1());
    EXPECT_EQ(Open()(user, 0, 1, nullptr), PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN)
        << "logged out";
}

// The game asks what the pad is before reading it: a connected standard pad, a DualShock 4's
// touch pad, as shadPS4 says.
TEST_F(PadTest, DescribesThePad) {
    ProsperoPadControllerInformation info{};
    EXPECT_EQ(ControllerInformation()(1, &info), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 user = Player1()->user_id;
    const int handle = Open()(user, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    std::memset(&info, 0xCD, sizeof(info));
    ASSERT_EQ(ControllerInformation()(handle, &info), PROSPERO_OK);
    EXPECT_TRUE(info.connected);
    ProsperoPadData data{};
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_GE(info.connectedCount, 1);
    EXPECT_EQ(info.connectedCount, data.connectedCount) << "as the pad's data says";
    EXPECT_EQ(info.connectionType, PROSPERO_PAD_CONNECTION_TYPE_LOCAL);
    EXPECT_EQ(info.deviceClass, ProsperoPadDeviceClass::Standard);
    EXPECT_FLOAT_EQ(info.touchPadInfo.pixelDensity, 1.0f);
    EXPECT_EQ(info.touchPadInfo.resolution.x, 1920);
    EXPECT_EQ(info.touchPadInfo.resolution.y, 942);
    EXPECT_EQ(info.stickInfo.deadZoneLeft, 1);
    EXPECT_EQ(info.stickInfo.deadZoneRight, 1);
    EXPECT_EQ(info.reserve[0], 0) << "the rest is cleared";

    // Other ports are no device's.
    const int special = Open()(user, PROSPERO_PAD_PORT_TYPE_SPECIAL, 0, nullptr);
    ASSERT_GT(special, 0);
    ASSERT_EQ(ControllerInformation()(special, &info), PROSPERO_OK);
    EXPECT_FALSE(info.connected);

    EXPECT_EQ(ControllerInformation()(handle, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(ControllerInformation()(handle + 5, &info), PROSPERO_PAD_ERROR_INVALID_HANDLE);
}

// Motion isn't read, so turning the sensors on or off changes nothing; the pad lies still.
TEST_F(PadTest, MotionSensorsCanBeSwitched) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(MotionSensorState()(handle, true), PROSPERO_OK);
    ProsperoPadData data{};
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_FLOAT_EQ(data.acceleration.y, 1.0f);
    EXPECT_EQ(MotionSensorState()(handle, false), PROSPERO_OK);
}

// libScePad has room for 24 pads.
TEST_F(PadTest, OpensAtMost24Pads) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 user = Player1()->user_id;
    for (s32 index = 0; index < 24; ++index) {
        ASSERT_GT(Open()(user, PROSPERO_PAD_PORT_TYPE_SPECIAL, index, nullptr), 0) << index;
    }
    EXPECT_EQ(Open()(user, 0, 0, nullptr), PROSPERO_PAD_ERROR_ALREADY_OPENED);
}

TEST_F(PadTest, ClosedPads) {
    const auto close = Pad<ResetLightBarFn>("6ncge5+l5Qs");
    ASSERT_NE(close, nullptr);
    EXPECT_EQ(close(1), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 user = Player1()->user_id;
    const int handle = Open()(user, 0, 0, nullptr);
    const int special = Open()(user, PROSPERO_PAD_PORT_TYPE_SPECIAL, 0, nullptr);
    ASSERT_GT(handle, 0);
    ASSERT_GT(special, 0);
    EXPECT_EQ(close(handle), PROSPERO_OK);
    EXPECT_EQ(close(handle), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    ProsperoPadData data{};
    EXPECT_EQ(ReadState()(handle, &data), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    // The other stays, and the port can be opened again.
    EXPECT_EQ(ReadState()(special, &data), PROSPERO_OK);
    EXPECT_EQ(Open()(user, PROSPERO_PAD_PORT_TYPE_SPECIAL, 0, nullptr),
              PROSPERO_PAD_ERROR_ALREADY_OPENED);
    const int again = Open()(user, 0, 0, nullptr);
    ASSERT_GT(again, 0);
    EXPECT_EQ(ReadState()(again, &data), PROSPERO_OK);
}

// Rumble reaches a gamepad's motors, the large one as SDL's low frequency, at the user's intensity.
// It stops when the pad is closed, when the game ends and when the gamepad leaves its player.
TEST_F(PadTest, VibrationDrivesTheMotors) {
    const auto close = Pad<ResetLightBarFn>("6ncge5+l5Qs");
    const auto vibrate =
        Pad<int(PS5_SYSV_ABI*)(s32, const ProsperoPadVibrationParam*)>("yFVnOdGxvZY");
    const auto set_mode = Pad<int(PS5_SYSV_ABI*)(s32, s32)>("W2G-yoyMF5U");
    ASSERT_NE(vibrate, nullptr);
    ASSERT_NE(set_mode, nullptr);
    const ProsperoPadVibrationParam both{255, 90};
    EXPECT_EQ(vibrate(1, &both), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(set_mode(1, 3), PROSPERO_PAD_ERROR_NOT_INITIALIZED);

    ASSERT_TRUE(SDL_Init(SDL_INIT_GAMEPAD)) << SDL_GetError();
    std::pair<int, int> motors{-1, -1};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.userdata = &motors;
    desc.Rumble = [](void* userdata, Uint16 low, Uint16 high) {
        *static_cast<std::pair<int, int>*>(userdata) = {low, high};
        return true;
    };
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    ASSERT_NE(id, 0u) << SDL_GetError();
    SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
    ASSERT_NE(gamepad, nullptr) << SDL_GetError();
    auto* controller = Input::GetController(1);
    controller->Connect(static_cast<int>(id));

    using Motors = std::pair<int, int>;
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 user = Player1()->user_id;
    s32 handle = Open()(user, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(set_mode(handle, 3), PROSPERO_OK);
    EXPECT_EQ(set_mode(handle + 1, 3), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    EXPECT_EQ(vibrate(handle, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(vibrate(handle + 1, &both), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    EXPECT_EQ(motors, Motors(-1, -1));
    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(0xFFFF, 90 * 0x101));

    Player1()->accessibility.vibration = 2;
    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(170 * 0x101, 60 * 0x101));
    Player1()->accessibility.vibration = 3;
    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(85 * 0x101, 30 * 0x101));
    Player1()->accessibility.vibration = 0;
    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(0, 0));
    Player1()->accessibility.vibration = 1;

    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(close(handle), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(0, 0));

    handle = Open()(user, 0, 0, nullptr);
    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(0xFFFF, 90 * 0x101));
    controller->Disconnect(static_cast<int>(id));
    EXPECT_EQ(motors, Motors(0, 0));

    controller->Connect(static_cast<int>(id));
    EXPECT_EQ(vibrate(handle, &both), PROSPERO_OK);
    EXPECT_EQ(motors, Motors(0xFFFF, 90 * 0x101));
    Libraries::Pad::Reset();
    EXPECT_EQ(motors, Motors(0, 0));

    controller->Disconnect(static_cast<int>(id));
    SDL_CloseGamepad(gamepad);
    SDL_DetachVirtualJoystick(id);
    SDL_Quit();
}

// The audio library's vibration port, as Dead Cells opens it: its samples drive the motors.
TEST_F(PadTest, VibrationPortsDriveTheMotors) {
    using namespace Libraries::AudioOut;
    ASSERT_TRUE(SDL_Init(SDL_INIT_GAMEPAD)) << SDL_GetError();
    // Low in the lower half, high in the upper: the port's own thread sets them.
    std::atomic<u32> motors{~0u};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.userdata = &motors;
    desc.Rumble = [](void* userdata, Uint16 low, Uint16 high) {
        *static_cast<std::atomic<u32>*>(userdata) = low | u32{high} << 16;
        return true;
    };
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    ASSERT_NE(id, 0u) << SDL_GetError();
    SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
    ASSERT_NE(gamepad, nullptr) << SDL_GetError();
    auto* controller = Input::GetController(1);
    controller->Connect(static_cast<int>(id));

    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    ProsperoAudioOutParamExtendedInformation format{};
    format.data_format.Assign(ProsperoAudioOutParamFormat::S16Stereo);
    const s32 port =
        sceAudioOutOpen(Player1()->user_id, ProsperoAudioOutPort::Vibration, 0, 256, 48000, format);
    ASSERT_GT(port, 0);
    // Plays a wave until the motors are at it.
    const auto play = [&](s16 left, s16 right, u8 large, u8 small) {
        std::array<s16, 512> samples;
        for (size_t i = 0; i < samples.size(); i += 2) {
            const s16 sign = i % 64 < 32 ? 1 : -1;
            samples[i] = static_cast<s16>(left * sign);
            samples[i + 1] = static_cast<s16>(right * sign);
        }
        const u32 expected = large * 0x101u | (small * 0x101u) << 16;
        for (int i = 0; i < 200 && motors != expected; ++i) {
            EXPECT_EQ(sceAudioOutOutput(port, samples.data()), 256);
        }
        return motors == expected;
    };
    EXPECT_TRUE(play(16384, 4096, 255, 64));
    EXPECT_TRUE(play(-32768, 0, 255, 0));
    EXPECT_TRUE(play(0, 0, 0, 0));
    Player1()->accessibility.vibration = 3;
    EXPECT_TRUE(play(16384, 0, 85, 0));
    Player1()->accessibility.vibration = 1;
    std::array<s32, 8> volume;
    volume.fill(PROSPERO_AUDIO_OUT_VOLUME_0DB / 2);
    EXPECT_EQ(sceAudioOutSetVolume(port, 3, volume.data()), PROSPERO_OK);
    EXPECT_TRUE(play(16384, 16384, 128, 128));

    // While the port is silent, scePadSetVibration has the motors.
    EXPECT_TRUE(play(0, 0, 0, 0));
    controller->SetVibration(10, 20);
    std::array<s16, 512> silence{};
    for (int i = 0; i < 20; ++i) {
        EXPECT_EQ(sceAudioOutOutput(port, silence.data()), 256);
    }
    EXPECT_EQ(motors, 10 * 0x101u | (20 * 0x101u) << 16);
    controller->SetVibration(0, 0);

    // A closed port's motors stop.
    EXPECT_TRUE(play(16384, 0, 128, 0));
    EXPECT_EQ(sceAudioOutClose(port), PROSPERO_OK);
    Libraries::AudioOut::Reset();
    EXPECT_EQ(motors, 0u);

    controller->Disconnect(static_cast<int>(id));
    SDL_CloseGamepad(gamepad);
    SDL_DetachVirtualJoystick(id);
    SDL_Quit();
}

// libSceAudioOut2's, as FMOD opens them: two ports of the user play on the same controller.
TEST_F(PadTest, AudioOut2VibrationPortsDriveTheMotors) {
    using namespace Libraries::AudioOut2;
    ASSERT_TRUE(SDL_Init(SDL_INIT_GAMEPAD)) << SDL_GetError();
    std::atomic<u32> motors{~0u};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.userdata = &motors;
    desc.Rumble = [](void* userdata, Uint16 low, Uint16 high) {
        *static_cast<std::atomic<u32>*>(userdata) = low | u32{high} << 16;
        return true;
    };
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    ASSERT_NE(id, 0u) << SDL_GetError();
    SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
    ASSERT_NE(gamepad, nullptr) << SDL_GetError();
    auto* controller = Input::GetController(1);
    controller->Connect(static_cast<int>(id));

    ASSERT_EQ(sceAudioOut2Initialize(), PROSPERO_OK);
    ProsperoAudioOut2ContextParam param;
    ASSERT_EQ(sceAudioOut2ContextResetParam(&param), PROSPERO_OK);
    param.max_ports = 8;
    ProsperoAudioOut2ContextHandle context{};
    ASSERT_EQ(sceAudioOut2ContextCreate(&param, nullptr, 0, &context), PROSPERO_OK);
    ProsperoAudioOut2UserHandle user{};
    ASSERT_EQ(sceAudioOut2UserCreate(Player1()->user_id, &user), PROSPERO_OK);
    const ProsperoAudioOut2PortParam port_param{.port_type =
                                                    PROSPERO_AUDIO_OUT2_PORT_TYPE_VIBRATION,
                                                .data_format = 0x201,
                                                .sampling_freq = 48000,
                                                .user = user};
    std::array<ProsperoAudioOut2PortHandle, 2> ports{};
    for (auto& port : ports) {
        ASSERT_EQ(sceAudioOut2PortCreate(context, &port_param, &port), PROSPERO_OK);
    }
    // One plays on the left, the other on the right, until the motors are at it.
    const auto play = [&](size_t num_ports, s16 left, s16 right, u8 large, u8 small) {
        std::array<std::array<s16, 512>, 2> samples{};
        for (size_t i = 0; i < 512; i += 2) {
            samples[0][i] = left;
            samples[1][i + 1] = right;
        }
        const u32 expected = large * 0x101u | (small * 0x101u) << 16;
        for (int i = 0; i < 200 && motors != expected; ++i) {
            for (size_t port = 0; port < num_ports; ++port) {
                const void* pcm = samples[port].data();
                const ProsperoAudioOut2Attribute attribute{
                    .attribute_id = PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_PCM,
                    .value = &pcm,
                    .value_size = sizeof(pcm)};
                EXPECT_EQ(sceAudioOut2PortSetAttributes(ports[port], &attribute, 1), PROSPERO_OK);
            }
            EXPECT_EQ(sceAudioOut2ContextAdvance(context), PROSPERO_OK);
            EXPECT_EQ(sceAudioOut2ContextPush(context, 1), PROSPERO_OK);
        }
        return motors == expected;
    };
    EXPECT_TRUE(play(2, 16384, 4096, 255, 64));
    // Without samples they're silent.
    EXPECT_TRUE(play(0, 0, 0, 0, 0));
    // The last port that's destroyed stops the motors.
    EXPECT_TRUE(play(2, 16384, 16384, 255, 255));
    EXPECT_EQ(sceAudioOut2PortDestroy(ports[1]), PROSPERO_OK);
    EXPECT_TRUE(play(1, 16384, 0, 255, 0));
    EXPECT_EQ(sceAudioOut2PortDestroy(ports[0]), PROSPERO_OK);
    EXPECT_EQ(motors, 0u);
    // And so does the context.
    ASSERT_EQ(sceAudioOut2PortCreate(context, &port_param, &ports[0]), PROSPERO_OK);
    EXPECT_TRUE(play(1, 16384, 0, 255, 0));
    EXPECT_EQ(sceAudioOut2ContextDestroy(context), PROSPERO_OK);
    EXPECT_EQ(motors, 0u);
    Libraries::AudioOut::Reset();

    controller->Disconnect(static_cast<int>(id));
    SDL_CloseGamepad(gamepad);
    SDL_DetachVirtualJoystick(id);
    SDL_Quit();
}

// The effects a DualSense gets, through SDL's virtual one.
TEST_F(PadTest, TriggerEffectsReachADualSense) {
    using Libraries::Pad::ProsperoPadTriggerEffectParam;
    using Mode = Libraries::Pad::ProsperoPadTriggerEffectMode;
    const auto close = Pad<ResetLightBarFn>("6ncge5+l5Qs");
    const auto set =
        Pad<int(PS5_SYSV_ABI*)(s32, const ProsperoPadTriggerEffectParam*)>("2JgFB2n9oUM");
    ASSERT_NE(set, nullptr);
    ProsperoPadTriggerEffectParam param{};
    EXPECT_EQ(set(1, &param), PROSPERO_PAD_ERROR_NOT_INITIALIZED);

    ASSERT_TRUE(SDL_Init(SDL_INIT_GAMEPAD)) << SDL_GetError();
    using Bytes = std::vector<u8>;
    std::vector<Bytes> sent;
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = 0x054C;
    desc.product_id = 0x0CE6;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.userdata = &sent;
    desc.SendEffect = [](void* userdata, const void* data, int size) {
        const auto* bytes = static_cast<const u8*>(data);
        static_cast<std::vector<Bytes>*>(userdata)->emplace_back(bytes, bytes + size);
        return true;
    };
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    ASSERT_NE(id, 0u) << SDL_GetError();
    SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
    ASSERT_NE(gamepad, nullptr) << SDL_GetError();
    ASSERT_EQ(SDL_GetGamepadType(gamepad), SDL_GAMEPAD_TYPE_PS5);
    auto* controller = Input::GetController(1);
    controller->Connect(static_cast<int>(id));

    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(set(handle, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(set(handle + 1, &param), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    // No trigger is asked for.
    EXPECT_EQ(set(handle, &param), PROSPERO_OK);
    EXPECT_TRUE(sent.empty());

    // The R2 effect that comes of a mode and its values.
    const auto r2 = [&](Mode mode, const Bytes& data) {
        sent.clear();
        param = {.triggerMask = 2};
        param.command[1].mode = mode;
        std::ranges::copy(data, param.command[1].data);
        EXPECT_EQ(set(handle, &param), PROSPERO_OK);
        if (sent.size() != 1 || sent[0].size() != 47) {
            ADD_FAILURE() << sent.size() << " effects";
            return Bytes{};
        }
        EXPECT_EQ(sent[0][0], 0x04);
        EXPECT_EQ(sent[0][21], 0) << "L2 is left as it is";
        return Bytes(sent[0].begin() + 10, sent[0].begin() + 21);
    };
    const Bytes off{0x05, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_EQ(r2(Mode::Off, {}), off);
    // Zones 8 and 9 at 3: 2 in each one's three bits.
    EXPECT_EQ(r2(Mode::Feedback, {8, 3}), Bytes({0x21, 0, 3, 0, 0, 0, 0x12, 0, 0, 0, 0}));
    EXPECT_EQ(r2(Mode::Feedback, {8, 0}), off);
    EXPECT_EQ(r2(Mode::Weapon, {2, 8, 5}), Bytes({0x25, 4, 1, 4, 0, 0, 0, 0, 0, 0, 0}));
    EXPECT_EQ(r2(Mode::Vibration, {9, 8, 40}), Bytes({0x26, 0, 2, 0, 0, 0, 0x38, 0, 0, 40, 0}));
    EXPECT_EQ(r2(Mode::Vibration, {9, 8, 0}), off);
    EXPECT_EQ(r2(Mode::MultiplePositionFeedback, {1, 2, 0, 8}),
              Bytes({0x21, 0x0B, 0, 0x08, 0x0E, 0, 0, 0, 0, 0, 0}));
    // 1 to 3 over zones 7 to 9, as if each were given.
    EXPECT_EQ(r2(Mode::SlopeFeedback, {7, 9, 1, 3}),
              r2(Mode::MultiplePositionFeedback, {0, 0, 0, 0, 0, 0, 0, 1, 2, 3}));
    EXPECT_EQ(r2(Mode::MultiplePositionVibration, {30, 1}),
              Bytes({0x26, 1, 0, 0, 0, 0, 0, 0, 0, 30, 0}));

    // Values out of range change nothing.
    sent.clear();
    const auto refuses = [&](u8 mask, Mode mode, const Bytes& data) {
        param = {.triggerMask = mask};
        param.command[0].mode = mode;
        std::ranges::copy(data, param.command[0].data);
        return set(handle, &param) == PROSPERO_PAD_ERROR_INVALID_ARG;
    };
    EXPECT_TRUE(refuses(4, Mode::Off, {}));
    EXPECT_TRUE(refuses(1, static_cast<Mode>(7), {}));
    EXPECT_TRUE(refuses(1, Mode::Feedback, {10, 1}));
    EXPECT_TRUE(refuses(1, Mode::Feedback, {0, 9}));
    EXPECT_TRUE(refuses(1, Mode::Weapon, {1, 5, 1}));
    EXPECT_TRUE(refuses(1, Mode::Weapon, {5, 5, 1}));
    EXPECT_TRUE(refuses(3, Mode::SlopeFeedback, {3, 10, 1, 1}));
    EXPECT_TRUE(sent.empty());

    // Both, then with the user's trigger effects off.
    param = {.triggerMask = 3};
    param.command[0] = {.mode = Mode::Weapon, .data = {2, 8, 5}};
    EXPECT_EQ(set(handle, &param), PROSPERO_OK);
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent[0][0], 0x0C);
    EXPECT_EQ(sent[0][21], 0x25);
    EXPECT_EQ(sent[0][10], 0x05);
    Player1()->accessibility.trigger_effect = 0;
    EXPECT_EQ(set(handle, &param), PROSPERO_OK);
    ASSERT_EQ(sent.size(), 2u);
    EXPECT_EQ(sent[1][21], 0x05);
    Player1()->accessibility.trigger_effect = 1;

    // A closed pad's triggers are let go, once.
    EXPECT_EQ(set(handle, &param), PROSPERO_OK);
    sent.clear();
    EXPECT_EQ(close(handle), PROSPERO_OK);
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent[0][0], 0x0C);
    EXPECT_EQ(sent[0][10], 0x05);
    EXPECT_EQ(sent[0][21], 0x05);
    Libraries::Pad::Reset();
    EXPECT_EQ(sent.size(), 1u);

    controller->Disconnect(static_cast<int>(id));
    SDL_CloseGamepad(gamepad);
    SDL_DetachVirtualJoystick(id);
    SDL_Quit();
}

// Where the triggers are in the effects the game gave them, for any device.
TEST_F(PadTest, TriggerEffectStates) {
    using namespace Libraries::Pad;
    using Input::TriggerState;
    using Mode = ProsperoPadTriggerEffectMode;
    const auto get = Pad<int(PS5_SYSV_ABI*)(s32, ProsperoPadTriggerEffectState*)>("znaWI0gpuo8");
    ASSERT_NE(get, nullptr);
    ProsperoPadTriggerEffectState state{{9, 9}};
    EXPECT_EQ(get(1, &state), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const s32 handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(get(handle, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(get(handle + 1, &state), PROSPERO_PAD_ERROR_INVALID_HANDLE);
    EXPECT_EQ(state.state[0], 9);

    auto* controller = Input::GetController(1);
    controller->Connect(Input::HOST_INPUT_CONTROLLER_ID);
    // The states with R2 pressed so far. L2 has no effect.
    const auto r2 = [&](int value) {
        Input::PadInputState input{};
        input.axes[std::to_underlying(Input::Axis::TriggerRight)] = value;
        controller->SetWholeState(input);
        EXPECT_EQ(get(handle, &state), PROSPERO_OK);
        EXPECT_EQ(state.state[0], 0);
        return static_cast<TriggerState>(state.state[1]);
    };
    ProsperoPadTriggerEffectParam param{.triggerMask = 2};
    const auto set = [&](Mode mode, std::initializer_list<u8> data) {
        param.command[1] = {.mode = mode};
        std::ranges::copy(data, param.command[1].data);
        EXPECT_EQ(scePadSetTriggerEffect(handle, &param), PROSPERO_OK);
    };
    EXPECT_EQ(r2(255), TriggerState::Off);
    set(Mode::Feedback, {4, 8});
    EXPECT_EQ(r2(0), TriggerState::FeedbackStandby);
    EXPECT_EQ(r2(255), TriggerState::FeedbackActive);
    set(Mode::Vibration, {4, 8, 30});
    EXPECT_EQ(r2(0), TriggerState::VibrationStandby);
    EXPECT_EQ(r2(200), TriggerState::VibrationActive);
    r2(0);
    set(Mode::Weapon, {2, 5, 8});
    EXPECT_EQ(r2(0), TriggerState::WeaponStandby);
    EXPECT_EQ(r2(100), TriggerState::WeaponPulling);
    EXPECT_EQ(r2(200), TriggerState::WeaponFired);
    EXPECT_EQ(r2(100), TriggerState::WeaponFired) << "until it's let go";
    set(Mode::Weapon, {2, 5, 8});
    EXPECT_EQ(r2(100), TriggerState::WeaponFired) << "the same effect again";
    EXPECT_EQ(r2(10), TriggerState::WeaponStandby);
    set(Mode::Off, {});
    EXPECT_EQ(r2(255), TriggerState::Off);
    controller->Disconnect(Input::HOST_INPUT_CONTROLLER_ID);
}

// A game's release lets go of the handles and the initialisation.
TEST_F(PadTest, ResetForgetsTheHandles) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    Libraries::Pad::Reset();
    ProsperoPadData data{};
    EXPECT_EQ(ReadState()(handle, &data), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    EXPECT_EQ(Open()(Player1()->user_id, 0, 0, nullptr), PROSPERO_PAD_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(Init()(), PROSPERO_OK);
    EXPECT_EQ(ReadState()(handle + 1, &data), PROSPERO_PAD_ERROR_INVALID_HANDLE) << "forgotten";
}

// ---- Players: which user each controller is ----

namespace {

using Input::DeviceInfo;

constexpr int Pad1 = 101;
constexpr int Pad2 = 102;

const DeviceInfo DualSense{.name = "DualSense", .guid = "0300aa", .serial = "s-1", .path = "p1"};
const DeviceInfo OtherPad{.name = "Xbox", .guid = "0300bb", .serial = "", .path = "p2"};

// A press and release on a gamepad, as the window gives them; true when the picker took it.
bool Press(int id, int button) {
    const bool taken = Input::PadButton(id, button, true);
    Input::PadButton(id, button, false);
    return taken;
}

u32 Buttons(int player) {
    Input::ControllerState state;
    bool connected = false;
    int count = 0;
    Input::GetController(player)->ReadState(&state, &connected, &count);
    return state.buttons;
}

bool Connected(int player) {
    Input::ControllerState state;
    bool connected = false;
    int count = 0;
    Input::GetController(player)->ReadState(&state, &connected, &count);
    return connected;
}

User* UserAt(int index) {
    return &UserManagement.GetUsers().user[index];
}

} // namespace

// A new controller belongs to no one: its first button opens the picker and doesn't reach the
// game. The picker offers player 1, who has only the keyboard, and the users who can log in.
TEST_F(PadTest, ANewControllerAsksWhoItIs) {
    Input::Connect(Pad1, DualSense);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    EXPECT_FALSE(Input::GetPicker().open);

    EXPECT_TRUE(Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH));
    const auto picker = Input::GetPicker();
    ASSERT_TRUE(picker.open);
    EXPECT_EQ(picker.device, Pad1);
    EXPECT_EQ(picker.device_name, "DualSense");
    ASSERT_EQ(picker.users.size(), 4u);
    EXPECT_EQ(picker.users[0].name, "shadPS5");
    EXPECT_TRUE(picker.users[0].logged_in);
    EXPECT_EQ(picker.users[1].name, "shadPS5-2");
    EXPECT_FALSE(picker.users[1].logged_in);
    EXPECT_EQ(picker.selected, 0);
    EXPECT_EQ(Buttons(1), 0u) << "the press wasn't the game's";
}

// Picking a logged out user logs them in on their seat, gives them the controller and saves it.
TEST_F(PadTest, PickingAUserLogsThemIn) {
    using namespace Libraries::UserService;
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    ProsperoUserServiceEvent event{};
    while (sceUserServiceGetEvent(&event) == PROSPERO_OK) {
    }
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_EAST); // opens it
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    EXPECT_EQ(Input::GetPicker().selected, 1);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_UP);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_UP);
    EXPECT_EQ(Input::GetPicker().selected, 3) << "it wraps";
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);

    EXPECT_FALSE(Input::GetPicker().open);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 2);
    auto* player2 = UserManagement.GetUserByPlayerIndex(2);
    ASSERT_NE(player2, nullptr);
    EXPECT_EQ(player2->user_name, "shadPS5-2");
    EXPECT_TRUE(player2->logged_in);
    ASSERT_EQ(sceUserServiceGetEvent(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(event.userId, player2->user_id);

    // Saved for next time.
    EXPECT_EQ(player2->device_guid, "0300aa");
    EXPECT_EQ(player2->device_serial, "s-1");
    EXPECT_EQ(player2->device_path, "p1");
    // users.json has it: a fresh load reads it back.
    UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
    UserSettings.Load();
    const auto& saved = UserManagement.GetAllUsers();
    const auto it = std::find_if(saved.begin(), saved.end(),
                                 [](const User& u) { return u.user_name == "shadPS5-2"; });
    ASSERT_NE(it, saved.end());
    EXPECT_EQ(it->device_serial, "s-1");
}

// Once it is a player's, the controller drives that player's pad and no other.
TEST_F(PadTest, EachControllerDrivesItsPlayer) {
    // The light bar takes the user's colour when they get the controller, whatever the seat's.
    UserAt(1)->user_color = 4;
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 2);
    const auto pink = Input::g_user_colours[3];
    EXPECT_EQ(Input::GetController(2)->GetLightBar().r, pink.r);
    EXPECT_EQ(Input::GetController(2)->GetLightBar().b, pink.b);
    UserAt(1)->user_color = 2;
    EXPECT_FALSE(Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_SOUTH, true)) << "the game's now";

    EXPECT_EQ(Buttons(2), Bit(ProsperoPadButtonDataOffset::Cross)) << "its cross, just now";
    EXPECT_EQ(Buttons(1), 0u);
    EXPECT_TRUE(Connected(2));
    EXPECT_FALSE(Connected(3));

    // Player 2's game handle reads it, in player 2's colour.
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(UserManagement.GetUserByPlayerIndex(2)->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    ProsperoPadData data{};
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_TRUE(data.connected);
    EXPECT_EQ(Bit(data.buttons), Bit(ProsperoPadButtonDataOffset::Cross));
    const auto red = Input::g_user_colours[1];
    EXPECT_EQ(Input::GetController(2)->GetLightBar().r, red.r);
    EXPECT_EQ(Input::GetController(2)->GetLightBar().b, red.b);
}

// Player 1 can take a controller too; the keyboard stays theirs, and the two together make
// their pad.
TEST_F(PadTest, Player1sKeyboardAndController) {
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH); // shadPS5, first
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 1);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 1);

    Input::KeyEvent(SDLK_V, true); // square
    Input::KeyEvent(SDLK_A, true); // left stick all the way left
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_LEFTX, 2000); // resting, nearly
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_LEFTY, 32767);

    Input::ControllerState state;
    bool connected = false;
    int count = 0;
    Input::GetController(1)->ReadState(&state, &connected, &count);
    EXPECT_EQ(state.buttons,
              Bit(ProsperoPadButtonDataOffset::Square) | Bit(ProsperoPadButtonDataOffset::Cross));
    EXPECT_LE(state.axes[0], 8) << "the key moves the stick the pad rests";
    EXPECT_EQ(state.axes[1], 255);

    // Now player 1 has a controller: the picker doesn't offer them again.
    Input::Connect(Pad2, OtherPad);
    Press(Pad2, SDL_GAMEPAD_BUTTON_SOUTH);
    const auto picker = Input::GetPicker();
    ASSERT_TRUE(picker.open);
    EXPECT_EQ(picker.users.size(), 3u);
    EXPECT_NE(picker.users[0].name, "shadPS5");
}

// A controller that goes leaves its user logged in, their pad disconnected; when it comes back
// it is theirs again without asking.
TEST_F(PadTest, AControllerComesBackToItsUser) {
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    auto* player2 = UserManagement.GetUserByPlayerIndex(2);
    ASSERT_NE(player2, nullptr);

    Input::ControllerState state;
    bool connected = false;
    int count_before = 0;
    Input::GetController(2)->ReadState(&state, &connected, &count_before);

    Input::Disconnect(Pad1);
    EXPECT_TRUE(player2->logged_in);
    EXPECT_FALSE(Connected(2));

    // SDL gives it a new id when it comes back.
    Input::Connect(Pad2, DualSense);
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 2);
    EXPECT_FALSE(Input::GetPicker().open);
    int count_after = 0;
    Input::GetController(2)->ReadState(&state, &connected, &count_after);
    EXPECT_TRUE(connected);
    EXPECT_EQ(count_after, count_before + 1);
}

// Next time, the saved controller logs its user in by itself.
TEST_F(PadTest, ASavedControllerLogsItsUserIn) {
    auto* user3 = UserAt(2);
    user3->device_guid = "0300bb";
    user3->device_path = "p2";
    EXPECT_FALSE(user3->logged_in);
    Input::Connect(Pad2, OtherPad);
    EXPECT_TRUE(user3->logged_in);
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), user3->player_index);
    EXPECT_EQ(user3->player_index, 3) << "their own seat";

    // Same model on another port isn't the same controller.
    DeviceInfo elsewhere = OtherPad;
    elsewhere.path = "p9";
    Input::Connect(Pad1, elsewhere);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
}

// A controller is one user's: picking a user for it takes it from whoever had it saved. Here
// that is a fifth user, who can't log in while four are.
TEST_F(PadTest, AControllerHasOneUser) {
    User fifth = *UserAt(3);
    fifth.user_id = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_FIRST + 4;
    fifth.user_name = "shadPS5-5";
    fifth.player_index = 5;
    fifth.logged_in = false;
    fifth.device_guid = "0300aa";
    fifth.device_serial = "s-1";
    UserManagement.GetUsers().user.push_back(fifth);
    for (int player = 2; player <= 4; player++) {
        UserManagement.LoginUser(UserManagement.GetUsers().user.data() + player - 1, player);
    }

    Input::Connect(Pad1, DualSense);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0) << "its user can't log in";
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    const auto picker = Input::GetPicker();
    ASSERT_EQ(picker.users.size(), 4u) << "the four logged in, none with a controller";
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 2);
    EXPECT_EQ(UserAt(1)->device_serial, "s-1");
    EXPECT_TRUE(UserAt(4)->device_guid.empty()) << "taken from the fifth user";
    EXPECT_TRUE(UserAt(4)->device_serial.empty());
    for (int player = 2; player <= 4; player++) {
        UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(player));
    }
}

// Circle closes the picker; the controller stays without a user, and its next button asks
// again. While one controller has the picker, another one's buttons wait.
TEST_F(PadTest, ThePickerCanBeClosed) {
    Input::Connect(Pad1, DualSense);
    Input::Connect(Pad2, OtherPad);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    EXPECT_TRUE(Press(Pad2, SDL_GAMEPAD_BUTTON_SOUTH));
    EXPECT_EQ(Input::GetPicker().device, Pad1) << "the first one's";
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 0);

    Press(Pad1, SDL_GAMEPAD_BUTTON_EAST);
    EXPECT_FALSE(Input::GetPicker().open);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    Press(Pad2, SDL_GAMEPAD_BUTTON_NORTH);
    EXPECT_EQ(Input::GetPicker().device, Pad2);

    // A controller that goes takes its picker with it.
    Input::Disconnect(Pad2);
    EXPECT_FALSE(Input::GetPicker().open);
}

// With four players logged in, each with a controller, a fifth has no one to be.
TEST_F(PadTest, NoOneLeftToPick) {
    const DeviceInfo pads[] = {
        {.name = "a", .guid = "g", .serial = "1", .path = ""},
        {.name = "b", .guid = "g", .serial = "2", .path = ""},
        {.name = "c", .guid = "g", .serial = "3", .path = ""},
        {.name = "d", .guid = "g", .serial = "4", .path = ""},
    };
    for (int i = 0; i < 4; i++) {
        Input::Connect(200 + i, pads[i]);
        Press(200 + i, SDL_GAMEPAD_BUTTON_SOUTH);
        Press(200 + i, SDL_GAMEPAD_BUTTON_SOUTH); // the first offered
        ASSERT_EQ(Input::PlayerOfDevice(200 + i), i + 1) << "controller " << i;
    }
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_TRUE(Input::GetPicker().open);
    EXPECT_TRUE(Input::GetPicker().users.empty());
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    EXPECT_FALSE(Input::GetPicker().open);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    for (int i = 0; i < 4; i++) {
        Input::Disconnect(200 + i);
    }
}

// ---- shadPS4's add and remove user hotkeys, F5 and F4 ----

// F5 logs in the user of the first free seat, without a controller: the game hears of them and
// their pad reads disconnected. With four logged in it does nothing.
TEST_F(PadTest, AddUserLogsInTheNextSeat) {
    using namespace Libraries::UserService;
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    ProsperoUserServiceEvent event{};
    while (sceUserServiceGetEvent(&event) == PROSPERO_OK) {
    }
    Input::AddUser();
    auto* player2 = UserManagement.GetUserByPlayerIndex(2);
    ASSERT_NE(player2, nullptr);
    EXPECT_TRUE(player2->logged_in);
    EXPECT_EQ(player2->user_name, "shadPS5-2");
    ASSERT_EQ(sceUserServiceGetEvent(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Login);
    EXPECT_EQ(event.userId, player2->user_id);
    EXPECT_FALSE(Connected(2));

    Input::AddUser();
    Input::AddUser();
    EXPECT_NE(UserManagement.GetLoggedInUsers()[3], nullptr);
    Input::AddUser();
    EXPECT_EQ(sceUserServiceGetEvent(&event), PROSPERO_OK);
    EXPECT_EQ(sceUserServiceGetEvent(&event), PROSPERO_OK);
    EXPECT_EQ(sceUserServiceGetEvent(&event), PROSPERO_USER_SERVICE_ERROR_NO_EVENT) << "no fifth";
    for (int player = 4; player >= 2; player--) {
        Input::RemoveUser();
    }
}

// The seat's own user comes first, before users listed earlier.
TEST_F(PadTest, AddUserPrefersTheSeatsUser) {
    UserAt(2)->player_index = 4;
    UserAt(3)->player_index = 3;
    Input::AddUser();
    Input::AddUser();
    const auto* seat3 = UserManagement.GetLoggedInUsers()[2];
    ASSERT_NE(seat3, nullptr);
    EXPECT_EQ(seat3, UserAt(3)) << "shadPS5-4, whose seat it is, not shadPS5-3";
    Input::RemoveUser();
    Input::RemoveUser();
}

// When the seat's own user is busy elsewhere, another logged out user takes it.
TEST_F(PadTest, AddUserTakesAnotherUserForAFreeSeat) {
    // The user whose seat is 2 is on 3, so seat 2 goes to the next logged out user.
    UserManagement.LoginUser(UserAt(1), 3);
    Input::AddUser();
    const auto* seat2 = UserManagement.GetLoggedInUsers()[1];
    ASSERT_NE(seat2, nullptr);
    EXPECT_NE(seat2, UserAt(1));
    EXPECT_FALSE(seat2->user_name.empty());
    // The seat's light bar is its new user's colour.
    const auto colour = Input::g_user_colours[seat2->user_color - 1];
    EXPECT_EQ(Input::GetController(2)->GetLightBar().r, colour.r);
    EXPECT_EQ(Input::GetController(2)->GetLightBar().g, colour.g);
    Input::RemoveUser();
    Input::RemoveUser();
}

// F4 logs out the last logged in user. Their controller belongs to no one again: its next
// button asks who it is, and offers them. Player 1 goes last, the keyboard staying theirs.
TEST_F(PadTest, RemoveUserLogsOutTheLast) {
    using namespace Libraries::UserService;
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 2);
    auto* player2 = UserManagement.GetUserByPlayerIndex(2);
    ASSERT_EQ(sceUserServiceInitialize(nullptr), PROSPERO_OK);
    ProsperoUserServiceEvent event{};
    while (sceUserServiceGetEvent(&event) == PROSPERO_OK) {
    }

    Input::RemoveUser();
    EXPECT_FALSE(player2->logged_in);
    EXPECT_TRUE(Player1()->logged_in) << "one at a time";
    EXPECT_EQ(UserManagement.GetLoggedInUsers()[1], nullptr);
    ASSERT_EQ(sceUserServiceGetEvent(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Logout);
    EXPECT_EQ(event.userId, player2->user_id);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    EXPECT_FALSE(Connected(2));
    EXPECT_EQ(player2->device_serial, "s-1") << "still saved";
    EXPECT_TRUE(Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH));
    const auto picker = Input::GetPicker();
    ASSERT_TRUE(picker.open);
    EXPECT_TRUE(std::any_of(picker.users.begin(), picker.users.end(),
                            [&](const auto& u) { return u.user_id == player2->user_id; }));
    Press(Pad1, SDL_GAMEPAD_BUTTON_EAST);

    // Then player 1, as shadPS4 does; their keyboard stays on seat 1.
    auto* player1 = Player1();
    Input::RemoveUser();
    EXPECT_FALSE(player1->logged_in);
    ASSERT_EQ(sceUserServiceGetEvent(&event), PROSPERO_OK);
    EXPECT_EQ(event.event, ProsperoUserServiceEventType::Logout);
    EXPECT_EQ(event.userId, player1->user_id);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 1);
    // No one left: nothing more to do.
    Input::RemoveUser();
    EXPECT_EQ(sceUserServiceGetEvent(&event), PROSPERO_USER_SERVICE_ERROR_NO_EVENT);
    UserManagement.LoginUser(player1, 1);
}

// The picker follows: a user logged in or out while it's open is offered or not.
TEST_F(PadTest, ThePickerFollowsTheHotkeys) {
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_EQ(Input::GetPicker().users.size(), 4u);
    Input::AddUser();
    Input::AddUser();
    Input::AddUser();
    // All four logged in, none with a controller: all four still offered, now logged in.
    const auto picker = Input::GetPicker();
    ASSERT_EQ(picker.users.size(), 4u);
    EXPECT_TRUE(std::all_of(picker.users.begin(), picker.users.end(),
                            [](const auto& u) { return u.logged_in; }));
    Input::RemoveUser();
    Input::RemoveUser();
    Input::RemoveUser();
    EXPECT_FALSE(Input::GetPicker().users[1].logged_in);
}

// ---- The bindings: default.json, global.json, hotkeys.json and each game's own ----

namespace {

Input::ControllerState Pad(int player = 1) {
    Input::ControllerState state;
    bool connected = false;
    int count = 0;
    Input::GetController(player)->ReadState(&state, &connected, &count);
    return state;
}

void WriteFile(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << text;
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

// default.json's keys: buttons, the d-pad, sticks and triggers, and keys that are bound to
// nothing do nothing.
TEST_F(PadTest, KeysPressButtonsAndSticks) {
    Input::KeyEvent(SDLK_N, true);
    Input::KeyEvent(SDLK_RETURN, true);
    Input::KeyEvent(SDLK_LEFT, true);
    Input::KeyEvent(SDLK_A, true);
    Input::KeyEvent(SDLK_E, true);
    Input::KeyEvent(SDLK_F12, true);
    auto state = Pad();
    EXPECT_EQ(state.buttons,
              Bit(ProsperoPadButtonDataOffset::Cross) | Bit(ProsperoPadButtonDataOffset::Options) |
                  Bit(ProsperoPadButtonDataOffset::Left) | Bit(ProsperoPadButtonDataOffset::L2));
    EXPECT_EQ(state.axes[0], 0);
    EXPECT_EQ(state.axes[1], 128);
    EXPECT_EQ(state.axes[4], 255);

    // Both directions centre the stick.
    Input::KeyEvent(SDLK_D, true);
    EXPECT_EQ(Pad().axes[0], 128);
    Input::KeyEvent(SDLK_A, false);
    EXPECT_EQ(Pad().axes[0], 255);

    // Losing focus lets go of everything.
    Input::ReleaseAll();
    state = Pad();
    EXPECT_EQ(state.buttons, 0u);
    EXPECT_EQ(state.axes[0], 128);
    EXPECT_EQ(state.axes[4], 0);
}

// default.json's controller half, on the player the gamepad belongs to.
TEST_F(PadTest, GamepadsPressButtonsSticksAndTriggers) {
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH); // player 1
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 1);
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_START, true);
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_TOUCHPAD, true);
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_LEFTX, -32768);
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_RIGHTY, 32767);
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    auto state = Pad();
    EXPECT_EQ(state.buttons, Bit(ProsperoPadButtonDataOffset::Cross) |
                                 Bit(ProsperoPadButtonDataOffset::Options) |
                                 Bit(ProsperoPadButtonDataOffset::TouchPad) |
                                 Bit(ProsperoPadButtonDataOffset::R2));
    EXPECT_EQ(state.axes[0], 0);
    EXPECT_EQ(state.axes[3], 255);
    EXPECT_EQ(state.axes[5], 255);

    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0);
    EXPECT_EQ(Pad().buttons & Bit(ProsperoPadButtonDataOffset::R2), 0u);

    // A gamepad that goes lets go of what it held.
    Input::Disconnect(Pad1);
    state = Pad();
    EXPECT_EQ(state.buttons, 0u);
    EXPECT_EQ(state.axes[0], 128);
}

// The files are written when missing, never rewritten; hotkeys.json only gains the hotkeys it
// doesn't mention, keeping what was rebound.
TEST_F(PadTest, TheFilesAreWrittenOnce) {
    const auto default_file = root / "default.json";
    ASSERT_TRUE(std::filesystem::exists(default_file));
    EXPECT_TRUE(std::filesystem::exists(root / "global.json"));
    EXPECT_TRUE(std::filesystem::is_directory(root / "custom_input_configs"));
    EXPECT_NE(ReadFile(default_file).find("\"cross\""), std::string::npos);

    WriteFile(default_file,
              "{ // mine\n \"bindings\": [ { \"output\": \"cross\", \"input\": \"z\" }, ] }");
    WriteFile(root / "hotkeys.json",
              R"({ "bindings": [ { "output": "hotkey_fullscreen", "input": "f2" } ] })");
    Input::LoadBindings("");
    EXPECT_NE(ReadFile(default_file).find("// mine"), std::string::npos) << "left alone";
    const auto hotkeys = ReadFile(root / "hotkeys.json");
    EXPECT_NE(hotkeys.find("\"f2\""), std::string::npos) << "the rebinding kept";
    EXPECT_EQ(hotkeys.find("\"f11\""), std::string::npos);
    EXPECT_NE(hotkeys.find("hotkey_add_virtual_user"), std::string::npos) << "the missing added";

    // Comments and trailing commas are read.
    Input::KeyEvent(SDLK_Z, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::Cross));
    Input::KeyEvent(SDLK_Z, false);
    Input::KeyEvent(SDLK_N, true);
    EXPECT_EQ(Pad().buttons, 0u) << "n isn't cross any more";
}

// A game's own file replaces default.json; global.json is added to either.
TEST_F(PadTest, AGameHasItsOwnBindings) {
    WriteFile(root / "custom_input_configs" / "PPSA00001.json",
              R"({ "bindings": [ { "output": "triangle", "input": "t" } ] })");
    WriteFile(root / "global.json", R"({ "bindings": [ { "output": "options", "input": "p" } ] })");
    Input::LoadBindings("PPSA00001");
    Input::KeyEvent(SDLK_T, true);
    Input::KeyEvent(SDLK_P, true);
    Input::KeyEvent(SDLK_N, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::Triangle) |
                                 Bit(ProsperoPadButtonDataOffset::Options));
    Input::ReleaseAll();

    // Another game has no file: default.json, and global.json still.
    Input::LoadBindings("PPSA00002");
    Input::KeyEvent(SDLK_N, true);
    Input::KeyEvent(SDLK_P, true);
    Input::KeyEvent(SDLK_T, true);
    EXPECT_EQ(Pad().buttons,
              Bit(ProsperoPadButtonDataOffset::Cross) | Bit(ProsperoPadButtonDataOffset::Options));
}

// Up to three keys held together; the longer binding takes its keys first, so ctrl+s isn't
// also s. A ":2" names a player.
TEST_F(PadTest, ChordsAndPlayers) {
    WriteFile(root / "default.json", R"({ "bindings": [
        { "output": "circle", "input": "s" },
        { "output": "square", "input": ["lctrl", "s"] },
        { "output": "cross:2", "input": "k" },
        { "output": "l1", "input": "l1:2" }
    ] })");
    Input::LoadBindings("");
    Input::KeyEvent(SDLK_S, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::Circle));
    Input::KeyEvent(SDLK_LCTRL, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::Square)) << "not circle too";
    Input::ReleaseAll();

    // The keyboard is player 1's, and k presses player 2's cross: player 2 has a gamepad.
    Input::Connect(Pad2, OtherPad);
    Press(Pad2, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad2, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad2, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_EQ(Input::PlayerOfDevice(Pad2), 2);
    Input::KeyEvent(SDLK_K, true);
    EXPECT_EQ(Pad(1).buttons, 0u);
    EXPECT_EQ(Pad(2).buttons, Bit(ProsperoPadButtonDataOffset::Cross));
    Input::ReleaseAll();

    // l1 only from player 2's gamepads: player 1's does nothing.
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH); // player 1
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
    EXPECT_EQ(Pad(1).buttons, 0u);
}

// Dead zones, from the file: a stick inside one rests, past it moves from zero.
TEST_F(PadTest, DeadZones) {
    WriteFile(root / "default.json", R"({
        "bindings": [ { "output": "axis_left_x", "input": "axis_left_x" } ],
        "deadzones": { "left_stick": { "min": 40, "max": 127 } }
    })");
    Input::LoadBindings("");
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_LEFTX, 32767 * 30 / 127);
    EXPECT_EQ(Pad().axes[0], 128) << "inside";
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_LEFTX, 32767);
    EXPECT_EQ(Pad().axes[0], 255);
    Input::PadAxis(Pad1, SDL_GAMEPAD_AXIS_LEFTX, 32767 * 50 / 127);
    EXPECT_GT(Pad().axes[0], 128);
    EXPECT_LT(Pad().axes[0], 160) << "from zero, not a jump";
}

// Hotkeys fire once when their keys come down, by their names in hotkeys.json.
TEST_F(PadTest, HotkeysFireOnce) {
    EXPECT_TRUE(Input::TakeHotkeys().empty());
    Input::KeyEvent(SDLK_F11, true);
    Input::KeyEvent(SDLK_F11, true);
    EXPECT_EQ(Input::TakeHotkeys(), std::vector<std::string>{"hotkey_fullscreen"});
    EXPECT_TRUE(Input::TakeHotkeys().empty()) << "held, not again";
    Input::KeyEvent(SDLK_F11, false);
    Input::KeyEvent(SDLK_F11, true);
    EXPECT_EQ(Input::TakeHotkeys().size(), 1u);

    Input::KeyEvent(SDLK_LCTRL, true);
    Input::KeyEvent(SDLK_LSHIFT, true);
    Input::KeyEvent(SDLK_END, true);
    EXPECT_EQ(Input::TakeHotkeys(), std::vector<std::string>{"hotkey_quit"});
}

// A misspelt name costs its line, not the file, and is reported.
TEST_F(PadTest, UnknownNamesAreReported) {
    WriteFile(root / "default.json", R"({ "bindings": [
        { "output": "crosss", "input": "n" },
        { "output": "circle", "input": "nope" },
        { "output": "square", "input": "v" }
    ] })");
    const auto config = Input::Bindings::Load("");
    const auto problems = Input::Bindings::Validate(config);
    ASSERT_EQ(problems.size(), 2u);
    EXPECT_EQ(problems[0].name, "crosss");
    EXPECT_EQ(problems[1].name, "nope");
    Input::LoadBindings("");
    Input::KeyEvent(SDLK_V, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::Square));
}

// ---- Ports: the F3 overlay's assignments ----

// A saved device matches by GUID; a serial or path saved and reported differently is another
// unit, one the device doesn't report rejects nothing, and the most specific match wins.
TEST_F(PadTest, TheMostSpecificSavedDeviceWins) {
    UserAt(1)->device_guid = "0300cc";
    Input::Connect(Pad2, OtherPad);
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 0) << "another model";
    Input::Disconnect(Pad2);

    UserAt(1)->device_guid = "0300aa";
    UserAt(2)->device_guid = "0300aa";
    UserAt(2)->device_serial = "s-1";
    Input::Connect(Pad1, DualSense);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 3) << "the serial, over the model alone";
    EXPECT_FALSE(UserAt(1)->logged_in);

    // The Xbox pad reports no serial: one saved for it doesn't count against it.
    UserAt(1)->device_guid = "0300bb";
    UserAt(1)->device_serial = "s-9";
    UserAt(3)->device_guid = "0300bb";
    Input::Connect(Pad2, OtherPad);
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 2) << "a tie goes to the lower seat";
    for (int player = 2; player <= 3; player++) {
        UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(player));
    }
}

// The keyboard is player 1's unless it is saved for someone: then it is theirs, logging them in.
TEST_F(PadTest, TheKeyboardGoesToItsUser) {
    Input::Shutdown();
    UserAt(1)->device_guid = "keyboard";
    Input::Initialize();
    EXPECT_TRUE(UserAt(1)->logged_in);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 2);
    Input::KeyEvent(SDLK_V, true);
    EXPECT_EQ(Pad(1).buttons, 0u);
    EXPECT_EQ(Pad(2).buttons, Bit(ProsperoPadButtonDataOffset::Square));
    Input::ReleaseAll();
    EXPECT_EQ(Input::GetPlayers()[1].saved, "keyboard");
    EXPECT_TRUE(Input::GetPlayers()[1].has_keyboard);
    EXPECT_FALSE(Input::GetPlayers()[0].has_keyboard);
    UserManagement.LogoutUser(UserAt(1));
}

// "assign": the next key moves the keyboard to the player and saves it for them; it doesn't
// reach the game, and a mouse click doesn't count.
TEST_F(PadTest, AssignTakesTheNextKey) {
    Input::AddUser();
    Input::BeginCapture(2);
    Input::MouseButtonEvent(1, true);
    Input::MouseButtonEvent(1, false);
    EXPECT_EQ(Input::CapturingPlayer(), 2) << "not a mouse click";
    Input::KeyEvent(SDLK_V, true);
    EXPECT_EQ(Input::CapturingPlayer(), 0);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 2);
    EXPECT_EQ(UserAt(1)->device_guid, "keyboard");
    EXPECT_EQ(Pad(2).buttons, 0u) << "the captured key isn't pressed";
    EXPECT_FALSE(Connected(1)) << "player 1 has nothing now";
    Input::KeyEvent(SDLK_V, false);
    Input::KeyEvent(SDLK_V, true);
    EXPECT_EQ(Pad(2).buttons, Bit(ProsperoPadButtonDataOffset::Square));
    Input::ReleaseAll();

    // Saved in users.json for next time.
    EXPECT_NE(ReadFile(root / "users.json").find("\"keyboard\""), std::string::npos);
    UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(2));
}

// A gamepad's button does the same, and takes it from whoever had it saved; the picker doesn't
// open for it. A signed out seat's user gets it saved, and it stays where it is until they log in.
TEST_F(PadTest, AssignTakesTheNextButton) {
    UserAt(2)->device_guid = "0300bb";
    UserAt(2)->device_path = "p2";
    Input::Connect(Pad2, OtherPad);
    ASSERT_EQ(Input::PlayerOfDevice(Pad2), 3);
    Input::PadButton(Pad2, SDL_GAMEPAD_BUTTON_SOUTH, true);
    EXPECT_EQ(Pad(3).buttons, Bit(ProsperoPadButtonDataOffset::Cross));
    Input::BeginCapture(1);
    EXPECT_TRUE(Press(Pad2, SDL_GAMEPAD_BUTTON_EAST));
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 1);
    EXPECT_EQ(Player1()->device_guid, "0300bb");
    EXPECT_EQ(Player1()->device_path, "p2");
    EXPECT_TRUE(UserAt(2)->device_guid.empty()) << "one user's";
    EXPECT_FALSE(Input::GetPicker().open);
    EXPECT_EQ(Pad(1).buttons, 0u) << "player 3's held cross let go, not brought along";
    EXPECT_FALSE(Connected(3)) << "it left player 3";
    Input::PadButton(Pad2, SDL_GAMEPAD_BUTTON_SOUTH, false);
    // Nothing stuck on player 3 for the next device there.
    Input::BeginCapture(3);
    Input::KeyEvent(SDLK_V, true);
    Input::KeyEvent(SDLK_V, false);
    ASSERT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 3);
    EXPECT_EQ(Pad(3).buttons, 0u);

    Input::Connect(Pad1, DualSense);
    Input::BeginCapture(4);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    EXPECT_EQ(UserAt(3)->device_serial, "s-1");
    EXPECT_FALSE(UserAt(3)->logged_in);
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0) << "player 4 isn't signed in";
    Input::CancelCapture();
    UserManagement.LogoutUser(UserAt(2));
}

// Cancelling, and "clear", which forgets the saved device but leaves it where it is.
TEST_F(PadTest, CancelAndClear) {
    Input::BeginCapture(1);
    Input::CancelCapture();
    Input::KeyEvent(SDLK_V, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::Square));
    Input::ReleaseAll();
    Input::BeginCapture(9);
    EXPECT_EQ(Input::CapturingPlayer(), 0);

    Player1()->device_guid = "keyboard";
    Player1()->device_serial = "x";
    Player1()->device_path = "y";
    EXPECT_TRUE(Input::Unassign(1));
    EXPECT_TRUE(Player1()->device_guid.empty());
    EXPECT_TRUE(Player1()->device_serial.empty());
    EXPECT_TRUE(Player1()->device_path.empty());
    EXPECT_EQ(ReadFile(root / "users.json").find("\"keyboard\""), std::string::npos) << "saved";
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 1);
    EXPECT_FALSE(Input::Unassign(0));
    EXPECT_FALSE(Input::Unassign(5));
}

// Signing in a player without a controller, and out again: not one a device drives.
TEST_F(PadTest, SignInAndOutWithoutAController) {
    EXPECT_FALSE(Input::SignIn(1)) << "taken";
    EXPECT_FALSE(Input::SignOut(1)) << "the keyboard drives player 1";
    EXPECT_FALSE(Input::SignIn(0));
    EXPECT_FALSE(Input::SignIn(5));
    EXPECT_TRUE(Input::SignIn(3));
    EXPECT_TRUE(UserAt(2)->logged_in);
    EXPECT_EQ(UserAt(2)->player_index, 3);
    auto players = Input::GetPlayers();
    EXPECT_TRUE(players[2].logged_in);
    EXPECT_EQ(players[2].user_name, UserAt(2)->user_name);
    EXPECT_FALSE(players[2].has_keyboard || players[2].has_pad);
    EXPECT_FALSE(players[3].logged_in);
    EXPECT_EQ(players[3].user_id, UserAt(3)->user_id) << "the seat's user, signed out";
    EXPECT_TRUE(Input::SignOut(3));
    EXPECT_FALSE(UserAt(2)->logged_in);
    EXPECT_FALSE(Input::SignOut(3)) << "no one to sign out";

    // A pad in the seat: that player is playing.
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 2);
    EXPECT_FALSE(Input::SignOut(2));
    EXPECT_TRUE(Input::GetPlayers()[1].has_pad);
    EXPECT_EQ(Input::GetPlayers()[1].saved, "0300aa (serial s-1)");
    UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(2));
}

// F3 is the port overlay's hotkey.
TEST_F(PadTest, F3IsThePortOverlay) {
    Input::KeyEvent(SDLK_F3, true);
    Input::KeyEvent(SDLK_F3, false);
    EXPECT_EQ(Input::TakeHotkeys(), std::vector<std::string>{"hotkey_port_config"});
}

// F4 on the player with the keyboard: it goes back to player 1, letting go of its keys, still
// saved for the other user. When they log in again it is theirs again, player 1 losing it.
TEST_F(PadTest, TheKeyboardComesBackWhenItsPlayerGoes) {
    Input::AddUser();
    Input::BeginCapture(2);
    Input::KeyEvent(SDLK_V, true);
    Input::KeyEvent(SDLK_V, false);
    ASSERT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 2);
    Input::KeyEvent(SDLK_N, true);
    ASSERT_EQ(Pad(2).buttons, Bit(ProsperoPadButtonDataOffset::Cross));

    Input::RemoveUser();
    EXPECT_FALSE(UserAt(1)->logged_in);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 1);
    EXPECT_TRUE(Connected(1));
    EXPECT_FALSE(Connected(2));
    EXPECT_EQ(Pad(1).buttons, 0u);
    EXPECT_EQ(Pad(2).buttons, 0u) << "cross let go";
    EXPECT_EQ(UserAt(1)->device_guid, "keyboard") << "still saved";
    Input::KeyEvent(SDLK_N, false);
    Input::KeyEvent(SDLK_N, true);
    EXPECT_EQ(Pad(1).buttons, Bit(ProsperoPadButtonDataOffset::Cross));

    Input::AddUser();
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 2);
    EXPECT_FALSE(Connected(1));
    EXPECT_EQ(Pad(1).buttons, 0u);
    Input::RemoveUser();
}

// Another player going leaves the keyboard where it is.
TEST_F(PadTest, TheKeyboardStaysWhenAnotherPlayerGoes) {
    Input::AddUser();
    Input::AddUser();
    Input::BeginCapture(2);
    Input::KeyEvent(SDLK_V, true);
    Input::RemoveUser();
    EXPECT_FALSE(UserAt(2)->logged_in);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 2);
    Input::RemoveUser();
}

// A gamepad assigned to a signed out player goes to them when they sign in, whether that is the
// overlay's "sign in" or F5, and the picker it had open closes.
TEST_F(PadTest, SigningInBringsTheSavedGamepad) {
    Input::Connect(Pad1, DualSense);
    Input::BeginCapture(3);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 0);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    ASSERT_TRUE(Input::GetPicker().open);
    EXPECT_TRUE(Input::SignIn(3));
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 3);
    EXPECT_TRUE(Connected(3));
    EXPECT_FALSE(Input::GetPicker().open);
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 1) << "not theirs";

    // F4 leaves it with no one; F5 fills seat 2 first, whose user it isn't, then seat 3.
    Input::RemoveUser();
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 0);
    Input::AddUser();
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    Input::AddUser();
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 3);
    Input::RemoveUser();
    Input::RemoveUser();
}

// A gamepad somebody plays with isn't taken, nor a keyboard its player has saved too.
TEST_F(PadTest, SigningInTakesNothingInUse) {
    Input::Connect(Pad1, DualSense);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH); // player 1
    ASSERT_EQ(Input::PlayerOfDevice(Pad1), 1);
    Player1()->device_guid.clear();
    UserAt(1)->device_guid = "0300aa";
    EXPECT_TRUE(Input::SignIn(2));
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 1);
    EXPECT_TRUE(Input::SignOut(2));

    // users.json edited by hand: the keyboard saved for players 2 and 3 alike, and 3 has it.
    UserAt(1)->device_guid.clear();
    EXPECT_TRUE(Input::SignIn(3));
    Input::BeginCapture(3);
    Input::KeyEvent(SDLK_V, true);
    ASSERT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 3);
    UserAt(1)->device_guid = "keyboard";
    EXPECT_TRUE(Input::SignIn(2));
    EXPECT_EQ(Input::PlayerOfDevice(Input::HOST_INPUT_CONTROLLER_ID), 3);
    Input::RemoveUser();
    Input::RemoveUser();
}

// Two of one model, neither anyone's: the one whose serial is saved comes.
TEST_F(PadTest, SigningInBringsTheRightUnit) {
    DeviceInfo no_serial = DualSense;
    no_serial.serial.clear();
    no_serial.path.clear();
    Input::Connect(Pad1, no_serial);
    Input::Connect(Pad2, DualSense);
    UserAt(1)->device_guid = "0300aa";
    UserAt(1)->device_serial = "s-1";
    EXPECT_TRUE(Input::SignIn(2));
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 2);
    Input::RemoveUser();

    // The other way round, whichever the router looks at first.
    Input::Disconnect(Pad1);
    Input::Disconnect(Pad2);
    UserAt(1)->device_guid.clear();
    Input::Connect(Pad1, DualSense);
    Input::Connect(Pad2, no_serial);
    UserAt(1)->device_guid = "0300aa";
    EXPECT_TRUE(Input::SignIn(2));
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 2);
    EXPECT_EQ(Input::PlayerOfDevice(Pad2), 0);
    Input::RemoveUser();
}

// One saved by its serial for another user, not signed in, waits for them.
TEST_F(PadTest, SigningInLeavesAnothersSavedGamepad) {
    Input::Connect(Pad1, DualSense);
    UserAt(1)->device_guid = "0300aa";
    UserAt(3)->device_guid = "0300aa";
    UserAt(3)->device_serial = "s-1";
    EXPECT_TRUE(Input::SignIn(2));
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 0);
    EXPECT_TRUE(Input::SignIn(4));
    EXPECT_EQ(Input::PlayerOfDevice(Pad1), 4);
    Input::RemoveUser();
    Input::RemoveUser();
}

// ---- The touchpad ----

namespace {

ProsperoPadTouchData TouchesOf(int handle) {
    ProsperoPadData data{};
    EXPECT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    return data.touchData;
}

} // namespace

// A region's key presses the touchpad there.
TEST_F(PadTest, RegionsTouchWhereTheyAre) {
    WriteFile(root / "default.json", R"({ "bindings": [
        { "output": "touchpad_left", "input": "1" },
        { "output": "touchpad_center", "input": "2" },
        { "output": "touchpad_right", "input": "3" }
    ] })");
    Input::LoadBindings("");
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(TouchesOf(handle).touchNum, 0);

    Input::KeyEvent(SDLK_1, true);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::TouchPad));
    auto touches = TouchesOf(handle);
    ASSERT_EQ(touches.touchNum, 1);
    EXPECT_EQ(touches.touch[0].x, 480);
    EXPECT_EQ(touches.touch[0].y, 471);
    const u8 left = touches.touch[0].id;

    // Two at once are two fingers, and a third is one too many.
    Input::KeyEvent(SDLK_3, true);
    Input::KeyEvent(SDLK_2, true);
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
    touches = TouchesOf(handle);
    ASSERT_EQ(touches.touchNum, 2);
    EXPECT_GE(touches.time_since_touch_held_down, 5000u);
    EXPECT_EQ(touches.touch[0].id, left);
    EXPECT_EQ(touches.touch[1].x, 1439);
    const u8 right = touches.touch[1].id;
    EXPECT_NE(right, left);
    Input::KeyEvent(SDLK_2, false);

    // The first one lifted: the other comes first, the same finger still.
    Input::KeyEvent(SDLK_1, false);
    touches = TouchesOf(handle);
    ASSERT_EQ(touches.touchNum, 1);
    EXPECT_EQ(touches.touch[0].id, right);

    // A dialog takes the touchpad too.
    Libraries::CommonDialog::SetOpen(true);
    EXPECT_EQ(TouchesOf(handle).touchNum, 0);
    Libraries::CommonDialog::SetOpen(false);
    Input::KeyEvent(SDLK_3, false);
    touches = TouchesOf(handle);
    EXPECT_EQ(touches.touchNum, 0);
    EXPECT_EQ(touches.time_since_touch_held_down, 0u);
}

// A gamepad's fingers are where they are, and its click presses there.
TEST_F(PadTest, GamepadsHaveTheirFingers) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    Input::Connect(Pad1, DualSense);
    Input::PadTouch(Pad1, 0, 0, true, 0.5f, 0.5f);
    EXPECT_FALSE(Input::GetPicker().open) << "a finger isn't a button";
    EXPECT_EQ(TouchesOf(handle).touchNum, 0) << "no one's gamepad";
    Input::PadTouch(Pad1, 0, 0, false, 0.5f, 0.5f);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH);
    Press(Pad1, SDL_GAMEPAD_BUTTON_SOUTH); // player 1

    Input::PadTouch(Pad1, 0, 0, true, 0.0f, 0.0f);
    auto touches = TouchesOf(handle);
    ASSERT_EQ(touches.touchNum, 1);
    EXPECT_EQ(touches.touch[0].x, 0);
    EXPECT_EQ(touches.touch[0].y, 0);
    const u8 first = touches.touch[0].id;
    Input::PadTouch(Pad1, 0, 0, true, 1.0f, 1.0f);
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_TOUCHPAD, true);
    touches = TouchesOf(handle);
    EXPECT_EQ(Pad().buttons, Bit(ProsperoPadButtonDataOffset::TouchPad));
    ASSERT_EQ(touches.touchNum, 1) << "the click has no finger of its own";
    EXPECT_EQ(touches.touch[0].x, 1919);
    EXPECT_EQ(touches.touch[0].y, 941);
    EXPECT_EQ(touches.touch[0].id, first);
    Input::PadButton(Pad1, SDL_GAMEPAD_BUTTON_TOUCHPAD, false);

    Input::PadTouch(Pad1, 0, 1, true, 0.5f, 0.0f);
    EXPECT_EQ(TouchesOf(handle).touchNum, 2);
    Input::PadTouch(Pad1, 0, 0, false, 1.0f, 1.0f);
    Input::PadTouch(Pad1, 0, 0, true, 0.0f, 0.0f);
    touches = TouchesOf(handle);
    ASSERT_EQ(touches.touchNum, 2);
    EXPECT_NE(touches.touch[0].id, first) << "put down again";

    // One that goes takes its fingers with it, and so does the window's focus.
    Input::ReleaseAll();
    EXPECT_EQ(TouchesOf(handle).touchNum, 0);
    Input::PadTouch(Pad1, 0, 0, true, 0.5f, 0.5f);
    EXPECT_EQ(TouchesOf(handle).touchNum, 1);
    Input::Disconnect(Pad1);
    EXPECT_EQ(TouchesOf(handle).touchNum, 0);
}

// A press of a swipe's key moves a finger once, however short or long it is, and doesn't press
// the touchpad.
TEST_F(PadTest, SwipesMoveAFinger) {
    WriteFile(root / "default.json", R"({ "bindings": [
        { "output": "touchpad_swipe_up", "input": "1" },
        { "output": "touchpad_swipe_down", "input": "2" },
        { "output": "touchpad_swipe_left", "input": "3" },
        { "output": "touchpad_swipe_right", "input": "4" }
    ] })");
    Input::LoadBindings("");
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    ASSERT_GT(handle, 0);
    const auto swipe = [&](int key, bool hold) {
        Input::KeyEvent(key, true);
        if (!hold) {
            Input::KeyEvent(key, false);
        }
        std::vector<ProsperoPadData> seen;
        ProsperoPadData data{};
        for (int i = 0; i < 1000; i++) {
            EXPECT_EQ(ReadState()(handle, &data), PROSPERO_OK);
            if (data.touchData.touchNum == 0) {
                break;
            }
            seen.push_back(data);
            std::this_thread::sleep_for(std::chrono::milliseconds{4});
        }
        EXPECT_EQ(data.touchData.touchNum, 0) << "lifted";
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
        EXPECT_EQ(TouchesOf(handle).touchNum, 0) << "once";
        Input::KeyEvent(key, false);
        EXPECT_EQ(TouchesOf(handle).touchNum, 0);
        return seen;
    };
    struct Case {
        int key;
        int x;
        int y;
    };
    u8 last_id = 0;
    for (const auto& [key, x, y] :
         {Case{SDLK_1, 0, -1}, Case{SDLK_2, 0, 1}, Case{SDLK_3, -1, 0}, Case{SDLK_4, 1, 0}}) {
        for (const bool hold : {false, true}) {
            const auto seen = swipe(key, hold);
            ASSERT_FALSE(seen.empty());
            for (std::size_t i = 0; i < seen.size(); i++) {
                const auto& touch = seen[i].touchData.touch[0];
                EXPECT_EQ(Bit(seen[i].buttons), 0u);
                EXPECT_EQ(seen[i].touchData.touchNum, 1);
                EXPECT_EQ(touch.id, seen[0].touchData.touch[0].id);
                if (i > 0) {
                    const auto& before = seen[i - 1].touchData.touch[0];
                    EXPECT_GT(seen[i].timestamp, seen[i - 1].timestamp);
                    EXPECT_GE((touch.x - before.x) * x + (touch.y - before.y) * y, 0);
                }
                // Half the touchpad in the time a swipe takes, from where it is at this read's own
                // time: a busy machine can read late, so how far apart the reads are says nothing.
                const auto held = seen[i].touchData.time_since_touch_held_down;
                EXPECT_LT(held, Input::TouchSwipeTime);
                const double moved = 0.5 * static_cast<double>(held) / Input::TouchSwipeTime - 0.25;
                EXPECT_NEAR(touch.x, (0.5 + x * moved) * (Input::TouchpadWidth - 1), 1.0);
                EXPECT_NEAR(touch.y, (0.5 + y * moved) * (Input::TouchpadHeight - 1), 1.0);
            }
            const u8 id = seen.front().touchData.touch[0].id;
            EXPECT_NE(id, last_id);
            last_id = id;
        }
    }

    // Another one takes the place of the last.
    Input::KeyEvent(SDLK_3, true);
    const u8 left = TouchesOf(handle).touch[0].id;
    Input::KeyEvent(SDLK_4, true);
    const auto touches = TouchesOf(handle);
    EXPECT_EQ(touches.touchNum, 1);
    EXPECT_NE(touches.touch[0].id, left);
}

// The ids go from 1 to 127 and round.
TEST_F(PadTest, FingerIdsGoRound) {
    ASSERT_EQ(Init()(), PROSPERO_OK);
    const int handle = Open()(Player1()->user_id, 0, 0, nullptr);
    for (int i = 0; i < 300; i++) {
        Input::KeyEvent(SDLK_SPACE, true);
        const auto touches = TouchesOf(handle);
        ASSERT_EQ(touches.touchNum, 1);
        EXPECT_GE(touches.touch[0].id, 1);
        EXPECT_LE(touches.touch[0].id, 127);
        Input::KeyEvent(SDLK_SPACE, false);
    }
}
