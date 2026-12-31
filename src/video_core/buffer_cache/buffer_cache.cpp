// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project, without the fault buffer. The arena page is 4
//               GB, or smaller where the device's sparse address space is, as lavapipe's 2 GB. A
//               texel buffer that reads a linear image gets it copied, as shadPS4's tile manager
//               does for one; a tiled one isn't written until the PS5's tiling comes. The
//               destructor frees the memory backing the arenas, which shadPS4 leaves to the device.
//   2026-12-18  Boost's containers, as in shadPS4.
//   2026-12-18  A texel buffer that reads a tiled image gets it tiled by the tile manager, as in
//               shadPS4.
//   2026-12-27  AddCopy and DownloadCopies: what a DMA packet copies is written to memory at the
//               next fence, as games read the GPU's results that way.
//   2026-12-28  A download leaves the pages alone that the CPU has written after the GPU. The GPU's
//               old data could replace commands that the game had just written there.
//   2026-12-28  The same for a part of a page, by a hash of what it had before the GPU wrote it.
//   2026-12-29  The null index buffer is always there, and vertex buffers use it too.
//   2026-12-29  shadPS4's fault buffer. What shaders can read by address is only brought up to date
//               after the game has written something.
//   2026-12-31  That doesn't replace what the GPU has written next to the game's data.

#include <algorithm>
#include <array>
#include <atomic>
#include <ranges>
#include <vector>
#include <magic_enum/magic_enum.hpp>
#include <xxhash.h>

#include "common/alignment.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/kernel/kernel.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/memory_tracker.h"
#include "video_core/buffer_cache/region_definitions.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

static constexpr size_t GDS_BUFFER_SIZE = 64_KB;
static constexpr size_t NULL_INPUT_BUFFER_SIZE = 16;
static constexpr size_t STREAM_BUFFER_SIZE = 128_MB;
constexpr std::optional<u32> CmaskColorExpandedValue(u32 num_samples) {
    switch (num_samples) {
    case 1:
        return 0xFFFFFFFF;
    case 2:
        return 0xDDDDDDDD;
    case 4:
        return 0xEEEEEEEE;
    case 8:
        return 0xFFFFFFFF;
    default:
        return 0;
    }
}
static_assert(CmaskColorExpandedValue(1) == 0xFFFFFFFF);
static_assert(CmaskColorExpandedValue(2) == 0xDDDDDDDD);
static_assert(CmaskColorExpandedValue(4) == 0xEEEEEEEE);
static_assert(CmaskColorExpandedValue(8) == 0xFFFFFFFF);

static constexpr auto ARENA_USAGE =
    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst |
    vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eStorageBuffer |
    vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eVertexBuffer |
    vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;

std::optional<u32> FindMemoryType(const vk::PhysicalDeviceMemoryProperties& properties,
                                  vk::MemoryPropertyFlags wanted, u32 memory_type_bits) {
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if (((memory_type_bits >> i) & 1) == 0) {
            continue;
        }
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & wanted) == wanted) {
            return i;
        }
    }
    return std::nullopt;
}

