// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The disassembler window; see disassembler.h. A module chosen from the list is gone
//               to after the list, and the toolbar keeps a copy of the current module: going
//               anywhere reloads the list.

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <imgui.h>

#include "common/singleton.h"
#include "core/devtools/widget/disassembler.h"
#include "core/linker.h"
#include "core/memory.h"

namespace Core::Devtools::Widget {

namespace G = GuestCode;

namespace {

constexpr std::size_t PageLines = 256;
constexpr std::size_t EarlierLines = 128;
// Instructions shown above an address that is gone to, for context.
constexpr std::size_t ContextLines = 16;

const ImVec4 Orange{1.0f, 0.55f, 0.2f, 1.0f};
const ImVec4 Green{0.45f, 0.85f, 0.45f, 1.0f};
const ImVec4 Grey{0.6f, 0.6f, 0.6f, 1.0f};
const ImVec4 Red{1.0f, 0.35f, 0.35f, 1.0f};

std::string Hex(u64 v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016" PRIx64, v);
    return buf;
}

std::string BytesText(const G::Instruction& i) {
    std::string s;
    char buf[4];
    for (std::size_t b = 0; b < i.length; ++b) {
        std::snprintf(buf, sizeof(buf), b == 0 ? "%02x" : " %02x", i.bytes[b]);
        s += buf;
    }
    return s;
}

std::string LineText(const G::Instruction& i) {
    std::string s = Hex(i.address) + "  " + BytesText(i) + "  " + i.text;
    if (!i.comment.empty()) {
        s += "  ; " + i.comment;
    }
    if (i.patched) {
        s += "  ; patched, ELF: " + i.elf_text;
    }
    return s;
}

} // namespace

G::Reader Disassembler::Reader() {
    return G::LiveReader(linker != nullptr ? *linker : *Common::Singleton<Core::Linker>::Instance(),
                         memory != nullptr ? *memory : *Memory::Instance());
}

void Disassembler::RefreshModules() {
    modules =
        G::ListModules(linker != nullptr ? *linker : *Common::Singleton<Core::Linker>::Instance());
}

const G::Module* Disassembler::ModuleOf(u64 at) const {
    for (const auto& m : modules) {
        if (at >= m.base && at - m.base < m.size) {
            return &m;
        }
    }
    return nullptr;
}

void Disassembler::Load(u64 at, std::size_t context) {
    RefreshModules();
    std::size_t index = 0;
    lines = G::DisassembleAround(Reader(), at, context, PageLines - context - 1, &index);
    address = lines.empty() ? at : lines.front().address;
    std::snprintf(address_text, sizeof(address_text), "%016" PRIx64, at);
    if (lines.empty()) {
        status = "No guest code at " + Hex(at) +
                 " (only the loaded modules' code and their patch trampolines can be read)";
        return;
    }
    std::size_t patched = 0;
    for (const auto& i : lines) {
        patched += i.patched ? 1 : 0;
    }
    status.clear();
    if (const auto* m = ModuleOf(at); m != nullptr) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "+0x%" PRIx64, at - m->base);
        status = m->name + buf + "   ";
    }
    status += std::to_string(lines.size()) + " instructions";
    if (patched != 0) {
        status += ", " + std::to_string(patched) + " differ from the ELF file";
    }
}

void Disassembler::GoTo(u64 at) {
    if (!lines.empty() && at != address) {
        back.push_back(selected != 0 ? selected : address);
        forward.clear();
    }
    Load(at, ContextLines);
    selected = at;
    scroll_to_selected = true;
}

void Disassembler::LoadEarlier() {
    std::size_t index = 0;
    auto earlier = G::DisassembleAround(Reader(), address, EarlierLines, 0, &index);
    if (index == 0) {
        status = "No code that decodes cleanly before " + Hex(address);
        return;
    }
    const u64 keep = selected;
    Load(earlier.front().address, 0);
    selected = keep;
    scroll_to_selected = true;
}

