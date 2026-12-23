// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's commondialog.h: the error codes and sceCommonDialogInitialize.
//               Reset, for a game that ends.
//   2026-12-23  shadPS4's statuses, results and parameter all dialogs have, and
//               sceCommonDialogIsUsed. Whether a dialog is open, for the pads.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::CommonDialog {

enum class Status : u32 {
    NONE = 0,
    INITIALIZED = 1,
    RUNNING = 2,
    FINISHED = 3,
};

enum class Result : u32 {
    OK = 0,
    USER_CANCELED = 1,
};

enum class Error : u32 {
    OK = 0,
    NOT_SYSTEM_INITIALIZED = 0x80B80001,
    ALREADY_SYSTEM_INITIALIZED = 0x80B80002,
    NOT_INITIALIZED = 0x80B80003,
    ALREADY_INITIALIZED = 0x80B80004,
    NOT_FINISHED = 0x80B80005,
    INVALID_STATE = 0x80B80006,
    RESULT_NONE = 0x80B80007,
    BUSY = 0x80B80008,
    OUT_OF_MEMORY = 0x80B80009,
    PARAM_INVALID = 0x80B8000A,
    NOT_RUNNING = 0x80B8000B,
    ALREADY_CLOSE = 0x80B8000C,
    ARG_NULL = 0x80B8000D,
    UNEXPECTED_FATAL = 0x80B8000E,
    NOT_SUPPORTED = 0x80B8000F,
    INHIBIT_SHAREPLAY_CLIENT = 0x80B80010,
};

struct BaseParam {
    u64 size;
    u8 reserved[36];
    u32 magic;
};
static_assert(sizeof(BaseParam) == 0x30);

Error PS5_SYSV_ABI sceCommonDialogInitialize();
bool PS5_SYSV_ABI sceCommonDialogIsUsed();

bool IsInitialized();

// A game uses one dialog at a time, from its initialisation to its termination. False if another
// is used.
bool Use();
void StopUsing();

// A dialog is over the game while it's open, and the pads are its own.
void SetOpen(bool is_open);
bool IsOpen();

// The dialogs aren't initialised, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::CommonDialog
