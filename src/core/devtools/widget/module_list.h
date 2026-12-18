// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  From shadPS4's module_list.h. The dynamic linker says whether a module is the
//               system's and whether it's HLE, and a module loaded again isn't listed twice.

#pragma once

#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Core::Devtools::Widget {

class ModuleList {
public:
    void Draw();
    bool open = false;

    // Header only, so the dynamic linker doesn't need ImGui.
    static void AddModule(std::string_view name, bool is_sys_module, bool is_lle) {
        std::scoped_lock lock{modules_mutex};
        const bool listed = std::ranges::any_of(modules, [&](const ModuleInfo& entry) {
            return entry.name == name && entry.is_lle == is_lle;
        });
        if (!listed) {
            modules.push_back({std::string{name}, is_sys_module, is_lle});
        }
    }

private:
    struct ModuleInfo {
        std::string name;
        bool is_sys_module;
        bool is_lle;
    };

    static inline std::mutex modules_mutex;
    static inline std::vector<ModuleInfo> modules;
};

} // namespace Core::Devtools::Widget
