// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's kernel.cpp: the memory manager. The address space has the PS5
//               budget: direct memory, then flexible memory, as param.json splits them, with no 64
//               MiB system share and no loading phase (param.json is read first). The newest PS4
//               kernel's errors apply to every game. Only anonymous and void mappings: files,
//               devices and blockpools wait for the handle table. Mappings aren't named after their
//               caller. ProtectType takes the PS5's memory types. Rasterizer calls are TODOs.
//   2026-12-14  MapMemory maps files and devices from the handle table, as shadPS4 does. No
//               blockpools yet.
//   2026-12-18  ReadMapped, for the devtools.
//   2026-12-18  As shadPS4's: a pool unmap unmaps GPU mappings from the rasterizer, and
//               InvalidateMemory invalidates its copies of the range.
//   2026-12-22  VirtualQuery can hide the system's mappings, as the PS5 does from a game.
//   2026-12-22  A mapping with no address, or a heap area's start for one, is looked for from the
//               process's heap, which randomization moves.

#include "common/alignment.h"
#include "common/assert.h"
#include "common/singleton.h"
#include "core/file_sys/devices/base_device.h"
#include "core/file_sys/fs.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

namespace Core {

MemoryManager::MemoryManager()
    : impl{GUEST_MEMORY_BUDGET - RESERVED_CACHE_SIZE}, blockpool{impl}, dmem{impl},
      vm_map{impl, dmem, blockpool, budget, flex_pool} {
    // Construct vma_map using the regions reserved by the address space
    vm_map.Init(impl.GetUsableRegions());

    budget.SetMallocLimit(BudgetPtype::System, PROSPERO_SYSTEM_MALLOC_LIMIT);
    budget.SetMlockLimit(BudgetPtype::System, PROSPERO_SYSTEM_MLOCK_LIMIT);

    // The default split, until the game's param.json is read.
    dmem.Init(0);
    SetupMemoryRegions({});
}

MemoryManager::~MemoryManager() = default;

bool MemoryManager::SetupMemoryRegions(const Param::MemoryParams& params) {
    // On the PS5 the game gets all of its flexible memory, while shadPS4 keeps 64 MiB of the
    // PS4's back for the system.
    const u64 total_size = GuestMemorySize(params);
    const u64 flexible_size = FlexibleMemorySize(params);
    if (total_size == 0 || total_size > impl.BackingSize()) {
        LOG_ERROR(Kernel_Vmm, "Unable to give the game {:#x} bytes of memory", total_size);
        return false;
    }

    // param.json is read before the game's modules load, so there is no loading phase to count
    // flexible memory in. The pools are rebuilt, so nothing may be mapped or allocated.
    bool dmem_in_use = false;
    dmem.ForEachEntry([&](const DmemEntry& entry) { dmem_in_use |= entry.IsAllocated(); });
    if (!vm_map.IsEmpty() || dmem_in_use || flex_pool.GetUsedSize() != 0) {
        LOG_ERROR(Kernel_Vmm, "Memory is in use, the memory regions can't change");
        return false;
    }

    total_flexible_size = flexible_size;
    total_direct_size = total_size - flexible_size;
    budget.SetDmemLimit(BudgetPtype::BigApp, total_direct_size);
    budget.SetMlockLimit(BudgetPtype::BigApp, total_flexible_size);
    budget.SetMallocLimit(BudgetPtype::BigApp, total_flexible_size);

    // Direct memory first, then flexible memory, in the same backing.
    dmem.Init(total_direct_size);
    flex_pool.Init(total_direct_size, total_flexible_size);

    LOG_INFO(Kernel_Vmm, "Configured memory regions: flexible size = {:#x}, direct size = {:#x}",
             total_flexible_size, total_direct_size);
    return true;
}

void MemoryManager::CopySparseMemory(VAddr virtual_addr, u8* dest, u64 size) {
    const auto& backing_pages = impl.BackingPages();
    while (size) {
        const u64 page = virtual_addr >> GUEST_PAGE_BITS;
        const u64 offset_in_page = virtual_addr % GUEST_PAGE_SIZE;
        const u64 copy_size = std::min<u64>(GUEST_PAGE_SIZE - offset_in_page, size);
        if (auto* entry = backing_pages.find(page); entry && *entry) {
            std::memcpy(dest, *entry + offset_in_page, copy_size);
        } else {
            std::memset(dest, 0, copy_size);
        }
        size -= copy_size;
        virtual_addr += copy_size;
        dest += copy_size;
    }
}

u64 MemoryManager::ReadMapped(VAddr address, void* dest, u64 size) {
    std::shared_lock lk{vm_map.lock};
    const auto [it, found] = vm_map.LookupEntryReadOnly(address);
    constexpr auto readable = MemoryProt::CpuRead | MemoryProt::GpuRead | MemoryProt::CpuExec;
    if (!found || False(it->protection & readable)) {
        return 0;
    }
    const u64 count = std::min<u64>(size, it->end - address);
    // The host maps what the guest can read, anonymous memory and files too, which have no
    // backing pages for CopySparseMemory.
    std::memcpy(dest, reinterpret_cast<const void*>(address), count);
    return count;
}

bool MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    const auto& backing_pages = impl.BackingPages();
    VAddr virtual_addr = std::bit_cast<VAddr>(address);
    const auto* src = static_cast<const u8*>(data);
    bool written = false;
    while (size) {
        const u64 page = virtual_addr >> GUEST_PAGE_BITS;
        const u64 offset_in_page = virtual_addr % GUEST_PAGE_SIZE;
        const u64 copy_size = std::min<u64>(GUEST_PAGE_SIZE - offset_in_page, size);
        if (auto* entry = backing_pages.find(page); entry && *entry) {
            std::memcpy(*entry + offset_in_page, src, copy_size);
            written = true;
        }
        size -= copy_size;
        virtual_addr += copy_size;
        src += copy_size;
    }
    return written;
}

