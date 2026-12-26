// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-26  libkernel's asynchronous reads and writes. As shadPS4's do, they're over when the
//               submit returns, so a wait never waits and there's nothing to cancel.

#include <limits>
#include <mutex>
#include <unordered_map>

#include "common/logging/log.h"
#include "core/libraries/kernel/aio.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

namespace {

// The states of the submits that weren't deleted yet.
std::mutex g_mutex;
std::unordered_map<ProsperoKernelAioSubmitId, u32> g_submits;
ProsperoKernelAioSubmitId g_last_id = 0;

u32 Run(const ProsperoKernelAioRWRequest& request, bool is_write) {
    const s64 done = is_write
                         ? sceKernelPwrite(request.fd, request.buf, request.nbyte, request.offset)
                         : sceKernelPread(request.fd, request.buf, request.nbyte, request.offset);
    const u32 state =
        done < 0 ? PROSPERO_KERNEL_AIO_STATE_ABORTED : PROSPERO_KERNEL_AIO_STATE_COMPLETED;
    if (done < 0) {
        LOG_ERROR(Lib_Kernel, "{} of {:#x} bytes at {:#x} failed: fd = {}, error = {:#x}",
                  is_write ? "Write" : "Read", request.nbyte, request.offset, request.fd,
                  static_cast<u32>(done));
    }
    if (request.result != nullptr) {
        request.result->return_value = done;
        request.result->state = state;
    }
    return state;
}

ProsperoKernelAioSubmitId AddSubmit(u32 state) {
    std::scoped_lock lock{g_mutex};
    do {
        g_last_id = g_last_id == std::numeric_limits<s32>::max() ? 1 : g_last_id + 1;
    } while (g_submits.contains(g_last_id));
    g_submits.emplace(g_last_id, state);
    return g_last_id;
}

// Every request has an id of its own, or they all have one.
s32 Submit(const ProsperoKernelAioRWRequest* requests, s32 count, ProsperoKernelAioSubmitId* ids,
           bool is_write, bool is_multiple) {
    if (requests == nullptr || ids == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (count < 1 || count > PROSPERO_KERNEL_AIO_MAX_REQUESTS) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    for (s32 i = 0; i < count; i++) {
        const u32 state = Run(requests[i], is_write);
        if (is_multiple) {
            ids[i] = AddSubmit(state);
        }
    }
    if (!is_multiple) {
        // Which of them failed is in their results.
        *ids = AddSubmit(PROSPERO_KERNEL_AIO_STATE_COMPLETED);
    }
    return PROSPERO_OK;
}

s32 GetStates(const ProsperoKernelAioSubmitId* ids, s32 count, s32* states) {
    if (ids == nullptr || states == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (count < 1 || count > PROSPERO_KERNEL_AIO_MAX_REQUESTS) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    std::scoped_lock lock{g_mutex};
    s32 result = PROSPERO_OK;
    for (s32 i = 0; i < count; i++) {
        const auto it = g_submits.find(ids[i]);
        if (it == g_submits.end()) {
            states[i] = PROSPERO_KERNEL_AIO_STATE_ABORTED;
            result = PROSPERO_KERNEL_ERROR_ESRCH;
            continue;
        }
        states[i] = static_cast<s32>(it->second);
    }
    return result;
}

} // namespace

s32 PS5_SYSV_ABI sceKernelAioInitializeImpl(const ProsperoKernelAioParam* param, s32 size) {
    LOG_INFO(Lib_Kernel, "called size = {:#x}", size);
    return PROSPERO_OK;
}

void PS5_SYSV_ABI sceKernelAioInitializeParam(ProsperoKernelAioParam* param) {
    if (param == nullptr) {
        return;
    }
    constexpr ProsperoKernelAioSchedulingParam Default{.scheduling_window_size = 32,
                                                       .delayed_count_limit = 32,
                                                       .enable_split = 1,
                                                       .split_size = 0x100000,
                                                       .split_chunk_size = 0x100000};
    *param = {.low = Default, .mid = Default, .high = Default};
}

s32 PS5_SYSV_ABI sceKernelAioSetParam(ProsperoKernelAioSchedulingParam* param, s32 window_size,
                                      s32 delayed_count, u32 enable_split, u32 split_size,
                                      u32 split_chunk_size) {
    if (param == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    *param = {.scheduling_window_size = window_size,
              .delayed_count_limit = delayed_count,
              .enable_split = enable_split,
              .split_size = split_size,
              .split_chunk_size = split_chunk_size};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelAioSubmitReadCommands(ProsperoKernelAioRWRequest* requests, s32 count,
                                                s32 priority, ProsperoKernelAioSubmitId* id) {
    return Submit(requests, count, id, false, false);
}

s32 PS5_SYSV_ABI sceKernelAioSubmitReadCommandsMultiple(ProsperoKernelAioRWRequest* requests,
                                                        s32 count, s32 priority,
                                                        ProsperoKernelAioSubmitId* ids) {
    return Submit(requests, count, ids, false, true);
}

s32 PS5_SYSV_ABI sceKernelAioSubmitWriteCommands(ProsperoKernelAioRWRequest* requests, s32 count,
                                                 s32 priority, ProsperoKernelAioSubmitId* id) {
    return Submit(requests, count, id, true, false);
}

s32 PS5_SYSV_ABI sceKernelAioSubmitWriteCommandsMultiple(ProsperoKernelAioRWRequest* requests,
                                                         s32 count, s32 priority,
                                                         ProsperoKernelAioSubmitId* ids) {
    return Submit(requests, count, ids, true, true);
}

s32 PS5_SYSV_ABI sceKernelAioWaitRequest(ProsperoKernelAioSubmitId id, s32* state, u32* usec) {
    return GetStates(&id, 1, state);
}

s32 PS5_SYSV_ABI sceKernelAioWaitRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                          s32* states, u32 mode, u32* usec) {
    if (mode != PROSPERO_KERNEL_AIO_WAIT_AND && mode != PROSPERO_KERNEL_AIO_WAIT_OR) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return GetStates(ids, count, states);
}

s32 PS5_SYSV_ABI sceKernelAioPollRequest(ProsperoKernelAioSubmitId id, s32* state) {
    return GetStates(&id, 1, state);
}

s32 PS5_SYSV_ABI sceKernelAioPollRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                          s32* states) {
    return GetStates(ids, count, states);
}

s32 PS5_SYSV_ABI sceKernelAioCancelRequest(ProsperoKernelAioSubmitId id, s32* state) {
    return GetStates(&id, 1, state);
}

s32 PS5_SYSV_ABI sceKernelAioCancelRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                            s32* states) {
    return GetStates(ids, count, states);
}

s32 PS5_SYSV_ABI sceKernelAioDeleteRequest(ProsperoKernelAioSubmitId id, s32* result) {
    return sceKernelAioDeleteRequests(&id, 1, result);
}

s32 PS5_SYSV_ABI sceKernelAioDeleteRequests(const ProsperoKernelAioSubmitId* ids, s32 count,
                                            s32* results) {
    if (ids == nullptr || results == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    if (count < 1 || count > PROSPERO_KERNEL_AIO_MAX_REQUESTS) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    std::scoped_lock lock{g_mutex};
    for (s32 i = 0; i < count; i++) {
        results[i] = g_submits.erase(ids[i]) != 0 ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ESRCH;
    }
    return PROSPERO_OK;
}

void RegisterAio(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&sceKernelAioCancelRequest>("fR521KIGgb8");
    lib.Export<&sceKernelAioCancelRequests>("3Lca1XBrQdY");
    lib.Export<&sceKernelAioDeleteRequest>("5TgME6AYty4");
    lib.Export<&sceKernelAioDeleteRequests>("Ft3EtsZzAoY");
    lib.Export<&sceKernelAioInitializeImpl>("vYU8P9Td2Zo");
    lib.Export<&sceKernelAioInitializeParam>("nu4a0-arQis");
    lib.Export<&sceKernelAioPollRequest>("2pOuoWoCxdk");
    lib.Export<&sceKernelAioPollRequests>("o7O4z3jwKzo");
    lib.Export<&sceKernelAioSetParam>("9WK-vhNXimw");
    lib.Export<&sceKernelAioSubmitReadCommands>("HgX7+AORI58");
    lib.Export<&sceKernelAioSubmitReadCommandsMultiple>("lXT0m3P-vs4");
    lib.Export<&sceKernelAioSubmitWriteCommands>("XQ8C8y+de+E");
    lib.Export<&sceKernelAioSubmitWriteCommandsMultiple>("xT3Cpz0yh6Y");
    lib.Export<&sceKernelAioWaitRequest>("KOF-oJbQVvc");
    lib.Export<&sceKernelAioWaitRequests>("lgK+oIWkJyA");
}

} // namespace Libraries::Kernel
