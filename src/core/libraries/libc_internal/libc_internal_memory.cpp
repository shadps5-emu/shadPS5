// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  memcpy, memmove and memset, from libc_internal.cpp, and shadPS4's mspaces, with
//               the PS5's libSceLibcInternal's checks: blocks aligned to 32 bytes, 0x5a1 bytes at
//               least, and an mspace without memory of its own needs flag 2. Such an mspace grows.

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <fmt/format.h>

#include "common/alignment.h"
#include "common/logging/log.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

namespace Libraries::LibcInternal {

void* PS5_SYSV_ABI internal_memcpy(void* dest, const void* src, size_t n) {
    return std::memcpy(dest, src, n);
}

void* PS5_SYSV_ABI internal_memmove(void* dest, const void* src, size_t n) {
    return std::memmove(dest, src, n);
}

void* PS5_SYSV_ABI internal_memset(void* s, int c, size_t n) {
    return std::memset(s, c, n);
}

namespace {

constexpr u64 BLOCK_ALIGNMENT = 32;
constexpr u64 MIN_CAPACITY = 0x5a1;
constexpr u64 MAP_GRANULARITY = 0x10000;
constexpr u32 MAX_FLAGS = 0xf;
constexpr u32 FLAG_NO_MEMORY = 0x2;
constexpr s32 PROT_READ_WRITE = 3;

struct Mapping {
    void* address;
    u64 size;
};

struct UsedBlock {
    u64 size;
    // The size the game asked for.
    u64 requested;
};

// What the PS5 keeps in the mspace is here instead: the game's memory has only the blocks.
struct Mspace {
    u64 size{};
    u64 current_inuse{};
    u64 max_inuse{};
    // Address and size.
    std::map<VAddr, u64> free_blocks;
    std::map<VAddr, UsedBlock> used_blocks;
    // The mspace's own memory, for one made without any.
    bool grows{};
    std::vector<Mapping> mappings;
};

std::mutex g_mspace_mutex;
// By their handle, which is their first address.
std::map<VAddr, std::unique_ptr<Mspace>> g_mspaces;

Mspace* FindMspace(void* handle) {
    const auto it = g_mspaces.find(reinterpret_cast<VAddr>(handle));
    if (it == g_mspaces.end()) {
        LOG_ERROR(Lib_LibcInternal, "{} isn't an mspace", fmt::ptr(handle));
        return nullptr;
    }
    return it->second.get();
}

void AddMemory(Mspace& mspace, VAddr address, u64 size) {
    const VAddr begin = Common::AlignUp(address, BLOCK_ALIGNMENT);
    const VAddr end = Common::AlignDown(address + size, BLOCK_ALIGNMENT);
    mspace.size += size;
    mspace.free_blocks.emplace(begin, end - begin);
}

bool Map(Mspace& mspace, u64 size, const char* name) {
    void* address = nullptr;
    size = Common::AlignUp(std::max<u64>(size, 1), MAP_GRANULARITY);
    if (Kernel::sceKernelMapNamedFlexibleMemory(&address, size, PROT_READ_WRITE, 0,
                                                name ? name : "") != PROSPERO_OK) {
        LOG_ERROR(Lib_LibcInternal, "Failed to map {:#x} bytes", size);
        return false;
    }
    mspace.mappings.push_back({address, size});
    AddMemory(mspace, reinterpret_cast<VAddr>(address), size);
    return true;
}

void* TryAllocate(Mspace& mspace, u64 requested, u64 alignment) {
    const u64 size = Common::AlignUp(std::max<u64>(requested, 1), BLOCK_ALIGNMENT);
    for (auto it = mspace.free_blocks.begin(); it != mspace.free_blocks.end(); ++it) {
        const auto [begin, length] = *it;
        const VAddr address = Common::AlignUp(begin, alignment);
        const u64 padding = address - begin;
        if (length < padding || length - padding < size) {
            continue;
        }
        mspace.free_blocks.erase(it);
        if (padding != 0) {
            mspace.free_blocks.emplace(begin, padding);
        }
        if (const u64 tail = length - padding - size; tail != 0) {
            mspace.free_blocks.emplace(address + size, tail);
        }
        mspace.used_blocks.emplace(address, UsedBlock{size, requested});
        mspace.current_inuse += size;
        mspace.max_inuse = std::max(mspace.max_inuse, mspace.current_inuse);
        return reinterpret_cast<void*>(address);
    }
    return nullptr;
}

void* Allocate(Mspace& mspace, u64 size, u64 alignment = BLOCK_ALIGNMENT) {
    constexpr u64 max_size = 1ULL << 40;
    void* block = nullptr;
    if (size < max_size && alignment < max_size) {
        alignment = std::max(alignment, BLOCK_ALIGNMENT);
        block = TryAllocate(mspace, size, alignment);
        if (block == nullptr && mspace.grows &&
            Map(mspace, size + 2 * alignment, "SceLibcMspace")) {
            block = TryAllocate(mspace, size, alignment);
        }
    }
    // errno stays as it is.
    return block;
}

bool Release(Mspace& mspace, void* block) {
    const auto used = mspace.used_blocks.find(reinterpret_cast<VAddr>(block));
    if (used == mspace.used_blocks.end()) {
        return false;
    }
    const VAddr address = used->first;
    u64 size = used->second.size;
    mspace.current_inuse -= size;
    mspace.used_blocks.erase(used);

    // Joined with the free blocks on both sides.
    auto next = mspace.free_blocks.lower_bound(address);
    if (next != mspace.free_blocks.end() && address + size == next->first) {
        size += next->second;
        next = mspace.free_blocks.erase(next);
    }
    if (next != mspace.free_blocks.begin()) {
        const auto previous = std::prev(next);
        if (previous->first + previous->second == address) {
            previous->second += size;
            return true;
        }
    }
    mspace.free_blocks.emplace(address, size);
    return true;
}

} // namespace

static void* PS5_SYSV_ABI sceLibcMspaceCreate(const char* name, void* base, size_t size,
                                              u32 flags) {
    LOG_INFO(Lib_LibcInternal, "name = {}, base = {}, size = {:#x}, flags = {:#x}",
             name ? name : "(null)", fmt::ptr(base), size, flags);
    if (flags > MAX_FLAGS) {
        LOG_ERROR(Lib_LibcInternal, "Invalid flags");
        return nullptr;
    }

    auto mspace = std::make_unique<Mspace>();
    if (base != nullptr) {
        const VAddr address = reinterpret_cast<VAddr>(base);
        if (address % 8 != 0 || size % 8 != 0 || size < MIN_CAPACITY) {
            LOG_ERROR(Lib_LibcInternal, "Invalid base or size");
            return nullptr;
        }
        AddMemory(*mspace, address, size);
    } else {
        if ((flags & FLAG_NO_MEMORY) == 0) {
            LOG_ERROR(Lib_LibcInternal, "No memory, and flag 2 isn't set");
            return nullptr;
        }
        mspace->grows = true;
        if (!Map(*mspace, size, name)) {
            return nullptr;
        }
        base = mspace->mappings.front().address;
    }

    std::scoped_lock lock{g_mspace_mutex};
    g_mspaces.insert_or_assign(reinterpret_cast<VAddr>(base), std::move(mspace));
    return base;
}

static s32 PS5_SYSV_ABI sceLibcMspaceDestroy(void* handle) {
    LOG_INFO(Lib_LibcInternal, "handle = {}", fmt::ptr(handle));
    std::unique_ptr<Mspace> mspace;
    {
        std::scoped_lock lock{g_mspace_mutex};
        if (FindMspace(handle) == nullptr) {
            return 1;
        }
        mspace = std::move(g_mspaces.extract(reinterpret_cast<VAddr>(handle)).mapped());
    }
    for (const auto& [address, size] : mspace->mappings) {
        Kernel::sceKernelMunmap(address, size);
    }
    return 0;
}

static void* PS5_SYSV_ABI sceLibcMspaceMalloc(void* handle, size_t size) {
    std::scoped_lock lock{g_mspace_mutex};
    auto* mspace = FindMspace(handle);
    return mspace ? Allocate(*mspace, size) : nullptr;
}

static void* PS5_SYSV_ABI sceLibcMspaceCalloc(void* handle, size_t count, size_t size) {
    u64 total{};
    if (__builtin_mul_overflow(count, size, &total)) {
        return nullptr;
    }
    void* block = sceLibcMspaceMalloc(handle, total);
    if (block != nullptr) {
        std::memset(block, 0, total);
    }
    return block;
}

static s32 PS5_SYSV_ABI sceLibcMspaceFree(void* handle, void* block) {
    if (block == nullptr) {
        return 0;
    }
    std::scoped_lock lock{g_mspace_mutex};
    auto* mspace = FindMspace(handle);
    if (mspace != nullptr && !Release(*mspace, block)) {
        LOG_ERROR(Lib_LibcInternal, "{} isn't a block of {}", fmt::ptr(block), fmt::ptr(handle));
    }
    return 0;
}

static void* PS5_SYSV_ABI sceLibcMspaceRealloc(void* handle, void* block, size_t size) {
    std::scoped_lock lock{g_mspace_mutex};
    auto* mspace = FindMspace(handle);
    if (mspace == nullptr) {
        return nullptr;
    }
    if (block == nullptr) {
        return Allocate(*mspace, size);
    }
    const auto used = mspace->used_blocks.find(reinterpret_cast<VAddr>(block));
    if (used == mspace->used_blocks.end()) {
        LOG_ERROR(Lib_LibcInternal, "{} isn't a block of {}", fmt::ptr(block), fmt::ptr(handle));
        return nullptr;
    }
    const u64 old_size = used->second.size;
    if (size <= old_size) {
        used->second.requested = size;
        return block;
    }
    void* moved = Allocate(*mspace, size);
    if (moved != nullptr) {
        std::memcpy(moved, block, old_size);
        Release(*mspace, block);
    }
    return moved;
}

static void* PS5_SYSV_ABI sceLibcMspaceMemalign(void* handle, size_t alignment, size_t size) {
    std::scoped_lock lock{g_mspace_mutex};
    auto* mspace = FindMspace(handle);
    constexpr size_t max_alignment = 1ULL << 40;
    return mspace ? Allocate(*mspace, size, std::bit_ceil(std::min(alignment, max_alignment)))
                  : nullptr;
}

static s32 PS5_SYSV_ABI sceLibcMspacePosixMemalign(void* handle, void** block, size_t alignment,
                                                   size_t size) {
    if (alignment < sizeof(void*) || !std::has_single_bit(alignment)) {
        return POSIX_EINVAL;
    }
    std::scoped_lock lock{g_mspace_mutex};
    auto* mspace = FindMspace(handle);
    void* result = mspace ? Allocate(*mspace, size, alignment) : nullptr;
    if (result == nullptr) {
        return POSIX_ENOMEM;
    }
    *block = result;
    return 0;
}

static size_t PS5_SYSV_ABI sceLibcMspaceMallocUsableSize(void* block) {
    const VAddr address = reinterpret_cast<VAddr>(block);
    std::scoped_lock lock{g_mspace_mutex};
    for (const auto& [handle, mspace] : g_mspaces) {
        if (const auto used = mspace->used_blocks.find(address);
            used != mspace->used_blocks.end()) {
            return used->second.requested;
        }
    }
    return 0;
}

static s32 PS5_SYSV_ABI sceLibcMspaceMallocStats(void* handle, MallocManagedSize* stats) {
    std::scoped_lock lock{g_mspace_mutex};
    const auto* mspace = FindMspace(handle);
    if (mspace == nullptr) {
        return 1;
    }
    if (stats == nullptr) {
        return 0;
    }
    if (stats->size != sizeof(MallocManagedSize) || stats->version != 1) {
        return 1;
    }
    stats->max_system_size = mspace->size;
    stats->current_system_size = mspace->size;
    stats->max_inuse_size = mspace->max_inuse;
    stats->current_inuse_size = mspace->current_inuse;
    return 0;
}

static s32 PS5_SYSV_ABI sceLibcMspaceIsHeapEmpty(void* handle) {
    std::scoped_lock lock{g_mspace_mutex};
    const auto* mspace = FindMspace(handle);
    return mspace != nullptr && mspace->used_blocks.empty() ? 1 : 0;
}

void ResetMemory() {
    // The memory is the game's, released with the rest of it.
    std::scoped_lock lock{g_mspace_mutex};
    g_mspaces.clear();
}

void RegisterMemory(HleLibraryDefinition& lib) {
    lib.Export<&internal_memcpy>("Q3VBxCXhUHs");
    lib.Export<&internal_memmove>("+P6FRGH4LfA");
    lib.Export<&internal_memset>("8zTFvBIAIN8");
    lib.Export<&sceLibcMspaceCreate>("-hn1tcVHq5Q");
    lib.Export<&sceLibcMspaceDestroy>("W6SiVSiCDtI");
    lib.Export<&sceLibcMspaceMalloc>("OJjm-QOIHlI");
    lib.Export<&sceLibcMspaceCalloc>("LYo3GhIlB38");
    lib.Export<&sceLibcMspaceFree>("Vla-Z+eXlxo");
    lib.Export<&sceLibcMspaceRealloc>("gigoVHZvVPE");
    lib.Export<&sceLibcMspaceMemalign>("iF1iQHzxBJU");
    lib.Export<&sceLibcMspacePosixMemalign>("qWESlyXMI3E");
    lib.Export<&sceLibcMspaceMallocUsableSize>("fEoW6BJsPt4");
    lib.Export<&sceLibcMspaceMallocStats>("mfHdJTIvhuo");
    lib.Export<&sceLibcMspaceMallocStats>("k04jLXu3+Ic"); // sceLibcMspaceMallocStatsFast
    lib.Export<&sceLibcMspaceIsHeapEmpty>("pzUa7KEoydw");
}

} // namespace Libraries::LibcInternal
