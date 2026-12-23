// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's msgdialog.cpp. The state is under a lock, as the window is drawn on
//               the presenter's thread. The message is logged, and a param that can't be shown
//               as an error.
//   2026-12-23  As the PS5's libSceMsgDialog.native.sprx: its library's name, its checks of the
//               params and their errors, the PS5's system messages, a bar that stops at 100, and
//               sceMsgDialogGetResult's return, which is the result.
//   2026-12-23  The PS5's system messages need a logged in user.
//   2026-12-23  The common dialog knows when it's open, and the pads are the dialog's then.

#include <algorithm>
#include <cstring>
#include <mutex>
#include <ranges>
#include <utility>

#include "common/logging/log.h"
#include "core/libraries/dialogs/message_dialog.h"
#include "core/libraries/libs.h"
#include "core/user_settings.h"

namespace Libraries::MsgDialog {

using CommonDialog::Error;
using CommonDialog::Result;
using CommonDialog::Status;

namespace {

std::mutex g_mutex;
Status g_status = Status::NONE;
Dialog g_dialog;
DialogResult g_result;
u64 g_last_id = 0;

bool IsValidButtonType(ButtonType type) {
    return type <= ButtonType::OK_CANCEL ||
           (type >= ButtonType::WAIT && type <= ButtonType::TWO_BUTTONS);
}

bool IsValidSystemMessage(SystemMessageType type) {
    switch (type) {
    case SystemMessageType::TRC_EMPTY_STORE:
    case SystemMessageType::CAMERA_NOT_CONNECTED:
    case SystemMessageType::PROSPERO_6:
    case SystemMessageType::PROSPERO_7:
    case SystemMessageType::PROSPERO_100:
        return true;
    }
    return false;
}

// The messages about a user are only for one who's logged in.
bool NeedsUser(SystemMessageType type) {
    return type == SystemMessageType::PROSPERO_6 || type == SystemMessageType::PROSPERO_7 ||
           type == SystemMessageType::PROSPERO_100;
}

bool IsLoggedIn(s32 user_id) {
    const auto users = UserManagement.GetLoggedInUsers();
    return std::ranges::any_of(
        users, [&](const User* user) { return user != nullptr && user->user_id == user_id; });
}

bool IsZero(const auto& reserved) {
    return std::ranges::all_of(reserved, [](auto byte) { return byte == 0; });
}

// The text ends before it reaches the size.
bool Fits(const char* text, size_t size) {
    return text == nullptr || std::memchr(text, 0, size) != nullptr;
}

bool IsButtonName(const char* text) {
    return text != nullptr && Fits(text, MAX_BUTTON_NAME) && std::strpbrk(text, "\r\n") == nullptr;
}

// As the module checks them: a mode has its own param and no other.
bool CopyParam(const Param& param, Dialog& dialog) {
    const auto& base = param.baseParam;
    const u32 magic = static_cast<u32>(reinterpret_cast<uintptr_t>(&param)) + PARAM_MAGIC;
    if (base.size != sizeof(CommonDialog::BaseParam) || base.magic != magic ||
        param.size != sizeof(Param) || !IsZero(base.reserved) || !IsZero(param.reserved)) {
        LOG_ERROR(Lib_MsgDlg, "size = {:#x}, base size = {:#x}, magic = {:#x}, expected {:#x}",
                  param.size, base.size, base.magic, magic);
        return false;
    }
    dialog.mode = param.mode;
    const auto* user = param.userMsgParam;
    const auto* bar = param.progBarParam;
    const auto* system = param.sysMsgParam;
    switch (param.mode) {
    case MsgDialogMode::USER_MSG: {
        if (!user || bar || system || !IsValidButtonType(user->buttonType) || !user->msg ||
            !Fits(user->msg, MAX_MESSAGE) || !IsZero(user->reserved)) {
            return false;
        }
        dialog.buttons = user->buttonType;
        dialog.msg = user->msg;
        const auto* names = user->buttonsParam;
        if (user->buttonType != ButtonType::TWO_BUTTONS) {
            return names == nullptr;
        }
        if (!names || !IsButtonName(names->msg1) || !IsButtonName(names->msg2)) {
            return false;
        }
        dialog.button1 = names->msg1;
        dialog.button2 = names->msg2;
        return true;
    }
    case MsgDialogMode::PROGRESS_BAR:
        if (!bar || user || system || bar->barType > ProgressBarType::PERCENTAGE_CANCEL ||
            !bar->msg || !Fits(bar->msg, MAX_MESSAGE) || !IsZero(bar->reserved)) {
            return false;
        }
        dialog.bar = bar->barType;
        dialog.msg = bar->msg;
        return true;
    case MsgDialogMode::SYSTEM_MSG:
        if (!system || user || bar || !IsValidSystemMessage(system->sysMsgType) ||
            !IsZero(system->reserved) ||
            (NeedsUser(system->sysMsgType) && !IsLoggedIn(param.userId))) {
            return false;
        }
        dialog.system = system->sysMsgType;
        return true;
    }
    return false;
}

// g_mutex is held.
void Finish(ButtonId button, Result result) {
    g_result.result = result;
    g_result.buttonId = button;
    g_status = Status::FINISHED;
    CommonDialog::SetOpen(false);
}

// The progress bar functions' checks. g_mutex is held.
Error CheckProgressBar(ProgressBarTarget target) {
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    if (g_dialog.mode != MsgDialogMode::PROGRESS_BAR) {
        return Error::NOT_SUPPORTED;
    }
    return target == ProgressBarTarget::DEFAULT ? Error::OK : Error::PARAM_INVALID;
}

} // namespace

Error PS5_SYSV_ABI sceMsgDialogClose() {
    LOG_DEBUG(Lib_MsgDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    Finish(ButtonId::INVALID, Result::OK);
    return Error::OK;
}

Error PS5_SYSV_ABI sceMsgDialogGetResult(DialogResult* result) {
    LOG_DEBUG(Lib_MsgDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (result == nullptr) {
        return Error::ARG_NULL;
    }
    if (!IsZero(result->reserved)) {
        return Error::PARAM_INVALID;
    }
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    if (g_status != Status::FINISHED) {
        return Error::NOT_FINISHED;
    }
    *result = g_result;
    // A cancelled dialog's is 1.
    return static_cast<Error>(g_result.result);
}

Status PS5_SYSV_ABI sceMsgDialogGetStatus() {
    std::scoped_lock lock{g_mutex};
    LOG_TRACE(Lib_MsgDlg, "status = {}", static_cast<u32>(g_status));
    return g_status;
}

Error PS5_SYSV_ABI sceMsgDialogInitialize() {
    LOG_DEBUG(Lib_MsgDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::NONE) {
        return Error::ALREADY_INITIALIZED;
    }
    if (!CommonDialog::IsInitialized()) {
        return Error::NOT_SYSTEM_INITIALIZED;
    }
    if (!CommonDialog::Use()) {
        return Error::BUSY;
    }
    g_status = Status::INITIALIZED;
    return Error::OK;
}

Error PS5_SYSV_ABI sceMsgDialogOpen(const Param* param) {
    std::scoped_lock lock{g_mutex};
    if (param == nullptr) {
        LOG_ERROR(Lib_MsgDlg, "param is null");
        return Error::ARG_NULL;
    }
    Dialog dialog;
    if (!CopyParam(*param, dialog)) {
        LOG_ERROR(Lib_MsgDlg, "Bad param for a dialog of mode {}", static_cast<u32>(param->mode));
        return Error::PARAM_INVALID;
    }
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    if (g_status == Status::RUNNING) {
        LOG_ERROR(Lib_MsgDlg, "A dialog is open already");
        return Error::INVALID_STATE;
    }
    LOG_INFO(Lib_MsgDlg, "mode = {}, buttons = {}, message = {}", static_cast<u32>(dialog.mode),
             static_cast<u32>(dialog.buttons), dialog.msg);
    dialog.id = ++g_last_id;
    g_dialog = std::move(dialog);
    g_result = {};
    g_status = Status::RUNNING;
    CommonDialog::SetOpen(true);
    return Error::OK;
}

Error PS5_SYSV_ABI sceMsgDialogProgressBarInc(ProgressBarTarget target, u32 delta) {
    LOG_DEBUG(Lib_MsgDlg, "delta = {}", delta);
    std::scoped_lock lock{g_mutex};
    const Error error = CheckProgressBar(target);
    if (error == Error::OK) {
        g_dialog.progress = std::min(g_dialog.progress + delta, 100u);
    }
    return error;
}

Error PS5_SYSV_ABI sceMsgDialogProgressBarSetMsg(ProgressBarTarget target, const char* msg) {
    LOG_DEBUG(Lib_MsgDlg, "called");
    std::scoped_lock lock{g_mutex};
    const Error error = CheckProgressBar(target);
    if (error == Error::OK) {
        if (!Fits(msg, MAX_MESSAGE)) {
            return Error::PARAM_INVALID;
        }
        g_dialog.msg = msg != nullptr ? msg : "";
    }
    return error;
}

Error PS5_SYSV_ABI sceMsgDialogProgressBarSetValue(ProgressBarTarget target, u32 value) {
    LOG_DEBUG(Lib_MsgDlg, "value = {}", value);
    std::scoped_lock lock{g_mutex};
    const Error error = CheckProgressBar(target);
    if (error == Error::OK) {
        g_dialog.progress = value;
    }
    return error;
}

Error PS5_SYSV_ABI sceMsgDialogTerminate() {
    LOG_DEBUG(Lib_MsgDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    g_status = Status::NONE;
    CommonDialog::SetOpen(false);
    CommonDialog::StopUsing();
    return Error::OK;
}

Status PS5_SYSV_ABI sceMsgDialogUpdateStatus() {
    return sceMsgDialogGetStatus();
}

std::optional<Dialog> GetOpenDialog() {
    std::scoped_lock lock{g_mutex};
    return g_status == Status::RUNNING ? std::optional{g_dialog} : std::nullopt;
}

bool IsDialogOpen() {
    std::scoped_lock lock{g_mutex};
    return g_status == Status::RUNNING;
}

void Answer(u64 id, ButtonId button, Result result) {
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::RUNNING && g_dialog.id == id) {
        LOG_INFO(Lib_MsgDlg, "button = {}, result = {}", static_cast<u32>(button),
                 static_cast<u32>(result));
        Finish(button, result);
    }
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_status = Status::NONE;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceMsgDialog.native", 1, "libSceMsgDialog");
    lib.Export<&sceMsgDialogClose>("HTrcDKlFKuM");
    lib.Export<&sceMsgDialogGetResult>("Lr8ovHH9l6A");
    lib.Export<&sceMsgDialogGetStatus>("CWVW78Qc3fI");
    lib.Export<&sceMsgDialogInitialize>("lDqxaY1UbEo");
    lib.Export<&sceMsgDialogOpen>("b06Hh0DPEaE");
    lib.Export<&sceMsgDialogProgressBarInc>("Gc5k1qcK4fs");
    lib.Export<&sceMsgDialogProgressBarSetMsg>("6H-71OdrpXM");
    lib.Export<&sceMsgDialogProgressBarSetValue>("wTpfglkmv34");
    lib.Export<&sceMsgDialogTerminate>("ePw-kqZmelo");
    lib.Export<&sceMsgDialogUpdateStatus>("6fIC3XKt2k0");
}

} // namespace Libraries::MsgDialog
