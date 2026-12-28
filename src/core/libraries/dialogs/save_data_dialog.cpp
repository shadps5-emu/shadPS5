// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's savedatadialog.cpp and savedatadialog_ui.cpp: the functions, the
//               messages and their buttons. The saves are the PS5's, and what's missing in the
//               parameter is an error instead of a crash. Without the answers of a firmware before
//               4.50. The wizards aren't supported.
//   2026-12-28  A save's date is in the console's time zone, by the settings.

#include <algorithm>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string_view>

#include <fmt/chrono.h>
#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/dialogs/save_data_dialog.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "core/libraries/save_data/savedata_error.h"

namespace Libraries::SaveDataDialog {

using CommonDialog::Error;
using CommonDialog::Result;
using CommonDialog::Status;

namespace {

constexpr u32 PROGRESS_MAX = 100;

constexpr Button OK{"OK", ButtonId::Ok};
constexpr Button YES{"Yes", ButtonId::Yes};
constexpr Button NO{"No", ButtonId::No};
constexpr Button CANCEL{"Cancel", ButtonId::Invalid, Result::USER_CANCELED};

struct Answer {
    Mode mode = Mode::Invalid;
    Result result = Result::OK;
    ButtonId button_id = ButtonId::Invalid;
    std::string dir_name;
    std::optional<SaveData::ProsperoSaveDataParam> param;
    void* user_data = nullptr;
};

std::mutex g_mutex;
Status g_status = Status::NONE;
// While it's running.
std::shared_ptr<Dialog> g_open;
Answer g_answer;

template <size_t N>
std::string FixedString(const char (&data)[N]) {
    return {data, std::find(data, data + N, '\0')};
}

std::string SizeText(u64 size) {
    constexpr u64 KB = 1024;
    if (size > KB * KB * KB) {
        return fmt::format("{:.2f} GB", static_cast<double>(size) / (KB * KB * KB));
    }
    if (size > KB * KB) {
        return fmt::format("{:.2f} MB", static_cast<double>(size) / (KB * KB));
    }
    return fmt::format("{:.2f} KB", static_cast<double>(size) / KB);
}

std::string DateText(s64 seconds) {
    // The console's local time, read as if it were UTC.
    const auto offsets = Kernel::GetLocalOffsets(seconds);
    const auto time = static_cast<std::time_t>(seconds + offsets.standard + offsets.dst);
    std::tm local{};
#ifdef _WIN32
    gmtime_s(&local, &time);
#else
    gmtime_r(&time, &local);
#endif
    return fmt::format("{:%d %b, %Y %H:%M}", local);
}

std::optional<Item> ReadItem(const ProsperoSaveDataDialogItems& items, const std::string& name) {
    const auto title_id =
        items.title_id != nullptr ? FixedString(items.title_id->data) : std::string{};
    auto save = SaveData::DescribeSave(items.user_id, title_id, name);
    if (!save) {
        return std::nullopt;
    }
    Item item;
    item.dir_name = name;
    item.title = FixedString(save->param.title);
    if (item.title.empty()) {
        item.title = name;
    }
    item.subtitle = FixedString(save->param.sub_title);
    item.date = DateText(save->param.mtime);
    item.size = SizeText(save->size);
    item.icon = std::move(save->icon);
    item.param = save->param;
    item.is_corrupted = save->is_broken;
    return item;
}

Item NewItem(const ProsperoSaveDataDialogNewItem& new_item) {
    Item item;
    item.title = new_item.title != nullptr ? new_item.title : "New Save";
    if (new_item.icon_buf != nullptr && new_item.icon_size != 0) {
        const auto* icon = static_cast<const u8*>(new_item.icon_buf);
        item.icon.assign(icon, icon + new_item.icon_size);
    } else if (auto icon = Common::Singleton<Core::FileSys::MntPoints>::Instance()->ReadFile(
                   "/app0/sce_sys/save_data.png")) {
        item.icon.assign(icon->begin(), icon->end());
    }
    return item;
}

// Where a list starts. saves are its items but the new one.
size_t FocusedItem(const ProsperoSaveDataDialogItems& items, const std::vector<Item>& list,
                   size_t first_save) {
    const auto begin = list.begin() + static_cast<std::ptrdiff_t>(first_save);
    const auto mtime = [](const Item& item) { return item.param->mtime; };
    auto found = list.end();
    switch (items.focus_pos) {
    case FocusPos::ListTail:
    case FocusPos::DataTail:
        return list.empty() ? 0 : list.size() - 1;
    case FocusPos::DataHead:
        found = begin;
        break;
    case FocusPos::DataLatest:
        found = std::ranges::max_element(begin, list.end(), {}, mtime);
        break;
    case FocusPos::DataOldest:
        found = std::ranges::min_element(begin, list.end(), {}, mtime);
        break;
    case FocusPos::DirName:
        if (items.focus_pos_dir_name != nullptr) {
            found = std::ranges::find(list, FixedString(items.focus_pos_dir_name->data),
                                      &Item::dir_name);
        }
        break;
    default:
        break;
    }
    return found != list.end() ? static_cast<size_t>(found - list.begin()) : 0;
}

void ReadItems(const ProsperoSaveDataDialogItems& items, Dialog& dialog) {
    if (dialog.type == Type::Save && items.new_item != nullptr) {
        dialog.items.push_back(NewItem(*items.new_item));
    }
    const size_t first_save = dialog.items.size();
    for (u32 i = 0; items.dir_names != nullptr && i < items.dir_names_num; i++) {
        if (auto item = ReadItem(items, FixedString(items.dir_names[i].data))) {
            dialog.items.push_back(*std::move(item));
        }
    }
    dialog.style = items.item_style;
    if (dialog.mode == Mode::List) {
        dialog.focused_item = FocusedItem(items, dialog.items, first_save);
    } else if (dialog.items.size() > first_save) {
        // The first save, before the new one.
        dialog.items = {std::move(dialog.items[first_save])};
    }
}

const char* ByType(Type type, const char* save, const char* load, const char* del) {
    return type == Type::Load ? load : type == Type::Delete ? del : save;
}

bool ReadUserMessage(const ProsperoSaveDataDialogUserMessageParam& param, Dialog& dialog) {
    dialog.message = param.msg != nullptr ? param.msg : "";
    dialog.is_error = param.msg_type == UserMessageType::Error;
    switch (param.button_type) {
    case ButtonType::Ok:
        dialog.buttons = {OK};
        return true;
    case ButtonType::YesNo:
        dialog.buttons = {YES, NO};
        dialog.focused_button = 1;
        return true;
    case ButtonType::None:
        return true;
    case ButtonType::OkCancel:
        dialog.buttons = {OK, CANCEL};
        return true;
    }
    return false;
}

bool ReadSystemMessage(const ProsperoSaveDataDialogSystemMessageParam& param, bool can_cancel,
                       Dialog& dialog) {
    dialog.buttons = {OK};
    switch (param.msg_type) {
    case SystemMessageType::NoData:
        dialog.message = "There is no saved data.";
        return true;
    case SystemMessageType::Confirm:
        dialog.message =
            ByType(dialog.type, "Do you want to save?", "Do you want to load this saved data?",
                   "Do you want to delete this saved data?");
        dialog.buttons = {YES, NO};
        dialog.focused_button = 1;
        return true;
    case SystemMessageType::Overwrite:
        dialog.message = "Do you want to overwrite the existing saved data?";
        dialog.buttons = {YES, NO};
        dialog.focused_button = 1;
        return true;
    case SystemMessageType::NoSpace:
        dialog.message = fmt::format("There is not enough space to save the data. To continue, {} "
                                     "of free space is required.",
                                     SizeText(param.value * SaveData::SAVE_DATA_BLOCK_SIZE));
        return true;
    case SystemMessageType::NoSpaceContinuable:
        dialog.message = fmt::format("There is not enough space to save the data. {} of free space "
                                     "is required.",
                                     SizeText(param.value * SaveData::SAVE_DATA_BLOCK_SIZE));
        return true;
    case SystemMessageType::Progress:
        dialog.message = ByType(dialog.type, "Saving...", "Loading...", "Deleting...");
        dialog.buttons.clear();
        if (can_cancel) {
            dialog.buttons = {CANCEL};
        }
        return true;
    case SystemMessageType::FileCorrupted:
        dialog.message = "The saved data is corrupted.";
        return true;
    case SystemMessageType::Finished:
        dialog.message =
            ByType(dialog.type, "Saved successfully.", "Loading complete.", "Deletion complete.");
        return true;
    case SystemMessageType::TotalSizeExceeded:
        dialog.message = "Cannot create more saved data.";
        return true;
    }
    return false;
}

void ReadErrorCode(const ProsperoSaveDataDialogErrorCodeParam& param, Dialog& dialog) {
    dialog.buttons = {OK};
    switch (param.error_code) {
    case PROSPERO_SAVE_DATA_ERROR_NOT_FOUND:
        dialog.message = "There is no saved data.";
        break;
    case PROSPERO_SAVE_DATA_ERROR_BROKEN:
        dialog.message = "The saved data is corrupted.";
        break;
    default:
        dialog.message =
            fmt::format("An error has occurred. ({:08X})", static_cast<u32>(param.error_code));
        break;
    }
}

void ReadProgressBar(const ProsperoSaveDataDialogProgressBarParam& param, Dialog& dialog) {
    if (param.msg != nullptr) {
        dialog.message = param.msg;
    } else if (param.msg_type == ProgressSystemMessageType::Progress) {
        dialog.message = ByType(dialog.type, "Saving...", "Loading...", "Deleting...");
    } else if (param.msg_type == ProgressSystemMessageType::Restore) {
        dialog.message = "Restoring saved data...";
    }
}

Error ReadParam(const ProsperoSaveDataDialogParam& param, Dialog& dialog) {
    if (param.size != sizeof(param) || param.base_param.size != sizeof(param.base_param)) {
        LOG_ERROR(Lib_SaveDataDlg, "size = {:#x}, base_param.size = {:#x}", param.size,
                  param.base_param.size);
        return Error::PARAM_INVALID;
    }
    dialog.mode = param.mode;
    dialog.type = param.disp_type;
    dialog.user_data = param.user_data;
    std::optional<bool> has_back;
    if (param.option_param != nullptr) {
        has_back = param.option_param->back == OptionBack::Enable;
    }

    bool valid = false;
    switch (param.mode) {
    case Mode::List:
        valid = param.items != nullptr;
        dialog.has_back = has_back.value_or(true);
        break;
    case Mode::UserMessage:
        valid = param.user_msg_param != nullptr && ReadUserMessage(*param.user_msg_param, dialog);
        break;
    case Mode::SystemMessage:
        valid = param.sys_msg_param != nullptr &&
                ReadSystemMessage(*param.sys_msg_param, has_back.value_or(false), dialog);
        break;
    case Mode::ErrorCode:
        valid = param.error_code_param != nullptr;
        if (valid) {
            ReadErrorCode(*param.error_code_param, dialog);
        }
        break;
    case Mode::ProgressBar:
        valid = param.prog_bar_param != nullptr;
        if (valid) {
            ReadProgressBar(*param.prog_bar_param, dialog);
        }
        break;
    case Mode::WizardList:
    case Mode::WizardConfirm:
        LOG_ERROR(Lib_SaveDataDlg, "The wizards aren't supported");
        return Error::NOT_SUPPORTED;
    default:
        break;
    }
    if (!valid) {
        LOG_ERROR(Lib_SaveDataDlg, "Bad parameters for the mode {}", static_cast<u32>(param.mode));
        return Error::PARAM_INVALID;
    }
    if (param.items != nullptr) {
        ReadItems(*param.items, dialog);
    }
    return Error::OK;
}

// Closes the dialog, with the answer so far as it is.
void Finish(ButtonId button_id, Result result) {
    g_answer.button_id = button_id;
    g_answer.result = result;
    LOG_INFO(Lib_SaveDataDlg, "result = {}, button = {}, dir_name = {}",
             magic_enum::enum_name(result), static_cast<u32>(button_id), g_answer.dir_name);
    g_status = Status::FINISHED;
    g_open.reset();
    CommonDialog::SetOpen(false);
}

Error SetProgress(ProgressBarTarget target, u32 value, bool add) {
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    if (g_open->mode != Mode::ProgressBar) {
        return Error::NOT_SUPPORTED;
    }
    if (target != ProgressBarTarget::Default) {
        return Error::PARAM_INVALID;
    }
    const u64 progress = u64{value} + (add ? g_open->progress.load() : 0);
    g_open->progress = static_cast<u32>(std::min<u64>(progress, PROGRESS_MAX));
    return Error::OK;
}

} // namespace

Error PS5_SYSV_ABI sceSaveDataDialogClose([[maybe_unused]] const void* close_param) {
    LOG_DEBUG(Lib_SaveDataDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    // No button was pressed.
    Finish(ButtonId::Invalid, Result::OK);
    return Error::OK;
}

Error PS5_SYSV_ABI sceSaveDataDialogGetResult(ProsperoSaveDataDialogResult* result) {
    LOG_DEBUG(Lib_SaveDataDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::FINISHED) {
        return Error::NOT_FINISHED;
    }
    if (result == nullptr) {
        return Error::ARG_NULL;
    }
    result->mode = g_answer.mode;
    result->result = g_answer.result;
    result->button_id = g_answer.button_id;
    if (result->dir_name != nullptr) {
        // It's from a name as long, or none.
        *result->dir_name = {};
        std::ranges::copy(g_answer.dir_name, result->dir_name->data);
    }
    if (result->param != nullptr && g_answer.param) {
        *result->param = *g_answer.param;
    }
    result->user_data = g_answer.user_data;
    return Error::OK;
}

Status PS5_SYSV_ABI sceSaveDataDialogGetStatus() {
    std::scoped_lock lock{g_mutex};
    LOG_TRACE(Lib_SaveDataDlg, "called status={}", magic_enum::enum_name(g_status));
    return g_status;
}

Error PS5_SYSV_ABI sceSaveDataDialogInitialize() {
    LOG_DEBUG(Lib_SaveDataDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (!CommonDialog::IsInitialized()) {
        return Error::NOT_SYSTEM_INITIALIZED;
    }
    if (g_status != Status::NONE) {
        return Error::ALREADY_INITIALIZED;
    }
    if (!CommonDialog::Use()) {
        return Error::BUSY;
    }
    g_status = Status::INITIALIZED;
    return Error::OK;
}

s32 PS5_SYSV_ABI sceSaveDataDialogIsReadyToDisplay() {
    return 1;
}

Error PS5_SYSV_ABI sceSaveDataDialogOpen(const ProsperoSaveDataDialogParam* param) {
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::INITIALIZED && g_status != Status::FINISHED) {
        LOG_INFO(Lib_SaveDataDlg, "called without initialize");
        return Error::INVALID_STATE;
    }
    if (param == nullptr) {
        LOG_ERROR(Lib_SaveDataDlg, "called param:(NULL)");
        return Error::ARG_NULL;
    }
    auto dialog = std::make_shared<Dialog>();
    if (const auto error = ReadParam(*param, *dialog); error != Error::OK) {
        return error;
    }
    LOG_INFO(Lib_SaveDataDlg, "mode = {}, type = {}, {} items: {}",
             magic_enum::enum_name(dialog->mode), magic_enum::enum_name(dialog->type),
             dialog->items.size(), dialog->message);
    g_answer = {.mode = dialog->mode, .dir_name = {}, .param = {}, .user_data = dialog->user_data};
    if (dialog->mode != Mode::List && !dialog->items.empty()) {
        g_answer.dir_name = dialog->items.front().dir_name;
    }
    g_open = std::move(dialog);
    g_status = Status::RUNNING;
    CommonDialog::SetOpen(true);
    return Error::OK;
}

Error PS5_SYSV_ABI sceSaveDataDialogProgressBarInc(ProgressBarTarget target, u32 delta) {
    LOG_DEBUG(Lib_SaveDataDlg, "target = {}, delta = {}", static_cast<u32>(target), delta);
    return SetProgress(target, delta, true);
}

Error PS5_SYSV_ABI sceSaveDataDialogProgressBarSetValue(ProgressBarTarget target, u32 rate) {
    LOG_DEBUG(Lib_SaveDataDlg, "target = {}, rate = {}", static_cast<u32>(target), rate);
    return SetProgress(target, rate, false);
}

Error PS5_SYSV_ABI sceSaveDataDialogTerminate() {
    LOG_DEBUG(Lib_SaveDataDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    g_status = Status::NONE;
    g_open.reset();
    CommonDialog::SetOpen(false);
    CommonDialog::StopUsing();
    return Error::OK;
}

Status PS5_SYSV_ABI sceSaveDataDialogUpdateStatus() {
    std::scoped_lock lock{g_mutex};
    LOG_TRACE(Lib_SaveDataDlg, "called status={}", magic_enum::enum_name(g_status));
    return g_status;
}

std::shared_ptr<const Dialog> GetOpen() {
    std::scoped_lock lock{g_mutex};
    return g_open;
}

void Press(const Dialog& dialog, const Button& button) {
    std::scoped_lock lock{g_mutex};
    if (g_open.get() == &dialog) {
        Finish(button.id, button.result);
    }
}

void Choose(const Dialog& dialog, const Item& item) {
    std::scoped_lock lock{g_mutex};
    if (g_open.get() == &dialog) {
        g_answer.dir_name = item.dir_name;
        g_answer.param = item.param;
        Finish(ButtonId::Invalid, Result::OK);
    }
}

void GoBack(const Dialog& dialog) {
    std::scoped_lock lock{g_mutex};
    if (g_open.get() == &dialog) {
        Finish(ButtonId::Invalid, Result::USER_CANCELED);
    }
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_status = Status::NONE;
    g_open.reset();
    g_answer = {};
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceSaveDataDialog.native", 1, "libSceSaveDataDialog");
    lib.Export<&sceSaveDataDialogClose>("fH46Lag88XY");
    lib.Export<&sceSaveDataDialogGetResult>("yEiJ-qqr6Cg");
    lib.Export<&sceSaveDataDialogGetStatus>("ERKzksauAJA");
    lib.Export<&sceSaveDataDialogInitialize>("s9e3+YpRnzw");
    lib.Export<&sceSaveDataDialogIsReadyToDisplay>("en7gNVnh878");
    lib.Export<&sceSaveDataDialogOpen>("4tPhsP6FpDI");
    lib.Export<&sceSaveDataDialogProgressBarInc>("V-uEeFKARJU");
    lib.Export<&sceSaveDataDialogProgressBarSetValue>("hay1CfTmLyA");
    lib.Export<&sceSaveDataDialogTerminate>("YuH2FA7azqQ");
    lib.Export<&sceSaveDataDialogUpdateStatus>("KK3Bdg1RWK0");
}

} // namespace Libraries::SaveDataDialog
