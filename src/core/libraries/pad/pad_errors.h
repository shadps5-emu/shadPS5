// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  the ones scePadInit, scePadOpen,scePadReadState and scePadSetLightBar give

#pragma once

#include "core/libraries/error_codes.h"

// Pad library
constexpr int PROSPERO_PAD_ERROR_INVALID_ARG = 0x80920001;
constexpr int PROSPERO_PAD_ERROR_INVALID_HANDLE = 0x80920003;
constexpr int PROSPERO_PAD_ERROR_ALREADY_OPENED = 0x80920004;
constexpr int PROSPERO_PAD_ERROR_NOT_INITIALIZED = 0x80920005;
constexpr int PROSPERO_PAD_ERROR_INVALID_LIGHTBAR_SETTING = 0x80920006;

constexpr s32 PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER = 0x809b0001;
constexpr s32 PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN = 0x809b0081;
