// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string>

#include "common/thread.h"

// --- common ------------------------------------------------------------------

std::string Common::GetCurrentThreadName() {
	return "main";
}

void Common::SetCurrentThreadName(const char*) {}