void Disassembler::LoadLater() {
    if (lines.empty()) {
        return;
    }
    const auto& last = lines.back();
    const u64 next = last.address + last.length;
    Load(next, ContextLines);
    selected = next;
    scroll_to_selected = true;
}

bool Disassembler::ParseAddress(const char* text, u64* out) const {
    std::string s(text);
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == ' ' || c == '\''; }),
            s.end());
    if (s.empty()) {
        return false;
    }
    u64 base = 0;
    if (const auto plus = s.find('+'); plus != std::string::npos) {
        // "eboot.bin+0x1234"
        const auto name = s.substr(0, plus);
        const auto it = std::find_if(modules.begin(), modules.end(),
                                     [&](const G::Module& m) { return m.name == name; });
        if (it == modules.end()) {
            return false;
        }
        base = it->base;
        s = s.substr(plus + 1);
    }
    char* end = nullptr;
    const u64 value = std::strtoull(s.c_str(), &end, 16);
    if (end == s.c_str() || *end != '\0') {
        return false;
    }
    *out = base + value;
    return true;
}

void Disassembler::DrawToolbar() {
    using namespace ImGui;

    // A copy: going anywhere reloads the module list.
    const auto current_module = [this]() -> std::optional<G::Module> {
        const auto* m = ModuleOf(address);
        return m != nullptr ? std::optional<G::Module>{*m} : std::nullopt;
    };
    auto current = current_module();
    SetNextItemWidth(260.0f);
    if (BeginCombo("##module", current ? current->name.c_str() : "Module")) {
        // GoTo reloads the modules, so the one chosen is gone to after the list.
        RefreshModules();
        std::optional<u64> chosen;
        for (const auto& m : modules) {
            char label[256];
            std::snprintf(label, sizeof(label), "%s  %016" PRIx64 "##%" PRIx64, m.name.c_str(),
                          m.base, m.base);
            if (Selectable(label, current && current->base == m.base)) {
                chosen = m.entry != 0 ? m.entry : (m.code.empty() ? m.base : m.code.front().start);
            }
        }
        if (modules.empty()) {
            TextDisabled("No modules loaded");
        }
        EndCombo();
        if (chosen) {
            GoTo(*chosen);
        }
        current = current_module();
    }
    SameLine();
    BeginDisabled(!current || current->entry == 0);
    if (Button("Entry") && current) {
        GoTo(current->entry);
    }
    EndDisabled();
    SameLine();
    BeginDisabled(!current || current->code.empty());
    if (Button("Code start") && current) {
        GoTo(current->code.front().start);
    }
    EndDisabled();

    SameLine();
    SetNextItemWidth(220.0f);
    const bool entered =
        InputTextWithHint("##address", "address, or module+offset", address_text,
                          sizeof(address_text), ImGuiInputTextFlags_EnterReturnsTrue);
    SameLine();
    if (Button("Go") || entered) {
        RefreshModules();
        u64 at = 0;
        if (ParseAddress(address_text, &at)) {
            GoTo(at);
        } else {
            status = std::string("Not an address: ") + address_text;
        }
    }

    SameLine();
    BeginDisabled(back.empty());
    if (ArrowButton("##back", ImGuiDir_Left)) {
        forward.push_back(selected != 0 ? selected : address);
        const u64 at = back.back();
        back.pop_back();
        Load(at, ContextLines);
        selected = at;
        scroll_to_selected = true;
    }
    EndDisabled();
    SameLine();
    BeginDisabled(forward.empty());
    if (ArrowButton("##forward", ImGuiDir_Right)) {
        back.push_back(selected != 0 ? selected : address);
        const u64 at = forward.back();
        forward.pop_back();
        Load(at, ContextLines);
        selected = at;
        scroll_to_selected = true;
    }
    EndDisabled();
    SameLine();
    BeginDisabled(lines.empty() && address == 0);
    if (Button("Refresh")) {
        const u64 keep = selected;
        Load(address, 0);
        selected = keep;
    }
    EndDisabled();

    if (!status.empty()) {
        if (lines.empty()) {
            TextColored(Red, "%s", status.c_str());
        } else {
            TextUnformatted(status.c_str());
        }
    } else {
        TextDisabled(
            "Pick a module, or enter an address. Double-click a call or jump to follow it.");
    }
}

