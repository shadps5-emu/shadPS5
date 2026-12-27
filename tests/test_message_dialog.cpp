// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <memory>
#include <string>
#include <utility>
#include <gtest/gtest.h>

#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/error_dialog.h"
#include "core/libraries/dialogs/error_dialog_ui.h"
#include "core/libraries/dialogs/message_dialog.h"
#include "core/libraries/dialogs/message_dialog_ui.h"
#include "core/user_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "imgui_text.h"

using namespace Libraries;
using namespace Libraries::MsgDialog;
using CommonDialog::Error;
using CommonDialog::Result;
using CommonDialog::Status;

namespace {

class MsgDialogTest : public ::testing::Test {
protected:
    void SetUp() override {
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
        Reset();
        CommonDialog::Reset();
    }

    void TearDown() override {
        Reset();
        CommonDialog::Reset();
        UserSettingsImpl::SetInstance(nullptr);
    }

    // The dialogs' window, which lets go of the gamepad as the test ends.
    struct Ui {
        MsgDialogUi window;
        ~Ui() {
            window.OnShutdown();
        }
    };

    static void Initialize() {
        ASSERT_EQ(CommonDialog::sceCommonDialogInitialize(), Error::OK);
        ASSERT_EQ(sceMsgDialogInitialize(), Error::OK);
    }

    // As the game's sceMsgDialogParamInitialize does.
    static void Init(Param& param, MsgDialogMode mode) {
        param = {};
        param.baseParam.magic = static_cast<u32>(reinterpret_cast<uintptr_t>(&param)) + 0xC0D1A109;
        param.baseParam.size = sizeof(CommonDialog::BaseParam);
        param.size = sizeof(Param);
        param.mode = mode;
    }

    static Error OpenUser(ButtonType buttons, const char* text, ButtonsParam* names = nullptr) {
        UserMessageParam user{};
        user.buttonType = buttons;
        user.msg = text;
        user.buttonsParam = names;
        Param param;
        Init(param, MsgDialogMode::USER_MSG);
        param.userMsgParam = &user;
        return sceMsgDialogOpen(&param);
    }

    static DialogResult GetResult() {
        DialogResult result{};
        EXPECT_EQ(sceMsgDialogGetResult(&result), Error::OK);
        return result;
    }
};

} // namespace

TEST_F(MsgDialogTest, States) {
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::NONE);
    EXPECT_EQ(sceMsgDialogInitialize(), Error::NOT_SYSTEM_INITIALIZED);
    EXPECT_EQ(sceMsgDialogClose(), Error::NOT_INITIALIZED);
    DialogResult early{};
    EXPECT_EQ(sceMsgDialogGetResult(&early), Error::NOT_INITIALIZED);
    EXPECT_EQ(CommonDialog::sceCommonDialogInitialize(), Error::OK);
    EXPECT_EQ(CommonDialog::sceCommonDialogInitialize(), Error::ALREADY_SYSTEM_INITIALIZED);
    EXPECT_EQ(OpenUser(ButtonType::OK, "early"), Error::NOT_INITIALIZED);
    EXPECT_FALSE(CommonDialog::sceCommonDialogIsUsed());
    EXPECT_EQ(sceMsgDialogInitialize(), Error::OK);
    EXPECT_TRUE(CommonDialog::sceCommonDialogIsUsed());
    EXPECT_EQ(sceMsgDialogInitialize(), Error::ALREADY_INITIALIZED);
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::INITIALIZED);
    EXPECT_EQ(sceMsgDialogClose(), Error::NOT_RUNNING);

    EXPECT_EQ(OpenUser(ButtonType::OK, "hello"), Error::OK);
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::RUNNING);
    DialogResult result{};
    EXPECT_EQ(sceMsgDialogGetResult(&result), Error::NOT_FINISHED);
    const auto dialog = GetOpenDialog();
    ASSERT_TRUE(dialog);
    EXPECT_EQ(dialog->msg, "hello");

    EXPECT_EQ(OpenUser(ButtonType::OK, "another"), Error::INVALID_STATE) << "one at a time";

    // An answer to another dialog does nothing.
    Answer(dialog->id + 1, ButtonId::OK);
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::RUNNING);
    Answer(dialog->id, ButtonId::OK);
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::FINISHED);
    EXPECT_EQ(sceMsgDialogGetResult(nullptr), Error::ARG_NULL);
    EXPECT_EQ(GetResult().buttonId, ButtonId::OK);
    EXPECT_EQ(GetResult().result, Result::OK);

    // Again, and closed by the game.
    EXPECT_EQ(OpenUser(ButtonType::NONE, "wait"), Error::OK);
    EXPECT_EQ(sceMsgDialogClose(), Error::OK);
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::FINISHED);
    EXPECT_EQ(GetResult().buttonId, ButtonId::INVALID);
    EXPECT_EQ(sceMsgDialogTerminate(), Error::OK);
    EXPECT_EQ(sceMsgDialogTerminate(), Error::NOT_INITIALIZED);
    EXPECT_FALSE(CommonDialog::sceCommonDialogIsUsed());
}

