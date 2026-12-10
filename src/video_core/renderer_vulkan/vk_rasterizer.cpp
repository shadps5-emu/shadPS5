// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's vk_rasterizer.cpp: the constructor binds the rasterizer to the
//               GPU unless null_gpu is on, and Draw gets the draw's shader stages from the
//               pipeline cache. The destructor unbinds it, as the presenter that owns it may go
//               before the GPU does.

#include "core/emulator_settings.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

namespace Vulkan {

Rasterizer::Rasterizer(const Instance& instance_, AmdGpu::Oberon* oberon_)
    : instance{instance_}, oberon{oberon_},
      pipeline_cache{std::make_unique<PipelineCache>(instance, oberon)} {
    if (!EmulatorSettings.IsNullGPU()) {
        oberon->BindRasterizer(this);
    }
}

Rasterizer::~Rasterizer() {
    oberon->BindRasterizer(nullptr);
}

void Rasterizer::Draw([[maybe_unused]] bool is_indexed, [[maybe_unused]] u32 index_offset) {
    if (!pipeline_cache->RefreshGraphicsKey()) {
        return;
    }
}

} // namespace Vulkan