BufferCache::BufferCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, AmdGpu::Oberon* oberon_,
                         TextureCache& texture_cache_, PageManager& tracker)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_},
      staging_pool{runtime_.GetStagingPool()}, oberon{oberon_}, memory{Core::Memory::Instance()},
      texture_cache{texture_cache_}, memory_tracker{std::make_unique<MemoryTracker>(tracker)},
      stream_buffer{instance, scheduler, MemoryType::Stream, STREAM_BUFFER_SIZE},
      gds_buffer{instance, 0, GDS_BUFFER_SIZE, MemoryType::Stream, "GDS Buffer"},
      memory_semaphore{instance} {
    arena_page_bits = MAX_ARENA_PAGE_BITS;
    while (arena_page_bits > MIN_ARENA_PAGE_BITS &&
           (u64{1} << arena_page_bits) > instance.GetSparseAddressSpaceSize()) {
        --arena_page_bits;
    }
    arena_page_size = u64{1} << arena_page_bits;
    num_arena_pages = u64{1} << (ADDRESS_SPACE_BITS - arena_page_bits);
    const vk::BufferCreateInfo probe_ci = {
        .flags =
            vk::BufferCreateFlagBits::eSparseBinding | vk::BufferCreateFlagBits::eSparseResidency,
        .size = arena_page_size,
        .usage = SupportedUsage(instance, ARENA_USAGE),
        .sharingMode = vk::SharingMode::eExclusive,
    };
    const vk::DeviceBufferMemoryRequirements req_info = {
        .pCreateInfo = &probe_ci,
    };
    const auto device = instance.GetDevice();
    const auto reqs = device.getBufferMemoryRequirements(req_info).memoryRequirements;
    block_size = Common::AlignUp(std::max<u64>(reqs.alignment, MIN_BLOCK_SIZE), reqs.alignment);
    ASSERT_MSG(std::popcount(block_size) == 1, "Sparse block size {} is not a power of 2",
               block_size);
    block_shift = std::bit_width(block_size) - 1;
    blocks_per_arena_page = arena_page_size / block_size;
    blocks_per_arena_page_shift = arena_page_bits - block_shift;
    arena_memory_type_index =
        FindMemoryType(instance.GetMemoryProperties(), vk::MemoryPropertyFlagBits::eDeviceLocal,
                       reqs.memoryTypeBits)
            .value();

    const u64 bda_pagetable_size =
        (blocks_per_arena_page * num_arena_pages) * sizeof(vk::DeviceAddress);
    bda_pagetable_buffer = std::make_unique<Buffer>(
        instance, 0, bda_pagetable_size, MemoryType::DeviceLocal, "BDA Page Table Buffer");
    runtime.FillBuffer(bda_pagetable_buffer.get(), 0u, bda_pagetable_size, 0u);
    null_input_buffer = std::make_unique<Buffer>(instance, 0, NULL_INPUT_BUFFER_SIZE,
                                                 MemoryType::DeviceLocal, "Null Input Buffer");
    runtime.FillBuffer(null_input_buffer.get(), 0u, NULL_INPUT_BUFFER_SIZE, 0u);
    if (instance.IsBufferDeviceAddressSupported()) {
        // Page 0 is never the game's: its entry is what shaders read in place of missing pages.
        const u64 zeros = null_input_buffer->BufferDeviceAddress();
        runtime.InlineData(bda_pagetable_buffer.get(), 0, static_cast<u32>(zeros));
        runtime.InlineData(bda_pagetable_buffer.get(), sizeof(u32), static_cast<u32>(zeros >> 32));
    }
}

BufferCache::~BufferCache() {
    // The memory backing the arenas' resident ranges, which shadPS4 leaves to the device: one
    // allocation backs the ranges made resident together. The GPU's work is done.
    std::vector<vk::DeviceMemory> memories;
    for (const auto& range : resident_ranges) {
        if (std::ranges::find(memories, range.memory) == memories.end()) {
            memories.push_back(range.memory);
        }
    }
    const auto device = instance.GetDevice();
    for (const vk::DeviceMemory memory : memories) {
        device.freeMemory(memory);
    }
}

void BufferCache::TickFrame() {
    if (std::exchange(fault_process_pending, false)) {
        fault_manager->ProcessFaultBuffer();
    }
}

const Buffer* BufferCache::GetFaultBuffer() {
    if (!fault_manager) {
        fault_manager =
            std::make_unique<FaultManager>(instance, scheduler, runtime, *this, block_shift,
                                           blocks_per_arena_page * num_arena_pages);
    }
    fault_process_pending = true;
    return fault_manager->GetFaultBuffer();
}

bool BufferCache::IsMemoryMapped(VAddr device_addr, u64 size) const {
    constexpr u64 GuestPageSize = 16_KB;
    for (u64 offset = 0; offset < size; offset += GuestPageSize) {
        u8 byte{};
        if (memory->ReadMapped(device_addr + offset, &byte, sizeof(byte)) != 0) {
            return true;
        }
    }
    return false;
}

void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks) {
    memory_tracker->InvalidateRegion(device_addr, size, [this, device_addr, size, assume_locks] {
        ReadMemory(device_addr, size, true, false, assume_locks);
    });
    ++num_cpu_writes;
}

void BufferCache::UnmarkRegionAsGpuModified(VAddr device_addr, u64 size, bool is_write) {
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size, is_write);
    ++num_cpu_writes;
    gpu_modified_ranges.Subtract(device_addr, size);
    RemoveSharedParts(device_addr, size);
}

void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_write, bool async,
                             bool assume_locks) {
    const auto flush_request = [this, device_addr, size, is_write, async] {
        const u32 first_block = device_addr >> block_shift;
        const u32 last_block = (device_addr + size - 1) >> block_shift;
        const auto* arena = GetArena(first_block, last_block);

        // GPU-modified ranges come as many small scattered islands,
        // so the download is widened to a window around the request
        constexpr u64 WindowSize = 512_KB;
        const VAddr arena_end = arena->cpu_addr + arena->size_bytes;
        const VAddr window_start =
            std::max<VAddr>(Common::AlignDown(device_addr, WindowSize), arena->cpu_addr);
        const VAddr window_end = std::min<VAddr>(
            std::max<VAddr>(window_start + WindowSize, device_addr + size), arena_end);
        DownloadMemory(arena, window_start, window_end - window_start, async);
        if (is_write) {
            memory_tracker->MarkRegionAsCpuModified(device_addr, size);
        }
    };
    if (assume_locks) {
        flush_request();
    } else {
        oberon->SendCommand<true>(std::move(flush_request));
    }
}

