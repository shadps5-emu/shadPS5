// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-12  From shadPS4's sysmodule.cpp, with the PS5 module table, as libSceSysmodule
//               has it. sceSysmoduleIsCameraPreloaded returns 0, as the PS5 library does, without
//               a stub's warning. sceSysmoduleUnloadModuleInternal and its WithArg variant unload
//               as sceSysmoduleUnloadModule does, after the id checks of their load
//               counterparts. shadPS4's PS4 workarounds are left out. Reset and
//               PreloadModulesForLibkernel, for the emulator.
//   2026-12-15  On the new linker: libSceSysmodule is an HLE module, and calls libkernel's
//               functions directly, as libkernel is always HLE. No PreloadModulesForLibkernel for
//               the emulator: libkernel runs the preload, as on the PS5.
//   2026-12-15  Calls libkernel through its imports, g_libkernel, as shadPS4 does, in place of
//               calling its functions directly.
//   2026-12-15  sceSysmoduleUnloadModuleInternalWithArg checks the id as its load does, debug
//               modules included, as shadPS4's does. A failed start is EINVAL from libkernel, never
//               ESTART.

#include <algorithm>
#include <mutex>

#include "common/logging/log.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/libs.h"
#include "core/libraries/sysmodule/libkernel_imports.h"
#include "core/libraries/sysmodule/sysmodule.h"
#include "core/libraries/sysmodule/sysmodule_error.h"
#include "core/libraries/sysmodule/sysmodule_internal.h"

