// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's self_patches.h, without static patching.
//   2026-12-28  ApplyPatches gets where the functions start, for their red zones.
//   2026-12-29  SetMainImage gets the eboot's segments, for the memory patches.

#pragma once

#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include "common/arch.h"
#include "common/types.h"
#include "core/kernel/errno.h"
#include "core/memory_patcher.h"

namespace Core {

struct LibraryInfo;
class AddressSpace;
class VmMap;

namespace SelfPatches {

/// Applies the memory patches to the eboot, before ApplyPatches and while it's writable.
void SetMainImage(std::string_view name, VAddr image_base, u64 image_size,
                  std::span<const MemoryPatcher::Segment> segments);

#ifdef ARCH_X86_64
static constexpr u64 TrampolineSize = 8_MB;

KernelError ReserveTrampoline(VAddr relocbase, u64 mapsize, VmMap& vm_map);
KernelError RegisterPatchModule(VAddr image_base, u64 mapsize, AddressSpace& address_space);
void UnregisterPatchModule(VAddr image_base);
void TrackExecutableSegment(VAddr segment_addr, u64 segment_size,
                            std::vector<std::pair<VAddr, u64>>& executable_segments);
void ApplyPatches(std::string_view name,
                  const std::vector<std::pair<VAddr, u64>>& executable_segments,
                  std::span<const std::span<const u8>> segments, VAddr eh_frame_hdr,
                  u64 eh_frame_hdr_size);
#else
static constexpr u64 TrampolineSize = 0;
#endif

} // namespace SelfPatches
} // namespace Core
