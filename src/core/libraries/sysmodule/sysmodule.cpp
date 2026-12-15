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
//   2026-12-15  Checked against the PS5's libSceSysmodule.sprx:
//               sceSysmoduleUnloadModuleInternalWithArg checks only the id's mask and the last
//               argument again, as the PS5 library does (shadPS4's debug-module check is the
//               PS4's). A failed start stays ESTART for PS5 SDK 9.00 and newer, else EINVAL.
//               sceSysmoduleIsCalledFromSysModule, sceSysmoduleMapLibcForLibkernel,
//               sceSysmoduleLoadModuleByNameInternal and sceSysmoduleUnloadModuleByNameInternal as
//               the library has them, the preload without the lock, and the library's other six
//               exports: three unlocked variants and the libSceSysmodule_jvm library.

#include <algorithm>
#include <array>
#include <mutex>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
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

// 1 when addr is in a module this library loaded, else 0.
s32 PS5_SYSV_ABI sceSysmoduleIsCalledFromSysModule(VAddr addr) {
    LOG_DEBUG(Lib_SysModule, "called");
    std::scoped_lock lk{g_mutex};
    return isCalledFromSysModule(addr) ? 1 : 0;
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

    // A module whose start function failed stays ESTART for a game built with PS5 SDK 9.00 or
    // newer, and is EINVAL for older ones, as libkernel already returns it.
    if (result == PROSPERO_KERNEL_ERROR_ESTART) {
        s32 sdk_version = 0;
        const bool is_new =
            g_libkernel->sceKernelGetProsperoCompiledSdkVersion(&sdk_version) == 0 &&
            static_cast<u32>(sdk_version) >= 0x09000000;
        result = is_new ? PROSPERO_KERNEL_ERROR_ESTART : PROSPERO_KERNEL_ERROR_EINVAL;
    }
    return result;
}

