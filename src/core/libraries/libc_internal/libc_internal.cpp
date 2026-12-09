// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Added sceLibcHeapGetTraceInfo

#include <array>

#include "common/logging/log.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

namespace Libraries::LibcInternal {

namespace {

// libc's heap tracing writes to these, from any thread.
u64 g_mspace_atomic_id_mask = 0;
std::array<u64, MstateTableSize> g_mstate_table{};

} // namespace

void PS5_SYSV_ABI sceLibcHeapGetTraceInfo(HeapTraceInfo* info) {
    if (info == nullptr) {
        LOG_ERROR(Lib_LibcInternal, "No info");
        return;
    }
    info->trace_enabled = 0;
    info->mspace_atomic_id_mask = &g_mspace_atomic_id_mask;
    info->mstate_table = g_mstate_table.data();
}

void Reset() {
    g_mspace_atomic_id_mask = 0;
    g_mstate_table.fill(0);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("NWtTN10cJzE", "libSceLibcInternalExt", 1, "libSceLibcInternal",
                 sceLibcHeapGetTraceInfo);
}

} // namespace Libraries::LibcInternal
