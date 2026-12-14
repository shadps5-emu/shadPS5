// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  The thread naming of shadPS4's thread.h, in place of the stubs that named every
//               thread "main".

#pragma once

#include <string>

namespace Common {

/// Names the calling thread for the log, whole, and for the debugger, as the system allows.
void SetCurrentThreadName(const char* name);

/// Names a thread for the debugger.
void SetThreadName(void* thread, const char* name);

/// The calling thread's name: the one it was given, else the system's.
std::string GetCurrentThreadName();

} // namespace Common
