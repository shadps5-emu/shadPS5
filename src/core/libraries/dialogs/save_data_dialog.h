// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's savedatadialog.h and savedatadialog_ui.h: the functions, with the
//               PS5's structures, and what the dialog shows, apart from how it's drawn.

#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common/types.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/save_data/savedata.h"

namespace Libraries::SaveDataDialog {

enum class Mode : u32 {
    Invalid = 0,
    List = 1,
    UserMessage = 2,
    SystemMessage = 3,
    ErrorCode = 4,
    ProgressBar = 5,
    WizardList = 6,
    WizardConfirm = 7,
};

enum class Type : u32 {
    Invalid = 0,
    Save = 1,
    Load = 2,
    Delete = 3,
};

enum class ButtonId : u32 {
    Invalid = 0,
    Ok = 1,
    Yes = 1,
    No = 2,
};

enum class ButtonType : u32 {
    Ok = 0,
    YesNo = 1,
    None = 2,
    OkCancel = 3,
};

enum class UserMessageType : u32 {
    Normal = 0,
    Error = 1,
};

enum class FocusPos : u32 {
    ListHead = 0,
    ListTail = 1,
    DataHead = 2,
    DataTail = 3,
    DataLatest = 4,
    DataOldest = 5,
    DirName = 6,
};

enum class ItemStyle : u32 {
    TitleDateSizeSubtitle = 0,
    TitleSubtitleDateSize = 1,
    TitleDateSize = 2,
};

enum class SystemMessageType : u32 {
    NoData = 1,
    Confirm = 2,
    Overwrite = 3,
    NoSpace = 4,
    Progress = 5,
    FileCorrupted = 6,
    Finished = 7,
    NoSpaceContinuable = 8,
    TotalSizeExceeded = 14,
};

enum class ProgressSystemMessageType : u32 {
    Invalid = 0,
    Progress = 1,
    Restore = 2,
};

enum class OptionBack : u32 {
    Enable = 0,
    Disable = 1,
};

enum class ProgressBarTarget : u32 {
    Default = 0,
};

struct ProsperoSaveDataDialogNewItem {
    const char* title;
    const void* icon_buf;
    u64 icon_size;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDialogNewItem) == 0x38);

struct ProsperoSaveDataDialogItems {
    s32 user_id;
    s32 pad;
    const SaveData::ProsperoSaveDataTitleId* title_id;
    const SaveData::ProsperoSaveDataDirName* dir_names;
    u32 dir_names_num;
    s32 pad2;
    const ProsperoSaveDataDialogNewItem* new_item;
    FocusPos focus_pos;
    s32 pad3;
    const SaveData::ProsperoSaveDataDirName* focus_pos_dir_name;
    ItemStyle item_style;
    u8 reserved[36];
};
static_assert(sizeof(ProsperoSaveDataDialogItems) == 0x60);

struct ProsperoSaveDataDialogUserMessageParam {
    ButtonType button_type;
    UserMessageType msg_type;
    const char* msg;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDialogUserMessageParam) == 0x30);

struct ProsperoSaveDataDialogSystemMessageParam {
    SystemMessageType msg_type;
    s32 pad;
    u64 value; // the blocks that are missing, when there's no space
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDialogSystemMessageParam) == 0x30);

struct ProsperoSaveDataDialogErrorCodeParam {
    s32 error_code;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDialogErrorCodeParam) == 0x24);

struct ProsperoSaveDataDialogProgressBarParam {
    u32 bar_type;
    s32 pad;
    const char* msg;
    ProgressSystemMessageType msg_type;
    u8 reserved[28];
};
static_assert(sizeof(ProsperoSaveDataDialogProgressBarParam) == 0x30);

struct ProsperoSaveDataDialogOptionParam {
    OptionBack back;
    u32 flag;
    u8 reserved[28];
};
static_assert(sizeof(ProsperoSaveDataDialogOptionParam) == 0x24);

struct ProsperoSaveDataDialogParam {
    CommonDialog::BaseParam base_param;
    s32 size;
    Mode mode;
    Type disp_type;
    s32 pad;
    const void* anim_param;
    const ProsperoSaveDataDialogItems* items;
    const ProsperoSaveDataDialogUserMessageParam* user_msg_param;
    const ProsperoSaveDataDialogSystemMessageParam* sys_msg_param;
    const ProsperoSaveDataDialogErrorCodeParam* error_code_param;
    const ProsperoSaveDataDialogProgressBarParam* prog_bar_param;
    void* user_data;
    const ProsperoSaveDataDialogOptionParam* option_param;
    const void* wizard_param;
    u8 reserved[16];
};
static_assert(sizeof(ProsperoSaveDataDialogParam) == 0x98);

struct ProsperoSaveDataDialogResult {
    Mode mode;
    CommonDialog::Result result;
    ButtonId button_id;
    s32 pad;
    SaveData::ProsperoSaveDataDirName* dir_name;
    SaveData::ProsperoSaveDataParam* param;
    void* user_data;
    u8 reserved[32];
};
static_assert(sizeof(ProsperoSaveDataDialogResult) == 0x48);

CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogClose(const void* close_param);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogGetResult(ProsperoSaveDataDialogResult* result);
CommonDialog::Status PS5_SYSV_ABI sceSaveDataDialogGetStatus();
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogInitialize();
s32 PS5_SYSV_ABI sceSaveDataDialogIsReadyToDisplay();
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogOpen(const ProsperoSaveDataDialogParam* param);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogProgressBarInc(ProgressBarTarget target,
                                                                 u32 delta);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogProgressBarSetValue(ProgressBarTarget target,
                                                                      u32 rate);
CommonDialog::Error PS5_SYSV_ABI sceSaveDataDialogTerminate();
CommonDialog::Status PS5_SYSV_ABI sceSaveDataDialogUpdateStatus();

// A save to show, or the new one a game offers to make, which has no directory name.
struct Item {
    std::string dir_name;
    std::string title;
    std::string subtitle;
    std::string date;
    std::string size;
    std::vector<u8> icon; // a PNG, or nothing
    std::optional<SaveData::ProsperoSaveDataParam> param;
    bool is_corrupted = false;
};

struct Button {
    const char* label;
    ButtonId id;
    CommonDialog::Result result = CommonDialog::Result::OK;
};

// What the player sees. Only its progress changes while it's open.
struct Dialog {
    Mode mode;
    Type type;
    ItemStyle style = ItemStyle::TitleDateSizeSubtitle;
    void* user_data = nullptr;
    // All of them in a list, and the one it's about, if any, in the others.
    std::vector<Item> items;
    size_t focused_item = 0;
    // A list's.
    bool has_back = false;
    // The others'.
    std::string message;
    bool is_error = false;
    std::vector<Button> buttons;
    size_t focused_button = 0;
    std::atomic<u32> progress{0}; // up to 100
};

// The dialog that's open, or null.
std::shared_ptr<const Dialog> GetOpen();

// The player's answers. They do nothing if the dialog isn't the open one any more.
void Press(const Dialog& dialog, const Button& button);
void Choose(const Dialog& dialog, const Item& item);
void GoBack(const Dialog& dialog);

// No dialog is open or initialised, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::SaveDataDialog
