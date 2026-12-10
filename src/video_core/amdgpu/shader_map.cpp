// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The shaders the game made; see shader_map.h. With a lock, as games make shaders on
//               any thread.

#include <mutex>
#include <unordered_map>

#include "video_core/amdgpu/shader_map.h"

namespace AmdGpu {

namespace {

std::mutex g_mutex;
std::unordered_map<VAddr, ShaderMapEntry> g_programs;

} // namespace

void ShaderMapAdd(VAddr code, const ShaderMapEntry& entry) {
    std::scoped_lock lock{g_mutex};
    g_programs[code] = entry;
}

std::optional<ShaderMapEntry> ShaderMapFind(VAddr code) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_programs.find(code);
    if (it == g_programs.end()) {
        return std::nullopt;
    }
    return it->second;
}

void ShaderMapReset() {
    std::scoped_lock lock{g_mutex};
    g_programs.clear();
}

} // namespace AmdGpu
