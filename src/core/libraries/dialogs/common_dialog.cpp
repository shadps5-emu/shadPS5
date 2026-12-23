// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's commondialog.cpp: sceCommonDialogInitialize. Reset.
//   2026-12-23  sceCommonDialogIsUsed, and which dialog is used and open.

#include <atomic>

#include "common/logging/log.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/libs.h"

namespace Libraries::CommonDialog {

static std::atomic<bool> g_is_initialized{false};
static std::atomic<bool> g_is_used{false};
static std::atomic<bool> g_is_open{false};

Error PS5_SYSV_ABI sceCommonDialogInitialize() {
    if (g_is_initialized.exchange(true)) {
        LOG_INFO(Lib_CommonDlg, "already initialized");
        return Error::ALREADY_SYSTEM_INITIALIZED;
    }
    LOG_INFO(Lib_CommonDlg, "initialized");
    return Error::OK;
}

bool PS5_SYSV_ABI sceCommonDialogIsUsed() {
    return g_is_used;
}

bool IsInitialized() {
    return g_is_initialized;
}

bool Use() {
    return !g_is_used.exchange(true);
}

void StopUsing() {
    g_is_used = false;
}

void SetOpen(bool is_open) {
    g_is_open = is_open;
}

bool IsOpen() {
    return g_is_open;
}

void Reset() {
    g_is_initialized = false;
    g_is_used = false;
    g_is_open = false;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceCommonDialog", 1, "libSceCommonDialog");
    lib.Export<&sceCommonDialogInitialize>("uoUpLGNkygk");
    lib.Export<&sceCommonDialogIsUsed>("BQ3tey0JmQM");
}

} // namespace Libraries::CommonDialog
