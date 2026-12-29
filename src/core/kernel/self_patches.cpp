// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's self_patches.cpp: the instructions the host can't run are patched
//               ahead, with a trampoline area after each module. No static patching, game patches
//               or guest rdtsc patching yet.
//   2026-12-26  The guest's rdtsc reads the TSC that sceKernelReadTsc returns. Before, a game that
//               reads it itself ran as much too fast as the host's TSC is faster than the PS5's.
//   2026-12-28  Windows overwrites what the guest has in its red zone when a memory access faults,
//               so those accesses are moved to where they can't do that. redzone_patches in the
//               settings turns it off.
//   2026-12-29  The launcher's memory patches, before the instructions'.

#include <chrono>

#include "common/logging/log.h"
#include "core/cpu_patches.h"
#include "core/emulator_settings.h"
#include "core/kernel/address_space.h"
#include "core/kernel/self_patches.h"
#include "core/kernel/vm_map.h"
#include "core/libraries/kernel/time.h"

namespace Core::SelfPatches {

void SetMainImage(std::string_view name, VAddr image_base, u64 image_size,
                  std::span<const MemoryPatcher::Segment> segments) {
    LOG_DEBUG(Core_Linker, "Main image {} at {:#x}, size {:#x}", name, image_base, image_size);
    MemoryPatcher::SetMainImage(image_base, segments);
}

#ifdef ARCH_X86_64
KernelError ReserveTrampoline(VAddr relocbase, u64 mapsize, VmMap& vm_map) {
    VAddr address = relocbase + mapsize;
    return vm_map.MapMemory(&address, TrampolineSize, MemoryProt::NoAccess, MemoryProt::NoAccess,
                            MemoryMapFlags::Void | MemoryMapFlags::Fixed |
                                MemoryMapFlags::NoOverwrite,
                            nullptr, 0, "CPU patch trampolines");
}

KernelError RegisterPatchModule(VAddr image_base, u64 mapsize, AddressSpace& address_space) {
    const VAddr address = image_base + mapsize;
    if (address_space.Map(address, TrampolineSize, -1, true) != reinterpret_cast<void*>(address)) {
        return KernelError::NoMem;
    }
    Core::RegisterPatchModule(reinterpret_cast<void*>(image_base), mapsize,
                              reinterpret_cast<void*>(address), TrampolineSize);
    return KernelError::Ok;
}

void UnregisterPatchModule(VAddr image_base) {
    Core::UnregisterPatchModule(reinterpret_cast<void*>(image_base));
}

void TrackExecutableSegment(VAddr segment_addr, u64 segment_size,
                            std::vector<std::pair<VAddr, u64>>& executable_segments) {
    executable_segments.emplace_back(segment_addr, segment_size);
}

void ApplyPatches(std::string_view name,
                  const std::vector<std::pair<VAddr, u64>>& executable_segments,
                  [[maybe_unused]] std::span<const std::span<const u8>> segments,
                  [[maybe_unused]] VAddr eh_frame_hdr, [[maybe_unused]] u64 eh_frame_hdr_size) {
    u64 patched_instructions = 0;
    u64 tsc_reads = 0;
    for (const auto& [segment_addr, segment_size] : executable_segments) {
        patched_instructions += PrePatchInstructions(segment_addr, segment_size);
        tsc_reads += PatchTscReads(segment_addr, segment_size, Libraries::Kernel::TscMultiplier());
    }
    if (tsc_reads != 0) {
        LOG_INFO(Core_Linker, "{}: {} reads of the TSC patched, the host's runs at {:.3f} GHz",
                 name, tsc_reads,
                 static_cast<double>(Libraries::Kernel::PROSPERO_TSC_FREQUENCY) * 4.294967296 /
                     static_cast<double>(Libraries::Kernel::TscMultiplier()));
    }
    if (patched_instructions != 0) {
        LOG_INFO(Core_Linker, "{}: {} instructions patched for the host", name,
                 patched_instructions);
    }
#ifdef _WIN32
    // The other hosts' signals leave the red zone alone.
    if (!EmulatorSettings.IsRedZonePatchingEnabled()) {
        LOG_INFO(Core_Linker, "{}: red zones aren't protected, as redzone_patches is off", name);
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto functions = RedZone::FindFunctions(eh_frame_hdr, eh_frame_hdr_size);
    if (functions.empty()) {
        LOG_WARNING(Core_Linker, "{}: no table of functions, so their red zones aren't protected",
                    name);
        return;
    }
    RedZone::Result total;
    for (const auto& [segment_addr, segment_size] : executable_segments) {
        const auto result = ProtectRedZones(segment_addr, segment_size, functions, segments);
        total.functions += result.functions;
        total.is_protected += result.is_protected;
        total.missed += result.missed;
    }
    const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    LOG_INFO(Core_Linker,
             "{}: {} of {} functions use the red zone, {} of their memory accesses protected, {} "
             "not, in {} ms",
             name, total.functions, functions.size(), total.is_protected, total.missed,
             time.count());
#endif
}
#endif

} // namespace Core::SelfPatches
