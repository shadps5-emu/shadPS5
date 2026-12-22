// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's kernel.h: the memory manager. SetupMemoryRegions takes
//               param.json's memory sizes. No rasterizer, SDK version, loading phase or devtools.
//   2026-12-14  The vnode objects of mapped files, from shadPS4.
//   2026-12-18  ReadMapped, for the devtools.
//   2026-12-18  SetRasterizer, as shadPS4's: the blockpool, VM map and direct memory tell the
//               rasterizer of their mappings.
//   2026-12-22  VirtualQuery can hide the system's mappings, as the PS5 does from a game.

#pragma once

#include <bit>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "common/singleton.h"
#include "common/types.h"
#include "core/file_format/param.h"
#include "core/kernel/address_space.h"
#include "core/kernel/blockpool.h"
#include "core/kernel/budget.h"
#include "core/kernel/dmem_map.h"
#include "core/kernel/flexible_pool.h"
#include "core/kernel/vm_map.h"

namespace Libraries::Kernel {
struct ProsperoVirtualQueryInfo;
}

namespace Vulkan {
class Rasterizer;
}

namespace Core {

constexpr u64 DEFAULT_MAPPING_BASE = HEAP_AREA.start;
constexpr u64 GUEST_PAGE_BITS = 14;
constexpr u64 GUEST_PAGE_SIZE = 1ULL << GUEST_PAGE_BITS;

class MemoryManager {
    static constexpr u64 PAGE_SIZE = 0x4000;
    static constexpr u64 PAGE_MASK = PAGE_SIZE - 1;

public:
    explicit MemoryManager();
    ~MemoryManager();

    AddressSpace& GetAddressSpace() {
        return impl;
    }

    // As shadPS4's: the rasterizer the mappings are registered with, mapped to and unmapped
    // from, or null.
    void SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
        blockpool.SetRasterizer(rasterizer_);
        vm_map.SetRasterizer(rasterizer_);
        dmem.SetRasterizer(rasterizer_);
        rasterizer = rasterizer_;
    }

    Blockpool& GetBlockpool() {
        return blockpool;
    }

    DmemManager& GetDmemManager() {
        return dmem;
    }

    FlexibleMemoryPool& GetFlexiblePool() {
        return flex_pool;
    }

    VmMap& GetVmMap() {
        return vm_map;
    }

    BudgetState& GetBudget() {
        return budget;
    }

    u64 GetTotalDirectSize() const {
        return total_direct_size;
    }

    u64 GetTotalFlexibleSize() const {
        return total_flexible_size;
    }

    u64 GetAvailableFlexibleSize() const {
        return budget.GetAvailableMlock(BudgetPtype::BigApp);
    }

    VAddr SystemReservedVirtualBase() noexcept {
        return impl.SystemReservedVirtualBase();
    }

    bool IsValidGpuMapping(VAddr virtual_addr, u64 size) {
        // The PS4's GPU can only handle 40 bit addresses.
        const VAddr max_gpu_address{0x10000000000};
        return virtual_addr + size < max_gpu_address;
    }

    bool IsValidMapping(const VAddr virtual_addr, const u64 size = 0) {
        if (virtual_addr < vm_map.MinOffset() || virtual_addr >= vm_map.MaxOffset()) {
            return false;
        }
        return size <= vm_map.MaxOffset() - virtual_addr;
    }

    bool TryWriteBacking(void* address, const void* data, u64 size);

    void CopySparseMemory(VAddr source, u8* dest, u64 size);

    /**
     * Copies mapped memory the guest can read, under the map's lock so it can't be unmapped
     * meanwhile. Stops at the end of the mapping that holds `address`.
     * @return how many bytes were copied: 0 where nothing readable is mapped.
     */
    u64 ReadMapped(VAddr address, void* dest, u64 size);

    /**
     * Splits the game's memory into flexible and direct memory, as param.json asks.
     * @return false when the sizes don't fit, or memory is in use.
     */
    bool SetupMemoryRegions(const Param::MemoryParams& params);

    KernelError MapMemory(VAddr* out_addr, u64 size, MemoryProt prot, MemoryMapFlags flags, s32 fd,
                          u64 offset, std::string_view name);

    KernelError UnmapMemory(VAddr virtual_addr, u64 size);

    KernelError MapDirectMemory(VAddr* out_addr, u64 size, DmemMemoryType mtype, MemoryProt prot,
                                MemoryMapFlags flags, PAddr phys_addr, u32 alignment_shift);

    KernelError PoolMap(VAddr virtual_addr, u64 size, MemoryProt prot, s32 mtype);

    KernelError PoolUnmap(VAddr virtual_addr, u64 size);

    KernelError QueryProtection(VAddr addr, VAddr* start, VAddr* end, u32* prot,
                                VmEntryFlags* eflags = nullptr);

    KernelError Protect(VAddr start, u64 size, MemoryProt new_prot);

    KernelError ProtectType(VAddr start, u64 size, DmemMemoryType new_mtype, MemoryProt new_prot);

    /// With `hide_system`, what is mapped wholly inside SYSTEM_ZONE isn't found, as for a game.
    KernelError VirtualQuery(VAddr addr, s32 flags,
                             ::Libraries::Kernel::ProsperoVirtualQueryInfo* info,
                             bool hide_system = false);

    void NameVirtualRange(VAddr virtual_addr, u64 size, std::string_view name);

    void InvalidateMemory(VAddr addr, u64 size) const;

private:
    AddressSpace impl;
    BudgetState budget;
    Blockpool blockpool;
    DmemManager dmem;
    VmMap vm_map;
    FlexibleMemoryPool flex_pool;
    std::mutex vnode_mutex;
    std::unordered_map<std::string, std::weak_ptr<VmObject>> vnode_objects;
    u64 total_direct_size{};
    u64 total_flexible_size{};
    Vulkan::Rasterizer* rasterizer{};
};

using Memory = Common::Singleton<MemoryManager>;

} // namespace Core