// Loads a system module by its file's name, from the first system folder that has it, without
// counting it: priv_ex, common_ex, priv and common as .sprx, then priv and common as .prx. The
// handle, or the last folder's error.
s32 PS5_SYSV_ABI sceSysmoduleLoadModuleByNameInternal(const char* name, s32 argc, const void* argv,
                                                      u32 flags, s32* res_out) {
    LOG_INFO(Lib_SysModule, "called, name = {}", name ? name : "(null)");
    if (name == nullptr) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    constexpr std::array<std::string_view, 6> Folders = {
        "/system_ex/priv_ex/lib/{}.sprx", "/system_ex/common_ex/lib/{}.sprx",
        "/system/priv/lib/{}.sprx",       "/system/common/lib/{}.sprx",
        "/system/priv/lib/{}.prx",        "/system/common/lib/{}.prx",
    };
    s32 result = 0;
    for (const auto folder : Folders) {
        const std::string path = fmt::format(fmt::runtime(folder), name);
        result = g_libkernel->sceKernelLoadStartModuleForSysmodule(path.c_str(), argc, argv, flags,
                                                                   nullptr, res_out);
        if (result > 0) {
            break;
        }
    }
    return result;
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

// Maps libc for libkernel once the preload has run: the game's, else the system's.
s32 PS5_SYSV_ABI sceSysmoduleMapLibcForLibkernel(s32* handle) {
    LOG_DEBUG(Lib_SysModule, "called");
    return mapLibcForLibkernel(handle);
}

// Without the lock, as the library runs it.
s32 PS5_SYSV_ABI sceSysmodulePreloadModuleForLibkernel() {
    LOG_DEBUG(Lib_SysModule, "called");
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

// Stops and unloads a module sceSysmoduleLoadModuleByNameInternal loaded, by its handle.
s32 PS5_SYSV_ABI sceSysmoduleUnloadModuleByNameInternal(s32 handle, s32 argc, const void* argv,
                                                        u32 flags, s32* res_out) {
    LOG_INFO(Lib_SysModule, "called, handle = {}", handle);
    return g_libkernel->sceKernelStopUnloadModule(handle, argc, argv, flags, nullptr, res_out);
}

// This and the WithArg variant, as the PS5 library has them: only the internal id's mask is
// checked (no debug-module check, which only loading makes), then the lock and the same unload as
// sceSysmoduleUnloadModule.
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
    if ((id & 0x7fffffff) == 0 || unk != 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    std::scoped_lock lk{g_mutex};
    return unloadModule(id, argc, argv, res_out, true);
}

// Three exports whose names aren't known: sceSysmoduleLoadModuleInternalWithArg,
// sceSysmoduleUnloadModuleInternalWithArg and sceSysmoduleIsLoadedInternal without the lock.
s32 PS5_SYSV_ABI LoadModuleInternalWithArgUnlocked(ProsperoSysModuleInternal id, s32 argc,
                                                   const void* argv, u64 unk, s32* res_out) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    const s32 result = validateModuleId(id);
    if (result < PROSPERO_OK) {
        return result;
    }
    if (unk != 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    return loadModule(id, argc, argv, res_out);
}

s32 PS5_SYSV_ABI UnloadModuleInternalWithArgUnlocked(ProsperoSysModuleInternal id, s32 argc,
                                                     const void* argv, u64 unk, s32* res_out) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    if ((id & 0x7fffffff) == 0 || unk != 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    return unloadModule(id, argc, argv, res_out, true);
}

s32 PS5_SYSV_ABI IsLoadedInternalUnlocked(ProsperoSysModuleInternal id) {
    if ((id & 0x7fffffff) == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    return getModuleHandle(id, nullptr);
}

// The libSceSysmodule_jvm library's three exports, whose names aren't known either: load, unload
// and is-loaded by internal id, for the internal ids of the preload's modules alone.
static bool isJvmModule(ProsperoSysModuleInternal id) {
    constexpr auto Ids = std::to_array<u32>({
        0x80000001, 0x80000002, 0x80000009, 0x8000000a, 0x8000000b, 0x8000000c, 0x8000000d,
        0x8000000f, 0x80000010, 0x80000011, 0x80000018, 0x8000001c, 0x8000001d, 0x8000001e,
        0x8000001f, 0x80000020, 0x80000021, 0x80000022, 0x80000023, 0x80000024, 0x80000026,
        0x80000078, 0x8000007e, 0x80000080, 0x8000008c, 0x8000008d, 0x8000008f, 0x80000094,
    });
    return std::ranges::find(Ids, id) != Ids.end();
}

s32 PS5_SYSV_ABI JvmLoadModuleInternal(ProsperoSysModuleInternal id) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    if (!isJvmModule(id)) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    const s32 result = validateModuleId(id);
    if (result < PROSPERO_OK) {
        return result;
    }
    std::scoped_lock lk{g_mutex};
    return loadModule(id, 0, nullptr, nullptr);
}

s32 PS5_SYSV_ABI JvmUnloadModuleInternal(ProsperoSysModuleInternal id) {
    LOG_INFO(Lib_SysModule, "called, id = {:#x}", id);
    if ((id & 0x7fffffff) == 0 || !isJvmModule(id)) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    std::scoped_lock lk{g_mutex};
    return unloadModule(id, 0, nullptr, nullptr, true);
}

s32 PS5_SYSV_ABI JvmIsLoadedInternal(ProsperoSysModuleInternal id) {
    if ((id & 0x7fffffff) == 0 || !isJvmModule(id)) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    std::scoped_lock lk{g_mutex};
    return getModuleHandle(id, nullptr);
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
    lib.Export<&LoadModuleInternalWithArgUnlocked>("kMn8gDsKp9Y");
    lib.Export<&UnloadModuleInternalWithArgUnlocked>("6XFxHG0KhBg");
    lib.Export<&IsLoadedInternalUnlocked>("cbjGaiFpMeE");

    auto& jvm = module.AddLibrary("libSceSysmodule_jvm", 1, "libSceSysmodule");
    jvm.Export<&JvmLoadModuleInternal>("5gs662NWKhE");
    jvm.Export<&JvmUnloadModuleInternal>("9Q9uHJVfB4w");
    jvm.Export<&JvmIsLoadedInternal>("uQqnJudN5fY");
}

} // namespace Libraries::SysModule
