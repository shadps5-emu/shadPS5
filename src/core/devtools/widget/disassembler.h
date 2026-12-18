// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The disassembler window. shadPS4 has no such window; it's shaped like shadPS4's
//               widgets, an open flag and Draw().

// Reads the loaded modules' code and the instruction patcher's trampolines, and changes nothing:
// a module list, an address box (hex, or "module+offset"), back and forward, calls and jumps
// followed by double-click, imports named through their GOT slot, and instructions whose bytes
// differ from the ELF file marked with the ELF's instruction.

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "common/types.h"
#include "core/devtools/guest_code.h"

namespace Core::Devtools::Widget {

class Disassembler {
public:
    bool open = false;

    // Where the code comes from: the emulator's dynamic linker and memory when null.
    Core::DynlibsInfo* dynlib = nullptr;
    Core::MemoryManager* memory = nullptr;

    // Called with an address to show in the Memory Viewer (the line's
    // context menu).
    std::function<void(u64 address)> on_show_memory;

    void Draw();

    // Shows address (and remembers where the window was, for Back).
    void GoTo(u64 address);

private:
    GuestCode::Reader Reader();
    void RefreshModules();
    // Decodes a page at `at`, with up to `context` instructions before it.
    void Load(u64 at, std::size_t context);
    void LoadEarlier();
    void LoadLater();
    bool ParseAddress(const char* text, u64* out) const;
    const GuestCode::Module* ModuleOf(u64 address) const;
    void DrawToolbar();
    void DrawListing();

    std::vector<GuestCode::Module> modules;
    std::vector<GuestCode::Instruction> lines;
    u64 address = 0;  // the first line's
    u64 selected = 0; // 0: none
    bool scroll_to_selected = false;
    std::vector<u64> back;
    std::vector<u64> forward;
    char address_text[96]{};
    std::string status;
};

} // namespace Core::Devtools::Widget
