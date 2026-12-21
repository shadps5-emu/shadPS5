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
#include "core/libraries/user_service/user_service_error.h"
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

    Input::PadInputState held;
    held.buttons = Bit(ProsperoPadButtonDataOffset::Cross);
    held.axes[0] = 0;
    held.axes[4] = 255;
    Input::SetDeviceState(Input::HOST_INPUT_CONTROLLER_ID, held);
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

// ---- Players: which user each controller is ----

namespace {

using Input::DeviceInfo;
using Input::PadInputState;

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

    PadInputState cross;
    cross.buttons = Bit(ProsperoPadButtonDataOffset::Cross);
    Input::SetDeviceState(Pad1, cross);
    EXPECT_EQ(Buttons(2), Bit(ProsperoPadButtonDataOffset::Cross));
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

    PadInputState keys;
    keys.buttons = Bit(ProsperoPadButtonDataOffset::Square);
    keys.axes[0] = 0; // left stick all the way left
    Input::SetDeviceState(Input::HOST_INPUT_CONTROLLER_ID, keys);
    PadInputState pad;
    pad.buttons = Bit(ProsperoPadButtonDataOffset::Cross);
    pad.axes[0] = 140;
    pad.axes[1] = 250;
    Input::SetDeviceState(Pad1, pad);

    Input::ControllerState state;
    bool connected = false;
    int count = 0;
    Input::GetController(1)->ReadState(&state, &connected, &count);
    EXPECT_EQ(state.buttons,
              Bit(ProsperoPadButtonDataOffset::Square) | Bit(ProsperoPadButtonDataOffset::Cross));
    EXPECT_EQ(state.axes[0], 0) << "the stick pushed further";
    EXPECT_EQ(state.axes[1], 250);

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
