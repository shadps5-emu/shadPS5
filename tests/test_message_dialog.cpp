// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <initializer_list>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/error_dialog.h"
#include "core/libraries/dialogs/error_dialog_ui.h"
#include "core/libraries/dialogs/ime.h"
#include "core/libraries/dialogs/ime_dialog.h"
#include "core/libraries/dialogs/ime_dialog_ui.h"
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

// The keyboard dialog, whose namespace has names like the message dialog's.
namespace Dlg = Libraries::ImeDialog;

class ImeDialogTest : public ::testing::Test {
protected:
    void SetUp() override {
        Dlg::Reset();
        CommonDialog::Reset();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    }
    void TearDown() override {
        ui.OnShutdown();
        Dlg::Reset();
        CommonDialog::Reset();
    }

    void Open(const char16_t* text = u"", u32 max_length = 20) {
        buffer.fill(u'#');
        std::u16string start = text;
        std::ranges::copy(start, buffer.begin());
        buffer[start.size()] = u'\0';
        param.max_text_length = max_length;
        ASSERT_EQ(Dlg::sceImeDialogInit(&param, nullptr), Dlg::Error::OK);
        // The field gets the keyboard.
        Frame();
        Frame();
        Frame();
    }
    std::string Frame() {
        return session.Frame([&] { ui.Draw(); });
    }
    void Press(std::initializer_list<ImGuiKey> keys) {
        for (const auto key : keys) {
            ImGui::GetIO().AddKeyEvent(key, true);
            Frame();
            ImGui::GetIO().AddKeyEvent(key, false);
            Frame();
        }
        Frame();
    }
    void Type(const char* text) {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        Frame();
        Frame();
    }
    // The text the game has once the dialog has ended.
    std::u16string Result(Dlg::EndStatus expected = Dlg::EndStatus::OK) {
        EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::FINISHED);
        Dlg::DialogResult result{};
        EXPECT_EQ(Dlg::sceImeDialogGetResult(&result), Dlg::Error::OK);
        EXPECT_EQ(result.end_status, expected);
        EXPECT_EQ(Dlg::sceImeDialogTerm(), Dlg::Error::OK);
        EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::NONE);
        return buffer.data();
    }

    TestImGui::Session session;
    Dlg::ImeDialogUi ui;
    std::array<char16_t, Dlg::MAX_TEXT_LENGTH + 1> buffer{};
    Dlg::Param param{.user_id = 0x10000000,
                     .input_text_buffer = buffer.data(),
                     .placeholder = u"Your name",
                     .title = u"Name the hero"};
};

