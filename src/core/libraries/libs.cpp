// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's libs.cpp.
//   2026-12-13  shadPS4's HLE module registry: only libkernel is HLE so far, and no system
//               module is allowed to load as LLE in place of an HLE one yet. No guest clock or
//               per-game modules folder yet.

#include <algorithm>
#include <array>

#include "agc/agc.h"
#include "common/logging/log.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/libs.h"

namespace Libraries {

static constexpr HleSysModule HLE_LIBRARIES[] = {{"libkernel.sprx", Libraries::Kernel::RegisterLib},
                                                 {"libSceAgc.sprx", Libraries::Agc::RegisterLib}};

// System modules that load as LLE when the game ships them or the firmware has them, with the HLE
// module to use when they don't. None yet.
static constexpr std::array<HleSysModule, 0> ALLOWED_LLE_MODULES{};

static const HleSysModule* FindAllowedLleModule(std::string_view module_name) {
    const auto it = std::ranges::find_if(ALLOWED_LLE_MODULES, [&](const HleSysModule& module) {
        return module_name == module.module_name;
    });
    return it == std::end(ALLOWED_LLE_MODULES) ? nullptr : &*it;
}

bool IsSystemModuleLleAllowed(std::string_view module_name) {
    return FindAllowedLleModule(module_name) != nullptr;
}

const HleModuleDefinition* FindOrRegisterHleModule(HleModuleRegistry& hle_modules,
                                                   std::string_view module_name) {
    if (const auto* definition = hle_modules.FindModule(module_name)) {
        return definition;
    }
    if (const auto* lle_entry = FindAllowedLleModule(module_name);
        lle_entry && lle_entry->callback) {
        auto name = lle_entry->module_name;
        if (name.ends_with(".sprx")) {
            name.remove_suffix(5);
        }
        return &hle_modules.RegisterModule(name, lle_entry->callback);
    }
    return nullptr;
}

void InitHLELibs(HleModuleRegistry& hle_modules) {
    // TODO: the guest clock, and the per-game modules folder that turns HLE modules into LLE.
    LOG_INFO(Lib_Kernel, "Initializing HLE libraries");
    for (const auto& lib : HLE_LIBRARIES) {
        auto filename = lib.module_name;
        if (filename.ends_with(".sprx")) {
            filename.remove_suffix(5);
        }
        hle_modules.RegisterModule(filename, lib.callback);
    }
}

} // namespace Libraries
