// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's vm_map.h. The PS5's AMPR and ACP prot bits, and the DmemCompat
//               flag. No SDK version or rasterizer.
//   2026-12-18  SetRasterizer, and UpgradeLock and UnmapFromGpu, as shadPS4's. Every mapping the
//               GPU can address is a GPU mapping, whatever its protection, as shadps5test's.
//   2026-12-22  No Align2MB: the PS5's kernel gives the bit another meaning, and takes it from no
//               game. The heap's end is the PS5's, a constant.
//   2026-12-22  The process's address randomization, which the kernel keeps with its map.

#pragma once

#include <shared_mutex>
#include <string_view>
#include <vector>
#include <boost/icl/interval_set.hpp>
#include "common/enum.h"
#include "common/sx_lock.h"
#include "common/types.h"
#include "core/kernel/aslr.h"
#include "core/kernel/budget.h"
#include "core/kernel/splay_tree.h"
#include "core/kernel/vm_object.h"

namespace Vulkan {
class Rasterizer;
}

namespace Core {

// The GPU addresses 40 bits.
constexpr VAddr MaxGpuAddress = 0x10000000000;

// The PS5 adds AMPR and ACP access to the PS4's bits.
enum class MemoryProt : u16 {
    NoAccess = 0,
    CpuRead = 1,
    CpuWrite = 2,
    CpuReadWrite = 3,
    CpuExec = 4,
    CpuAll = 7,
    GpuRead = 16,
    GpuWrite = 32,
    GpuReadWrite = 48,
    AmprRead = 0x40,
    AmprWrite = 0x80,
    AmprReadWrite = 0xC0,
    AcpRead = 0x100,
    AcpWrite = 0x200,
    AcpReadWrite = 0x300,
    All = 0x3F7,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryProt)

enum class MemoryMapFlags : u32 {
    NoFlags = 0,
    Shared = 1,
    Private = 2,
    Fixed = 0x10,
    NoOverwrite = 0x80,
    Void = 0x100,
    Stack = 0x400,
    DmemCompat = 0x400, // SCE_KERNEL_MAP_DMEM_COMPAT, the same bit as Stack.
    NoSync = 0x800,
    Anon = 0x1000,
    System = 0x2000,
    NoCore = 0x20000,
    Sanitizer = 0x200000,
    NoCoalesce = 0x400000,
    WriteWbGarlic = 0x800000,
    AlignmentMask = 0x1f000000,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryMapFlags)

constexpr u32 MAP_ALIGNMENT_SHIFT = 24;

[[nodiscard]] constexpr MemoryMapFlags MapAlignment(u32 alignment_log2) {
    return static_cast<MemoryMapFlags>(alignment_log2 << MAP_ALIGNMENT_SHIFT) &
           MemoryMapFlags::AlignmentMask;
}

[[nodiscard]] constexpr u32 GetMapAlignment(MemoryMapFlags flags) {
    return static_cast<u32>(flags & MemoryMapFlags::AlignmentMask) >> MAP_ALIGNMENT_SHIFT;
}

enum class VmInherit : u8 {
    Share = 0,
    Copy = 1,
    None = 2,
};

enum class VmMapWireFlags : u32 {
    System = 0,
    User = 1,
    NoHoles = 0,
    HolesOk = 2,
    Write = 4,
};
DECLARE_ENUM_FLAG_OPERATORS(VmMapWireFlags)

enum class VmEntryFlags : u32 {
    None = 0,
    CopyOnWrite = 1,
    NeedsCopy = 2,
    NoFault = 4,
    NoSync = 0x20,
    NoCoalesce = 0x200,
    NoCoredump = 0x400,
    InTransition = 0x800,
    InTransition2 = 0x1000,
    NeedsWakeup = 0x2000,
    IsSubMap = 0x4000,
    Dmem2 = 0x80000,
    WireBudget = 0x100000,
    InBudget = 0x200000,
    GrowsDown = 0x400000,
    GrowsUp = 0x800000,
    Kernel = 0x80000000,
};
DECLARE_ENUM_FLAG_OPERATORS(VmEntryFlags)

enum class VmExtFlags : u32 {
    None = 0,
    Hide = 1,
    GpuOnly = 2,
    Kernel = 4,
    Page2MB = 8,
};
DECLARE_ENUM_FLAG_OPERATORS(VmExtFlags)

struct VmMapEntry : SplayTreeNode {
    VAddr start{};
    VAddr end{};
    std::shared_ptr<VmObject> object{};
    u64 offset{};
    MemoryProt protection{MemoryProt::NoAccess};
    MemoryProt max_protection{MemoryProt::NoAccess};
    VmEntryFlags eflags{VmEntryFlags::None};
    VmExtFlags ext_flags{VmExtFlags::None};
    VmInherit inheritance{VmInherit::Copy};
    BudgetPtype budget_ptype{BudgetPtype::BigApp};
    s32 wired_count{};
    u64 obj_entry_id{};
    char name[32]{};