TEST_F(ImeDialogTest, States) {
    Dlg::DialogResult result{};
    EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::NONE);
    EXPECT_EQ(Dlg::sceImeDialogGetResult(&result), Dlg::Error::DIALOG_NOT_IN_USE);
    EXPECT_EQ(Dlg::sceImeDialogTerm(), Dlg::Error::DIALOG_NOT_IN_USE);
    EXPECT_EQ(Dlg::sceImeDialogAbort(), Dlg::Error::DIALOG_NOT_IN_USE);
    EXPECT_EQ(Dlg::sceImeDialogInit(nullptr, nullptr), Dlg::Error::INVALID_ADDRESS);
    const auto init_with = [&](auto change) {
        param.max_text_length = 20;
        auto changed = param;
        change(changed);
        return Dlg::sceImeDialogInit(&changed, nullptr);
    };
    EXPECT_EQ(init_with([](auto& p) { p.type = Dlg::Type{5}; }), Dlg::Error::INVALID_TYPE);
    EXPECT_EQ(init_with([](auto& p) { p.user_id = -1; }), Dlg::Error::INVALID_USER_ID);
    EXPECT_EQ(init_with([](auto& p) { p.max_text_length = 0; }),
              Dlg::Error::INVALID_MAX_TEXT_LENGTH);
    EXPECT_EQ(init_with([](auto& p) { p.max_text_length = 2049; }),
              Dlg::Error::INVALID_MAX_TEXT_LENGTH);
    EXPECT_EQ(init_with([](auto& p) { p.input_text_buffer = nullptr; }),
              Dlg::Error::INVALID_INPUT_TEXT_BUFFER);
    EXPECT_EQ(init_with([](auto& p) { p.option = 5; }), Dlg::Error::INVALID_PARAM);
    EXPECT_FALSE(ui.ShouldKeepDrawing());

    Open(u"Old");
    EXPECT_EQ(Dlg::sceImeDialogInit(&param, nullptr), Dlg::Error::BUSY);
    EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::RUNNING);
    EXPECT_EQ(Dlg::sceImeDialogGetResult(&result), Dlg::Error::DIALOG_NOT_FINISHED);
    EXPECT_EQ(Dlg::sceImeDialogTerm(), Dlg::Error::DIALOG_NOT_FINISHED);
    EXPECT_TRUE(CommonDialog::IsOpen());
    EXPECT_TRUE(ImGui::Core::IsGamepadInputCaptured());
    EXPECT_NE(Frame().find("Name the hero"), std::string::npos);
    u32 width = 0;
    u32 height = 0;
    EXPECT_EQ(Dlg::sceImeDialogGetPanelSize(&param, &width, &height), Dlg::Error::OK);
    EXPECT_EQ(width, 793u);
    EXPECT_EQ(height, 528u);
    Type("er");
    EXPECT_EQ(Dlg::sceImeDialogAbort(), Dlg::Error::OK);
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_EQ(Dlg::sceImeDialogAbort(), Dlg::Error::DIALOG_NOT_RUNNING);
    EXPECT_EQ(Result(Dlg::EndStatus::ABORTED), u"Old");
    Frame();
    EXPECT_FALSE(ImGui::Core::IsGamepadInputCaptured());

    Open();
    EXPECT_EQ(Dlg::sceImeDialogForceClose(), Dlg::Error::OK);
    EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::NONE);
    EXPECT_FALSE(CommonDialog::IsOpen());
}

TEST_F(ImeDialogTest, TheComputersKeyboard) {
    // What's there stays, and the caret is after it. Greek, and a surrogate pair in the old text.
    Open(u"A\U0001F600");
    Type("b \u03B1\u03B2");
    Press({ImGuiKey_Backspace, ImGuiKey_LeftArrow});
    Type("c");
    Press({ImGuiKey_Enter});
    EXPECT_EQ(Result(), u"A\U0001F600b c\u03B1");

    // Space and the letters don't press the window's keys, and escape leaves the text as it was.
    Open(u"Old");
    Press({ImGuiKey_Space});
    Type("x");
    EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::RUNNING);
    Press({ImGuiKey_Escape});
    EXPECT_EQ(Result(Dlg::EndStatus::USER_CANCELED), u"Old");

    // No more than there's room for.
    Open(u"", 4);
    Type("abcdefgh");
    Press({ImGuiKey_Enter});
    EXPECT_EQ(Result(), u"abcd");
    EXPECT_EQ(buffer[5], u'#');

    param.type = Dlg::Type::NUMBER;
    Open();
    Type("1a2 3");
    Press({ImGuiKey_Enter});
    EXPECT_EQ(Result(), u"123");

    // Enter is a new line in a text of more than one.
    param.type = Dlg::Type::DEFAULT;
    param.option = Dlg::OPTION_MULTILINE;
    Open();
    Type("a");
    Press({ImGuiKey_Enter});
    Type("b");
    EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::RUNNING);
    Press({ImGuiKey_GamepadStart});
    EXPECT_EQ(Result(), u"a\nb");
}