// The pads are the dialog's while it's open, and one is used at a time.
TEST_F(MsgDialogTest, TheCommonDialog) {
    ASSERT_EQ(CommonDialog::sceCommonDialogInitialize(), Error::OK);
    ASSERT_TRUE(CommonDialog::Use()) << "as the save data dialog does";
    EXPECT_EQ(sceMsgDialogInitialize(), Error::BUSY);
    CommonDialog::StopUsing();
    ASSERT_EQ(sceMsgDialogInitialize(), Error::OK);
    EXPECT_FALSE(CommonDialog::Use());
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_EQ(OpenUser(ButtonType::OK, nullptr), Error::PARAM_INVALID);
    EXPECT_FALSE(CommonDialog::IsOpen());

    ASSERT_EQ(OpenUser(ButtonType::OK, "one"), Error::OK);
    EXPECT_TRUE(CommonDialog::IsOpen());
    Answer(GetOpenDialog()->id, ButtonId::OK);
    EXPECT_FALSE(CommonDialog::IsOpen());
    ASSERT_EQ(OpenUser(ButtonType::OK, "two"), Error::OK);
    EXPECT_EQ(sceMsgDialogClose(), Error::OK);
    EXPECT_FALSE(CommonDialog::IsOpen());
    ASSERT_EQ(OpenUser(ButtonType::OK, "three"), Error::OK);
    EXPECT_EQ(sceMsgDialogTerminate(), Error::OK);
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_TRUE(CommonDialog::Use());
}

TEST_F(MsgDialogTest, TheWindowTakesTheGamepad) {
    using ImGui::Core::IsGamepadInputCaptured;
    Initialize();
    TestImGui::Session session;
    Ui owner;
    MsgDialogUi& ui = owner.window;
    const auto draw = [&] { ui.Draw(); };
    session.Frame(draw);
    EXPECT_FALSE(IsGamepadInputCaptured());
    ASSERT_EQ(OpenUser(ButtonType::NONE, "Wait"), Error::OK);
    session.Frame(draw);
    session.Frame(draw);
    EXPECT_TRUE(IsGamepadInputCaptured());
    EXPECT_EQ(sceMsgDialogClose(), Error::OK);
    EXPECT_TRUE(ui.ShouldKeepDrawing()) << "until it's gone";
    session.Frame(draw);
    EXPECT_FALSE(ui.ShouldKeepDrawing());
    EXPECT_FALSE(IsGamepadInputCaptured());

    // The emulator's window closes with one open.
    ASSERT_EQ(OpenUser(ButtonType::NONE, "Wait"), Error::OK);
    session.Frame(draw);
    ui.OnShutdown();
    EXPECT_FALSE(IsGamepadInputCaptured());
    ui.OnShutdown();
    EXPECT_FALSE(IsGamepadInputCaptured());
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::RUNNING) << "it isn't answered";
}

