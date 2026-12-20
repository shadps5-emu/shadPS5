// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <filesystem>
#include <memory>
#include <gtest/gtest.h>

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keycode.h>

#include "common/path_util.h"
#include "core/libraries/libs.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/pad/pad_errors.h"
#include "core/user_settings.h"
#include "input/controller.h"
#include "input/default_bindings.h"

using namespace Libraries::Pad;
using Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_SYSTEM;

namespace {

// libScePad's export, as the game calls it.
template <typename F>
F Pad(const char* nid) {
    static const auto registry = [] {
        auto r = std::make_unique<Libraries::HleModuleRegistry>();
        Libraries::InitHLELibs(*r);
        return r;
    }();
    const auto* module = registry->FindModule("libScePad");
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
        root = std::filesystem::temp_directory_path() / "shadps5_pad_test";
        std::filesystem::remove_all(root);
        saved_home = Common::FS::GetUserPath(Common::FS::PathType::HomeDir);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "ps5" / "user" / "home");
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(Player1(), 1);
        Input::Initialize();
    }

    void TearDown() override {
        Input::Shutdown();
        UserManagement.LogoutUser(Player1());
        Libraries::Pad::Reset();
        UserSettingsImpl::SetInstance(nullptr);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, saved_home);
        std::filesystem::remove_all(root);
    }

    std::filesystem::path root;
    std::filesystem::path saved_home;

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

    Input::PadInputState held;
    held.buttons = Bit(ProsperoPadButtonDataOffset::Cross);
    held.axes[0] = 0;
    held.axes[4] = 255;
    Input::SetPadState(held);
    ASSERT_EQ(ReadState()(handle, &data), PROSPERO_OK);
    EXPECT_EQ(Bit(data.buttons), Bit(ProsperoPadButtonDataOffset::Cross));
    EXPECT_EQ(data.leftStick.x, 0);
    EXPECT_EQ(data.analogButtons.l2, 255);
    EXPECT_NE(data.timestamp, 0u);

    EXPECT_EQ(ReadState()(handle, nullptr), PROSPERO_PAD_ERROR_INVALID_ARG);
    EXPECT_EQ(ReadState()(handle + 1, &data), PROSPERO_PAD_ERROR_INVALID_HANDLE);
}

// Only player 1's standard port is the controller: other ports read as disconnected.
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

TEST(DefaultBindingsTest, KeysPressButtonsAndSticks) {
    Input::DefaultBindings bindings;
    EXPECT_TRUE(bindings.KeyEvent(SDLK_N, true));
    EXPECT_FALSE(bindings.KeyEvent(SDLK_N, true));
    EXPECT_TRUE(bindings.KeyEvent(SDLK_RETURN, true));
    EXPECT_TRUE(bindings.KeyEvent(SDLK_LEFT, true));
    EXPECT_TRUE(bindings.KeyEvent(SDLK_A, true));
    EXPECT_TRUE(bindings.KeyEvent(SDLK_E, true));
    EXPECT_FALSE(bindings.KeyEvent(SDLK_F12, true));
    auto state = bindings.GetPadState();
    EXPECT_EQ(state.buttons,
              Bit(ProsperoPadButtonDataOffset::Cross) | Bit(ProsperoPadButtonDataOffset::Options) |
                  Bit(ProsperoPadButtonDataOffset::Left) | Bit(ProsperoPadButtonDataOffset::L2));
    EXPECT_EQ(state.axes[0], 0);
    EXPECT_EQ(state.axes[1], 128);
    EXPECT_EQ(state.axes[4], 255);

    // Both directions centre the stick.
    EXPECT_TRUE(bindings.KeyEvent(SDLK_D, true));
    EXPECT_EQ(bindings.GetPadState().axes[0], 128);
    EXPECT_TRUE(bindings.KeyEvent(SDLK_A, false));
    EXPECT_EQ(bindings.GetPadState().axes[0], 255);

    bindings.ReleaseAll();
    state = bindings.GetPadState();
    EXPECT_EQ(state.buttons, 0u);
    EXPECT_EQ(state.axes[0], 128);
    EXPECT_EQ(state.axes[4], 0);
}

TEST(DefaultBindingsTest, GamepadsPressButtonsSticksAndTriggers) {
    Input::DefaultBindings bindings;
    EXPECT_TRUE(bindings.PadButtonEvent(SDL_GAMEPAD_BUTTON_SOUTH, true));
    EXPECT_TRUE(bindings.PadButtonEvent(SDL_GAMEPAD_BUTTON_START, true));
    EXPECT_TRUE(bindings.PadAxisEvent(SDL_GAMEPAD_AXIS_LEFTX, -32768));
    EXPECT_TRUE(bindings.PadAxisEvent(SDL_GAMEPAD_AXIS_RIGHTY, 32767));
    EXPECT_TRUE(bindings.PadAxisEvent(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767));
    auto state = bindings.GetPadState();
    EXPECT_EQ(state.buttons, Bit(ProsperoPadButtonDataOffset::Cross) |
                                 Bit(ProsperoPadButtonDataOffset::Options) |
                                 Bit(ProsperoPadButtonDataOffset::R2));
    EXPECT_EQ(state.axes[0], 0);
    EXPECT_EQ(state.axes[3], 255);
    EXPECT_EQ(state.axes[5], 255);

    // A stick key wins over the gamepad's stick.
    bindings.KeyEvent(SDLK_D, true);
    EXPECT_EQ(bindings.GetPadState().axes[0], 255);

    EXPECT_TRUE(bindings.PadAxisEvent(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0));
    EXPECT_EQ(bindings.GetPadState().buttons & Bit(ProsperoPadButtonDataOffset::R2), 0u);
}