void BufferCache::AddSharedParts(VAddr device_addr, u64 size) {
    const VAddr range_end = device_addr + size;
    const auto add = [this](VAddr start, VAddr end) {
        constexpr size_t MaxParts = 64;
        std::array<u8, BYTES_PER_PAGE> data;
        memory->CopySparseMemory(start, data.data(), end - start);
        auto& parts = shared_parts[Common::AlignDown(start, BYTES_PER_PAGE)];
        // This one is the newest wherever it overlaps others.
        std::erase_if(parts, [&](const auto& p) { return p.start >= start && p.end <= end; });
        if (parts.size() == MaxParts) {
            parts.erase(parts.begin());
        }
        parts.push_back({start, end, XXH3_64bits(data.data(), end - start)});
    };
    const VAddr head_end = std::min<VAddr>(Common::AlignUp(device_addr, BYTES_PER_PAGE), range_end);
    if (device_addr < head_end) {
        add(device_addr, head_end);
    }
    const VAddr tail = std::max<VAddr>(Common::AlignDown(range_end, BYTES_PER_PAGE), head_end);
    if (tail < range_end) {
        add(tail, range_end);
    }
}

void BufferCache::RemoveSharedParts(VAddr device_addr, u64 size) {
    const VAddr range_end = device_addr + size;
    const auto remove = [&](VAddr page) {
        const auto it = shared_parts.find(page);
        if (it == shared_parts.end()) {
            return;
        }
        std::erase_if(it->second,
                      [&](const auto& p) { return p.start < range_end && device_addr < p.end; });
        if (it->second.empty()) {
            shared_parts.erase(it);
        }
    };
    const VAddr first = Common::AlignDown(device_addr, BYTES_PER_PAGE);
    if (size / BYTES_PER_PAGE > shared_parts.size()) {
        for (auto it = shared_parts.begin(); it != shared_parts.end();) {
            const VAddr page = (it++)->first;
            if (page >= first && page < range_end) {
                remove(page);
            }
        }
        return;
    }
    for (VAddr page = first; page < range_end; page += BYTES_PER_PAGE) {
        remove(page);
    }
}

void BufferCache::ForEachNewerPart(VAddr page, auto&& func) {
    RangeSet remaining;
    gpu_modified_ranges.ForEachInRange(
        page, BYTES_PER_PAGE, [&](VAddr start, VAddr end) { remaining.Add(start, end - start); });
    if (const auto it = shared_parts.find(page); it != shared_parts.end()) {
        for (const auto& part : it->second | std::views::reverse) {
            const u64 size = part.end - part.start;
            if (!remaining.Intersects(part.start, size)) {
                continue;
            }
            std::array<u8, BYTES_PER_PAGE> data;
            memory->CopySparseMemory(part.start, data.data(), size);
            if (XXH3_64bits(data.data(), size) == part.hash) {
                remaining.ForEachInRange(part.start, size, func);
            } else {
                static std::atomic<u32> num_logged{};
                if (num_logged < 8 && num_logged++ < 8) {
                    LOG_INFO(Render, "The game's data at {:#x} - {:#x} is newer than the GPU's",
                             part.start, part.end);
                }
            }
            remaining.Subtract(part.start, size);
        }
    }
    remaining.ForEach(func);
}

void BufferCache::WriteDownload(VAddr device_addr, const u8* data, u64 size) {
    memory_tracker->ForEachCpuState(
        device_addr, size, [&](VAddr address, u64 part_size, bool is_cpu_modified) {
            const auto write = [&](VAddr start, VAddr end) {
                if (start < end) {
                    memory->TryWriteBacking(std::bit_cast<u8*>(start), data + (start - device_addr),
                                            end - start);
                }
            };
            const VAddr end = address + part_size;
            if (!is_cpu_modified) {
                write(address, end);
                return;
            }
            // The pages at the ends have others' data too, which the CPU may have written.
            write(address, std::min<VAddr>(Common::AlignUp(address, BYTES_PER_PAGE), end));
            write(std::max<VAddr>(Common::AlignDown(end, BYTES_PER_PAGE),
                                  Common::AlignUp(address, BYTES_PER_PAGE)),
                  end);
        });
}

