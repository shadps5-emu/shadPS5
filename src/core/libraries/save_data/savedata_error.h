// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  libSceSaveData's errors, as libSceSaveData has them.

#pragma once

#include "core/libraries/error_codes.h"

constexpr int PROSPERO_SAVE_DATA_ERROR_PARAMETER = static_cast<int>(0x809F0000);
constexpr int PROSPERO_SAVE_DATA_ERROR_BUSY = static_cast<int>(0x809F0003);
constexpr int PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED = static_cast<int>(0x809F0004);
constexpr int PROSPERO_SAVE_DATA_ERROR_EXISTS = static_cast<int>(0x809F0007);
constexpr int PROSPERO_SAVE_DATA_ERROR_NOT_FOUND = static_cast<int>(0x809F0008);
constexpr int PROSPERO_SAVE_DATA_ERROR_INTERNAL = static_cast<int>(0x809F000B);
constexpr int PROSPERO_SAVE_DATA_ERROR_MOUNT_FULL = static_cast<int>(0x809F000C);
constexpr int PROSPERO_SAVE_DATA_ERROR_BROKEN = static_cast<int>(0x809F000F);
constexpr int PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER = static_cast<int>(0x809F0011);