TEST_F(ImeDialogTest, TheGamepad) {
    // The first letter is a capital. From 1: down to Q, right to W; the next one is small.
    Open();
    Press({ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadFaceDown,
           ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceUp,
           ImGuiKey_GamepadL2, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceDown,
           ImGuiKey_GamepadFaceDown});
    // The one before the last goes.
    Press({ImGuiKey_GamepadL1, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadR1});
    Type("!");
    Press({ImGuiKey_GamepadStart});
    EXPECT_EQ(Result(), u"We Ee!");

    // Up from 1 is the last row, where the last key ends it.
    param.option = Dlg::OPTION_NO_AUTO_CAPITALIZATION;
    Open(u"", 2);
    Press({ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceDown,
           ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadFaceDown});
    EXPECT_EQ(Result(), u"11");

    Open(u"Old");
    Press({ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight});
    EXPECT_EQ(Result(Dlg::EndStatus::USER_CANCELED), u"Old");
}

// The button that made the game open the dialog is still down.
TEST_F(ImeDialogTest, HeldButtons) {
    for (const auto key : {ImGuiKey_Enter, ImGuiKey_GamepadFaceDown}) {
        ImGui::GetIO().AddKeyEvent(key, true);
        Open(u"Old");
        for (u32 frame = 0; frame < 120; frame++) {
            Frame();
        }
        EXPECT_EQ(Dlg::sceImeDialogGetStatus(), Dlg::Status::RUNNING);
        ImGui::GetIO().AddKeyEvent(key, false);
        Frame();
        Frame();
        Frame();
        Type("er");
        Press({ImGuiKey_Enter});
        EXPECT_EQ(Result(), u"Older");
    }
}

// A click on a key types it, and the field keeps the keyboard.
TEST_F(ImeDialogTest, TheMouse) {
    param.option = Dlg::OPTION_NO_AUTO_CAPITALIZATION;
    Open(u"x");
    ImVec2 min;
    ImVec2 max;
    session.Frame([&] {
        ui.Draw();
        const auto* window = ImGui::FindWindowByName("Keyboard##ImeDialog");
        ASSERT_NE(window, nullptr);
        min = window->WorkRect.Min;
        max = window->WorkRect.Max;
    });
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float letter = (max.x - min.x) / 10.0f;
    const float keys = max.y - line - 5.0f * 45.0f;
    const auto click = [&](float x, float key_row) {
        session.Click({min.x + letter * x, keys + key_row * 45.0f + 15.0f}, [&] { ui.Draw(); });
        Frame();
    };
    click(2.5f, 0.0f); // 3
    click(0.5f, 1.0f); // q
    Type("y");
    click(5.0f, 4.0f); // the space bar
    click(9.5f, 4.0f); // done
    EXPECT_EQ(Result(), u"x3qy ");
}

static s32 PS5_SYSV_ABI FilterDigits(char16_t* out_text, u32* out_length, const char16_t* text,
                                     u32 length) {
    // It may ask for the status.
    EXPECT_TRUE(Dlg::sceImeDialogGetStatus() != Dlg::Status::NONE || Libraries::Ime::IsOpen());
    u32 count = 0;
    for (u32 i = 0; i < length; i++) {
        if (text[i] < u'0' || text[i] > u'9') {
            out_text[count++] = text[i];
        }
    }
    *out_length = count;
    return 0;
}

TEST_F(ImeDialogTest, TheGamesFilter) {
    param.filter = FilterDigits;
    Open(u"a1");
    Type("2b");
    Press({ImGuiKey_Enter});
    EXPECT_EQ(Result(), u"ab");
}

// A game that draws its own text field, and only knows the text from libSceIme's events.
class ImeTest : public ImeDialogTest {
protected:
    void SetUp() override {
        ImeDialogTest::SetUp();
        Libraries::Ime::Reset();
        Libraries::Ime::sceImeParamInit(&ime_param);
        ime_param.user_id = 0x10000000;
        ime_param.max_text_length = 20;
        ime_param.input_text_buffer = buffer.data();
        ime_param.posx = 960.0f;
        ime_param.posy = 1000.0f;
        ime_param.horizontal_alignment = 1;
        ime_param.vertical_alignment = 2;
        ime_param.work = work.data();
        ime_param.arg = this;
        ime_param.handler = Handle;
    }
    void TearDown() override {
        Libraries::Ime::Reset();
        ImeDialogTest::TearDown();
    }

