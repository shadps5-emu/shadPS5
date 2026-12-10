// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The rasterizer, for the tests that run the GPU and the memory manager without
// a presenter: nothing binds a rasterizer there, so none of these is ever
// called. Declared alone, as these tests have no Vulkan.

#include "common/types.h"

namespace Vulkan {

class Rasterizer {
public:
  void Draw(bool is_indexed, u32 index_offset);
  bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks);
  void MapMemory(VAddr addr, u64 size);
  void RegisterMemory(VAddr addr, u64 size);
  void UnmapMemory(VAddr addr, u64 size);
  u64 Flush();
  void OnSubmit();
};

void Rasterizer::Draw(bool, u32) {}
bool Rasterizer::InvalidateMemory(VAddr, u64, bool) { return false; }
void Rasterizer::MapMemory(VAddr, u64) {}
void Rasterizer::RegisterMemory(VAddr, u64) {}
void Rasterizer::UnmapMemory(VAddr, u64) {}
u64 Rasterizer::Flush() { return 0; }
void Rasterizer::OnSubmit() {}

} // namespace Vulkan
