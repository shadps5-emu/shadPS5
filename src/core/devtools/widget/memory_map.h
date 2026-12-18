// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-17  From shadPS4's memory_map.h.

#pragma once

namespace Core::Devtools::Widget {

class MemoryMapViewer {
public:
    void Draw();
    bool open = false;

private:
    bool showing_vma = true;
};

} // namespace Core::Devtools::Widget
