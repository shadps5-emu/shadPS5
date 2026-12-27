// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-27  From shadPS4's error_dialog.h. The dialog is kept here and its window, which the
//               overlay draws, asks for it, as the message dialog's.

#pragma once

#include <optional>

#include "common/types.h"
#include "core/libraries/dialogs/common_dialog.h"

namespace Libraries::ErrorDialog {

struct Param {
    s32 size;
    s32 error_code;
    s32 user_id;
    s32 reserved;
};
static_assert(sizeof(Param) == 0x10);

CommonDialog::Error PS5_SYSV_ABI sceErrorDialogInitialize();
CommonDialog::Error PS5_SYSV_ABI sceErrorDialogOpen(const Param* param);
CommonDialog::Error PS5_SYSV_ABI sceErrorDialogClose();
CommonDialog::Error PS5_SYSV_ABI sceErrorDialogTerminate();
CommonDialog::Status PS5_SYSV_ABI sceErrorDialogGetStatus();
CommonDialog::Status PS5_SYSV_ABI sceErrorDialogUpdateStatus();

/// An open dialog.
struct Dialog {
    u64 id; // a new one for each dialog
    u32 error_code;
};

/// For the window that shows the dialog: the open one, and that the user closed it. A dialog
/// that's no longer open isn't closed again.
std::optional<Dialog> GetOpenDialog();
void Dismiss(u64 id);

/// Closes the last game's dialog.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::ErrorDialog
