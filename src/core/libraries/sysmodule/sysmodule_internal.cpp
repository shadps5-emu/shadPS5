// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-12  From shadPS4's sysmodule_internal.cpp, driven by the PS5 module table
//               (sysmodule_table.h), as libSceSysmodule has it:
//                 - The PS5 library looks up internal id 0x80000096 as 0xae
//                   (libSceVideoCoreInterface), and checks libc by its slot in the PS5 table (5).
//                 - A system module's file is the one the PS5 table names: <name>.native.sprx
//                   for the ten public modules named <name>.native (libSceNgs2.native, ...),
//                   <name>.sprx for the others.
//                 - System modules are loaded from the PS5's /system/common/lib, the user
//                   directory's sys_fw/system/common/lib, where shadPS4 has a sys_modules folder
//                   and a folder of each game's.
//                 - The modules allowed to load from there are shadPS4's list, by the PS5
//                   table's names (libSceAvPlayer.native and libSceFont.native among them), less
//                   the ones with no PS5 module id. None has an HLE to fall back to: one that
//                   isn't there counts as loaded, with a warning, and its functions stay
//                   unresolved.
//                 - libkernel's preload list is libSceRtc alone (internal id 0x80000020), the
//                   one module here the PS5 preloads for every game. At boot it's only loaded:
//                   the emulator starts it with the game's modules.
//                 - A module that can't be loaded is an error, where shadPS4 asserts.
//                 - Unloading lowers the stored count, where shadPS4 lowers a copy's.
//                 - A game module's name gets .prx in a string, where shadPS4 copies it into a
//                   fixed buffer.
//                 - shadPS4's PS4 renames, SDK-version checks and second preload list are left
//                   out: none of their modules is in the PS5 table.
//               resetModules.
//   2026-12-15  On the new linker, as shadPS4's is: modules load through
//               sceKernelLoadStartModuleForSysmodule, which loads a system module from
//               /system/common/lib when it may load from there, else its HLE module; one with
//               neither counts as loaded. The list of modules allowed from /system/common/lib is
//               libs.cpp's. Modules are started when loaded, the preload's too. shadPS5 is a retail
//               console: no development-kit setting.
//   2026-12-15  From shadPS4 e2481d4: the modules that only count as loaded are tracked, and the
//               last unload of a loaded one unloads it with sceKernelStopUnloadModule, the
//               requested module with its arguments and result, the modules it needs with neither;
//               a failed unload is the error. Its PS4 libSceDiscMap and libSceGpuException cases
//               don't apply.
//   2026-12-15  Calls libkernel through g_libkernel, as shadPS4 does.
//   2026-12-15  A module that can't be loaded returns libkernel's error, as shadPS4's does, in
//               place of PROSPERO_SYSMODULE_ERROR_FATAL.
//   2026-12-15  Checked against the PS5's libSceSysmodule.sprx: libkernel's preload is the
//               library's 36-module list (one order for PS5 SDK 8.00 and newer, one for older
//               games), less the five a retail console skips; what it loads is kept, so an unload
//               that would end its last load does nothing, and a module that fails to load ends the
//               process unless it isn't there. libc loads from the system once the preload has
//               started, when the game has none. A system module loads from the folder its row
//               names (priv/lib, common/lib or /system_ex/common_ex/lib). A game's own library
//               starts without arguments, and its module param is checked: whole, and not built for
//               a newer system (ESDKVERSION), else it's unloaded again. The start result goes to
//               res_out on failure too, and a load past the count's limit is FATAL.
//               mapLibcForLibkernel and isCalledFromSysModule.

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>

#include "common/assert.h"
#include "common/logging/log.h"
#include "core/kernel/dynlib.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/sysmodule/libkernel_imports.h"
#include "core/libraries/sysmodule/sysmodule_error.h"
#include "core/libraries/sysmodule/sysmodule_internal.h"
#include "core/libraries/sysmodule/sysmodule_table.h"