KernelError MemoryManager::MapDirectMemory(VAddr* out_addr, u64 size, DmemMemoryType mtype,
                                           MemoryProt prot, MemoryMapFlags flags, PAddr phys_addr,
                                           u32 alignment_shift) {
    return dmem.MapDirectMemory(vm_map, out_addr, size, mtype, prot, flags, phys_addr,
                                alignment_shift);
}

KernelError MemoryManager::PoolMap(VAddr virtual_addr, u64 size, MemoryProt prot, s32 mtype) {
    if (!Common::Is64KBAligned(virtual_addr) || !Common::Is64KBAligned(size)) {
        return KernelError::Inval;
    }

    std::shared_lock lk{vm_map.lock};

    auto [entry, found] = vm_map.LookupEntryReadOnly(virtual_addr);
    if (!found || !entry->IsBlockpool() || virtual_addr + size > entry->end) {
        LOG_ERROR(Kernel_Vmm, "Attempting to commit non-pooled memory at {:#x}", virtual_addr);
        return KernelError::Inval;
    }

    if (blockpool.HasCommittedBlocks(*entry, virtual_addr, size)) {
        return KernelError::Busy;
    }

    if (size && !blockpool.Map(*entry, virtual_addr, size, prot, mtype)) {
        return KernelError::NoMem;
    }

    return KernelError::Ok;
}

KernelError MemoryManager::PoolUnmap(VAddr virtual_addr, u64 size) {
    if (!Common::Is64KBAligned(virtual_addr) || !Common::Is64KBAligned(size)) {
        return KernelError::Inval;
    }

    std::shared_lock lk{vm_map.lock};

    auto [entry, found] = vm_map.LookupEntryReadOnly(virtual_addr);
    if (!found || !entry->IsBlockpool() || virtual_addr + size > entry->end) {
        LOG_ERROR(Kernel_Vmm, "Attempting to decommit non-pooled memory at {:#x}", virtual_addr);
        return KernelError::Inval;
    }

    if (size) {
        if (rasterizer && entry->IsGpuMapping()) {
            rasterizer->UnmapMemory(virtual_addr, size);
        }
        blockpool.Unmap(*entry, virtual_addr, size);
    }

    return KernelError::Ok;
}