// The checks of the PS5's libSceMsgDialog.native.sprx.
TEST_F(MsgDialogTest, Params) {
    Initialize();
    EXPECT_EQ(sceMsgDialogOpen(nullptr), Error::ARG_NULL);
    UserMessageParam user{};
    user.msg = "text";
    ProgressBarParam bar{};
    bar.msg = "bar";
    SystemMessageParam system{};
    Param param;
    const auto open = [&](MsgDialogMode mode, auto change) {
        Init(param, mode);
        param.userMsgParam = mode == MsgDialogMode::USER_MSG ? &user : nullptr;
        param.progBarParam = mode == MsgDialogMode::PROGRESS_BAR ? &bar : nullptr;
        param.sysMsgParam = mode == MsgDialogMode::SYSTEM_MSG ? &system : nullptr;
        change();
        const Error error = sceMsgDialogOpen(&param);
        if (error == Error::OK) {
            EXPECT_EQ(sceMsgDialogClose(), Error::OK);
        }
        return error;
    };
    using enum MsgDialogMode;
    const auto as_is = [] {};
    for (const auto mode : {USER_MSG, PROGRESS_BAR, SYSTEM_MSG}) {
        EXPECT_EQ(open(mode, as_is), Error::OK);
        EXPECT_EQ(open(mode, [&] { param.size += 8; }), Error::PARAM_INVALID);
        EXPECT_EQ(open(mode, [&] { param.baseParam.size = 0; }), Error::PARAM_INVALID);
        EXPECT_EQ(open(mode, [&] { param.baseParam.magic++; }), Error::PARAM_INVALID);
        EXPECT_EQ(open(mode, [&] { param.reserved[39] = 1; }), Error::PARAM_INVALID);
        // Its own param, and no other.
        EXPECT_EQ(open(mode,
                       [&] {
                           param.userMsgParam = nullptr;
                           param.progBarParam = nullptr;
                           param.sysMsgParam = nullptr;
                       }),
                  Error::PARAM_INVALID);
        EXPECT_EQ(open(mode,
                       [&] {
                           param.userMsgParam = &user;
                           param.progBarParam = &bar;
                       }),
                  Error::PARAM_INVALID);
    }
    EXPECT_EQ(open(static_cast<MsgDialogMode>(9), as_is), Error::PARAM_INVALID);

    EXPECT_EQ(OpenUser(static_cast<ButtonType>(4), "none"), Error::PARAM_INVALID);
    EXPECT_EQ(OpenUser(ButtonType::OK, nullptr), Error::PARAM_INVALID);
    EXPECT_EQ(OpenUser(ButtonType::OK, std::string(MAX_MESSAGE, 'a').c_str()),
              Error::PARAM_INVALID);
    EXPECT_EQ(OpenUser(ButtonType::OK, std::string(MAX_MESSAGE - 1, 'a').c_str()), Error::OK);
    EXPECT_EQ(sceMsgDialogClose(), Error::OK);
    ButtonsParam names{"One", "Two", {}};
    EXPECT_EQ(OpenUser(ButtonType::OK, "names for no reason", &names), Error::PARAM_INVALID);
    EXPECT_EQ(OpenUser(ButtonType::TWO_BUTTONS, "no names"), Error::PARAM_INVALID);
    names.msg2 = "Two\nlines";
    EXPECT_EQ(OpenUser(ButtonType::TWO_BUTTONS, "lines", &names), Error::PARAM_INVALID);

    names.msg1 = "One\rline";
    names.msg2 = "Two";
    EXPECT_EQ(OpenUser(ButtonType::TWO_BUTTONS, "lines", &names), Error::PARAM_INVALID);

    // What's reserved is 0.
    EXPECT_EQ(open(USER_MSG, [&] { param.baseParam.reserved[35] = 1; }), Error::PARAM_INVALID);
    user.reserved[23] = 1;
    EXPECT_EQ(open(USER_MSG, as_is), Error::PARAM_INVALID);
    bar.reserved[63] = 1;
    EXPECT_EQ(open(PROGRESS_BAR, as_is), Error::PARAM_INVALID);
    bar.reserved[63] = 0;
    bar.barType = static_cast<ProgressBarType>(2);
    EXPECT_EQ(open(PROGRESS_BAR, as_is), Error::PARAM_INVALID);
    system.reserved[31] = 1;
    EXPECT_EQ(open(SYSTEM_MSG, as_is), Error::PARAM_INVALID);
    system.reserved[31] = 0;
    DialogResult result{};
    result.reserved[31] = 1;
    EXPECT_EQ(sceMsgDialogGetResult(&result), Error::PARAM_INVALID);

    // The PS5's system messages. Some are about a user, who has to be logged in.
    const auto* user_1 = UserManagement.GetUserByPlayerIndex(1);
    const auto* user_2 = UserManagement.GetUserByPlayerIndex(2);
    ASSERT_TRUE(user_1 && user_2);
    for (u32 type = 0; type <= 101; type++) {
        system.sysMsgType = static_cast<SystemMessageType>(type);
        const bool about_user = type == 6 || type == 7 || type == 100;
        const bool valid = type == 0 || type == 4 || about_user;
        EXPECT_EQ(open(SYSTEM_MSG, [&] { param.userId = user_1->user_id; }),
                  valid ? Error::OK : Error::PARAM_INVALID)
            << type;
        EXPECT_EQ(open(SYSTEM_MSG, [&] { param.userId = user_2->user_id; }),
                  valid && !about_user ? Error::OK : Error::PARAM_INVALID)
            << type;
    }
}