namespace Libraries::SysModule {

const LibkernelImports* g_libkernel{};

static std::mutex g_mutex{};

s32 PS5_SYSV_ABI sceSysmoduleGetModuleHandleInternal(ProsperoSysModuleInternal id, s32* handle) {
    LOG_INFO(Lib_SysModule, "called");
    if ((id & 0x7fffffff) == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return getModuleHandle(id, handle);
}

s32 PS5_SYSV_ABI sceSysmoduleGetModuleInfoForUnwind(VAddr addr, s32 flags,
                                                    Kernel::ProsperoModuleInfoForUnwind* info) {
    LOG_TRACE(Lib_SysModule, "sceSysmoduleGetModuleInfoForUnwind called");
    s32 res = g_libkernel->sceKernelGetModuleInfoForUnwind(addr, flags, info);
    if (res != PROSPERO_OK) {
        return res;
    }

    if (shouldHideName(info->name.data())) {
        std::ranges::fill(info->name, '\0');
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSysmoduleIsCalledFromSysModule() {
    LOG_ERROR(Lib_SysModule, "(STUBBED) called");
    return PROSPERO_OK;
}

// The PS5 library returns 0 for PS5 processes.
s32 PS5_SYSV_ABI sceSysmoduleIsCameraPreloaded() {
    LOG_DEBUG(Lib_SysModule, "called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSysmoduleIsLoaded(ProsperoSysModule id) {
    if (id == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return getModuleHandle(id, nullptr);
}

s32 PS5_SYSV_ABI sceSysmoduleIsLoadedInternal(ProsperoSysModuleInternal id) {
    if ((id & 0x7fffffff) == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return getModuleHandle(id, nullptr);
}

s32 PS5_SYSV_ABI sceSysmoduleLoadModule(ProsperoSysModule id) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    s32 result = validateModuleId(id);
    if (result < PROSPERO_OK) {
        return result;
    }

    // Only locks for internal loadModule call.
    {
        std::scoped_lock lk{g_mutex};
        result = loadModule(id, 0, nullptr, nullptr);
    }

    // shadPS4 maps ESTART, a module whose start function failed, to EINVAL for old titles. A failed
    // start never comes back as ESTART here: libkernel only returns it for the 0x10000 flag, and
    // modules are loaded with no flags, so it's EINVAL already, as in shadPS4.
    return result;
}

s32 PS5_SYSV_ABI sceSysmoduleLoadModuleByNameInternal() {
    LOG_ERROR(Lib_SysModule, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSysmoduleLoadModuleInternal(ProsperoSysModuleInternal id) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    s32 result = validateModuleId(id);
    if (result < PROSPERO_OK) {
        return result;
    }

    // shadPS4 loads internal id 0x80000039 without the lock here. That id is a PS4 module; the
    // PS5 library has no row for it, so loadModule refuses it like any unknown id.
    std::scoped_lock lk{g_mutex};
    return loadModule(id, 0, nullptr, nullptr);
}

s32 PS5_SYSV_ABI sceSysmoduleLoadModuleInternalWithArg(ProsperoSysModuleInternal id, s32 argc,
                                                       const void* argv, u64 unk, s32* res_out) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    s32 result = validateModuleId(id);
    if (result < PROSPERO_OK) {
        return result;
    }

    if (unk != 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return loadModule(id, argc, argv, res_out);
}

s32 PS5_SYSV_ABI sceSysmoduleMapLibcForLibkernel() {
    LOG_ERROR(Lib_SysModule, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceSysmodulePreloadModuleForLibkernel() {
    LOG_DEBUG(Lib_SysModule, "called");
    std::scoped_lock lk{g_mutex};
    return preloadModulesForLibkernel();
}

s32 PS5_SYSV_ABI sceSysmoduleUnloadModule(ProsperoSysModule id) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    if (id == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return unloadModule(id, 0, nullptr, nullptr, false);
}

s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleByNameInternal() {
    LOG_ERROR(Lib_SysModule, "(STUBBED) called");
    return PROSPERO_OK;
}

// This and the WithArg variant, as the PS5 library has them: the id check of their Load
// counterparts (without the debug-module check, which only loading makes), the lock, then the
// same unload as sceSysmoduleUnloadModule. The PS5 library also never unloads a module it has
// marked keep-loaded (libkernel, libSceLibcInternal) when its count is 1; those rows have no id,
// so no request reaches them here.
s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleInternal(ProsperoSysModuleInternal id) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    if ((id & 0x7fffffff) == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return unloadModule(id, 0, nullptr, nullptr, true);
}

s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleInternalWithArg(ProsperoSysModuleInternal id, s32 argc,
                                                         const void* argv, u64 unk, s32* res_out) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    s32 result = validateModuleId(id);
    if (result < PROSPERO_OK) {
        return result;
    }

    if (unk != 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return unloadModule(id, argc, argv, res_out, true);
}

void Reset() {
    std::scoped_lock lk{g_mutex};
    resetModules();
}

void RegisterLib(HleModuleDefinition& module) {
    g_libkernel = &module.AddImports<LibkernelImports>("libkernel", "libkernel", 1);

    auto& lib = module.AddLibrary("libSceSysmodule", 1, "libSceSysmodule");
    lib.Export<&sceSysmoduleGetModuleHandleInternal>("D8cuU4d72xM");
    lib.Export<&sceSysmoduleGetModuleInfoForUnwind>("4fU5yvOkVG4");
    lib.Export<&sceSysmoduleIsCalledFromSysModule>("ctfO7dQ7geg");
    lib.Export<&sceSysmoduleIsCameraPreloaded>("no6T3EfiS3E");
    lib.Export<&sceSysmoduleIsLoaded>("fMP5NHUOaMk");
    lib.Export<&sceSysmoduleIsLoadedInternal>("ynFKQ5bfGks");
    lib.Export<&sceSysmoduleLoadModule>("g8cM39EUZ6o");
    lib.Export<&sceSysmoduleLoadModuleByNameInternal>("CU8m+Qs+HN4");
    lib.Export<&sceSysmoduleLoadModuleInternal>("39iV5E1HoCk");
    lib.Export<&sceSysmoduleLoadModuleInternalWithArg>("hHrGoGoNf+s");
    lib.Export<&sceSysmoduleMapLibcForLibkernel>("lZ6RvVl0vo0");
    lib.Export<&sceSysmodulePreloadModuleForLibkernel>("DOO+zuW1lrE");
    lib.Export<&sceSysmoduleUnloadModule>("eR2bZFAAU0Q");
    lib.Export<&sceSysmoduleUnloadModuleByNameInternal>("vpTHmA6Knvg");
    lib.Export<&sceSysmoduleUnloadModuleInternal>("vXZhrtJxkGc");
    lib.Export<&sceSysmoduleUnloadModuleInternalWithArg>("aKa6YfBKZs4");
}

} // namespace Libraries::SysModule
