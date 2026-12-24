// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Added sceLibcHeapGetTraceInfo
//   2026-12-22  Registered as a HLE module, which the linker uses when the firmware's
//               libSceLibcInternal.sprx isn't there. shadPS4's memcpy, memmove, memset and strlen.
//   2026-12-24  What libSceHttp imports: __cxa_finalize here, with __cxa_atexit, and the memory,
//               string, character and output functions in files of their own, as shadPS4 has them.

#include <algorithm>
#include <array>
#include <mutex>
#include <vector>

#include "common/logging/log.h"
#include "core/kernel/dynlib.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

namespace Libraries::LibcInternal {

namespace {

// libc's heap tracing writes to these, from any thread.
u64 g_mspace_atomic_id_mask = 0;
std::array<u64, MstateTableSize> g_mstate_table{};

struct ExitFunction {
    PS5_SYSV_ABI void (*function)(void*);
    void* argument;
    void* dso;
};

std::mutex g_exit_mutex;
std::vector<ExitFunction> g_exit_functions;

// The modules import it only to need libSceLibcInternal.
u32 g_need_libc_internal = 1;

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

// Runs the functions that __cxa_atexit registered for the module that dso is in, or all, the last
// one first.
static void PS5_SYSV_ABI internal___cxa_finalize(void* dso) {
    auto& dl = Core::CurProc().p_dynlib;
    const auto* module =
        dso != nullptr ? dl.GetLibByAddr(reinterpret_cast<VAddr>(dso), 1) : nullptr;
    std::unique_lock lock{g_exit_mutex};
    while (true) {
        const auto it = std::find_if(
            g_exit_functions.rbegin(), g_exit_functions.rend(), [&](const ExitFunction& exit) {
                return dso == nullptr || exit.dso == dso ||
                       (module != nullptr &&
                        dl.GetLibByAddr(reinterpret_cast<VAddr>(exit.function), 1) == module);
            });
        if (it == g_exit_functions.rend()) {
            return;
        }
        const auto [function, argument, owner] = *it;
        g_exit_functions.erase(std::next(it).base());
        // It may register or finalize others.
        lock.unlock();
        function(argument);
        lock.lock();
    }
}

static s32 PS5_SYSV_ABI internal___cxa_atexit(PS5_SYSV_ABI void (*function)(void*), void* argument,
                                              void* dso) {
    std::scoped_lock lock{g_exit_mutex};
    g_exit_functions.push_back({function, argument, dso});
    return 0;
}

void Reset() {
    g_mspace_atomic_id_mask = 0;
    g_mstate_table.fill(0);
    ResetMemory();
    std::scoped_lock lock{g_exit_mutex};
    g_exit_functions.clear();
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceLibcInternal", 1, "libSceLibcInternal");
    lib.Export<&g_need_libc_internal>("ZT4ODD2Ts9o");
    lib.Export<&internal___cxa_atexit>("tsvEmnenz48");
    lib.Export<&internal___cxa_finalize>("H2e8t5ScQGc");
    RegisterMemory(lib);
    RegisterStr(lib);
    RegisterCtype(lib);
    RegisterIo(lib);

    auto& ext = module.AddLibrary("libSceLibcInternalExt", 1, "libSceLibcInternal");
    ext.Export<&sceLibcHeapGetTraceInfo>("NWtTN10cJzE");
}

} // namespace Libraries::LibcInternal
