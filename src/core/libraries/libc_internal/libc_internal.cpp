// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Added sceLibcHeapGetTraceInfo
//   2026-12-22  Registered as a HLE module, which the linker uses when the firmware's
//               libSceLibcInternal.sprx isn't there. shadPS4's memcpy, memmove, memset and strlen.

#include <array>
#include <cstring>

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

void* PS5_SYSV_ABI internal_memcpy(void* dest, const void* src, size_t n) {
    return std::memcpy(dest, src, n);
}

void* PS5_SYSV_ABI internal_memmove(void* dest, const void* src, size_t n) {
    return std::memmove(dest, src, n);
}

void* PS5_SYSV_ABI internal_memset(void* s, int c, size_t n) {
    return std::memset(s, c, n);
}

size_t PS5_SYSV_ABI internal_strlen(const char* str) {
    return std::strlen(str);
}

void Reset() {
    g_mspace_atomic_id_mask = 0;
    g_mstate_table.fill(0);
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceLibcInternal", 1, "libSceLibcInternal");
    lib.Export<&internal_memcpy>("Q3VBxCXhUHs");
    lib.Export<&internal_memmove>("+P6FRGH4LfA");
    lib.Export<&internal_memset>("8zTFvBIAIN8");
    lib.Export<&internal_strlen>("j4ViWNHEgww");

    auto& ext = module.AddLibrary("libSceLibcInternalExt", 1, "libSceLibcInternal");
    ext.Export<&sceLibcHeapGetTraceInfo>("NWtTN10cJzE");
}

} // namespace Libraries::LibcInternal
