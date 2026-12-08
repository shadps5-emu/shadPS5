// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The memory viewer window; see memory_viewer.h.

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <imgui.h>

#include "common/singleton.h"
#include "core/devtools/widget/memory_viewer.h"
#include "core/linker.h"
#include "core/memory.h"

namespace Core::Devtools::Widget {

namespace {

constexpr ImU32 UnreadableColor = IM_COL32(150, 30, 30, 140);

} // namespace

MemoryViewer::MemoryViewer() : buffer(ViewSize), readable(ViewSize / PageSize, false) {
    editor.ReadOnly = true;
    editor.OptShowDataPreview = true;
    editor.OptAddrDigitsCount = 16;
    editor.BgColorFn = &MemoryViewer::PageColor;
    editor.UserData = this;
}

Core::Linker& MemoryViewer::Linker() const {
    return linker != nullptr ? *linker : *Common::Singleton<Core::Linker>::Instance();
}

Core::MemoryManager& MemoryViewer::Memory() const {
    return memory != nullptr ? *memory : *Core::Memory::Instance();
}

ImU32 MemoryViewer::PageColor(const ImU8*, std::size_t off, void* user_data) {
    const auto* self = static_cast<const MemoryViewer*>(user_data);
    const auto page = off / PageSize;
    return page < self->readable.size() && !self->readable[page] ? UnreadableColor : 0;
}

void MemoryViewer::Read() {
    unreadable = 0;
    for (std::size_t page = 0; page < readable.size(); ++page) {
        u8* dst = buffer.data() + page * PageSize;
        const u64 at = base + page * PageSize;
        // A wrapped address cannot be read.
        const bool ok = at >= base && Memory().ReadMapped(at, dst, PageSize) == PageSize;
        if (!ok) {
            std::memset(dst, 0, PageSize);
            ++unreadable;
        }
        readable[page] = ok;
    }
}

void MemoryViewer::GoTo(u64 address, std::size_t length) {
    open = true;
    target = address;
    base = address & ~static_cast<u64>(PageSize - 1);
    std::snprintf(address_text, sizeof(address_text), "%016" PRIx64, address);
    const auto off = static_cast<std::size_t>(address - base);
    editor.GotoAddrAndHighlight(off, std::min(off + std::max<std::size_t>(length, 1), ViewSize));
    status.clear();
}

void MemoryViewer::StartSearch() {
    search_error.clear();
    hit_index = -1;
    std::vector<u8> pattern;
    if (!MemorySearch::ParsePattern(static_cast<MemorySearch::Kind>(search_kind), search_text,
                                    &pattern, &search_error)) {
        return;
    }
    search_areas = GuestCode::ListAreas(Memory());
    std::vector<MemorySearch::Range> ranges;
    if (search_scope == 0) {
        const auto it = std::find_if(search_areas.begin(), search_areas.end(), [&](const auto& a) {
            return target >= a.start && target - a.start < a.size;
        });
        if (it == search_areas.end()) {
            search_error = "the current address is in no range of the memory map";
            return;
        }
        ranges.emplace_back(it->start, it->start + it->size);
    } else {
        for (const auto& a : search_areas) {
            if (a.readable) {
                ranges.emplace_back(a.start, a.start + a.size);
            }
        }
        if (ranges.empty()) {
            search_error = "no readable memory";
            return;
        }
    }
    search.Start(std::move(pattern), std::move(ranges),
                 [&memory = Memory()](u64 address, void* dst, std::size_t size) {
                     return static_cast<std::size_t>(memory.ReadMapped(address, dst, size));
                 });
}

std::string MemoryViewer::HitLocation(u64 address) const {
    std::string where = GuestCode::LiveReader(Linker(), Memory()).locate(address);
    if (!where.empty()) {
        return where;
    }
    for (const auto& a : search_areas) {
        if (address >= a.start && address - a.start < a.size) {
            char text[160];
            std::snprintf(text, sizeof(text), "%s+0x%" PRIx64 " (%s)",
                          a.name.empty() ? "range" : a.name.c_str(), address - a.start,
                          a.type.c_str());
            return text;
        }
    }
    return {};
}

void MemoryViewer::DrawSearch() {
    using namespace ImGui;

    static constexpr const char* Kinds[] = {"Hex bytes", "Text", "u32", "u64"};
    static constexpr const char* Scopes[] = {"This range", "All readable memory"};
    SetNextItemWidth(100.0f);
    Combo("##kind", &search_kind, Kinds, IM_ARRAYSIZE(Kinds));
    SameLine();
    SetNextItemWidth(220.0f);
    const char* hint = search_kind == 0 ? "48 8b 05" : search_kind == 1 ? "text" : "1234 or 0x4d2";
    const bool entered = InputTextWithHint("##find", hint, search_text, sizeof(search_text),
                                           ImGuiInputTextFlags_EnterReturnsTrue);
    SameLine();
    SetNextItemWidth(170.0f);
    Combo("##scope", &search_scope, Scopes, IM_ARRAYSIZE(Scopes));
    SameLine();
    if (search.Running()) {
        if (Button("Cancel")) {
            search.Cancel();
        }
    } else if (Button("Find") || entered) {
        StartSearch();
    }

    if (search.Running()) {
        search.Step();
    }

    if (!search_error.empty()) {
        TextColored(ImVec4{1.0f, 0.35f, 0.35f, 1.0f}, "%s", search_error.c_str());
        return;
    }
    if (search.Total() == 0) {
        return;
    }
    const auto& hits = search.Hits();
    if (search.Running()) {
        const float done = static_cast<float>(static_cast<double>(search.Searched()) /
                                              static_cast<double>(search.Total()));
        char overlay[96];
        std::snprintf(overlay, sizeof(overlay), "%.0f MiB of %.0f MiB, %zu found",
                      static_cast<double>(search.Searched()) / 1048576.0,
                      static_cast<double>(search.Total()) / 1048576.0, hits.size());
        ProgressBar(done, ImVec2(-FLT_MIN, 0), overlay);
    } else {
        Text("%zu found%s%s", hits.size(),
             search.HitLimit() ? " (the first ones; there may be more)" : "",
             search.Cancelled() ? " (cancelled)" : "");
    }
    if (hits.empty()) {
        return;
    }
    SameLine();
    BeginDisabled(hit_index <= 0);
    if (ArrowButton("##prev", ImGuiDir_Up)) {
        hit_index--;
        GoTo(hits[hit_index], search.PatternSize());
    }
    EndDisabled();
    SameLine();
    BeginDisabled(hit_index + 1 >= static_cast<int>(hits.size()));
    if (ArrowButton("##next", ImGuiDir_Down)) {
        hit_index++;
        GoTo(hits[hit_index], search.PatternSize());
    }
    EndDisabled();

    if (BeginChild("##hits", ImVec2(0, 110.0f), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(hits.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                char label[48];
                std::snprintf(label, sizeof(label), "%016" PRIx64 "##hit%d", hits[i], i);
                if (Selectable(label, i == hit_index, ImGuiSelectableFlags_AllowOverlap)) {
                    hit_index = i;
                    GoTo(hits[i], search.PatternSize());
                }
                SameLine();
                TextDisabled("%s", HitLocation(hits[i]).c_str());
            }
        }
    }
    EndChild();
}

bool MemoryViewer::ParseAddress(const char* text, u64* out) const {
    std::string s(text);
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == ' ' || c == '\''; }),
            s.end());
    if (s.empty()) {
        return false;
    }
    u64 offset_base = 0;
    if (const auto plus = s.find('+'); plus != std::string::npos) {
        // "eboot.bin+0x1234", as in the Disassembler.
        const auto name = s.substr(0, plus);
        const auto modules = GuestCode::ListModules(Linker());
        const auto it = std::find_if(modules.begin(), modules.end(),
                                     [&](const GuestCode::Module& m) { return m.name == name; });
        if (it == modules.end()) {
            return false;
        }
        offset_base = it->base;
        s = s.substr(plus + 1);
    }
    char* end = nullptr;
    const u64 value = std::strtoull(s.c_str(), &end, 16);
    if (end == s.c_str() || *end != '\0') {
        return false;
    }
    *out = offset_base + value;
    return true;
}