    static void PS5_SYSV_ABI Handle(void* arg, const Libraries::Ime::Event* event) {
        using namespace Libraries::Ime;
        auto& game = *static_cast<ImeTest*>(arg);
        switch (event->id) {
        case EventId::UPDATE_TEXT: {
            const auto& edit = event->param.text;
            EXPECT_EQ(edit.str, game.buffer.data());
            EXPECT_EQ(edit.area_num, 1u);
            game.text = edit.str;
            game.caret = edit.caret_index;
            game.log += "t" + std::to_string(edit.text_area[0].index) +
                        (edit.text_area[0].length < 0 ? "" : "+") +
                        std::to_string(edit.text_area[0].length) + " ";
            if (game.echoes) {
                EXPECT_EQ(sceImeSetText(game.text.c_str(), static_cast<u32>(game.text.size())),
                          Libraries::Ime::Error::OK);
            }
            break;
        }
        case EventId::UPDATE_CARET: {
            const bool is_left = event->param.caret_move == CaretMove::LEFT;
            game.log += is_left ? "< " : "> ";
            const Caret moved{0.0f, 0.0f, 20, is_left ? game.caret - 1 : game.caret + 1};
            EXPECT_EQ(sceImeSetCaret(&moved), Libraries::Ime::Error::OK);
            break;
        }
        case EventId::PRESS_ENTER:
            game.log += "enter ";
            if (game.closes) {
                EXPECT_EQ(sceImeClose(), Libraries::Ime::Error::OK);
            }
            break;
        case EventId::PRESS_CLOSE:
            game.log += "close ";
            break;
        case EventId::OPEN:
            EXPECT_EQ(event->param.rect.width, 793u);
            game.log += "open ";
            break;
        case EventId::KEYBOARD_OPEN:
            game.log += "keyboard ";
            break;
        }
    }

    void OpenIme(const char16_t* start = u"") {
        text = start;
        caret = static_cast<u32>(text.size());
        std::ranges::copy(text, buffer.begin());
        buffer[text.size()] = u'\0';
        ASSERT_EQ(Libraries::Ime::sceImeOpen(&ime_param, nullptr), Libraries::Ime::Error::OK);
        Frame();
        Frame();
        Frame();
        EXPECT_EQ(Update(), "open ");
    }
    std::string Update() {
        log.clear();
        EXPECT_EQ(Libraries::Ime::sceImeUpdate(Handle), Libraries::Ime::Error::OK);
        return log;
    }

    Libraries::Ime::Param ime_param{};
    std::array<u32, 0x1400> work{};
    std::u16string text; // what the game draws
    u32 caret = 0;
    std::string log;
    bool closes = false;
    bool echoes = false;
};