void Disassembler::DrawListing() {
    using namespace ImGui;

    if (lines.empty()) {
        return;
    }
    if (SmallButton("Earlier")) {
        LoadEarlier();
    }
    SameLine();
    if (SmallButton("Later")) {
        LoadLater();
    }

    constexpr ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_SizingFixedFit;
    if (!BeginTable("##listing", 5, flags)) {
        return;
    }
    TableSetupScrollFreeze(0, 1);
    TableSetupColumn("Address");
    TableSetupColumn("Location");
    TableSetupColumn("Bytes");
    TableSetupColumn("Instruction");
    TableSetupColumn("Notes", ImGuiTableColumnFlags_WidthStretch);
    TableHeadersRow();

    std::optional<u64> follow;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(lines.size()));
    if (scroll_to_selected) {
        // Make sure the selected row is laid out so SetScrollHereY reaches it.
        for (std::size_t n = 0; n < lines.size(); ++n) {
            if (lines[n].address == selected) {
                clipper.IncludeItemByIndex(static_cast<int>(n));
                break;
            }
        }
    }
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const auto& i = lines[static_cast<std::size_t>(row)];
            PushID(row);
            TableNextRow();

            TableSetColumnIndex(0);
            const bool is_selected = i.address == selected;
            if (Selectable(Hex(i.address).c_str(), is_selected,
                           ImGuiSelectableFlags_SpanAllColumns |
                               ImGuiSelectableFlags_AllowDoubleClick)) {
                selected = i.address;
                if (IsMouseDoubleClicked(ImGuiMouseButton_Left) && i.is_branch) {
                    follow = i.target;
                }
            }
            if (is_selected && scroll_to_selected) {
                SetScrollHereY(0.3f);
                scroll_to_selected = false;
            }
            if (BeginPopupContextItem("##line")) {
                if (MenuItem("Follow", nullptr, false, i.is_branch)) {
                    follow = i.target;
                }
                if (MenuItem("Go to memory operand", nullptr, false, i.memory != 0)) {
                    follow = i.memory;
                }
                if (MenuItem("Show in memory viewer", nullptr, false,
                             static_cast<bool>(on_show_memory))) {
                    on_show_memory(i.address);
                }
                if (MenuItem("Show memory operand in memory viewer", nullptr, false,
                             on_show_memory && i.memory != 0)) {
                    on_show_memory(i.memory);
                }
                if (MenuItem("Copy line")) {
                    SetClipboardText(LineText(i).c_str());
                }
                if (MenuItem("Copy address")) {
                    SetClipboardText(Hex(i.address).c_str());
                }
                EndPopup();
            }

            TableSetColumnIndex(1);
            if (const auto* m = ModuleOf(i.address); m != nullptr) {
                TextColored(Grey, "%s+0x%" PRIx64, m->name.c_str(), i.address - m->base);
            }
            TableSetColumnIndex(2);
            TextColored(Grey, "%s", BytesText(i).c_str());
            TableSetColumnIndex(3);
            if (i.patched) {
                TextColored(Orange, "%s", i.text.c_str());
            } else if (!i.valid) {
                TextColored(Red, "%s", i.text.c_str());
            } else {
                TextUnformatted(i.text.c_str());
            }
            TableSetColumnIndex(4);
            if (!i.comment.empty()) {
                TextColored(Green, "%s", i.comment.c_str());
                if (i.patched) {
                    SameLine();
                }
            }
            if (i.patched) {
                TextColored(Orange, "patched; ELF: %s", i.elf_text.c_str());
            }
            PopID();
        }
    }
    EndTable();

    if (follow) {
        GoTo(*follow);
    }
}

void Disassembler::Draw() {
    if (!open) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(1000, 600), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Disassembler", &open)) {
        ImGui::End();
        return;
    }
    DrawToolbar();
    ImGui::Separator();
    DrawListing();
    ImGui::End();
}

} // namespace Core::Devtools::Widget
