// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  From shadPS4's module_list.h. There's no system modules folder: modules loaded
//               from files are the game's. AddModule's search captures only the name it uses.

#pragma once

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>
#include "common/elf_info.h"
#include "common/path_util.h"

namespace Core::Devtools::Widget {

class ModuleList {
public:
    ModuleList() = default;
    ~ModuleList() = default;

    void Draw();
    bool open = false;

    // There's no system modules folder yet: every module loaded from a file is the game's.
    static bool IsSystemModule([[maybe_unused]] const std::filesystem::path& path) {
        return false;
    }

    static bool IsSystemModule(const std::string& name) {
        const auto game_modules_path = Common::ElfInfo::Instance().GetGameFolder() / "sce_module";
        const auto prx_path = game_modules_path / name;

        if (!std::filesystem::exists(prx_path)) {
            return true;
        }
        return false;
    }

    static void AddModule(const std::string& name, std::filesystem::path path) {
        if (name == "eboot.bin") {
            return;
        }
        std::scoped_lock lock(modules_mutex);
        modules.push_back({name, IsSystemModule(path), true});
    }

    static void AddModule(std::string name) {
        name = name + ".prx";
        std::scoped_lock lock(modules_mutex);

        bool is_sys_module = IsSystemModule(name);
        bool is_lle = false;
        auto it = std::find_if(modules.begin(), modules.end(), [&name](const ModuleInfo& entry) {
            return entry.name == name && !entry.is_lle;
        });

        if (it == modules.end()) {
            modules.push_back({name, is_sys_module, is_lle});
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