KernelError MemoryManager::MapMemory(VAddr* out_addr, u64 size, MemoryProt prot,
                                     MemoryMapFlags flags, s32 fd, u64 offset,
                                     std::string_view name) {
    // Only dev kits have the address sanitizer.
    if (True(flags & MemoryMapFlags::Sanitizer)) {
        return KernelError::Inval;
    }

    if (size == 0) {
        return KernelError::Inval;
    }

    if (True(flags & (MemoryMapFlags::Anon | MemoryMapFlags::Void)) && (offset != 0 || fd != -1)) {
        return KernelError::Inval;
    }

    if (True(prot & MemoryProt::CpuWrite)) {
        // On PS4, read is appended to write mappings.
        prot |= MemoryProt::CpuRead;
    }

    if (True(flags & MemoryMapFlags::Stack)) {
        if ((prot & (MemoryProt::CpuReadWrite)) != MemoryProt::CpuReadWrite || fd != -1) {
            return KernelError::Inval;
        }
        flags |= MemoryMapFlags::Anon;
        offset = 0;
    }

    VAddr addr = *out_addr;
    const u64 page_offset = offset & PAGE_MASK;
    offset -= page_offset;

    size += page_offset;
    size = Common::AlignUpPow2(size, PAGE_SIZE);

    // Resolve the address hint.
    if (True(flags & MemoryMapFlags::Fixed)) {
        addr -= page_offset;
        if ((addr & PAGE_MASK) != 0) {
            return KernelError::Inval;
        }
        if (addr < vm_map.MinOffset() || addr + size > vm_map.MaxOffset()) {
            return KernelError::Inval;
        }
    } else {
        if (addr == 0 || addr == HEAP_AREA.start) {
            addr = vm_map.GetAslr().HeapStart();
        } else if (addr == SYSTEM_HEAP_AREA.start) {
            addr = vm_map.GetAslr().SystemHeapStart();
        }
        addr = (addr + PAGE_MASK) & ~PAGE_MASK;
    }

    MemoryProt max_prot = MemoryProt::NoAccess;
    std::shared_ptr<VmObject> object = nullptr;
    std::unique_lock<std::mutex> vnode_lock;

    if (True(flags & MemoryMapFlags::Void)) {
        prot = MemoryProt::NoAccess;
        max_prot = MemoryProt::NoAccess;
    } else if (True(flags & MemoryMapFlags::Anon)) {
        max_prot = MemoryProt::All;
        const BudgetPtype budget_ptype =
            True(flags & (MemoryMapFlags::System | MemoryMapFlags::Sanitizer))
                ? BudgetPtype::System
                : BudgetPtype::BigApp;
        object = std::make_shared<VmObject>();
        object->type = VmObjectType::Default;
        object->budget_ptype = budget_ptype;
        object->size = size;
        if (!flex_pool.Allocate(size, object->anon.backing)) {
            LOG_ERROR(
                Kernel_Vmm,
                "Out of flexible memory, available flexible memory = {:#x} requested size = {:#x}",
                flex_pool.GetAvailableSize(), size);
            return KernelError::NoMem;
        }
    } else {
        ASSERT(fd != -1);
        auto* table = Common::Singleton<Core::FileSys::HandleTable>::Instance();
        auto* file = table->GetFile(fd);
        if (!file) {
            return KernelError::BadF;
        }
        switch (file->type) {
        case Core::FileSys::FileType::Device: {
            max_prot = MemoryProt::All;
            if (const auto ret = file->device->mmap(offset, size, prot, &max_prot, flags, &object);
                ret != KernelError::Ok) {
                return ret;
            }
            break;
        }
        case Core::FileSys::FileType::Regular: {
            Core::FileSys::FileStat stat{};
            file->handle->Stat(stat);
            if (offset + size > Common::AlignUpPow2(stat.size, PAGE_SIZE)) {
                return KernelError::Acces;
            }
            max_prot = MemoryProt::CpuReadWrite | MemoryProt::GpuReadWrite;
            auto* host_file = file->GetHostFile();
            if (True(flags & MemoryMapFlags::Shared) &&
                (!host_file ||
                 (False(host_file->GetAccessMode() & Common::FS::FileAccessMode::Write) &&
                  False(host_file->GetAccessMode() & Common::FS::FileAccessMode::Append)))) {
                // If the file does not have write access, ensure prot does not contain write
                // permissions. On real hardware, shared mappings succeed, but the memory cannot be
                // written to. Private mappings are writable copies.
                max_prot &= ~(MemoryProt::CpuWrite | MemoryProt::GpuWrite);
            }
            // On real hardware, protections outside of max_prot are silently removed.
            prot &= max_prot;
            // Files in system folders don't count towards the budget.
            const bool is_app_file =
                file->m_guest_name.contains("app0/") || file->m_guest_name.contains("download0/");
            vnode_lock = std::unique_lock{vnode_mutex};
            auto& vnode_object = vnode_objects[file->m_host_name.generic_string()];
            object = vnode_object.lock();
            if (!object) {
                object = std::make_shared<VmObject>();
                object->type = VmObjectType::Vnode;
                object->budget_ptype = is_app_file ? BudgetPtype::BigApp : BudgetPtype::Invalid;
                vnode_object = object;
            }
            object->ExtendSize(offset + size);
            object->vnode.file = file;
            break;
        }
        case Core::FileSys::FileType::Directory:
            return KernelError::Inval;
        default:
            max_prot = MemoryProt::All;
            break;
        }
    }

    if (const KernelError ret =
            vm_map.MapMemory(&addr, size, prot, max_prot, flags, object, offset, name);
        ret != Core::KernelError::Ok) {
        if (True(flags & MemoryMapFlags::Anon)) {
            flex_pool.Free(object->anon.backing);
        }
        return ret;
    }

    if (True(flags & MemoryMapFlags::Shared)) {
        vm_map.Inherit(addr, addr + size, VmInherit::Share);
    }

    if (vm_map.IsWireFuture() &&
        False(flags & (MemoryMapFlags::Void | MemoryMapFlags::Sanitizer))) {
        if (const KernelError ret =
                vm_map.Wire(addr, addr + size, VmMapWireFlags::User | VmMapWireFlags::HolesOk);
            ret != KernelError::Ok) {
            UnmapMemory(addr, size);
            return ret == KernelError::Inval ? KernelError::NoMem : ret;
        }
    }

    *out_addr = addr + page_offset;
    return KernelError::Ok;
}

