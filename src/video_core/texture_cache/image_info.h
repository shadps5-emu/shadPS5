// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's image_info.h, for the PS5's surfaces: a swizzle mode in place of the
//               PS4's tile and array modes, bank swizzle and alternate tiling, and the mips of one
//               layer, which each layer repeats a layer stride apart, as the PS5's tiling lays them
//               out. The video out buffer's info is made from its PS5 attribute.

#pragma once

#include "common/types.h"
#include "video_core/amdgpu/cb_db_extent.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/tiling_ps5.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/types.h"

namespace AmdGpu {
struct ColorBuffer;
struct DepthBuffer;
} // namespace AmdGpu

namespace Libraries::VideoOut {
struct BufferAttribute2;
}

namespace Shader {
struct ImageResource;
}

namespace VideoCore {

struct ImageProperties {
    u32 is_volume : 1;
    u32 is_tiled : 1;
    u32 is_pow2 : 1;
    u32 is_block : 1;
    u32 is_depth : 1;
    u32 has_stencil : 1;
};

struct ImageInfo {
    ImageInfo() = default;
    ImageInfo(const Libraries::VideoOut::BufferAttribute2& attribute, VAddr cpu_address) noexcept;
    ImageInfo(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint) noexcept;
    ImageInfo(const AmdGpu::DepthBuffer& buffer, u32 num_slices, VAddr htile_address,
              AmdGpu::CbDbExtent hint, bool write_buffer = false) noexcept;
    ImageInfo(const AmdGpu::Image& sharp, const Shader::ImageResource& desc) noexcept;

    bool IsTiled() const {
        return swizzle_mode != AmdGpu::SwizzleMode::Linear;
    }

    Extent2D BlockDim() const {
        const auto dim = props.is_block ? 2 : 0;
        return Extent2D{pitch >> dim, size.height >> dim};
    }

    s32 MipOf(const ImageInfo& info) const;
    s32 SliceOf(const ImageInfo& info, s32 mip) const;

    bool IsCompatible(const ImageInfo& info) const;

    bool IsSubrectOf(const ImageInfo& info) const {
        return (size.width < info.size.width || size.height < info.size.height) &&
               size.width <= info.size.width && size.height <= info.size.height &&
               size.depth == 1 && info.size.depth == 1 && guest_address == info.guest_address &&
               guest_size <= info.guest_size && type == AmdGpu::ImageType::Color2D &&
               type == info.type && resources.levels == 1 && resources.layers == 1 &&
               info.resources.levels == 1 && info.resources.layers == 1 && !props.is_depth &&
               !info.props.is_depth && !props.is_block && !info.props.is_block &&
               pixel_format == info.pixel_format && num_bits == info.num_bits &&
               num_samples == info.num_samples && pitch == info.pitch &&
               swizzle_mode == info.swizzle_mode &&
               mips_layout[0].pitch == info.mips_layout[0].pitch;
    }
    void UpdateSize() noexcept;

    struct {
        VAddr cmask_addr;
        VAddr fmask_addr;
        VAddr htile_addr;
        VAddr dcc_addr; // of the color target or texture it was made from, if it's compressed
        s32 htile_clear_mask = -1;
    } meta_info{};

    ImageProperties props;
    vk::Format pixel_format;
    AmdGpu::ImageType type;
    SubresourceExtent resources;
    Extent3D size;
    u32 num_bits;
    u32 num_samples;
    u32 pitch;
    AmdGpu::SwizzleMode swizzle_mode{};
    // One layer's mips: each layer has the whole chain, layer_stride bytes apart.
    std::array<MipInfo, MAX_MIPS> mips_layout{};
    u32 layer_stride{};
    VAddr guest_address;
    u32 guest_size;
    VAddr stencil_addr{};
    u32 stencil_size{};
};

} // namespace VideoCore