namespace Libraries::SysModule {

namespace {

// The PS5 library's load, unload and is-loaded routines all start by looking up internal id
// 0x80000096 as 0xae (libSceVideoCoreInterface), which has no row of its own under that id.
// They also look up 0x80000025 as libSceDbgAssist (22) when /dev/dipsw switch 7 is on, which it
// isn't on a retail console.
s32 resolveModuleId(s32 id) {
    return static_cast<u32>(id) == 0x80000096u ? 0xae : id;
}

// shadPS5 is a retail console: /dev/dipsw switch 6, which debug modules need, is off.
constexpr bool IsDevKit = false;

// libc's row, which the library treats on its own in places.
constexpr u32 LibcIndex = 5;

// The load count past which the library refuses another load.
constexpr s32 MaxLoadCount = 0x7fffffff;

// libkernel's preload lists, as indexes into g_modules_array: the first for games built with PS5
// SDK 8.00 or newer, the second for older ones.
constexpr u32 PreloadSdkVersion = 0x08000000;
constexpr auto PreloadList = std::to_array<u16>({
    3,  11, 42, 43, 5,  6,  7,  8,  9,  10, 12, 13, 14, 15, 16, 17, 18, 19,
    20, 21, 23, 25, 40, 24, 37, 26, 27, 38, 39, 41, 30, 31, 32, 33, 34, 44,
});
constexpr auto PreloadListOld = std::to_array<u16>({
    3,  42, 43, 5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
    20, 21, 23, 25, 40, 24, 37, 26, 27, 38, 39, 41, 30, 31, 32, 33, 34, 44,
});

// The preload's modules that a retail console skips: libSceMat (3), libSceDbg (21),
// libSceRazorCpu_debug (34) and libSceHdrScopes (44) need /dev/dipsw switch 6, and libSceDbg
// switch 6 or 7 (with 7, libSceDbgAssist loads in its place). libSceWorkspace (43) needs switch 6,
// or switch 7 and SDK 3.00.
constexpr bool IsSkippedByRetailPreload(u16 index) {
    return index == 3 || index == 21 || index == 34 || index == 43 || index == 44;
}

// The handles of modules that count as loaded without a file.
s32 g_stub_handle = 100;

// The modules that count as loaded with nothing loaded, which unloading leaves alone.
std::array<bool, g_num_modules> g_stubbed_modules{};

// The modules the preload loaded, which the library keeps: an unload that would end their last
// load does nothing. The library keeps this flag in the row's byte at +0x1c.
std::array<bool, g_num_modules> g_keep_loaded{};

// Set once the preload starts. From then libc loads from the system when the game has no
// libc.prx, and sceSysmoduleMapLibcForLibkernel maps it.
bool g_preloaded = false;

// The file a system module loads from, by its row's flags in the PS5 library's order, as it
// builds it outside the sandbox. A game's library (libc's fallback) loads from common/lib. No row
// with an id lacks a path flag or has 0x2000 (/system_ex/priv_ex/lib), the library's other cases.
std::string systemModulePath(u32 index) {
    const auto& mod = g_modules_array[index];
    std::string_view dir = "/system/common/lib";
    if ((mod.flags & ProsperoSysmoduleModuleInternalFlags::IsPriv) != 0) {
        dir = "/system/priv/lib";
    } else if ((mod.flags & ProsperoSysmoduleModuleInternalFlags::IsCommon) == 0 &&
               (mod.flags & ProsperoSysmoduleModuleInternalFlags::IsCommonEx) != 0) {
        dir = "/system_ex/common_ex/lib";
    }
    return std::string(dir).append("/").append(mod.name).append(".sprx");
}

// What the PS5 library checks of a game's own library once it's loaded: its module param, when it
// has one, must be whole, and built for this system software.
s32 checkGameModule(s32 handle) {
    VAddr param_addr = 0;
    if (g_libkernel->dynlib_get_obj_member(handle, 8, &param_addr) != 0) {
        LOG_ERROR(Lib_SysModule, "Can't get the module param of {}", handle);
        return PROSPERO_KERNEL_ERROR_ESRCH;
    }
    if (param_addr == 0) {
        return PROSPERO_OK;
    }
    const auto* param = reinterpret_cast<const Core::ProsperoModuleParam*>(param_addr);
    if (param->size < 0x18) {
        LOG_ERROR(Lib_SysModule, "Invalid module param size {:#x}", param->size);
        return PROSPERO_KERNEL_ERROR_ENOEXEC;
    }
    if (g_libkernel->checkModuleSdkVersion(param->sdk_version) != 0) {
        LOG_ERROR(Lib_SysModule, "Invalid SDK version {:#x}", param->sdk_version);
        return PROSPERO_KERNEL_ERROR_ESDKVERSION;
    }
    return PROSPERO_OK;
}

} // namespace

s32 getModuleHandle(s32 id, s32* handle) {
    if (id == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    id = resolveModuleId(id);
    for (ProsperoSysmoduleModuleInternal mod : g_modules_array) {
        if (mod.id != static_cast<u32>(id)) {
            continue;
        }
        if (mod.is_loaded < 1) {
            return PROSPERO_SYSMODULE_ERROR_UNLOADED;
        }
        if (handle != nullptr) {
            *handle = mod.handle;
        }
        return PROSPERO_OK;
    }
    return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
}

bool shouldHideName(const char* module_name) {
    for (u64 i = 0; i < g_num_modules; i++) {
        ProsperoSysmoduleModuleInternal mod = g_modules_array[i];
        if ((mod.flags & ProsperoSysmoduleModuleInternalFlags::IsGame) == 0) {
            continue;
        }
        // Module table stores names without extensions, so check with .prx appended to the name.
        const std::string name_copy = std::string(mod.name) + ".prx";
        s32 result = std::strncmp(module_name, name_copy.c_str(), 0x100);
        if (result == 0) {
            return true;
        }

        // shadPS4 checks libSceFios2 and libc as .sprx too, by their slots in the PS4 table.
        // The PS5 library checks libc alone, at its slot in the PS5 table.
        if (i == 5) {
            result = std::strncmp(module_name, "libc.sprx", 0x100);
        }

        if (result == 0) {
            return true;
        }
    }
    return false;
}

bool isDebugModule(s32 id) {
    for (ProsperoSysmoduleModuleInternal mod : g_modules_array) {
        if (mod.id == static_cast<u32>(id) &&
            (mod.flags & ProsperoSysmoduleModuleInternalFlags::IsDebug) != 0) {
            return true;
        }
    }
    return false;
}

s32 validateModuleId(s32 id) {
    if ((id & 0x7fffffff) == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    // Cannot load debug modules on retail hardware.
    if (isDebugModule(id) && !IsDevKit) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    // The PS5 library also refuses rows flagged IsDipsw unless a /dev/dipsw switch is set. The
    // one such row (libSceDbgAssist) has no id, so no request can reach it.
    return PROSPERO_OK;
}

s32 loadModuleInternal(s32 index, s32 argc, const void* argv, s32* res_out, bool preload) {
    ProsperoSysmoduleModuleInternal& mod = g_modules_array[index];
    if (mod.is_loaded == MaxLoadCount) {
        return PROSPERO_SYSMODULE_ERROR_FATAL;
    }
    // If the module is already loaded, increment is_loaded and return PROSPERO_OK.
    if (mod.is_loaded > 0) {
        mod.is_loaded++;
        return PROSPERO_OK;
    }

    // The start result goes to res_out whether the load worked or not.
    s32 start_result = 0;
    const auto result = [&](s32 value) {
        if (res_out != nullptr) {
            *res_out = start_result;
        }
        return value;
    };

    s32 handle = 0;
    bool from_system = (mod.flags & ProsperoSysmoduleModuleInternalFlags::IsGame) == 0;
    if (!from_system) {
        // The game's own library, from /app0/sce_module, started without arguments.
        std::string guest_path = std::string("/app0/sce_module/").append(mod.name);
        guest_path.append(".prx");
        handle = g_libkernel->sceKernelLoadStartModuleForSysmodule(guest_path.c_str(), 0, nullptr,
                                                                   0, nullptr, &start_result);
        if (handle < 0) {
            // If the module is missing, the library prints a very helpful message for
            // developers. We'll just log an error. libc falls back to the system's once the
            // preload has started.
            LOG_ERROR(Lib_SysModule, "Failed to load game library {}: {:#x}", guest_path,
                      static_cast<u32>(handle));
            if (index != LibcIndex || !g_preloaded) {
                return result(handle);
            }
            from_system = true;
        } else if (const s32 error = checkGameModule(handle); error != PROSPERO_OK) {
            g_libkernel->sceKernelStopUnloadModule(handle, 0, nullptr, 0, nullptr, nullptr);
            return result(error);
        }
    }
    if (from_system) {
        // A system module, from the folder its row names. libkernel loads it when it may load
        // from there and is there, and otherwise its HLE module, when there is one.
        const std::string guest_path = systemModulePath(index);
        handle = g_libkernel->sceKernelLoadStartModuleForSysmodule(guest_path.c_str(), argc, argv,
                                                                   0, nullptr, &start_result);
        if (handle == PROSPERO_KERNEL_ERROR_ENOENT) {
            const std::string mod_name = std::string(mod.name).append(".sprx");
            if (Libraries::IsSystemModuleLleAllowed(mod_name)) {
                LOG_WARNING(Loader, "{} isn't there and has no HLE: its functions stay unresolved",
                            guest_path);
            }
            // Some internal checks rely on a handle, stub a valid one.
            handle = g_stub_handle++;
            start_result = PROSPERO_OK;
            g_stubbed_modules[index] = true;
        } else if (handle < 0) {
            LOG_ERROR(Lib_SysModule, "Failed to load system library {}: {:#x}", guest_path,
                      static_cast<u32>(handle));
            return result(handle);
        } else {
            g_stubbed_modules[index] = false;
        }
    }

    if (preload) {
        g_keep_loaded[index] = true;
    }
    mod.handle = handle;
    mod.is_loaded++;
    return result(PROSPERO_OK);
}

s32 loadModule(s32 id, s32 argc, const void* argv, s32* res_out) {
    id = resolveModuleId(id);

    // Retrieve the module to load from the table
    ProsperoSysmoduleModuleInternal requested_module{};
    for (ProsperoSysmoduleModuleInternal mod : g_modules_array) {
        if (mod.id == static_cast<u32>(id)) {
            requested_module = mod;
            break;
        }
    }
    if (requested_module.id != static_cast<u32>(id) || requested_module.id == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }

    // Every module has a pointer to an array of indexes to modules that need loading.
    if (requested_module.to_load == nullptr) {
        // Seems like PROSPERO_SYSMODULE_ERROR_FATAL is a generic internal error.
        return PROSPERO_SYSMODULE_ERROR_FATAL;
    }

    LOG_INFO(Lib_SysModule, "Loading {}", requested_module.name);

    // Loop through every module that requires loading, in reverse order. The library also skips
    // a module flagged 0x80 without /dev/dipsw switch 7: only libSceDbgAssist is, which no list
    // but its own holds.
    for (s64 i = requested_module.num_to_load - 1; i >= 0; i--) {
        // Modules flagged as debug modules only load for devkits
        u32 mod_index = requested_module.to_load[i];
        if (!IsDevKit && (g_modules_array[mod_index].flags &
                          ProsperoSysmoduleModuleInternalFlags::IsDebug) != 0) {
            continue;
        }

        // Arguments and result should only be applied to the requested module
        // Dependencies don't receive these values.
        s32 result = 0;
        if (i != 0) {
            result = loadModuleInternal(mod_index, 0, nullptr, nullptr);
        } else {
            result = loadModuleInternal(mod_index, argc, argv, res_out);
        }

        // If loading any module fails, abort there.
        if (result != PROSPERO_OK) {
            return result;
        }
    }
    return PROSPERO_OK;
}

s32 unloadModule(s32 id, s32 argc, const void* argv, s32* res_out, bool /*is_internal*/) {
    id = resolveModuleId(id);

    const auto row = std::ranges::find(g_modules_array, static_cast<u32>(id),
                                       &ProsperoSysmoduleModuleInternal::id);
    // If we failed to locate the module, return invalid id.
    if (id == 0 || row == g_modules_array.end()) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
    }
    const ProsperoSysmoduleModuleInternal mod = *row;

    // A module the preload loaded stays: its last unload does nothing.
    const auto index = static_cast<u64>(row - g_modules_array.begin());
    if (g_keep_loaded[index] && mod.is_loaded == 1) {
        return PROSPERO_OK;
    }

    // If the module has no dependencies, then return an internal error.
    if (mod.num_to_load == 0 || mod.to_load == nullptr) {
        return PROSPERO_SYSMODULE_ERROR_FATAL;
    }

    // Unload the module and it's dependencies
    for (s64 i = 0; i < mod.num_to_load; i++) {
        const u16 dep_index = mod.to_load[i];
        ProsperoSysmoduleModuleInternal& dep_mod = g_modules_array[dep_index];
        // If this is a debug module and we're not emulating a devkit, skip it.
        if ((dep_mod.flags & ProsperoSysmoduleModuleInternalFlags::IsDebug) != 0 && !IsDevKit) {
            continue;
        }

        // If the module to unload is marked as unloaded, then return not loaded
        if (dep_mod.is_loaded == 0) {
            return PROSPERO_SYSMODULE_ERROR_UNLOADED;
        }

        // By this point, all necessary checks are performed, decrement the load count.
        dep_mod.is_loaded--;

        // If this was the last load of a module that was loaded, unload it.
        if (dep_mod.is_loaded == 0 && !g_stubbed_modules[dep_index]) {
            s32 ret = 0;
            s32 unload_ret = 0;
            if (i == 0) {
                // Unloading the module this was called on, apply args and save return.
                ret = g_libkernel->sceKernelStopUnloadModule(dep_mod.handle, argc, argv, 0, nullptr,
                                                             &unload_ret);
                if (res_out) {
                    *res_out = unload_ret;
                }
            } else {
                // Unloading a dependency, arguments are skipped and the unload result is ignored.
                ret = g_libkernel->sceKernelStopUnloadModule(dep_mod.handle, 0, nullptr, 0, nullptr,
                                                             &unload_ret);
            }

            if (ret < 0) {
                LOG_ERROR(Lib_SysModule, "module unloading failed, ret {:#x}",
                          static_cast<u32>(ret));
                return ret;
            }
        }
    }
    return PROSPERO_OK;
}

s32 preloadModulesForLibkernel() {
    // The library skips the preload for system processes and the Blu-ray Java player, and has a
    // mask of its own for processes their proc param gives one; a game has neither. libkernel and
    // libSceLibcInternal, which aren't loaded here, are kept too.
    s32 sdk_version = 0;
    if (g_libkernel->sceKernelGetProsperoCompiledSdkVersion(&sdk_version) != 0) {
        sdk_version = 0;
    }
    g_keep_loaded[1] = true;
    g_keep_loaded[2] = true;
    g_preloaded = true;

    const auto& list =
        static_cast<u32>(sdk_version) >= PreloadSdkVersion ? PreloadList : PreloadListOld;
    for (const u16 index : list) {
        if (IsSkippedByRetailPreload(index)) {
            continue;
        }
        const s32 result = loadModuleInternal(index, 0, nullptr, nullptr, true);
        // A module that isn't there is skipped. libc, or any other that fails to load, ends the
        // process, as the library raises an exception for it.
        if (result == PROSPERO_OK ||
            (result == PROSPERO_KERNEL_ERROR_ENOENT && index != LibcIndex)) {
            continue;
        }
        UNREACHABLE_MSG("{} cannot be loaded ({:#x})", g_modules_array[index].name,
                        static_cast<u32>(result));
    }
    return PROSPERO_OK;
}

s32 mapLibcForLibkernel(s32* handle) {
    // No preload, no libc to map.
    if (!g_preloaded) {
        *handle = -1;
        return 0x5d;
    }
    // The game's own libc, else the system's. The library tries the sandbox's copy between the
    // two, which is the system's here.
    if (g_libkernel->sys_dynlib_load_prx("/app0/sce_module/libc.prx", 0, handle, 0) == 0) {
        return 0;
    }
    const s32 result =
        g_libkernel->sys_dynlib_load_prx("/system/common/lib/libc.sprx", 0, handle, 0);
    if (result != 0) {
        *handle = -1;
    }
    return result;
}

bool isCalledFromSysModule(VAddr addr) {
    return std::ranges::any_of(g_modules_array, [addr](const ProsperoSysmoduleModuleInternal& mod) {
        return mod.handle > 0 && g_libkernel->isAddressInModule(mod.handle, addr);
    });
}

void resetModules() {
    for (auto& mod : g_modules_array) {
        mod.handle = -1;
        mod.is_loaded = 0;
    }
    g_stub_handle = 100;
    g_stubbed_modules.fill(false);
    g_keep_loaded.fill(false);
    g_preloaded = false;
}

} // namespace Libraries::SysModule
