// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's memory_map.h, with on_open_address.

#pragma once

#include <functional>

#include "common/types.h"

namespace Core::Devtools::Widget {

class MemoryMapViewer {
public:
    bool open = false;

    // Called with the address of a virtual range whose row is double-clicked.
    std::function<void(u64 address)> on_open_address;

    void Draw();

private:
    bool showing_vma = true;
};

} // namespace Core::Devtools::Widget
