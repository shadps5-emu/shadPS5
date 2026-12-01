// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's tls.h: only HOST_CALL, for HLE functions.

#pragma once

#include "common/types.h"

namespace Core {

// TODO: DtvEntry, Tcb, GetTcbKey, SetTcbBase, GetTcbBase and InitializeTLS, with running the game.

template <auto f>
struct HostCallWrapperImpl;

template <class ReturnType, class... Args, PS5_SYSV_ABI ReturnType (*func)(Args...)>
struct HostCallWrapperImpl<func> {
    static ReturnType PS5_SYSV_ABI wrap(Args... args) {
        return func(args...);
    }
};

#define HOST_CALL(func) (Core::HostCallWrapperImpl<func>::wrap)

} // namespace Core