TEST_F(ImeTest, TellsTheGame) {
    using namespace Libraries::Ime;
    using Error = Libraries::Ime::Error;
    EXPECT_EQ(sceImeUpdate(Handle), Error::NOT_OPENED);
    EXPECT_EQ(sceImeClose(), Error::NOT_OPENED);
    OpenIme(u"ab");
    EXPECT_EQ(sceImeOpen(&ime_param, nullptr), Error::BUSY);
    EXPECT_TRUE(CommonDialog::IsOpen());
    EXPECT_EQ(Update(), "");

    // Typed at the end, in the middle, and deleted.
    Type("cd");
    EXPECT_EQ(Update(), "t2+2 ");
    EXPECT_EQ(text, u"abcd");
    EXPECT_EQ(caret, 4u);
    Press({ImGuiKey_LeftArrow, ImGuiKey_GamepadL1, ImGuiKey_LeftArrow});
    // The game's sceImeSetCaret has it told of the text again.
    EXPECT_EQ(Update(), "< t0+0 < t0+0 < t0+0 ");
    EXPECT_EQ(caret, 1u);
    Type("x");
    EXPECT_EQ(Update(), "t1+1 ");
    EXPECT_EQ(text, u"axbcd");
    EXPECT_EQ(caret, 2u);
    Press({ImGuiKey_Backspace, ImGuiKey_Backspace, ImGuiKey_RightArrow});
    EXPECT_EQ(Update(), "t0-2 ");
    EXPECT_EQ(text, u"bcd");
    EXPECT_EQ(caret, 1u);

    // Enter comes after what was typed before it, and leaves the window open for more.
    Type("y");
    Press({ImGuiKey_Enter});
    EXPECT_EQ(Update(), "t1+1 enter ");
    EXPECT_EQ(text, u"bycd");
    Frame();
    Type("z");
    EXPECT_EQ(Update(), "t2+1 ");
    EXPECT_EQ(text, u"byzcd");

    // So does escape, with the text as it is.
    Press({ImGuiKey_Escape});
    EXPECT_EQ(Update(), "close ");
    Frame();
    Type("1");
    Press({ImGuiKey_GamepadFaceRight});
    EXPECT_EQ(Update(), "t3+1 close ");
    EXPECT_EQ(text, u"byz1cd");

    closes = true;
    Press({ImGuiKey_GamepadStart});
    EXPECT_EQ(Update(), "enter ");
    EXPECT_FALSE(IsOpen());
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_EQ(sceImeUpdate(Handle), Error::NOT_OPENED);
    Frame();
    EXPECT_FALSE(ImGui::Core::IsGamepadInputCaptured());
}

TEST_F(ImeTest, TheGameChangesIt) {
    using namespace Libraries::Ime;
    using Error = Libraries::Ime::Error;
    OpenIme(u"old");
    EXPECT_EQ(sceImeSetText(u"new text", 3), Error::OK);
    EXPECT_STREQ(ImeDialog::ToUtf8(buffer.data()).c_str(), "new");
    EXPECT_EQ(Update(), "");
    Frame();
    Type("er");
    EXPECT_EQ(Update(), "t3+2 ");
    EXPECT_EQ(text, u"newer");

    const Caret start{0.0f, 0.0f, 20, 0};
    const Caret beyond{0.0f, 0.0f, 20, 6};
    EXPECT_EQ(sceImeSetCaret(&beyond), Error::INVALID_PARAM);
    EXPECT_EQ(sceImeSetCaret(&start), Error::OK);
    Frame();
    Type("a ");
    EXPECT_EQ(Update(), "t0+2 ");
    EXPECT_EQ(text, u"a newer");
    EXPECT_EQ(caret, 2u);
    EXPECT_EQ(sceImeSetText(u"", 0), Error::OK);
    Frame();
    EXPECT_EQ(Update(), "");

    // A game that sets the text it's told of, while the user types on.
    echoes = true;
    for (const char* letter : {"a", "b", "c", "d"}) {
        Type(letter);
        Update();
        EXPECT_EQ(Update(), "");
    }
    EXPECT_EQ(text, u"abcd");
    echoes = false;

    // One that filters it.
    EXPECT_EQ(sceImeClose(), Error::OK);
    ime_param.filter = FilterDigits;
    OpenIme(u"a");
    Type("1b2");
    EXPECT_EQ(Update(), "t1+1 ");
    EXPECT_EQ(text, u"ab");
    Frame();
    Type("c");
    EXPECT_EQ(Update(), "t2+1 ");
    EXPECT_EQ(text, u"abc");
}

