// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-24  The PS5's geometry shaders as Vulkan's mesh shaders: the size of their groups, and
//               whether the device can run them.

#pragma once

#include <string_view>
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/regs.h"

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;

/// Sets the draw's geometry shader's groups. Returns why it can't be drawn; empty if it can.
std::string_view GetMeshRuntimeInfo(const AmdGpu::Regs& regs, const Instance& instance,
                                    Shader::MeshRuntimeInfo& mesh);

/// Why the device can't run the compiled geometry shader; empty if it can.
std::string_view FindMeshProgramProblem(const Shader::Info& info, bool wave32,
                                        const Instance& instance);

} // namespace Vulkan
