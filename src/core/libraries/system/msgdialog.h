// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's msgdialog.h. Functions use PS5_SYSV_ABI. Reset, for a game
//               that ends.

#pragma once

#include "core/libraries/system/commondialog.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::MsgDialog {

struct DialogResult;
struct ProsperoParam;
enum class ProsperoMsgDialogProgressBarTarget : u32;

CommonDialog::Error PS5_SYSV_ABI sceMsgDialogClose();
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogGetResult(DialogResult* result);
CommonDialog::Status PS5_SYSV_ABI sceMsgDialogGetStatus();
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogInitialize();
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogOpen(const ProsperoParam* param);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogProgressBarInc(ProsperoMsgDialogProgressBarTarget,
                                                            u32 delta);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogProgressBarSetMsg(ProsperoMsgDialogProgressBarTarget,
                                                               const char* msg);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogProgressBarSetValue(ProsperoMsgDialogProgressBarTarget,
                                                                 u32 value);
CommonDialog::Error PS5_SYSV_ABI sceMsgDialogTerminate();
CommonDialog::Status PS5_SYSV_ABI sceMsgDialogUpdateStatus();

// No dialog is open or initialised, as before the game.
void Reset();

void RegisterLib(Core::Loader::SymbolsResolver* sym);
} // namespace Libraries::MsgDialog