// Where the game has it, but all of it on the screen.
TEST_F(ImeTest, TheWindowsPlace) {
    const auto place = [&](float x, float y, u32 horizontal, u32 vertical) {
        ime_param.posx = x;
        ime_param.posy = y;
        ime_param.horizontal_alignment = horizontal;
        ime_param.vertical_alignment = vertical;
        OpenIme();
        ImVec2 min;
        ImVec2 max;
        session.Frame([&] {
            ui.Draw();
            const auto* window = ImGui::FindWindowByName("Keyboard##ImeDialog");
            min = window->Pos;
            max = window->Pos + window->Size;
        });
        EXPECT_EQ(Libraries::Ime::sceImeClose(), Libraries::Ime::Error::OK);
        Frame();
        return std::pair{min, max};
    };
    // The middle of its bottom, in the game's 1080p.
    auto [min, max] = place(960.0f, 900.0f, 1, 2);
    EXPECT_NEAR((min.x + max.x) / 2.0f, 640.0f, 1.0f);
    EXPECT_NEAR(max.y, 600.0f, 1.0f);
    std::tie(min, max) = place(1900.0f, 1070.0f, 0, 0);
    EXPECT_NEAR(max.x, 1280.0f, 1.0f);
    EXPECT_NEAR(max.y, 720.0f, 1.0f);
    std::tie(min, max) = place(0.0f, 0.0f, 2, 2);
    EXPECT_NEAR(min.x, 0.0f, 1.0f);
    EXPECT_NEAR(min.y, 0.0f, 1.0f);
}

// There's one window for the two libraries, and no keyboard.
TEST_F(ImeTest, WithTheOthers) {
    using namespace Libraries::Ime;
    using Error = Libraries::Ime::Error;
    OpenIme();
    param.max_text_length = 20;
    EXPECT_EQ(ImeDialog::sceImeDialogInit(&param, nullptr), ImeDialog::Error::NOT_ACTIVE);
    EXPECT_EQ(sceImeClose(), Error::OK);
    Open(u"x");
    EXPECT_EQ(sceImeOpen(&ime_param, nullptr), Error::NOT_ACTIVE);
    Type("y");
    Press({ImGuiKey_Enter});
    EXPECT_EQ(Result(), u"xy");
    OpenIme();
    EXPECT_EQ(sceImeClose(), Error::OK);

    KeyboardParam keyboard{.arg = this, .handler = Handle};
    EXPECT_EQ(sceImeKeyboardUpdate(Handle), Error::NOT_OPENED);
    EXPECT_EQ(sceImeKeyboardOpen(0x10000000, &keyboard), Error::OK);
    EXPECT_EQ(sceImeKeyboardOpen(0x10000000, &keyboard), Error::BUSY);
    EXPECT_EQ(Update(), "keyboard ");
    EXPECT_EQ(Update(), "");
    ResourceIds ids{};
    EXPECT_EQ(sceImeKeyboardGetResourceId(0x10000000, &ids), Error::OK);
    EXPECT_EQ(ids.resource_id[0], 0u);
    EXPECT_EQ(sceImeKeyboardGetInfo(1, &ids), Error::NO_RESOURCE_ID);
    EXPECT_EQ(sceImeKeyboardClose(0x10000000), Error::OK);

    const auto open_with = [&](auto change) {
        auto changed = ime_param;
        change(changed);
        return sceImeOpen(&changed, nullptr);
    };
    EXPECT_EQ(open_with([](auto& p) { p.user_id = -1; }), Error::INVALID_USER_ID);
    EXPECT_EQ(open_with([](auto& p) { p.handler = nullptr; }), Error::INVALID_HANDLER);
    EXPECT_EQ(open_with([](auto& p) { p.posx = 1920.0f; }), Error::INVALID_POSX);
    EXPECT_EQ(open_with([](auto& p) { p.posy = -1.0f; }), Error::INVALID_POSY);
    EXPECT_EQ(open_with([](auto& p) { p.vertical_alignment = 3; }),
              Error::INVALID_VERTICAL_ALIGNMENT);
    EXPECT_FALSE(CommonDialog::IsOpen());
}