KernelError MemoryManager::UnmapMemory(VAddr addr, u64 size) {
    std::scoped_lock lk{vm_map.lock};
    size = Common::AlignUpPow2((addr & (PAGE_SIZE - 1)) + size, PAGE_SIZE);
    addr = Common::AlignDownPow2(addr, PAGE_SIZE);
    return vm_map.Delete(addr, addr + size);
}

KernelError MemoryManager::QueryProtection(VAddr addr, VAddr* out_start, VAddr* out_end,
                                           u32* out_prot, VmEntryFlags* out_eflags) {
    addr = Common::AlignDownPow2(addr, PAGE_SIZE);
    if (addr > vm_map.MaxOffset()) {
        return KernelError::Inval;
    }

    std::shared_lock lk{vm_map.lock};

    auto [entry, found] = vm_map.LookupEntryReadOnly(addr);
    if (!found) {
        return KernelError::Acces;
    }

    VAddr start, end;
    u32 prot;

    if (!entry->IsBlockpool()) {
        start = entry->start;
        end = entry->end;
        prot = static_cast<u32>(entry->max_protection & entry->protection);
    } else {
        ::Libraries::Kernel::ProsperoVirtualQueryInfo info;
        blockpool.Query(addr, entry->start, entry->Size(), entry->object->blockpool.blocks.data(),
                        &info);
        start = info.start;
        end = info.end;
        prot = info.protection;
    }

    if (out_start) {
        *out_start = start;
    }
    if (out_end) {
        *out_end = end;
    }
    if (out_prot) {
        *out_prot = prot;
    }
    if (out_eflags) {
        *out_eflags = entry->eflags;
    }

    return KernelError::Ok;
}

KernelError MemoryManager::Protect(VAddr start, u64 size, MemoryProt new_prot) {
    size = Common::AlignUpPow2((start & (PAGE_SIZE - 1)) + size, PAGE_SIZE);
    start = Common::AlignDownPow2(start, PAGE_SIZE);
    KernelError result = vm_map.Protect(dmem, start, start + size, new_prot, 0);
    if (result == KernelError::Ok) {
        InvalidateMemory(start, size);
    }
    return result;
}

