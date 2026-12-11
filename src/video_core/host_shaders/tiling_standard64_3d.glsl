// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  The 64 KB volume blocks' tiling. The bit positions by element size are picked with
//               a switch, as lavapipe got the ?: of vectors on the specialization constant wrong.

#include "tiling_standard4_3d.glsl"
uvec3 standard64_3d_extent() {
	if (ELEMENT_BYTES == 1) return uvec3(64, 32, 32);
	if (ELEMENT_BYTES == 2) return uvec3(32, 32, 32);
	if (ELEMENT_BYTES == 4) return uvec3(32, 32, 16);
	if (ELEMENT_BYTES == 8) return uvec3(32, 16, 16);
	return uvec3(16, 16, 16);
}
// Which coordinate bits go where, by element size: a switch, where the ?: of vectors on the
// specialization constant came out wrong on lavapipe.
uvec4 standard64_3d_bits() {
	switch (ELEMENT_BYTES) {
	case 1: return uvec4(4, 4, 4, 5);
	case 2: return uvec4(3, 4, 4, 4);
	case 4: return uvec4(3, 3, 4, 4);
	case 8: return uvec4(3, 3, 3, 4);
	default: return uvec4(2, 3, 3, 3);
	}
}
uint standard64_3d_offset(uvec3 p) {
	uvec4 s = standard64_3d_bits();
	return standard3d_offset(p) ^ (((p.x >> s.x) & 1u) << 12) ^
	       (((p.z >> s.y) & 1u) << 13) ^ (((p.y >> s.z) & 1u) << 14) ^
	       (((p.x >> s.w) & 1u) << 15);
}
