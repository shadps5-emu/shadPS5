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
//                   directory's ps5/system/common/lib, where shadPS4 has a sys_modules folder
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

#include <array>
#include <cstring>
#include <string>
#include <string_view>

#include "common/logging/log.h"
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
s32 resolveModuleId(s32 id) {
    return static_cast<u32>(id) == 0x80000096u ? 0xae : id;
}

// shadPS5 is a retail console: debug modules don't load.
constexpr bool IsDevKit = false;

// Where the PS5 keeps its system modules.
constexpr std::string_view SystemLibDir = "/system/common/lib";

// libkernel's preload list, as indexes into g_modules_array.
// 10: libSceRtc (internal id 0x80000020).
constexpr auto PreloadList = std::to_array<u32>({10});

// The handles of modules that count as loaded without a file.
s32 g_stub_handle = 100;

// The modules that count as loaded with nothing loaded, which unloading leaves alone.
std::array<bool, g_num_modules> g_stubbed_modules{};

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

s32 loadModuleInternal(s32 index, s32 argc, const void* argv, s32* res_out) {
    // If the module is already loaded, increment is_loaded and return PROSPERO_OK.
    ProsperoSysmoduleModuleInternal& mod = g_modules_array[index];
    if (mod.is_loaded > 0) {
        mod.is_loaded++;
        return PROSPERO_OK;
    }

    s32 start_result = 0;
    // Most of the logic the actual module has here is to get the correct location of this module.
    // Since we only care about a small subset of LLEs, we can simplify this logic.
    if ((mod.flags & ProsperoSysmoduleModuleInternalFlags::IsGame) != 0) {
        std::string guest_path = std::string("/app0/sce_module/").append(mod.name);
        guest_path.append(".prx");
        const s32 result = g_libkernel->sceKernelLoadStartModuleForSysmodule(
            guest_path.c_str(), argc, argv, 0, nullptr, &start_result);
        // If the module is missing, the library prints a very helpful message for developers.
        // We'll just log an error.
        if (result < 0) {
            LOG_ERROR(Lib_SysModule, "Failed to load game library {}", guest_path);
            return result;
        }
        // libkernel validated the module parameters and ran its DT_INIT entrypoint.
        mod.handle = result;
        mod.is_loaded++;
    } else {
        // A system module, from the PS5's /system/common/lib. libkernel loads it when it may
        // load from there and is there, and otherwise its HLE module, when there is one.
        const std::string mod_name = std::string(mod.name).append(".sprx");
        const std::string guest_path = std::string(SystemLibDir).append("/").append(mod_name);
        const s32 handle = g_libkernel->sceKernelLoadStartModuleForSysmodule(
            guest_path.c_str(), argc, argv, 0, nullptr, &start_result);
        if (handle >= 0) {
            mod.handle = handle;
            g_stubbed_modules[index] = false;
        } else if (handle == PROSPERO_KERNEL_ERROR_ENOENT) {
            if (Libraries::IsSystemModuleLleAllowed(mod_name)) {
                LOG_WARNING(Loader, "{} isn't in {} and has no HLE: its functions stay unresolved",
                            mod_name, SystemLibDir);
            }
            // Some internal checks rely on a handle, stub a valid one.
            mod.handle = g_stub_handle++;
            g_stubbed_modules[index] = true;
            start_result = PROSPERO_OK;
        } else {
            LOG_ERROR(Lib_SysModule, "Failed to load system library {}: {:#x}", mod_name, handle);
            return handle;
        }

        // Mark module as loaded.
        mod.is_loaded++;
    }

    // Only successful loads will reach here
    if (res_out != nullptr) {
        *res_out = start_result;
    }

    return PROSPERO_OK;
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

    // Loop through every module that requires loading, in reverse order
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

    ProsperoSysmoduleModuleInternal mod{};
    for (ProsperoSysmoduleModuleInternal row : g_modules_array) {
        if (row.id == static_cast<u32>(id)) {
            mod = row;
            break;
        }
    }

    // If we failed to locate the module, return invalid id.
    if (mod.id != static_cast<u32>(id) || mod.id == 0) {
        return PROSPERO_SYSMODULE_ERROR_INVALID_VALUE;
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
    for (u32 module_index : PreloadList) {
        // Load the actual module
        s32 result = loadModuleInternal(module_index, 0, nullptr, nullptr);
        if (result != PROSPERO_OK) {
            LOG_CRITICAL(Lib_SysModule, "Failed to preload {}, expect crashes",
                         g_modules_array[module_index].name);
        }
    }
    return PROSPERO_OK;
}

void resetModules() {
    for (auto& mod : g_modules_array) {
        mod.handle = -1;
        mod.is_loaded = 0;
    }
    g_stub_handle = 100;
    g_stubbed_modules.fill(false);
}

} // namespace Libraries::SysModule
