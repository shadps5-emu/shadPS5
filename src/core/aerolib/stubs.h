// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's stubs.h.

#pragma once

#include "common/types.h"

namespace Core::AeroLib {

// A function that logs that the NID's function was called and returns 0, for an import nothing
// provides. The same NID gets the same stub.
u64 GetStub(const char* nid);

} // namespace Core::AeroLib
