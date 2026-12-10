// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The rasterizer's draws, for the tests that run the GPU without a presenter: nothing binds a
// rasterizer there, so a draw never gets here. Declared alone, as these tests have no Vulkan.

#include "common/types.h"

namespace Vulkan {

class Rasterizer {
public:
	void Draw(bool is_indexed, u32 index_offset);
};

void Rasterizer::Draw(bool, u32) {}

} // namespace Vulkan
