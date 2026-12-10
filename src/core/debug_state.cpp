// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Cut down from shadPS4's debug_state.cpp: the instance and the menu bar's flag.
//   2026-12-10  CollectShader, with what the shader list shows.

#include "common/singleton.h"
#include "debug_state.h"

using namespace DebugStateType;

DebugStateImpl& DebugState = *Common::Singleton<DebugStateImpl>::Instance();

bool DebugStateType::showing_debug_menu_bar = false;

void DebugStateImpl::CollectShader(ShaderDump shader) {
    std::scoped_lock lock{shader_dump_list_mutex};
    for (const auto& dump : shader_dump_list) {
        if (dump.name == shader.name) {
            return;
        }
    }
    shader_dump_list.push_back(std::move(shader));
}
