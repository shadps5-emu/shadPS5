// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's vk_rasterizer.h: the rasterizer, bound to the GPU unless
//               null_gpu is on, with its pipeline cache, which only it includes. A draw compiles
//               its shader stages, as shadPS4's Draw does when it gets its pipeline. No
//               scheduler, buffer or texture caches, pipelines or rendering yet.

#pragma once

#include <memory>

#include "common/types.h"

namespace AmdGpu {
struct Oberon;
}

namespace Vulkan {

class Instance;
class PipelineCache;

class Rasterizer {
public:
    explicit Rasterizer(const Instance& instance, AmdGpu::Oberon* oberon);
    ~Rasterizer();

    Rasterizer(const Rasterizer&) = delete;
    Rasterizer& operator=(const Rasterizer&) = delete;

    void Draw(bool is_indexed, u32 index_offset = 0);

    const PipelineCache& GetPipelineCache() const {
        return *pipeline_cache;
    }

private:
    const Instance& instance;
    AmdGpu::Oberon* oberon;
    std::unique_ptr<PipelineCache> pipeline_cache;
};

} // namespace Vulkan