void MemoryViewer::DrawToolbar() {
    using namespace ImGui;

    SetNextItemWidth(220.0f);
    const bool entered =
        InputTextWithHint("##address", "address, or module+offset", address_text,
                          sizeof(address_text), ImGuiInputTextFlags_EnterReturnsTrue);
    SameLine();
    if (Button("Go") || entered) {
        u64 at = 0;
        if (ParseAddress(address_text, &at)) {
            GoTo(at);
        } else {
            status = std::string("Not an address: ") + address_text;
        }
    }
    SameLine();
    BeginDisabled(base < ViewSize);
    if (Button("- 64 KiB")) {
        GoTo(base - ViewSize);
    }
    EndDisabled();
    SameLine();
    if (Button("+ 64 KiB")) {
        GoTo(base + ViewSize);
    }
    SameLine();
    // The selected byte, or the address gone to.
    const u64 at = editor.DataPreviewAddr != static_cast<std::size_t>(-1)
                       ? base + editor.DataPreviewAddr
                       : target;
    BeginDisabled(!on_disassemble);
    if (Button("Disassemble here") && on_disassemble) {
        on_disassemble(at);
    }
    EndDisabled();

    if (base == 0 && target == 0 && status.empty()) {
        TextDisabled("Enter an address, or double-click a range in the Memory map window.");
    } else if (!status.empty()) {
        TextColored(ImVec4{1.0f, 0.35f, 0.35f, 1.0f}, "%s", status.c_str());
    } else if (unreadable == readable.size()) {
        TextColored(ImVec4{1.0f, 0.35f, 0.35f, 1.0f},
                    "%016" PRIx64 "-%016" PRIx64 ": nothing readable", base, base + ViewSize - 1);
    } else if (unreadable != 0) {
        Text("%016" PRIx64 "-%016" PRIx64 ": %zu of %zu pages are not readable (red, shown as 0)",
             base, base + ViewSize - 1, unreadable, readable.size());
    } else {
        Text("%016" PRIx64 "-%016" PRIx64 ", read-only, refreshed every frame", base,
             base + ViewSize - 1);
    }
}

void MemoryViewer::Draw() {
    if (!open) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(720, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Memory viewer", &open)) {
        ImGui::End();
        return;
    }
    Read();
    DrawToolbar();
    DrawSearch();
    ImGui::Separator();
    editor.DrawContents(buffer.data(), buffer.size(), static_cast<std::size_t>(base));
    ImGui::End();
}

} // namespace Core::Devtools::Widget
