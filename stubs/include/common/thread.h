// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

namespace Common {

std::string GetCurrentThreadName();

void SetCurrentThreadName(const char* name);

} // namespace Common