void BufferCache::DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size, bool async) {
    boost::container::small_vector<vk::BufferCopy, 1> copies;
    u64 total_size_bytes = 0;
    const VAddr arena_base = arena->cpu_addr;
    const auto add_download = [&](VAddr start, VAddr end) {
        const u64 new_offset = start - arena_base;
        const u64 new_size = end - start;
        copies.push_back(vk::BufferCopy{
            .srcOffset = new_offset,
            .dstOffset = total_size_bytes,
            .size = new_size,
        });
        // Align up to avoid cache conflicts
        constexpr u64 align = 64ULL;
        constexpr u64 mask = ~(align - 1ULL);
        total_size_bytes += (new_size + align - 1) & mask;
    };

    struct Pages {
        VAddr address;
        u64 size;
        bool is_cpu_modified;
    };
    boost::container::small_vector<std::pair<VAddr, u64>, 8> gpu_pages;
    memory_tracker->ForEachDownloadRange<false>(
        device_addr, size, [&](VAddr address, u64 size) { gpu_pages.emplace_back(address, size); });
    boost::container::small_vector<Pages, 8> pages;
    for (const auto& [address, size] : gpu_pages) {
        memory_tracker->ForEachCpuState(address, size,
                                        [&](VAddr address, u64 size, bool is_cpu_modified) {
                                            pages.emplace_back(address, size, is_cpu_modified);
                                        });
    }
    // The pages that have nothing more of the GPU's once this is done.
    boost::container::small_vector<std::pair<VAddr, u64>, 8> done;
    for (const auto& [address, size, is_cpu_modified] : pages) {
        if (!is_cpu_modified) {
            gpu_modified_ranges.ForEachInRange(address, size, add_download);
            gpu_modified_ranges.Subtract(address, size);
            done.emplace_back(address, size);
            continue;
        }
        // The CPU has written here after the GPU, without the GPU's data having been read back.
        for (VAddr page = address; page < address + size; page += BYTES_PER_PAGE) {
            if (gpu_modified_ranges.Contains(page, BYTES_PER_PAGE)) {
                // The memory is the game's again, with other data: that's the newer.
                static std::atomic<u32> num_logged{};
                if (num_logged < 8 && num_logged++ < 8) {
                    LOG_INFO(Render, "The game's data at {:#x} is newer than the GPU's", page);
                }
                gpu_modified_ranges.Subtract(page, BYTES_PER_PAGE);
                done.emplace_back(page, BYTES_PER_PAGE);
                continue;
            }
            // The game's data and the GPU's share the page. The GPU's is lost if the page is
            // uploaded before this. But some may be the game's again.
            ForEachNewerPart(page, add_download);
            gpu_modified_ranges.Subtract(page, BYTES_PER_PAGE);
            done.emplace_back(page, BYTES_PER_PAGE);
        }
    }
    for (const auto& [address, size] : done) {
        RemoveSharedParts(address, size);
    }
    auto unmark = [this, done = std::move(done)] {
        for (const auto& [address, size] : done) {
            memory_tracker->UnmarkRegionAsGpuModified(address, size, false);
        }
    };
    if (total_size_bytes == 0) {
        unmark();
        return;
    }
    const auto download =
        staging_pool.Request(total_size_bytes, VideoCore::MemoryType::HostCached, 16, async);
    for (auto& copy : copies) {
        copy.dstOffset += download.offset;
    }
    runtime.CopyBuffer(arena, download.buffer, copies);

    const auto write_data = [this, arena_base, download, async, unmark = std::move(unmark),
                             copies = std::move(copies)] {
        download.Invalidate();
        for (const auto& copy : copies) {
            WriteDownload(arena_base + copy.srcOffset,
                          download.mapped + (copy.dstOffset - download.offset), copy.size);
        }
        unmark();

        if (async) {
            staging_pool.FreeDeferred(download);
        }
    };

    if (async) {
        scheduler.DeferOperation(std::move(write_data));
    } else {
        scheduler.Finish();
        write_data();
    }
}

void BufferCache::AddCopy(VAddr device_addr, u64 size) {
    // Larger ones are the GPU's own data, which the CPU hardly reads.
    constexpr u64 MaxSize = 1_MB;
    // With precise readbacks the CPU's reads of it fault, and get it then.
    if (size <= MaxSize && EmulatorSettings.GetReadbacksMode() != GpuReadbacksMode::Precise) {
        copied_ranges.Add(device_addr, size);
    }
}

