// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  From shadPS4's tile_manager.h, for the PS5's (gfx10) tiling: pipelines are keyed by
//               block family, element size and direction. The linear side is packed, a mip's
//               layers or slices one after the other, so the copies to and from the image are one
//               a mip. Images it can't tile are left to the caller.

#pragma once

#include <array>
#include <span>
#include <unordered_map>
#include <utility>
#include <boost/container_hash/hash.hpp>

#include "common/types.h"
#include "video_core/amdgpu/tiling_ps5.h"
#include "video_core/buffer_cache/buffer.h"

namespace Vulkan {
class Instance;
class Runtime;
class Scheduler;
} // namespace Vulkan

namespace VideoCore {

struct ImageInfo;
struct Image;

class TileManager {
    struct TilingKey {
        AmdGpu::TileBlockFamily family;
        u32 bytes_per_element;
        bool is_tiler;

        bool operator==(const TilingKey&) const = default;

        struct Hash {
            size_t operator()(const TilingKey& key) const {
                size_t hash = 0;
                boost::hash_combine(hash, key.family);
                boost::hash_combine(hash, key.bytes_per_element);
                boost::hash_combine(hash, key.is_tiler);
                return hash;
            }
        };
    };

public:
    static constexpr u32 MAX_MIPS = 16;

    /// One mip of the packed linear data: its layers, or a volume's slices, one after the other.
    struct LinearMip {
        u64 offset;
        u32 width;  ///< In elements
        u32 height; ///< In elements
        u32 depth;  ///< Layers, or a volume's slices
    };

    struct LinearLayout {
        std::array<LinearMip, MAX_MIPS> mips{};
        u64 size{};
    };

    explicit TileManager(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, StreamBuffer& stream_buffer);
    ~TileManager();

    /// Whether the image is tiled in a way this can detile and tile: one sample, a power of two
    /// bytes an element, and a block family with a shader.
    static bool CanTile(const ImageInfo& info);

    /// The packed linear layout DetileImage writes and TileImage reads.
    static LinearLayout GetLinearLayout(const ImageInfo& info);

    /// The copies between the packed linear data and the image, one a mip.
    template <typename Copies>
    static void LinearCopies(const ImageInfo& info, vk::ImageAspectFlags aspect, Copies& copies);

    /// The image's guest data, detiled; the linear data as is.
    std::pair<const Buffer*, u64> DetileImage(const Buffer* in_buffer, u64 in_offset,
                                              const ImageInfo& info);

    /// Writes the image, through buffer_copies, to out_buffer at out_offset, tiled when it is.
    void TileImage(Image& in_image, std::span<vk::BufferImageCopy> buffer_copies,
                   const Buffer* out_buffer, u64 out_offset);

    /// Detiles a tiled image's guest data into the packed linear layout.
    void DetileBuffer(const ImageInfo& info, const Buffer* tiled, u64 tiled_offset,
                      const Buffer* linear, u64 linear_offset);

    /// Tiles the packed linear layout into a tiled image's guest data.
    void TileBuffer(const ImageInfo& info, const Buffer* linear, u64 linear_offset,
                    const Buffer* tiled, u64 tiled_offset);

private:
    vk::Pipeline GetTilingPipeline(const ImageInfo& info, bool is_tiler);
    void Dispatch(const ImageInfo& info, bool is_tiler, const Buffer* tiled, u64 tiled_offset,
                  const Buffer* linear, u64 linear_offset);

private:
    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    StreamBuffer& stream_buffer;
    vk::UniqueDescriptorSetLayout desc_layout;
    vk::UniquePipelineLayout pl_layout;
    std::unordered_map<TilingKey, vk::UniquePipeline, TilingKey::Hash> tiling_pipelines;
};

template <typename Copies>
void TileManager::LinearCopies(const ImageInfo& info, vk::ImageAspectFlags aspect, Copies& copies) {
    const auto layout = GetLinearLayout(info);
    const u32 texel_dim = info.props.is_block ? 4 : 1;
    for (u32 m = 0; m < info.resources.levels; m++) {
        const auto& mip = layout.mips[m];
        const u32 width = std::max(info.size.width >> m, 1u);
        const u32 height = std::max(info.size.height >> m, 1u);
        copies.push_back({
            .bufferOffset = mip.offset,
            .bufferRowLength = mip.width * texel_dim,
            .bufferImageHeight = mip.height * texel_dim,
            .imageSubresource{
                .aspectMask = aspect,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = info.props.is_volume ? 1 : mip.depth,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, info.props.is_volume ? mip.depth : 1},
        });
    }
}

} // namespace VideoCore