TEST_F(MsgDialogTest, ProgressBar) {
    Initialize();
    EXPECT_EQ(sceMsgDialogProgressBarInc(ProgressBarTarget::DEFAULT, 1), Error::NOT_RUNNING);
    ProgressBarParam bar{};
    bar.msg = "copying";
    Param param;
    Init(param, MsgDialogMode::PROGRESS_BAR);
    param.progBarParam = &bar;
    ASSERT_EQ(sceMsgDialogOpen(&param), Error::OK);
    EXPECT_EQ(sceMsgDialogProgressBarSetValue(ProgressBarTarget::DEFAULT, 40), Error::OK);
    EXPECT_EQ(sceMsgDialogProgressBarInc(ProgressBarTarget::DEFAULT, 2), Error::OK);
    EXPECT_EQ(sceMsgDialogProgressBarInc(static_cast<ProgressBarTarget>(1), 2),
              Error::PARAM_INVALID);
    EXPECT_EQ(sceMsgDialogProgressBarSetMsg(ProgressBarTarget::DEFAULT, "still"), Error::OK);
    TestImGui::Session session;
    Ui owner;
    MsgDialogUi& ui = owner.window;
    const auto text = session.Frame([&] { ui.Draw(); });
    EXPECT_NE(text.find("still"), std::string::npos) << text;
    EXPECT_NE(text.find("42%"), std::string::npos) << text;
    EXPECT_EQ(sceMsgDialogProgressBarSetMsg(ProgressBarTarget::DEFAULT,
                                            std::string(MAX_MESSAGE, 'a').c_str()),
              Error::PARAM_INVALID);
    EXPECT_EQ(GetOpenDialog()->msg, "still");
    EXPECT_EQ(sceMsgDialogProgressBarSetMsg(ProgressBarTarget::DEFAULT, nullptr), Error::OK);
    EXPECT_EQ(GetOpenDialog()->msg, "");
    EXPECT_EQ(sceMsgDialogProgressBarInc(ProgressBarTarget::DEFAULT, 90), Error::OK);
    EXPECT_EQ(GetOpenDialog()->progress, 100u);
    EXPECT_EQ(sceMsgDialogClose(), Error::OK);

    ASSERT_EQ(OpenUser(ButtonType::OK, "not a bar"), Error::OK);
    EXPECT_EQ(sceMsgDialogProgressBarInc(ProgressBarTarget::DEFAULT, 1), Error::NOT_SUPPORTED);
}