void BufferCache::DownloadCopies() {
    struct Download {
        VAddr address;
        u64 size;
        Vulkan::StagingBufferRef staging;
    };
    boost::container::small_vector<Download, 4> downloads;
    copied_ranges.ForEach([&](VAddr copy_start, VAddr copy_end) {
        // Only these bytes: the CPU may have written others of their pages since.
        gpu_modified_ranges.ForEachInRange(
            copy_start, copy_end - copy_start, [&](VAddr start, VAddr end) {
                const u64 size = end - start;
                const auto* arena = GetArena(start >> block_shift, (end - 1) >> block_shift);
                const auto staging =
                    staging_pool.Request(size, VideoCore::MemoryType::HostCached, 16, true);
                const vk::BufferCopy copy{
                    .srcOffset = arena->Offset(start), .dstOffset = staging.offset, .size = size};
                runtime.CopyBuffer(arena, staging.buffer, std::span{&copy, 1});
                downloads.push_back({start, size, staging});
            });
    });
    copied_ranges.Clear();
    if (downloads.empty()) {
        return;
    }
    scheduler.Finish();
    for (const auto& [address, size, staging] : downloads) {
        staging.Invalidate();
        WriteDownload(address, staging.mapped, size);
        staging_pool.FreeDeferred(staging);
        gpu_modified_ranges.Subtract(address, size);
        RemoveSharedParts(address, size);
        // The first and the last page may have other data of the GPU's.
        const auto has_others = [this](VAddr page) {
            bool result = false;
            gpu_modified_ranges.ForEachInRange(page, BYTES_PER_PAGE,
                                               [&](VAddr, VAddr) { result = true; });
            return result;
        };
        VAddr start = Common::AlignDown(address, BYTES_PER_PAGE);
        VAddr end = Common::AlignUp(address + size, BYTES_PER_PAGE);
        if (has_others(start)) {
            start += BYTES_PER_PAGE;
        }
        if (start < end && has_others(end - BYTES_PER_PAGE)) {
            end -= BYTES_PER_PAGE;
        }
        if (start < end) {
            memory_tracker->UnmarkRegionAsGpuModified(start, end - start, false);
        }
    }
}

std::pair<const Buffer*, u64> BufferCache::ObtainBuffer(VAddr device_addr, u32 size,
                                                        ObtainBufferFlags flags) {
    const bool is_written = True(flags & ObtainBufferFlags::IsWritten);
    const bool is_texel_buffer = True(flags & ObtainBufferFlags::IsTexelBuffer);
    const bool skip_stream_buffer = True(flags & ObtainBufferFlags::IgnoreStreamBuffer);
    // For read-only buffers use device local stream buffer to reduce renderpass breaks.
    if (!is_written && !skip_stream_buffer && size <= STREAM_THRESHOLD &&
        !IsRegionGpuModified(device_addr, size)) {
        const auto [data, offset] = stream_buffer.Map(size, instance.UniformMinAlignment());
        memory->CopySparseMemory(device_addr, data, size);
        stream_buffer.Commit();
        return {&stream_buffer, offset};
    }
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    EnsureResident(arena, first_block, last_block);
    if (is_written) {
        texture_cache.MarkAsMaybeGpuDirty(device_addr, size);
    }
    SynchronizeMemory(arena, device_addr, size, is_written, is_texel_buffer);
    if (is_written) {
        gpu_modified_ranges.Add(device_addr, size);
        AddSharedParts(device_addr, size);
    }
    return {arena, arena->Offset(device_addr)};
}

std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(VAddr device_addr, u32 size) {
    if (IsRegionGpuModified(device_addr, size)) {
        return ObtainBuffer(device_addr, size);
    }
    const auto staging = staging_pool.Request(size, VideoCore::MemoryType::HostUncached,
                                              instance.StorageMinAlignment());
    memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
    staging.Flush();
    return {staging.buffer, staging.offset};
}

bool BufferCache::IsRegionCpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionCpuModified(addr, size);
}

bool BufferCache::IsRegionGpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionGpuModified(addr, size);
}

void BufferCache::MarkRegionAsGpuModified(VAddr addr, size_t size) {
    texture_cache.MarkAsMaybeGpuDirty(addr, size);
    memory_tracker->MarkRegionAsGpuModified(addr, size);
    gpu_modified_ranges.Add(addr, size);
}

