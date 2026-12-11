// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's rtc.h: the tick, its epoch, and sceRtcGetCurrentTick and
//               sceRtcGetTickResolution. Functions use PS5_SYSV_ABI.

#pragma once

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Rtc {

// The tick of 1970-01-01, in microseconds since 0001-01-01.
constexpr s64 UNIX_EPOCH_TICKS = 0xdcbffeff2bc000;

struct ProsperoRtcTick {
    u64 tick;
};

int PS5_SYSV_ABI sceRtcGetCurrentTick(ProsperoRtcTick* pTick);
u32 PS5_SYSV_ABI sceRtcGetTickResolution();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Rtc
