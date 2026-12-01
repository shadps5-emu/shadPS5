// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-29  From shadPS4's symbols_resolver.cpp, without the debug dump.

#include "common/assert.h"
#include "core/loader/symbols_resolver.h"

namespace Core::Loader {

void SymbolsResolver::AddSymbol(const SymbolResolver& s, u64 virtual_addr) {
    m_symbols.emplace_back(s, virtual_addr);
}

std::string_view SymbolsResolver::SymbolTypeToS(SymbolType sym_type) {
    switch (sym_type) {
    case SymbolType::Unknown:
        return "Unknown";
    case SymbolType::Function:
        return "Function";
    case SymbolType::Object:
        return "Object";
    case SymbolType::Tls:
        return "Tls";
    case SymbolType::NoType:
        return "NoType";
    default:
        UNREACHABLE();
    }
}

const SymbolRecord* SymbolsResolver::FindSymbol(const SymbolResolver& s) const {
    for (u32 i = 0; i < m_symbols.size(); i++) {
        if (m_symbols[i].symbol == s) {
            return &m_symbols[i];
        }
    }

    // LOG_INFO(Core_Linker, "Unresolved! {}", name);
    return nullptr;
}

bool SymbolResolver::operator==(SymbolResolver const& o) const {
    // not checking the version and type as they're ignored on real hardware as well
    return this->name == o.name && this->library == o.library && this->module == o.module;
}

} // namespace Core::Loader