void BufferCache::ReadEdgeImagePages(const Image& image) {
    // May happen that after downloading the image and invalidating region,
    // that there were GPU modified ranges that are lost due to CPU reuploading.
    // This doesn't change tracker state and it is spected to call DownloadImageMemory after this.
    const VAddr image_addr = image.info.guest_address;
    const u64 image_size = image.info.guest_size;
    const VAddr image_end = image_addr + image_size;
    const VAddr page_start = PageManager::GetPageAddr(image_addr);
    const VAddr page_end = PageManager::GetNextPageAddr(image_end - 1);
    boost::container::small_vector<vk::BufferCopy, 2> copies;
    u64 total_size_bytes = 0;
    const auto [buffer, offset] = ObtainBuffer(page_start, page_end - page_start);
    const auto add_download = [&](VAddr start, VAddr end) {
        const u64 new_offset = start - buffer->CpuAddr();
        const u64 new_size = end - start;
        copies.push_back(vk::BufferCopy{
            .srcOffset = new_offset,
            .dstOffset = total_size_bytes,
            .size = new_size,
        });
        // Align up to avoid cache conflicts
        constexpr u64 align = 64ULL;
        constexpr u64 mask = ~(align - 1ULL);
        total_size_bytes += (new_size + align - 1) & mask;
    };
    gpu_modified_ranges.ForEachInRange(page_start, image_addr - page_start, add_download);
    gpu_modified_ranges.ForEachInRange(image_end, page_end - image_end, add_download);
    gpu_modified_ranges.Subtract(page_start, page_end - page_start);
    if (total_size_bytes == 0) {
        return;
    }
    const auto download =
        staging_pool.Request(total_size_bytes, VideoCore::MemoryType::HostCached, 16, true);
    for (auto& copy : copies) {
        // Modify copies to have the staging offset in mind
        copy.dstOffset += download.offset;
    }
    scheduler.EndRendering();
    runtime.CopyBuffer(buffer, download.buffer, copies);
    scheduler.DeferOperation(
        [this, base = buffer->CpuAddr(), download, copies = std::move(copies)]() {
            download.Invalidate();
            auto* memory = Core::Memory::Instance();
            for (const auto& copy : copies) {
                const VAddr copy_device_addr = base + copy.srcOffset;
                const u64 dst_offset = copy.dstOffset - download.offset;
                memory->TryWriteBacking(std::bit_cast<u8*>(copy_device_addr),
                                        download.mapped + dst_offset, copy.size);
            }
            staging_pool.FreeDeferred(download);
        });
}

void BufferCache::SynchronizeDmaBuffers() {
    // Read first: a write meanwhile counts for the next time.
    const u64 cpu_writes = num_cpu_writes;
    if (synchronized_cpu_writes == cpu_writes) {
        return;
    }
    synchronized_cpu_writes = cpu_writes;
    for (const auto& range : resident_ranges) {
        const u64 page = range.start >> (arena_page_bits - block_shift);
        const VAddr device_addr = range.start << block_shift;
        const u64 size = (range.end - range.start) << block_shift;
        SynchronizeMemory(address_space[page], device_addr, size, false, false, true);
    }
}

void BufferCache::ForEachCpuPart(VAddr device_addr, u64 size, auto&& func) {
    VAddr start = device_addr;
    const VAddr range_end = device_addr + size;
    for (VAddr page = device_addr; page < range_end; page += BYTES_PER_PAGE) {
        // A page that has nothing of the GPU's, or is the game's again as a whole.
        if (!gpu_modified_ranges.Intersects(page, BYTES_PER_PAGE) ||
            gpu_modified_ranges.Contains(page, BYTES_PER_PAGE)) {
            continue;
        }
        RangeSet newer;
        ForEachNewerPart(page, [&](VAddr part_start, VAddr part_end) {
            newer.Add(part_start, part_end - part_start);
        });
        newer.ForEach([&](VAddr part_start, VAddr part_end) {
            if (start < part_start) {
                func(start, part_start - start);
            }
            start = part_end;
        });
    }
    if (start < range_end) {
        func(start, range_end - start);
    }
}

