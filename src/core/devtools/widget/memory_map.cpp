// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's memory_map.cpp, on VmMap and DmemManager. The ranges are copied
//               under their locks and drawn after. A virtual range's row opens the memory viewer
//               when double-clicked.

#include <cinttypes>
#include <cstdio>
#include <shared_mutex>
#include <string>
#include <vector>
#include <imgui.h>

#include "core/devtools/guest_code.h"
#include "core/devtools/widget/memory_map.h"
#include "core/kernel/kernel.h"

using namespace ImGui;

namespace Core::Devtools::Widget {

namespace {

struct Row {
    u64 start;
    u64 size;
    const char* type;
    std::string prot;
    std::string name;
};

// CPU read, write and execute, then GPU read and write.
std::string ProtName(MemoryProt prot) {
    const auto bit = [prot](MemoryProt flag, char letter) {
        return True(prot & flag) ? letter : '-';
    };
    return {bit(MemoryProt::CpuRead, 'r'), bit(MemoryProt::CpuWrite, 'w'),
            bit(MemoryProt::CpuExec, 'x'), ' ',
            bit(MemoryProt::GpuRead, 'r'), bit(MemoryProt::GpuWrite, 'w')};
}

const char* MtypeName(DmemMemoryType mtype) {
    static constexpr const char* Names[] = {
        "WbOnion",          "WbOnionNonVolatile",  "WcGarlicVolatile", "WcGarlic",
        "WtOnionVolatile",  "WtOnionNonVolatile",  "WpOnionVolatile",  "WpOnionNonVolatile",
        "UcGarlicVolatile", "UcGarlicNonVolatile", "WbGarlic",
    };
    const auto index = static_cast<u32>(mtype);
    return index < std::size(Names) ? Names[index] : "Other";
}

std::vector<Row> VirtualRows() {
    auto& map = Memory::Instance()->GetVmMap();
    std::shared_lock lock{map.lock};
    std::vector<Row> rows;
    for (const auto& entry : map.GetTree()) {
        rows.push_back({entry.start, entry.Size(), GuestCode::EntryTypeName(entry),
                        ProtName(entry.protection), entry.name});
    }
    return rows;
}

std::vector<Row> DirectRows() {
    std::vector<Row> rows;
    Memory::Instance()->GetDmemManager().ForEachEntry([&rows](const DmemEntry& entry) {
        if (!entry.is_free) {
            rows.push_back({entry.start, entry.Size(), MtypeName(entry.mtype), {}, {}});
        }
    });
    return rows;
}

} // namespace

void MemoryMapViewer::Draw() {
    SetNextWindowSize({600.0f, 500.0f}, ImGuiCond_FirstUseEver);
    if (!Begin("Memory map", &open)) {
        End();
        return;
    }

    if (RadioButton("VMem", showing_vma)) {
        showing_vma = true;
    }
    SameLine();
    if (RadioButton("DMem", !showing_vma)) {
        showing_vma = false;
    }

    const std::vector<Row> rows = showing_vma ? VirtualRows() : DirectRows();
    const int columns = showing_vma ? 5 : 3;
    if (BeginTable(showing_vma ? "vmem" : "dmem", columns,
                   ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_RowBg |
                       ImGuiTableFlags_SizingFixedFit)) {
        TableSetupColumn("Address");
        TableSetupColumn("Size");
        TableSetupColumn("Type");
        if (showing_vma) {
            TableSetupColumn("Prot");
            TableSetupColumn("Name");
        }
        TableHeadersRow();

        for (const Row& row : rows) {
            TableNextRow();
            TableNextColumn();
            PushID(reinterpret_cast<void*>(row.start));
            const bool clicked = Selectable("##row", false,
                                            ImGuiSelectableFlags_SpanAllColumns |
                                                ImGuiSelectableFlags_AllowDoubleClick |
                                                ImGuiSelectableFlags_AllowOverlap);
            PopID();
            if (showing_vma && clicked && IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                on_open_address) {
                on_open_address(row.start);
            }
            SameLine(0.0f, 0.0f);
            Text("%" PRIX64, row.start);
            TableNextColumn();
            Text("%" PRIX64, row.size);
            TableNextColumn();
            TextUnformatted(row.type);
            if (showing_vma) {
                TableNextColumn();
                TextUnformatted(row.prot.c_str());
                TableNextColumn();
                TextUnformatted(row.name.c_str());
            }
        }
        EndTable();
    }

    End();
}

} // namespace Core::Devtools::Widget