    u64 Size() const {
        return end - start;
    }

    bool IsFree() const {
        return max_protection == MemoryProt::NoAccess && object == nullptr &&
               protection == MemoryProt::NoAccess;
    }

    bool IsBlockpool() const {
        return False(eflags & VmEntryFlags::IsSubMap) && object && object->IsBlockpool();
    }

    bool IsDmem() const {
        return object && object->IsDmem();
    }

    bool IsDmem2() const {
        return True(eflags & VmEntryFlags::Dmem2);
    }

    // Games draw from memory they map without the GPU bits, so every mapping the GPU can address
    // is the GPU's, whatever its protection, as shadps5test does. Reservations are not.
    bool IsGpuMapping() const {
        return object != nullptr && end < MaxGpuAddress;
    }
};

struct VmMapSplayTraits {
    using EntryType = VmMapEntry;

    static SplayTreeNode* GetNode(VmMapEntry* entry) {
        return static_cast<SplayTreeNode*>(entry);
    }
    static VmMapEntry* FromNode(SplayTreeNode* node) {
        return static_cast<VmMapEntry*>(node);
    }
    static u64 GetStart(const VmMapEntry* entry) {
        return entry->start;
    }
    static u64 GetEnd(const VmMapEntry* entry) {
        return entry->end;
    }
};

class Blockpool;
class DmemManager;
class FlexibleMemoryPool;
enum class DmemMemoryType : s32;

class AddressSpace;
enum class MemoryPermission : u32;

MemoryPermission ToHostPerm(MemoryProt guest_prot);

class VmMapLock : public Common::SxLock {
public:
    void lock() {
        SxLock::lock();
        ++timestamp;
    }

    bool try_lock() {
        if (!SxLock::try_lock()) {
            return false;
        }
        ++timestamp;
        return true;
    }

private:
    friend class VmMap;

    u32 timestamp{};
};

class VmMap {
public:
    using Tree = SplayTree<VmMapSplayTraits>;

    explicit VmMap(AddressSpace& impl_, DmemManager& dmem_, Blockpool& blockpool_,
                   BudgetState& budget_, FlexibleMemoryPool& flex_pool_)
        : impl{impl_}, dmem{dmem_}, blockpool{blockpool_}, budget{budget_}, flex_pool{flex_pool_} {}
    ~VmMap() = default;

    VmMap(const VmMap&) = delete;
    VmMap& operator=(const VmMap&) = delete;

    // The rasterizer that's told of the mappings, or null.
    void SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
        rasterizer = rasterizer_;
    }

    void Init(const boost::icl::interval_set<VAddr>& usable_regions);

    bool IsWireFuture() const {
        return m_wire_future;
    }

    BudgetPtype GetProcessBudget() const {
        return m_process_budget;
    }

    Tree::iterator Insert(Tree::iterator prev, VAddr start, VAddr end,
                          std::shared_ptr<VmObject> object, u64 offset, MemoryProt prot,
                          MemoryProt max_prot, VmEntryFlags eflags, std::string_view name);

