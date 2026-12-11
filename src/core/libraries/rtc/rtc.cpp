// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's rtc.cpp: sceRtcGetCurrentTick, from the kernel's real-time clock,
//               and sceRtcGetTickResolution.

#include "common/logging/log.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "core/libraries/rtc/rtc.h"
#include "core/libraries/rtc/rtc_error.h"

namespace Libraries::Rtc {

int PS5_SYSV_ABI sceRtcGetCurrentTick(ProsperoRtcTick* pTick) {
    LOG_TRACE(Lib_Rtc, "called");

    if (pTick == nullptr)
        return PROSPERO_RTC_ERROR_DATETIME_UNINITIALIZED;

    Kernel::ProsperoKernelTimespec clocktime;
    int returnValue = Kernel::sceKernelClockGettime(Kernel::PROSPERO_CLOCK_REALTIME, &clocktime);

    if (returnValue >= 0) {
        pTick->tick = clocktime.tv_nsec / 1000 + clocktime.tv_sec * 1000000 + UNIX_EPOCH_TICKS;
    }

    return PROSPERO_OK;
}

u32 PS5_SYSV_ABI sceRtcGetTickResolution() {
    LOG_TRACE(Lib_Rtc, "called");

    return 1000000;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("18B2NS1y9UU", "libSceRtc", 1, "libSceRtc", sceRtcGetCurrentTick);
    LIB_FUNCTION("jMNwqYr4R-k", "libSceRtc", 1, "libSceRtc", sceRtcGetTickResolution);
}

} // namespace Libraries::Rtc
