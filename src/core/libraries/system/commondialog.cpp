// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's commondialog.cpp: sceCommonDialogInitialize and
//               sceCommonDialogIsUsed, without the CommonDialogUtil stubs. Reset.

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/system/commondialog.h"

namespace Libraries::CommonDialog {

bool g_isInitialized = false;
bool g_isUsed = false;

Error PS5_SYSV_ABI sceCommonDialogInitialize() {
    if (g_isInitialized) {
        LOG_INFO(Lib_CommonDlg, "already initialized");
        return Error::ALREADY_SYSTEM_INITIALIZED;
    }
    LOG_DEBUG(Lib_CommonDlg, "initialized");
    g_isInitialized = true;
    return Error::OK;
}

bool PS5_SYSV_ABI sceCommonDialogIsUsed() {
    LOG_TRACE(Lib_CommonDlg, "called");
    return g_isUsed;
}

void Reset() {
    g_isInitialized = false;
    g_isUsed = false;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("uoUpLGNkygk", "libSceCommonDialog", 1, "libSceCommonDialog",
                 sceCommonDialogInitialize);
    LIB_FUNCTION("BQ3tey0JmQM", "libSceCommonDialog", 1, "libSceCommonDialog",
                 sceCommonDialogIsUsed);
}

} // namespace Libraries::CommonDialog
