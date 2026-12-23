// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The rasterizer, for the tests that run the GPU and the memory manager without a presenter:
// nothing binds a rasterizer there, so none of these is ever called. Declared alone, as these
// tests have no Vulkan. Linked as a library, so the tests that have the rasterizer use its own.

#include "common/types.h"

namespace Vulkan {

class Rasterizer {
public:
    void Draw(bool is_indexed, u32 index_offset);
    void DispatchDirect();
    bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks);
    void MapMemory(VAddr addr, u64 size);
    void RegisterMemory(VAddr addr, u64 size);
    void UnmapMemory(VAddr addr, u64 size);
    u64 Flush();
    void OnSubmit();
    void OnFence();
    void FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds);
    void CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds);
};

void Rasterizer::Draw(bool, u32) {}
void Rasterizer::DispatchDirect() {}
bool Rasterizer::InvalidateMemory(VAddr, u64, bool) {
    return false;
}
void Rasterizer::MapMemory(VAddr, u64) {}
void Rasterizer::RegisterMemory(VAddr, u64) {}
void Rasterizer::UnmapMemory(VAddr, u64) {}
u64 Rasterizer::Flush() {
    return 0;
}
void Rasterizer::OnSubmit() {}
void Rasterizer::OnFence() {}
void Rasterizer::FillBuffer(VAddr, u32, u32, bool) {}
void Rasterizer::CopyBuffer(VAddr, VAddr, u32, bool, bool) {}

} // namespace Vulkan
