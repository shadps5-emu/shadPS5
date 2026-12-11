// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's savedatadialog.cpp: initialising, the status, closing and
//               terminating, with the PS5's parameter and result as libSceSaveDataDialog has
//               them. No dialog is drawn yet: an opened one runs for one status update, as
//               games wait to see it run, then finishes with OK and the first item's directory
//               name. The progress bar functions check the state and do nothing else. Reset.

#include <cstring>
#include <mutex>
#include <string>

#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/save_data/savedatadialog.h"

namespace Libraries::SaveData::Dialog {

using CommonDialog::Error;
using CommonDialog::Result;
using CommonDialog::Status;

namespace {
std::mutex g_mutex;
Status g_status = Status::NONE;
bool g_running_seen = false;
s32 g_mode = 0;
void* g_user_data = nullptr;
std::string g_dir_name;
} // namespace

Error PS5_SYSV_ABI sceSaveDataDialogClose(const void* close_param) {
    LOG_DEBUG(Lib_SaveDataDialog, "close_param = {}", fmt::ptr(close_param));
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    g_status = Status::FINISHED;
    return Error::OK;
}

Error PS5_SYSV_ABI sceSaveDataDialogGetResult(ProsperoSaveDataDialogResult* result) {
    LOG_DEBUG(Lib_SaveDataDialog, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::FINISHED) {
        return Error::NOT_FINISHED;
    }
    if (result == nullptr) {
        return Error::ARG_NULL;
    }
    result->mode = g_mode;
    result->result = static_cast<s32>(Result::OK);
    result->buttonId = SAVE_DATA_DIALOG_BUTTON_ID_OK;
    result->userData = g_user_data;
    if (result->dirName != nullptr && !g_dir_name.empty()) {
        std::memset(*result->dirName, 0, sizeof(*result->dirName));
        std::memcpy(*result->dirName, g_dir_name.data(), g_dir_name.size());
    }
    return Error::OK;
}

Status PS5_SYSV_ABI sceSaveDataDialogGetStatus() {
    std::scoped_lock lock{g_mutex};
    LOG_TRACE(Lib_SaveDataDialog, "called status={}", magic_enum::enum_name(g_status));
    return g_status;
}

Error PS5_SYSV_ABI sceSaveDataDialogInitialize() {
    LOG_DEBUG(Lib_SaveDataDialog, "called");
    std::scoped_lock lock{g_mutex};
    if (!CommonDialog::g_isInitialized) {
        return Error::NOT_SYSTEM_INITIALIZED;
    }
    if (g_status != Status::NONE) {
        return Error::ALREADY_INITIALIZED;
    }
    if (CommonDialog::g_isUsed) {
        return Error::BUSY;
    }
    g_status = Status::INITIALIZED;
    CommonDialog::g_isUsed = true;

    return Error::OK;
}

s32 PS5_SYSV_ABI sceSaveDataDialogIsReadyToDisplay() {
    return 1;
}

Error PS5_SYSV_ABI sceSaveDataDialogOpen(const ProsperoSaveDataDialogParam* param) {
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::INITIALIZED && g_status != Status::FINISHED) {
        LOG_INFO(Lib_SaveDataDialog, "called without initialize");
        return Error::INVALID_STATE;
    }
    if (param == nullptr) {
        LOG_DEBUG(Lib_SaveDataDialog, "called param:(NULL)");
        return Error::ARG_NULL;
    }
    g_mode = param->mode;
    g_user_data = param->userData;
    g_dir_name.clear();
    const auto* items = static_cast<const ProsperoSaveDataDialogItems*>(param->items);
    if (items != nullptr && items->dirNames != nullptr) {
        for (u32 i = 0; i < items->dirNamesNum; i++) {
            const char* name = items->dirNames[i];
            if (name[0] != '\0') {
                g_dir_name.assign(name, strnlen(name, sizeof(items->dirNames[i])));
                break;
            }
        }
    }
    LOG_WARNING(Lib_SaveDataDialog,
                "Not drawn: mode = {}, display type = {}, directory = {}; it finishes with OK",
                param->mode, param->dispType, g_dir_name);
    g_status = Status::RUNNING;
    g_running_seen = false;
    return Error::OK;
}

Error PS5_SYSV_ABI sceSaveDataDialogProgressBarInc(u32 target, u32 delta) {
    LOG_DEBUG(Lib_SaveDataDialog, "target = {}, delta = {}", target, delta);
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    return target == 0 ? Error::OK : Error::PARAM_INVALID;
}

Error PS5_SYSV_ABI sceSaveDataDialogProgressBarSetValue(u32 target, u32 rate) {
    LOG_DEBUG(Lib_SaveDataDialog, "target = {}, rate = {}", target, rate);
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    return target == 0 ? Error::OK : Error::PARAM_INVALID;
}

Error PS5_SYSV_ABI sceSaveDataDialogTerminate() {
    LOG_DEBUG(Lib_SaveDataDialog, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    g_status = Status::NONE;
    CommonDialog::g_isUsed = false;
    return Error::OK;
}

Status PS5_SYSV_ABI sceSaveDataDialogUpdateStatus() {
    std::scoped_lock lock{g_mutex};
    LOG_TRACE(Lib_SaveDataDialog, "called status={}", magic_enum::enum_name(g_status));
    // Games wait to see the dialog running before it finishes.
    if (g_status == Status::RUNNING) {
        if (g_running_seen) {
            g_status = Status::FINISHED;
        }
        g_running_seen = true;
    }
    return g_status;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_status = Status::NONE;
    g_running_seen = false;
    g_mode = 0;
    g_user_data = nullptr;
    g_dir_name.clear();
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    for (const char* lib : {"libSceSaveDataDialog", "libSceSaveDataDialog.native"}) {
        LIB_FUNCTION("fH46Lag88XY", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogClose);
        LIB_FUNCTION("yEiJ-qqr6Cg", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogGetResult);
        LIB_FUNCTION("ERKzksauAJA", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogGetStatus);
        LIB_FUNCTION("s9e3+YpRnzw", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogInitialize);
        LIB_FUNCTION("en7gNVnh878", lib, 1, "libSceSaveDataDialog",
                     sceSaveDataDialogIsReadyToDisplay);
        LIB_FUNCTION("4tPhsP6FpDI", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogOpen);
        LIB_FUNCTION("V-uEeFKARJU", lib, 1, "libSceSaveDataDialog",
                     sceSaveDataDialogProgressBarInc);
        LIB_FUNCTION("hay1CfTmLyA", lib, 1, "libSceSaveDataDialog",
                     sceSaveDataDialogProgressBarSetValue);
        LIB_FUNCTION("YuH2FA7azqQ", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogTerminate);
        LIB_FUNCTION("KK3Bdg1RWK0", lib, 1, "libSceSaveDataDialog", sceSaveDataDialogUpdateStatus);
    }
}

} // namespace Libraries::SaveData::Dialog
