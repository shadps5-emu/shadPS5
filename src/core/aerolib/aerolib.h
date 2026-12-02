// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  Copied from shadPS4 Emulator Project

#pragma once

#include <cstdint>

namespace Core::AeroLib {

struct NidEntry {
    const char* nid;
    const char* name;
};

const NidEntry* FindByNid(const char* nid);

} // namespace Core::AeroLib
