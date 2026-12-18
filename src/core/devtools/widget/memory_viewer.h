// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The memory viewer window. shadPS4 has no such window; it's shaped like shadPS4's
//               widgets, an open flag and Draw(), and shows guest memory with the ImGui Club memory
//               editor shadPS4 has, read-only.

// Shows 64 KiB at a time, copied each frame a page at a time with the memory manager's
// ReadMapped, so an unmapped page reads as zeros, drawn on red, instead of faulting. A search row
// finds bytes, text or an integer in the current range or all readable memory.

#pragma once

#include <cstddef>
#include <cstring> // imgui_memory_editor.h uses memset without including it
#include <functional>
#include <string>
#include <vector>
#include <imgui.h> // imgui_memory_editor.h uses ImGui without including it

#include "common/types.h"
#include "core/devtools/guest_code.h"
#include "core/devtools/widget/imgui_memory_editor.h"
#include "core/devtools/widget/memory_search.h"

namespace Core::Devtools::Widget {

class MemoryViewer {
public:
    MemoryViewer();

    bool open = false;

    // Where the memory comes from: the emulator's dynamic linker and memory when null.
    Core::DynlibsInfo* dynlib = nullptr;
    Core::MemoryManager* memory = nullptr;

    // Called with an address to show in the Disassembler ("Disassemble here").
    std::function<void(u64 address)> on_disassemble;

    void Draw();

    // Opens the window at `address`, with `length` bytes there highlighted.
    void GoTo(u64 address, std::size_t length = 1);

    static constexpr std::size_t PageSize = 4096;
    static constexpr std::size_t ViewSize = 64 * 1024;

private:
    Core::DynlibsInfo& Dynlib() const;
    Core::MemoryManager& Memory() const;
    void Read();
    bool ParseAddress(const char* text, u64* out) const;
    void DrawToolbar();
    void DrawSearch();
    void StartSearch();
    std::string HitLocation(u64 address) const;

    static ImU32 PageColor(const ImU8* mem, std::size_t off, void* user_data);

    MemoryEditor editor;
    u64 base = 0;   // the view's first byte, page aligned
    u64 target = 0; // the address last gone to
    std::vector<u8> buffer;
    std::vector<bool> readable; // per page
    std::size_t unreadable = 0;
    char address_text[96]{};
    std::string status;

    MemorySearch search;
    int search_kind = 0;  // MemorySearch::Kind
    int search_scope = 0; // 0: this range, 1: all readable memory
    char search_text[128]{};
    std::string search_error;
    int hit_index = -1;
    // The memory map when the search started, to name hits outside modules.
    std::vector<GuestCode::VirtualArea> search_areas;
};

} // namespace Core::Devtools::Widget