// The window is 500 by 300 in the middle of 1280 by 720, with its buttons at the bottom.
TEST_F(MsgDialogTest, TheWindowsButtons) {
    Initialize();
    TestImGui::Session session;
    Ui owner;
    MsgDialogUi& ui = owner.window;
    const auto draw = [&] { ui.Draw(); };
    const auto click = [&](ImVec2 pos) { session.Click(pos, draw); };
    constexpr float ButtonsY = 360.0f + 150.0f - 25.0f;
    EXPECT_FALSE(ui.ShouldKeepDrawing());
    EXPECT_EQ(session.Frame(draw).find("OK"), std::string::npos) << "no dialog";

    ASSERT_EQ(OpenUser(ButtonType::OK, "This game saves automatically."), Error::OK);
    EXPECT_TRUE(ui.ShouldKeepDrawing());
    const auto text = session.Frame(draw);
    EXPECT_NE(text.find("This game saves automatically."), std::string::npos) << text;
    EXPECT_NE(text.find("OK"), std::string::npos) << text;
    click({640.0f, 300.0f});
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::RUNNING) << "not on a button";
    click({640.0f, ButtonsY});
    EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::FINISHED);
    EXPECT_EQ(GetResult().buttonId, ButtonId::OK);
    session.Frame(draw);
    EXPECT_FALSE(ui.ShouldKeepDrawing());

    // The second button is at the left.
    ASSERT_EQ(OpenUser(ButtonType::YESNO, "Sure?"), Error::OK);
    session.Frame(draw);
    click({590.0f, ButtonsY});
    EXPECT_EQ(GetResult().buttonId, ButtonId::NO);
    ASSERT_EQ(OpenUser(ButtonType::YESNO, "Sure?"), Error::OK);
    session.Frame(draw);
    click({700.0f, ButtonsY});
    EXPECT_EQ(GetResult().buttonId, ButtonId::YES);
    ASSERT_EQ(OpenUser(ButtonType::OK_CANCEL, "Sure?"), Error::OK);
    session.Frame(draw);
    click({590.0f, ButtonsY});
    DialogResult cancelled{};
    EXPECT_EQ(static_cast<u32>(sceMsgDialogGetResult(&cancelled)), 1u) << "the result, as the PS5";
    EXPECT_EQ(cancelled.result, Result::USER_CANCELED);
    EXPECT_EQ(cancelled.buttonId, ButtonId::INVALID);

    ButtonsParam names{};
    names.msg1 = "Play";
    names.msg2 = "Leave";
    ASSERT_EQ(OpenUser(ButtonType::TWO_BUTTONS, "Choose", &names), Error::OK);
    const auto choice = session.Frame(draw);
    EXPECT_NE(choice.find("Play"), std::string::npos) << choice;
    EXPECT_NE(choice.find("Leave"), std::string::npos) << choice;
}

// The button a key presses if the player hasn't moved.
TEST_F(MsgDialogTest, TheFirstFocus) {
    Initialize();
    const auto press = [](MsgDialogUi& ui) {
        const auto draw = [&] { ui.Draw(); };
        TestImGui::Session session;
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        session.Frame(draw);
        session.Frame(draw);
        io.AddKeyEvent(ImGuiKey_Space, true);
        session.Frame(draw);
        io.AddKeyEvent(ImGuiKey_Space, false);
        session.Frame(draw);
        session.Frame(draw);
        DialogResult result{};
        sceMsgDialogGetResult(&result);
        return std::pair{result.result, result.buttonId};
    };
    using Answered = std::pair<Result, ButtonId>;
    Ui owner;
    MsgDialogUi& ui = owner.window;
    ASSERT_EQ(OpenUser(ButtonType::YESNO, "Sure?"), Error::OK);
    EXPECT_EQ(press(ui), (Answered{Result::OK, ButtonId::YES}));
    ASSERT_EQ(OpenUser(ButtonType::YESNO_FOCUS_NO, "Sure?"), Error::OK);
    EXPECT_EQ(press(ui), (Answered{Result::OK, ButtonId::NO}));
    ASSERT_EQ(OpenUser(ButtonType::OK_CANCEL_FOCUS_CANCEL, "Sure?"), Error::OK);
    EXPECT_EQ(press(ui), (Answered{Result::USER_CANCELED, ButtonId::INVALID}));

    // In another emulator window, with the same dialog.
    ASSERT_EQ(OpenUser(ButtonType::YESNO, "Sure?"), Error::OK);
    {
        TestImGui::Session session;
        session.Frame([&] { ui.Draw(); });
        ui.OnShutdown();
    }
    EXPECT_EQ(press(ui), (Answered{Result::OK, ButtonId::YES}));
}

