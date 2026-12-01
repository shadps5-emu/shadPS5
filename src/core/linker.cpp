// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's linker.cpp: loading and finding modules. Modules are opened by
//               their guest path only, and one that can't be loaded is reported, not asserted.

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