KernelError MemoryManager::ProtectType(VAddr start, u64 size, DmemMemoryType new_mtype,
                                       MemoryProt new_prot) {
    // The PS5's memory types.
    if (static_cast<s32>(new_mtype) >= static_cast<s32>(DmemManager::MTYPE_END) ||
        new_mtype < DmemMemoryType::WbOnion) {
        return KernelError::Inval;
    }
    if (True(new_prot & ~MemoryProt::All)) {
        return KernelError::Inval;
    }
    const VAddr end = Common::AlignUpPow2(start + size, PAGE_SIZE);
    start = Common::AlignDownPow2(start, PAGE_SIZE);
    KernelError result = vm_map.ProtectType(dmem, start, end, new_mtype, new_prot);
    if (result == KernelError::Ok) {
        InvalidateMemory(start, size);
    }
    return result;
}

KernelError MemoryManager::VirtualQuery(VAddr addr, s32 flags,
                                        ::Libraries::Kernel::ProsperoVirtualQueryInfo* info,
                                        bool hide_system) {
    std::shared_lock lk{vm_map.lock};

    auto [entry, found] = vm_map.LookupEntryReadOnly(addr);
    // Not there, or not to be shown: the next one that is, when asked for.
    while (!found ||
           (hide_system && entry->start >= SYSTEM_ZONE.start && entry->end <= SYSTEM_ZONE.end)) {
        if ((flags & 1) == 0 || ++entry == vm_map.GetTree().end()) {
            return KernelError::Acces;
        }
        found = true;
        addr = entry->start;
    }

    memset(info, 0, sizeof(*info));
    strncpy(info->name, entry->name, ::Libraries::Kernel::PROSPERO_KERNEL_MAXIMUM_NAME_LENGTH);

    if (entry->IsBlockpool()) {
        blockpool.Query(addr, entry->start, entry->Size(), entry->object->blockpool.blocks.data(),
                        info);
        return KernelError::Ok;
    }

    info->start = entry->start;
    info->end = entry->end;
    info->protection = static_cast<s32>(entry->max_protection & entry->protection);
    info->memory_type = static_cast<s32>(DmemMemoryType::WbOnion);

    if (entry->object) {
        if (entry->IsDmem()) {
            info->is_direct = 1;
            info->is_committed = 1;

            const u64 relofs = entry->offset - entry->start;
            addr = std::max(addr, entry->start);

            s32 memory_type;
            PAddr dmem_start, dmem_end;
            ASSERT(dmem.GetDirectMemoryType(addr + relofs, &memory_type, &dmem_start, &dmem_end) ==
                   KernelError::Ok);

            info->start = std::max<u64>(dmem_start - relofs, entry->start);
            info->end = std::min<u64>(dmem_end - relofs, entry->end);
            info->memory_type = memory_type;
            info->offset = info->start + relofs;
            LOG_DEBUG(Kernel_Vmm,
                      "start={:#x}, end={:#x}, offset={:#x}, prot={:#x}, mtype={}, is_flexible={}, "
                      "is_direct={}, is_stack={}, is_pooled={}, is_commited={}, name={}",
                      info->start, info->end, info->offset, info->protection, info->memory_type,
                      u32(info->is_flexible), u32(info->is_direct), u32(info->is_stack),
                      u32(info->is_pooled), u32(info->is_committed), info->name);
            return KernelError::Ok;
        }
        if (!entry->object->IsPageable()) {
            ASSERT(entry->object->type != VmObjectType::PhysShm);
            return KernelError::Ok;
        }
    }

    if (entry->max_protection != MemoryProt::NoAccess) {
        info->is_flexible = 1;
        info->is_committed = entry->wired_count > 0;
        info->is_stack = True(entry->eflags & (VmEntryFlags::GrowsUp | VmEntryFlags::GrowsDown));
    }

    return KernelError::Ok;
}

void MemoryManager::NameVirtualRange(VAddr start, u64 size, std::string_view name) {
    size = Common::AlignUpPow2((start & (PAGE_SIZE - 1)) + size, PAGE_SIZE);
    start = Common::AlignDownPow2(start, PAGE_SIZE);
    return vm_map.NameRange(start, start + size, name);
}

void MemoryManager::InvalidateMemory(const VAddr addr, const u64 size) const {
    if (rasterizer) {
        rasterizer->InvalidateMemory(addr, size);
    }
}

} // namespace Core