const Buffer* BufferCache::GetArena(u64 first_block, u64 last_block) {
    const u64 first_page = first_block >> blocks_per_arena_page_shift;
    const u64 last_page = last_block >> blocks_per_arena_page_shift;
    ASSERT_MSG(last_page - first_page <= 1,
               "Buffer request cannot span more than two VA arena pages");

    const auto* first_arena = address_space[first_page];
    const auto* last_arena = address_space[last_page];
    if (first_arena == last_arena) {
        if (!first_arena) {
            const u64 base_block = Common::AlignDownPow2<u64>(first_block, blocks_per_arena_page);
            const u64 num_pages = last_page - first_page + 1;
            const auto* new_arena =
                &arenas.emplace_back(instance, base_block << block_shift,
                                     num_pages << arena_page_bits, MemoryType::Sparse);
            address_space[first_page] = new_arena;
            address_space[last_page] = new_arena;
        }
        return address_space[first_page];
    }

    LOG_WARNING(Render, "Migrating arena");

    const u64 first_addr = first_arena ? first_arena->cpu_addr : (first_page << arena_page_bits);
    const u64 first_size = first_arena ? first_arena->size_bytes : arena_page_size;
    const u64 last_size = last_arena ? last_arena->size_bytes : arena_page_size;

    const u64 base_block = first_addr >> block_shift;
    const u64 total_size = first_size + last_size;
    const u64 end_block = (first_addr + total_size) >> block_shift;
    auto* new_arena = &arenas.emplace_back(instance, first_addr, total_size, MemoryType::Sparse);
    auto* bind = BindsForArena(new_arena);
    resident_ranges.ForEachInRange(base_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(base_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        bind->binds.push_back(vk::SparseMemoryBind{
            .resourceOffset = (start - base_block) << block_shift,
            .size = (end - start) << block_shift,
            .memory = backing.memory,
            .memoryOffset = (backing.offset + start - backing.start) << block_shift,
        });
    });

    u64 base_page = first_addr >> arena_page_bits;
    for (u32 page = 0; page < (first_size >> arena_page_bits); ++page) {
        address_space[base_page + page] = new_arena;
    }
    base_page = last_page;
    for (u32 page = 0; page < (last_size >> arena_page_bits); ++page) {
        address_space[base_page + page] = new_arena;
    }
    return new_arena;
}

void BufferCache::EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
    u32 resident_blocks{};
    IntervalList bind_ranges;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64 start, u64 end) {
        resident_blocks += end - start;
        bind_ranges.Add({start, end});
    });

    if (bind_ranges.Empty()) {
        return;
    }

    const bool has_bda = instance.IsBufferDeviceAddressSupported();
    const vk::MemoryAllocateFlagsInfo alloc_flags = {
        .flags = vk::MemoryAllocateFlagBits::eDeviceAddress,
    };
    const vk::MemoryAllocateInfo alloc_info = {
        .pNext = has_bda ? &alloc_flags : nullptr,
        .allocationSize = resident_blocks << block_shift,
        .memoryTypeIndex = arena_memory_type_index,
    };
    const auto device_memory = Vulkan::Check(instance.GetDevice().allocateMemory(alloc_info));

    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(resident_blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached);

    u64 memory_offset{};
    ArenaBinds* binds = BindsForArena(arena);
    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    u64 offset = staging.offset;
    for (const auto& range : bind_ranges) {
        Backing backing;
        backing.start = range.start;
        backing.end = range.end;
        backing.memory = device_memory;
        backing.offset = memory_offset >> block_shift;
        resident_ranges.Add(backing);

        LOG_INFO(Render, "Making range start={}, end={} resident", backing.start, backing.end);

        const auto& bind = binds->binds.emplace_back(vk::SparseMemoryBind{
            .resourceOffset = (range.start << block_shift) - arena->cpu_addr,
            .size = (range.end - range.start) << block_shift,
            .memory = device_memory,
            .memoryOffset = memory_offset,
        });
        memory_offset += bind.size;

        if (!has_bda) {
            continue;
        }
        for (u32 block = 0; block < bind.size; block += block_size) {
            *(bda_addrs++) = arena->BufferDeviceAddress() + bind.resourceOffset + block;
        }
        const u64 copy_size = (backing.end - backing.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, backing.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }

    if (has_bda) {
        staging.Flush();
        runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
    }
    // Shaders may read all of the blocks now, which have nothing yet.
    ++num_cpu_writes;
}

bool BufferCache::SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size,
                                    bool is_written, bool is_texel_buffer, bool keeps_gpu_data) {
    boost::container::small_vector<vk::BufferCopy, 4> copies;
    size_t total_size_bytes{};
    const auto add_copy = [&](u64 addr, u64 size) {
        copies.emplace_back(total_size_bytes, addr, size);
        total_size_bytes += size;
    };
    memory_tracker->ForEachUploadRange(device_addr, size, is_written, [&](u64 addr, u64 size) {
        if (keeps_gpu_data) {
            ForEachCpuPart(addr, size, add_copy);
        } else {
            add_copy(addr, size);
        }
    });
    if (!copies.empty()) {
        const auto staging = staging_pool.Request(total_size_bytes, MemoryType::HostUncached);
        for (auto& copy : copies) {
            memory->CopySparseMemory(copy.dstOffset, staging.mapped + copy.srcOffset, copy.size);
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
        }
        staging.Flush();
        runtime.CopyBuffer(staging.buffer, arena, copies);
    }
    if (is_texel_buffer && !is_written) {
        return SynchronizeMemoryFromImage(arena, device_addr, size);
    }
    return false;
}

bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size) {
    if (const auto meta = texture_cache.GetMetaInfo(device_addr)) {
        if (meta->type == TextureCache::MetaType::HTile) {
            static constexpr u32 ZmaskUncompressed = 0xf;
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, ZmaskUncompressed);
            return true;
        } else if (meta->type == TextureCache::MetaType::CMask) {
            if (meta->clear_mask == -1) {
                runtime.FillBuffer(arena, arena->Offset(device_addr), size, 0);
                return true;
            }
            const auto expanded_value = CmaskColorExpandedValue(meta->num_samples);
            if (!expanded_value) {
                LOG_WARNING(Render_Vulkan,
                            "Unsupported CMask sample count: address={:#x}, size={:#x}, "
                            "samples={}, owner={}:{}",
                            device_addr, size, meta->num_samples, meta->owner_id.index,
                            meta->owner_uid);
                return false;
            }
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, *expanded_value);
            return true;
        } else {
            LOG_WARNING(Render_Vulkan, "Unhandled metadata type {}",
                        magic_enum::enum_name(meta->type));
        }
    }
    const ImageId image_id = texture_cache.FindImageFromRange(device_addr, size);
    if (!image_id) {
        return false;
    }
    Image& image = texture_cache.GetImage(image_id);
    ASSERT_MSG(device_addr == image.info.guest_address,
               "Texel buffer aliases image subresources {:x} : {:x}", device_addr,
               image.info.guest_address);
    const u64 arena_offset = arena->Offset(device_addr);
    boost::container::small_vector<vk::BufferImageCopy, 8> buffer_copies;
    for (u32 mip = 0; mip < image.info.resources.levels; mip++) {
        const auto& mip_info = image.info.mips_layout[mip];
        const u32 width = std::max(image.info.size.width >> mip, 1u);
        const u32 height = std::max(image.info.size.height >> mip, 1u);
        const u32 depth = std::max(image.info.size.depth >> mip, 1u);
        if (arena_offset + mip_info.offset + mip_info.size > arena->size_bytes) {
            break;
        }
        buffer_copies.push_back(vk::BufferImageCopy{
            .bufferOffset = mip_info.offset,
            .bufferRowLength = mip_info.pitch,
            .bufferImageHeight = mip_info.height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = mip,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, depth},
        });
    }
    if (buffer_copies.empty()) {
        return false;
    }
    // A tiled image is tiled into the arena from packed copies.
    if (image.info.props.is_tiled) {
        if (!TileManager::CanTile(image.info) ||
            arena_offset + image.info.guest_size > arena->size_bytes) {
            LOG_WARNING(Render_Vulkan, "Texel buffer at {:#x} reads tiled image {:#x}: not written",
                        device_addr, image.info.guest_address);
            return false;
        }
        buffer_copies.clear();
        TileManager::LinearCopies(
            image.info, image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil, buffer_copies);
    }
    auto& tile_manager = texture_cache.GetTileManager();
    tile_manager.TileImage(image, buffer_copies, arena, arena_offset);
    return true;
}

void BufferCache::SubmitPendingArenaBinds(Vulkan::SubmitInfo& info) {
    if (pending_binds.empty()) {
        return;
    }

    std::vector<vk::SparseBufferMemoryBindInfo> buffer_binds;
    buffer_binds.reserve(pending_binds.size());

    for (const auto& binds : pending_binds) {
        buffer_binds.emplace_back(vk::SparseBufferMemoryBindInfo{
            .buffer = binds.arena->Handle(),
            .bindCount = static_cast<u32>(binds.binds.size()),
            .pBinds = binds.binds.data(),
        });
    }

    const u64 signal_tick = memory_semaphore.NextTick();
    const auto signal_sema = memory_semaphore.Handle();

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .signalSemaphoreValueCount = 1u,
        .pSignalSemaphoreValues = &signal_tick,
    };

    const vk::BindSparseInfo sparse_info = {
        .pNext = &timeline_si,
        .bufferBindCount = static_cast<u32>(buffer_binds.size()),
        .pBufferBinds = buffer_binds.data(),
        .signalSemaphoreCount = 1u,
        .pSignalSemaphores = &signal_sema,
    };

    info.AddWait(signal_sema, signal_tick);
    auto submit_result = instance.GetGraphicsQueue().bindSparse(sparse_info);
    if (submit_result == vk::Result::eErrorDeviceLost) {
        instance.LogDeviceLost();
    }
    ASSERT_MSG(submit_result != vk::Result::eErrorDeviceLost, "Device lost during submit");

    pending_binds.clear();
}

} // namespace VideoCore
