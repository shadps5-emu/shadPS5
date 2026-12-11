// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's savedatadialog.h: the dialog's functions, with the PS5's
//               parameter and result, as libSceSaveDataDialog has them. No dialog is drawn
//               yet: an opened one finishes with OK. Functions use PS5_SYSV_ABI. Reset, for a
//               game that ends.

#pragma once

#include "common/types.h"
#include "core/libraries/system/commondialog.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::SaveData::Dialog {

struct ProsperoSaveDataDialogParam {
    CommonDialog::BaseParam baseParam;
    s32 size;
    s32 mode;
    s32 dispType;
    u32 pad0;
    void* animParam;
    const void* items;
    void* userMsgParam;
    void* sysMsgParam;
    void* errorCodeParam;
    void* progBarParam;
    void* userData;
    void* optionParam;
    void* wizardParam;
    u8 reserved[16];
};
static_assert(sizeof(ProsperoSaveDataDialogParam) == 0x98);

struct ProsperoSaveDataDialogItems {
    s32 userId;
    s32 pad0;
    const void* titleId;
    const char (*dirNames)[32];
    u32 dirNamesNum;
};

struct ProsperoSaveDataDialogResult {
    s32 mode;
    s32 result;
    s32 buttonId;
    u32 pad0;
    char (*dirName)[32];
    void* param;
    void* userData;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDialogResult) == 0x48);

// The OK button's ID.
constexpr s32 SAVE_DATA_DIALOG_BUTTON_ID_OK = 1;

CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogClose(const void* close_param);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogGetResult(ProsperoSaveDataDialogResult* result);
CommonDialog::Status PS5_SYSV_ABI sceSaveDataDialogGetStatus();
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogInitialize();
s32 PS5_SYSV_ABI sceSaveDataDialogIsReadyToDisplay();
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogOpen(const ProsperoSaveDataDialogParam* param);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogProgressBarInc(u32 target, u32 delta);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogProgressBarSetValue(u32 target, u32 rate);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogTerminate();
CommonDialog::Status PS5_SYSV_ABI sceSaveDataDialogUpdateStatus();

// No dialog is open or initialised, as before the game.
void Reset();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::SaveData::Dialog
