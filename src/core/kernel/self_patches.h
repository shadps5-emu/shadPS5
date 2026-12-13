// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's self_patches.h, without static patching.

#pragma once

#include <string_view>
#include <utility>
#include <vector>
#include "common/arch.h"
#include "common/types.h"
#include "core/kernel/errno.h"

namespace Core {

struct LibraryInfo;
class AddressSpace;
class VmMap;

namespace SelfPatches {

void SetMainImage(std::string_view name, VAddr image_base, u64 image_size);

#ifdef ARCH_X86_64
static constexpr u64 TrampolineSize = 8_MB;

KernelError ReserveTrampoline(VAddr relocbase, u64 mapsize, VmMap& vm_map);
KernelError RegisterPatchModule(VAddr image_base, u64 mapsize, AddressSpace& address_space);
void UnregisterPatchModule(VAddr image_base);
void TrackExecutableSegment(VAddr segment_addr, u64 segment_size,
                            std::vector<std::pair<VAddr, u64>>& executable_segments);
void ApplyPatches(std::string_view name,
                  const std::vector<std::pair<VAddr, u64>>& executable_segments);
#else
static constexpr u64 TrampolineSize = 0;
#endif

} // namespace SelfPatches
} // namespace Core
