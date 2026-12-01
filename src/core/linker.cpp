// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's linker.cpp: loading and finding modules. Modules are opened by
//               their guest path only, and one that can't be loaded is reported, not asserted.
//               LoadNeededModules is shadPS5's: shadPS4 waits for the game to load them.

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>
#include <fmt/ranges.h>
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/linker.h"
#include "core/memory.h"

namespace Core {

Linker::Linker(MemoryManager* memory_) : memory{memory_} {}

Linker::~Linker() = default;

s32 Linker::LoadModule(const std::filesystem::path& elf_name, bool is_dynamic) {
    std::scoped_lock lk{mutex};
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const std::string as_guest = elf_name.generic_string();
    std::unique_ptr<Core::FileSys::IFile> handle;
    if (!as_guest.empty() && as_guest.front() == '/') {
        handle = mnt->Open(as_guest, /*writable=*/false);
    }
    // TODO: host paths, for the system modules folder.
    if (!handle) {
        LOG_ERROR(Core_Linker, "Provided file {} does not exist", as_guest);
        return -1;
    }

    s32 mod_id = static_cast<s32>(m_modules.size());
    auto module =
        std::make_unique<Module>(memory, elf_name, std::move(handle), max_tls_index, mod_id);
    if (!module->IsValid()) {
        LOG_ERROR(
            Core_Linker,
            "Provided file {} is not valid ELF file. This usually indicated a corrupted dump.",
            as_guest);
        return -1;
    }

    num_static_modules += !is_dynamic;
    m_modules.emplace_back(std::move(module));

    // TODO: Core::Devtools::Widget::ModuleList::AddModule, with the devtools.

    return mod_id;
}

bool Linker::LoadNeededModules() {
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    std::vector<std::string> left_to_hle;
    const auto leave_to_hle = [&left_to_hle](const std::string& name) {
        if (std::ranges::find(left_to_hle, name) == left_to_hle.end()) {
            left_to_hle.push_back(name);
        }
    };

    // Modules loaded here are added to the end, and their needs are looked at in turn.
    for (size_t i = 0; i < m_modules.size(); i++) {
        for (const std::string name : m_modules[i]->dynamic_info.needed) {
            if (name.empty() || name.find_first_of("/\\") != std::string::npos) {
                LOG_WARNING(Core_Linker, "{} needs '{}', which is not a module's name",
                            m_modules[i]->name, name);
                continue;
            }
            std::string lower = name;
            std::ranges::transform(lower, lower.begin(),
                                   [](unsigned char c) { return std::tolower(c); });
            // libkernel is always HLE
            if (lower.starts_with("libkernel")) {
                leave_to_hle(name);
                continue;
            }

            std::string path;
            for (const char* folder : {"/app0/sce_module/", "/app0/"}) {
                if (mnt->Exists(folder + name)) {
                    path = folder + name;
                    break;
                }
            }
            if (path.empty()) {
                leave_to_hle(name);
                continue;
            }
            if (FindByName(path) != u32(-1)) {
                continue;
            }
            const s32 id = LoadModule(path);
            if (id == -1) {
                LOG_CRITICAL(Core_Linker, "Can't load {}", path);
                return false;
            }
            LOG_INFO(Core_Linker, "Loaded {} at {:#x}", path, GetModule(id)->GetBaseAddress());
        }
    }
    if (!left_to_hle.empty()) {
        LOG_INFO(Core_Linker, "Left to HLE: {}", fmt::join(left_to_hle, ", "));
    }
    return true;
}

Module* Linker::FindByAddress(VAddr address) {
    for (auto& module : m_modules) {
        const VAddr base = module->GetBaseAddress();
        if (address >= base && address < base + module->aligned_base_size) {
            return module.get();
        }
    }
    return nullptr;
}

} // namespace Core
