// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-27  From shadPS4's error_dialog.cpp. The state is under a lock, as the window is drawn
//               on the presenter's thread, and a param of another size is an error.

#include <mutex>

#include "common/logging/log.h"
#include "core/libraries/dialogs/error_dialog.h"
#include "core/libraries/libs.h"

namespace Libraries::ErrorDialog {

using CommonDialog::Error;
using CommonDialog::Status;

namespace {

std::mutex g_mutex;
Status g_status = Status::NONE;
Dialog g_dialog{};

// g_mutex is held.
void Finish() {
    g_status = Status::FINISHED;
    CommonDialog::SetOpen(false);
}

} // namespace

Error PS5_SYSV_ABI sceErrorDialogInitialize() {
    LOG_DEBUG(Lib_CommonDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::NONE) {
        return Error::ALREADY_INITIALIZED;
    }
    g_status = Status::INITIALIZED;
    return Error::OK;
}

Error PS5_SYSV_ABI sceErrorDialogOpen(const Param* param) {
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::INITIALIZED && g_status != Status::FINISHED) {
        LOG_ERROR(Lib_CommonDlg, "status = {}", static_cast<u32>(g_status));
        return Error::INVALID_STATE;
    }
    if (param == nullptr) {
        return Error::ARG_NULL;
    }
    if (param->size != sizeof(Param)) {
        LOG_ERROR(Lib_CommonDlg, "size = {:#x}", param->size);
        return Error::PARAM_INVALID;
    }
    g_dialog = {.id = g_dialog.id + 1, .error_code = static_cast<u32>(param->error_code)};
    LOG_ERROR(Lib_CommonDlg, "The game shows the error {:#x}", g_dialog.error_code);
    g_status = Status::RUNNING;
    CommonDialog::SetOpen(true);
    return Error::OK;
}

Error PS5_SYSV_ABI sceErrorDialogClose() {
    LOG_DEBUG(Lib_CommonDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::RUNNING) {
        return Error::NOT_RUNNING;
    }
    Finish();
    return Error::OK;
}

Error PS5_SYSV_ABI sceErrorDialogTerminate() {
    LOG_DEBUG(Lib_CommonDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::NOT_INITIALIZED;
    }
    if (g_status == Status::RUNNING) {
        Finish();
    }
    g_status = Status::NONE;
    return Error::OK;
}

Status PS5_SYSV_ABI sceErrorDialogGetStatus() {
    std::scoped_lock lock{g_mutex};
    return g_status;
}

Status PS5_SYSV_ABI sceErrorDialogUpdateStatus() {
    return sceErrorDialogGetStatus();
}

std::optional<Dialog> GetOpenDialog() {
    std::scoped_lock lock{g_mutex};
    return g_status == Status::RUNNING ? std::optional{g_dialog} : std::nullopt;
}

void Dismiss(u64 id) {
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::RUNNING && g_dialog.id == id) {
        Finish();
    }
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_status = Status::NONE;
}

void RegisterLib(HleModuleDefinition& module) {
    // TODO: sceErrorDialogOpenDetail and sceErrorDialogOpenWithReport.
    auto& lib = module.AddLibrary("libSceErrorDialog", 1, "libSceErrorDialog");
    lib.Export<&sceErrorDialogInitialize>("I88KChlynSs");
    lib.Export<&sceErrorDialogOpen>("M2ZF-ClLhgY");
    lib.Export<&sceErrorDialogClose>("ekXHb1kDBl0");
    lib.Export<&sceErrorDialogTerminate>("9XAxK2PMwk8");
    lib.Export<&sceErrorDialogGetStatus>("t2FvHRXzgqk");
    lib.Export<&sceErrorDialogUpdateStatus>("WWiGuh9XfgQ");
}

} // namespace Libraries::ErrorDialog
