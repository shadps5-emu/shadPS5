// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's msgdialog.h and msgdialog_ui.h. The dialog is kept here and its
//               window, which the overlay draws, asks for it: programs without ImGui can link
//               this.

#pragma once

#include <array>
#include <optional>
#include <string>

#include "common/types.h"
#include "core/libraries/dialogs/common_dialog.h"

namespace Libraries::MsgDialog {

// A message's and a button's longest text, with its end.
constexpr size_t MAX_MESSAGE = 0x2000;
constexpr size_t MAX_BUTTON_NAME = 0x40;

// Added to a param's address, it's the param's magic.
constexpr u32 PARAM_MAGIC = 0xC0D1A109;

enum class MsgDialogMode : u32 {
    USER_MSG = 1,
    PROGRESS_BAR = 2,
    SYSTEM_MSG = 3,
};

enum class ButtonId : u32 {
    INVALID = 0,
    OK = 1,
    YES = 1,
    NO = 2,
    BUTTON1 = 1,
    BUTTON2 = 2,
};

enum class ButtonType : u32 {
    OK = 0,
    YESNO = 1,
    NONE = 2,
    OK_CANCEL = 3,
    WAIT = 5,
    WAIT_CANCEL = 6,
    YESNO_FOCUS_NO = 7,
    OK_CANCEL_FOCUS_CANCEL = 8,
    TWO_BUTTONS = 9,
};

enum class ProgressBarType : u32 {
    PERCENTAGE = 0,
    PERCENTAGE_CANCEL = 1,
};

enum class SystemMessageType : u32 {
    TRC_EMPTY_STORE = 0,
    CAMERA_NOT_CONNECTED = 4,
    // The PS5's, whose texts aren't known: they're about the param's user.
    PROSPERO_6 = 6,
    PROSPERO_7 = 7,
    PROSPERO_100 = 100,
};

enum class ProgressBarTarget : u32 {
    DEFAULT = 0,
};

struct ButtonsParam {
    const char* msg1{};
    const char* msg2{};
    std::array<char, 32> reserved{};
};

struct UserMessageParam {
    ButtonType buttonType{};
    s32 : 32;
    const char* msg{};
    ButtonsParam* buttonsParam{};
    std::array<char, 24> reserved{};
};

struct ProgressBarParam {
    ProgressBarType barType{};
    s32 : 32;
    const char* msg{};
    std::array<char, 64> reserved{};
};

struct SystemMessageParam {
    SystemMessageType sysMsgType{};
    std::array<char, 32> reserved{};
};
static_assert(sizeof(UserMessageParam) == 0x30);
static_assert(sizeof(ProgressBarParam) == 0x50);
static_assert(sizeof(SystemMessageParam) == 0x24);

struct Param {
    CommonDialog::BaseParam baseParam;
    std::size_t size;
    MsgDialogMode mode;
    s32 : 32;
    UserMessageParam* userMsgParam;
    ProgressBarParam* progBarParam;
    SystemMessageParam* sysMsgParam;
    s32 userId;
    std::array<char, 40> reserved;
    s32 : 32;
};
static_assert(sizeof(Param) == 0x88);

struct DialogResult {
    u32 mode{};
    CommonDialog::Result result{CommonDialog::Result::OK};
    ButtonId buttonId{ButtonId::INVALID};
    std::array<char, 32> reserved{};
};
static_assert(sizeof(DialogResult) == 0x2C);

CommonDialog::Error PS5_SYSV_ABI sceMsgDialogClose();
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogGetResult(DialogResult* result);
CommonDialog::Status PS5_SYSV_ABI sceMsgDialogGetStatus();
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogInitialize();
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogOpen(const Param* param);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogProgressBarInc(ProgressBarTarget target, u32 delta);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogProgressBarSetMsg(ProgressBarTarget target,
                                                               const char* msg);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogProgressBarSetValue(ProgressBarTarget target,
                                                                 u32 value);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogTerminate();
CommonDialog::Status PS5_SYSV_ABI sceMsgDialogUpdateStatus();

/// An open dialog, copied from what the game gave.
struct Dialog {
    u64 id{}; // a new one for each dialog
    MsgDialogMode mode{};
    std::string msg;
    ButtonType buttons{};
    std::string button1; // TWO_BUTTONS' texts
    std::string button2;
    ProgressBarType bar{};
    u32 progress{};
    SystemMessageType system{};
};

/// For the window that shows the dialog: the open one, and what the user answered. An answer to a
/// dialog that's no longer open does nothing.
std::optional<Dialog> GetOpenDialog();
bool IsDialogOpen();
void Answer(u64 id, ButtonId button, CommonDialog::Result result = CommonDialog::Result::OK);

/// Closes the last game's dialog.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::MsgDialog
