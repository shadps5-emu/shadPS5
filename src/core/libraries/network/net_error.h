// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  The errors libSceNet and libSceNetCtl give here, from shadPS4's net_error.h and
//               net_ctl_codes.h.

#pragma once

#include "core/libraries/error_codes.h"

// Net library: an error is 0x80410100 and its sce_net_errno.
constexpr int PROSPERO_NET_ERROR_EBADF = 0x80410109;
constexpr int PROSPERO_NET_ERROR_EFAULT = 0x8041010e;
constexpr int PROSPERO_NET_ERROR_EINVAL = 0x80410116;
constexpr int PROSPERO_NET_ERROR_ENOSPC = 0x8041011c;
constexpr int PROSPERO_NET_ERROR_EAFNOSUPPORT = 0x8041012f;
constexpr int PROSPERO_NET_ERROR_ENETDOWN = 0x80410132;
constexpr int PROSPERO_NET_ERROR_RESOLVER_ENODNS = 0x804101e1;

// NetCtl library
constexpr int PROSPERO_NET_CTL_ERROR_INVALID_ADDR = 0x80412107;
constexpr int PROSPERO_NET_CTL_ERROR_NOT_CONNECTED = 0x80412108;