// The keyboard and the pad press the focused button.
TEST_F(MsgDialogTest, KeysAnswer) {
    Initialize();
    Ui owner;
    MsgDialogUi& ui = owner.window;
    const auto draw = [&] { ui.Draw(); };
    for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown}) {
        TestImGui::Session session;
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        ASSERT_EQ(OpenUser(ButtonType::OK, "Press a key"), Error::OK);
        session.Frame(draw);
        session.Frame(draw);
        io.AddKeyEvent(key, true);
        session.Frame(draw);
        io.AddKeyEvent(key, false);
        session.Frame(draw);
        session.Frame(draw);
        EXPECT_EQ(sceMsgDialogUpdateStatus(), Status::FINISHED) << ImGui::GetKeyName(key);
        EXPECT_EQ(sceMsgDialogTerminate(), Error::OK);
        EXPECT_EQ(sceMsgDialogInitialize(), Error::OK);
    }
}

TEST(ErrorDialogTest, OpensAndIsDismissed) {
    using namespace Libraries::ErrorDialog;
    using Libraries::ErrorDialog::GetOpenDialog;
    Libraries::ErrorDialog::Reset();
    CommonDialog::Reset();
    Libraries::ErrorDialog::Param param{.size = sizeof(param),
                                        .error_code = static_cast<s32>(0x80020002)};
    EXPECT_EQ(sceErrorDialogUpdateStatus(), Status::NONE);
    EXPECT_EQ(sceErrorDialogOpen(&param), Error::INVALID_STATE);
    EXPECT_EQ(sceErrorDialogTerminate(), Error::NOT_INITIALIZED);
    EXPECT_EQ(sceErrorDialogInitialize(), Error::OK);
    EXPECT_EQ(sceErrorDialogInitialize(), Error::ALREADY_INITIALIZED);
    EXPECT_EQ(sceErrorDialogUpdateStatus(), Status::INITIALIZED);
    EXPECT_EQ(sceErrorDialogClose(), Error::NOT_RUNNING);
    EXPECT_EQ(sceErrorDialogOpen(nullptr), Error::ARG_NULL);
    param.size = 8;
    EXPECT_EQ(sceErrorDialogOpen(&param), Error::PARAM_INVALID);
    param.size = sizeof(param);

    TestImGui::Session session;
    ErrorDialogUi ui;
    const auto draw = [&] { ui.Draw(); };
    EXPECT_FALSE(ui.ShouldKeepDrawing());
    ASSERT_EQ(sceErrorDialogOpen(&param), Error::OK);
    EXPECT_EQ(sceErrorDialogOpen(&param), Error::INVALID_STATE) << "one at a time";
    EXPECT_TRUE(CommonDialog::IsOpen());
    const auto text = session.Frame(draw);
    EXPECT_NE(text.find("80020002"), std::string::npos) << text;
    EXPECT_TRUE(ImGui::Core::IsGamepadInputCaptured());
    session.Click({640.0f, 360.0f + 150.0f - 25.0f}, draw);
    EXPECT_EQ(sceErrorDialogUpdateStatus(), Status::FINISHED);
    EXPECT_FALSE(CommonDialog::IsOpen());
    session.Frame(draw);
    EXPECT_FALSE(ImGui::Core::IsGamepadInputCaptured());

    // Again, and ended by the game.
    ASSERT_EQ(sceErrorDialogOpen(&param), Error::OK);
    EXPECT_EQ(sceErrorDialogTerminate(), Error::OK);
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_EQ(sceErrorDialogGetStatus(), Status::NONE);
    EXPECT_FALSE(GetOpenDialog());
}
