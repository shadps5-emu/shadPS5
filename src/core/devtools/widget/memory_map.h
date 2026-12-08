// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  From shadPS4's memory_map.h, with on_open_address.

#pragma once

#include <functional>

#include "core/memory.h"

namespace Core::Devtools::Widget {

class MemoryMapViewer {
    struct Iterator {
        bool is_vma;
        struct {
            MemoryManager::PhysMap::iterator it;
            MemoryManager::PhysMap::iterator end;
        } dmem;
        struct {
            MemoryManager::VMAMap::iterator it;
            MemoryManager::VMAMap::iterator end;
        } vma;

        // Called with a range's address when its row is double-clicked.
        const std::function<void(u64 address)>* on_open_address;

        bool DrawLine();
    };

    bool showing_vma = true;

public:
    bool open = false;

    // Called with the address of a virtual range whose row is double-clicked.
    std::function<void(u64 address)> on_open_address;

    void Draw();
};

} // namespace Core::Devtools::Widget