    Tree::iterator ClipStart(Tree::iterator entry, VAddr addr);

    Tree::iterator ClipEnd(Tree::iterator entry, VAddr addr);

    KernelError MapMemory(VAddr* out_addr, u64 size, MemoryProt prot, MemoryProt max_prot,
                          MemoryMapFlags flags, std::shared_ptr<VmObject> object, u64 offset,
                          std::string_view name);

    KernelError FindAddress(VAddr* addr, u64 size, MemoryMapFlags flags);

    KernelError Delete(VAddr start, VAddr end);

    KernelError Protect(DmemManager& dmem, VAddr start, VAddr end, MemoryProt new_prot,
                        bool set_max);

    KernelError ProtectType(DmemManager& dmem, VAddr start, VAddr end, DmemMemoryType mtype,
                            MemoryProt new_prot);

    KernelError Wire(VAddr start, VAddr end, VmMapWireFlags flags);

    void UnwireRange(Tree::iterator first_entry, VAddr upto_addr, VmMapWireFlags flags);

    void SimplifyEntry(Tree::iterator entry);

    void NameRange(VAddr start, VAddr end, std::string_view name);

    void Inherit(VAddr start, VAddr end, VmInherit inheritance);

    Aslr& GetAslr() {
        return m_aslr;
    }

    VAddr FindSpaceAligned(VAddr start, u64 length, u64 alignment);

    // The first address from addr on where the host has room for the guest: 0 without one.
    VAddr FindUsable(VAddr addr, u64 size) const;

    auto LookupEntry(VAddr addr) {
        return m_tree.LookupEntry(addr);
    }

    auto LookupEntryReadOnly(VAddr addr) {
        return m_tree.LookupEntryReadOnly(addr);
    }

    bool IsEmpty() const {
        return m_tree.IsEmpty();
    }
    u32 Count() const {
        return m_tree.Count();
    }
    u64 Size() const {
        return m_size;
    }
    VAddr MinOffset() const {
        return m_min_offset;
    }
    VAddr MaxOffset() const {
        return m_max_offset;
    }

    Tree& GetTree() {
        return m_tree;
    }

    VmMapLock lock;

private:
    // Upgrades the shared lock UnmapFromGpu downgraded to: false if the map may have changed
    // meanwhile.
    bool UpgradeLock();

    // Unmaps ranges from the GPU under a shared lock, as the rasterizer may wait on the GPU's
    // thread, which may map memory. False if the map may have changed.
    bool UnmapFromGpu(const std::vector<std::pair<VAddr, u64>>& ranges);

    void EnsureObject(VmMapEntry* entry) {
        if (!entry->object) {
            ReplaceObject(entry);
        }
    }

    void ReplaceObject(VmMapEntry* entry) {
        entry->object = std::make_shared<VmObject>();
        entry->object->type = VmObjectType::Default;
        entry->object->size = entry->Size();
        entry->offset = 0;
    }

    bool CoalescePrev(Tree::iterator prev, VAddr start, VAddr end, MemoryProt prot,
                      MemoryProt max_prot, VmEntryFlags eflags, BudgetPtype budget_ptype,
                      std::shared_ptr<VmObject>& object, u64& offset);

    void BlockpoolNameSplit(VAddr start, VAddr end);

    void BlockpoolSetName(VAddr start, VAddr end, const char* name);

    AddressSpace& impl;
    DmemManager& dmem;
    Blockpool& blockpool;
    BudgetState& budget;
    FlexibleMemoryPool& flex_pool;
    Vulkan::Rasterizer* rasterizer{};
    Tree m_tree;
    VmMapEntry m_header;
    VAddr m_min_offset{};
    VAddr m_max_offset{};
    u64 m_size{};
    u64 m_obj_entry_count{};
    bool m_wire_future{};
    Aslr m_aslr;
    boost::icl::interval_set<VAddr> m_usable_regions;
    BudgetPtype m_process_budget{BudgetPtype::BigApp};
    bool m_wire_on_map{true};
};

} // namespace Core
