// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's image_info.cpp, for the PS5's surfaces. The sizes and mips are the
//               PS5's: render and depth targets are 64 KB block surfaces, a texture's layout is its
//               swizzle mode's, and each layer repeats the mip chain, which MipOf and SliceOf
//               follow. A display buffer is a render target, with the PS5's video out formats. No
//               PS4 tile modes, bank swizzle, alternate tiling or Neo mode.
//   2026-12-18  A display buffer whose tiling mode is linear is linear: it was read as tiled.
//   2026-12-26  A color target can be a volume, as the textures at its address are.

#include "common/assert.h"
#include "core/libraries/videoout/video_out.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/tiling_ps5.h"
#include "video_core/renderer_vulkan/oberon_to_vk.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/image_info.h"

namespace VideoCore {

using namespace Vulkan;

// The PS5's video out pixel formats.
static vk::Format ConvertPixelFormat(u64 format) {
    switch (format) {
    case 0x8000000022000000ULL:
    // Remaining formats are mapped to RGBA for internal consistency and changed to BGRA in the
    // frame image view.
    case 0x8000000000000000ULL:
        return vk::Format::eR8G8B8A8Srgb;
    case 0x8100000022000000ULL:
    case 0x8100000000000000ULL:
    case 0x8100000622000000ULL:
    case 0x8100000600000000ULL:
    case 0x8100070422000000ULL:
    case 0x8100070400000000ULL:
        return vk::Format::eA2B10G10R10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={:#x}", format);
    return {};
}

// The element of a format: a texel, or a block of 4x4 for a block coded one.
static AmdGpu::SurfaceElement ElementOf(u32 num_bits, bool is_block) {
    return {num_bits / 8, is_block ? 4u : 1u, is_block ? 4u : 1u};
}

ImageInfo::ImageInfo(const Libraries::VideoOut::BufferAttribute2& attribute,
                     VAddr cpu_address) noexcept {
    // The PS5's display buffers are render targets, in their 64 KB swizzle mode, unless their
    // tiling mode is linear.
    const bool linear = attribute.tiling_mode == Libraries::VideoOut::TilingModeLinear;
    props = ImageProperties{
        .is_tiled = !linear,
    };
    swizzle_mode = linear ? AmdGpu::SwizzleMode::Linear : AmdGpu::SwizzleMode::RenderTarget;
    pixel_format = ConvertPixelFormat(attribute.pixel_format);
    num_samples = 1;
    type = AmdGpu::ImageType::Color2D;
    size.width = attribute.width;
    size.height = attribute.height;
    size.depth = 1;
    num_bits = 32;
    // A linear one's pitch is its layout's.
    pitch = linear ? size.width : AmdGpu::GetRenderTargetPitch(size.width, num_bits / 8);

    guest_address = cpu_address;
    UpdateSize();
}

ImageInfo::ImageInfo(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint) noexcept {
    props = ImageProperties{
        .is_volume = buffer.IsVolume(),
        .is_tiled = buffer.IsTiled(),
    };
    swizzle_mode = AmdGpu::SwizzleMode(buffer.SwizzleMode());
    pixel_format = OberonToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
    num_samples = buffer.NumSamples();
    num_bits = NumBitsPerBlock(buffer.GetDataFmt());
    type = props.is_volume ? AmdGpu::ImageType::Color3D : AmdGpu::ImageType::Color2D;
    size.width = hint.Valid() ? hint.width : buffer.Width();
    size.height = hint.Valid() ? hint.height : buffer.Height();
    size.depth = props.is_volume ? buffer.Depth() : 1;
    resources.layers = props.is_volume ? 1 : buffer.NumSlices();
    meta_info.cmask_addr = buffer.info.fast_clear ? buffer.CmaskAddress() : 0;
    meta_info.fmask_addr = buffer.info.compression ? buffer.FmaskAddress() : 0;
    meta_info.dcc_addr = buffer.info.dcc_enable ? buffer.DccAddress() : 0;

    guest_address = buffer.Address();
    const u32 bytes = num_bits / 8;
    const u32 fragments_log2 = std::countr_zero(num_samples);
    if (props.is_volume) {
        pitch = buffer.Width();
        UpdateSize();
    } else if (props.is_tiled) {
        pitch = AmdGpu::GetRenderTargetPitch(buffer.Width(), bytes, fragments_log2);
        layer_stride = static_cast<u32>(
            AmdGpu::GetRenderTargetSize(buffer.Width(), buffer.Height(), bytes, fragments_log2));
        guest_size = layer_stride * resources.layers;
        mips_layout[0] = MipInfo{layer_stride, pitch, buffer.Height(), 0};
    } else {
        pitch = buffer.Width();
        UpdateSize();
    }
}

ImageInfo::ImageInfo(const AmdGpu::DepthBuffer& buffer, u32 num_slices, VAddr htile_address,
                     AmdGpu::CbDbExtent hint, bool write_buffer) noexcept {
    swizzle_mode = AmdGpu::SwizzleMode(buffer.SwizzleMode());
    pixel_format = OberonToVK::DepthFormat(buffer.z_info.format, buffer.stencil_info.format);
    type = AmdGpu::ImageType::Color2D;
    props = ImageProperties{
        .is_tiled = buffer.IsTiled(),
        .is_depth = true,
        .has_stencil = buffer.stencil_info.format != AmdGpu::DepthBuffer::StencilFormat::Invalid,
    };
    num_samples = buffer.NumSamples();
    num_bits = buffer.NumBits();
    size.width = hint.Valid() ? hint.width : buffer.Width();
    size.height = hint.Valid() ? hint.height : buffer.Height();
    size.depth = 1;
    resources.layers = num_slices;
    meta_info.htile_addr = buffer.z_info.tile_surface_enable ? htile_address : 0;

    // The PS5's: the depth and stencil planes are 64 KB block surfaces of their own.
    const u32 fragments_log2 = std::countr_zero(num_samples);
    const auto plane_size = [&](u32 bytes) {
        return static_cast<u32>(
            AmdGpu::GetDepthPlaneSize(buffer.Width(), buffer.Height(), bytes, fragments_log2));
    };
    stencil_addr = write_buffer ? buffer.StencilWriteAddress() : buffer.StencilAddress();
    if (props.has_stencil) {
        stencil_size = plane_size(1) * resources.layers;
    }

    pitch =
        AmdGpu::GetRenderTargetPitch(buffer.Width(), std::max(num_bits / 8, 1u), fragments_log2);
    if (buffer.z_info.format != AmdGpu::DepthBuffer::ZFormat::Invalid) {
        guest_address = write_buffer ? buffer.DepthWriteAddress() : buffer.DepthAddress();
        layer_stride = plane_size(num_bits / 8);
        guest_size = layer_stride * resources.layers;
    } else {
        guest_address = stencil_addr;
        layer_stride = plane_size(1);
        guest_size = stencil_size;
        num_bits = 8;
    }
    mips_layout[0] = MipInfo{layer_stride, pitch, buffer.Height(), 0};
}

ImageInfo::ImageInfo(const AmdGpu::Image& sharp, const Shader::ImageResource& desc) noexcept {
    const bool is_depth = desc.is_depth;
    const auto image = sharp;
    const auto data_fmt = image.GetDataFmt();
    swizzle_mode = AmdGpu::SwizzleMode(image.tiling_index);
    pixel_format = OberonToVK::SurfaceFormat(data_fmt, image.GetNumberFmt());
    if (is_depth) {
        pixel_format = OberonToVK::PromoteFormatToDepth(pixel_format);
    }
    type = image.GetBaseType();
    props = ImageProperties{
        .is_volume = type == AmdGpu::ImageType::Color3D,
        .is_tiled = image.IsTiled(),
        .is_pow2 = static_cast<u32>(image.pow2pad),
        .is_block = AmdGpu::IsBlockCoded(data_fmt),
        .is_depth = is_depth,
    };
    size.width = image.Width() + 1;
    size.height = image.height + 1;
    size.depth = props.is_volume ? image.depth + 1 : 1;
    pitch = image.Pitch();
    // Where a level is depends on how many the texture has, though the T# is of the first ones
    // only, as a storage image of one level is.
    resources.levels = image.NumResourceLevels();
    resources.layers = image.NumLayers();
    num_samples = image.NumSamples();
    num_bits = NumBitsPerBlock(data_fmt);
    guest_address = image.Address();
    meta_info.dcc_addr = image.compression_en && !is_depth ? VAddr(image.meta_address) << 8 : 0;
    UpdateSize();
}

bool ImageInfo::IsCompatible(const ImageInfo& info) const {
    return (IsVulkanFormatCompatible(pixel_format, info.pixel_format) ||
            IsVulkanFormatCompatible(info.pixel_format, pixel_format)) &&
           num_samples == info.num_samples && num_bits == info.num_bits;
}

void ImageInfo::UpdateSize() noexcept {
    // The PS5's layouts: each layer, or volume slice of blocks, has the whole mip chain.
    AmdGpu::SurfaceLayout layout{};
    const u32 layers = props.is_volume ? 1 : resources.layers;
    const bool valid = AmdGpu::GetSurfaceLayout(swizzle_mode, ElementOf(num_bits, props.is_block),
                                                size.width, size.height, size.depth,
                                                resources.levels, layers, props.is_volume, layout);
    ASSERT_MSG(valid, "Unsupported surface: swizzle mode {}, {} bits, {}x{}x{}, {} levels",
               static_cast<u32>(swizzle_mode), num_bits, size.width, size.height, size.depth,
               resources.levels);
    const u32 texel_dim = props.is_block ? 4 : 1;
    for (u32 mip = 0; mip < resources.levels; ++mip) {
        const auto& mip_layout = layout.mips[mip];
        mips_layout[mip] =
            MipInfo{static_cast<u32>(mip_layout.size), mip_layout.pitch * texel_dim,
                    mip_layout.height * texel_dim, static_cast<u32>(mip_layout.offset)};
    }
    // A tiled texture's rows are whole blocks too, as a target's are, or the texture isn't taken
    // for the target at its address. A block has fewer texels with more samples, which isn't known
    // here.
    if (!props.is_tiled || num_samples == 1) {
        pitch = mips_layout[0].pitch;
    }
    layer_stride = static_cast<u32>(layout.slice_size);
    guest_size = static_cast<u32>(layout.total_size);
}

s32 ImageInfo::MipOf(const ImageInfo& info) const {
    if (!IsCompatible(info)) {
        return -1;
    }

    if (info.swizzle_mode != swizzle_mode) {
        return -1;
    }

    // Currently we expect only one level to be copied.
    if (resources.levels != 1) {
        return -1;
    }

    const auto info_dim = info.props.is_block ? 2 : 0;
    const auto this_dim = props.is_block ? 2 : 0;

    // Find mip
    auto mip = -1;
    // A mip of any of info's layers, which repeat the chain a layer stride apart.
    for (auto m = 0; m < info.resources.levels; ++m) {
        const auto& [mip_size, mip_pitch, mip_height, mip_ofs] = info.mips_layout[m];
        const VAddr mip_base = info.guest_address + mip_ofs;
        if (guest_address < mip_base || guest_address >= info.guest_address + info.guest_size) {
            continue;
        }
        const u64 layer_offset = guest_address - mip_base;
        if (info.layer_stride != 0 && layer_offset % info.layer_stride == 0 &&
            (pitch >> this_dim) == (mip_pitch >> info_dim)) {
            mip = m;
            break;
        }
    }

    if (mip < 0) {
        return -1;
    }

    // 2D block dimensions of both images should be the same.
    const auto mip_w = std::max(info.size.width >> (mip + info_dim), 1u);
    const auto mip_h = std::max(info.size.height >> (mip + info_dim), 1u);
    const auto this_w = std::max(size.width >> this_dim, 1u);
    const auto this_h = std::max(size.height >> this_dim, 1u);
    if ((this_w != mip_w) || (this_h != mip_h)) {
        return -1;
    }

    const auto mip_d = std::max(info.size.depth >> mip, 1u);
    if (info.type == AmdGpu::ImageType::Color3D && type == AmdGpu::ImageType::Color2D) {
        // In case of 2D array to 3D copy, make sure we have proper number of layers.
        if (resources.layers != mip_d) {
            return -1;
        }
    } else {
        if (type != info.type) {
            return -1;
        }
    }

    return mip;
}

s32 ImageInfo::SliceOf(const ImageInfo& info, s32 mip) const {
    if (!IsCompatible(info)) {
        return -1;
    }

    // Array slices should be of the same type.
    if (type != info.type) {
        return -1;
    }

    // 2D block dimensions of both images should be the same.
    const auto info_dim = info.props.is_block ? 2 : 0;
    const auto mip_w = std::max(info.size.width >> (mip + info_dim), 1u);
    const auto mip_h = std::max(info.size.height >> (mip + info_dim), 1u);
    const auto mip_p = std::max<u32>(info.mips_layout[mip].pitch >> info_dim, 1u);

    const auto this_dim = props.is_block ? 2 : 0;
    const auto this_w = std::max(size.width >> this_dim, 1u);
    const auto this_h = std::max(size.height >> this_dim, 1u);
    const auto this_p = std::max(pitch >> this_dim, 1u);
    if ((this_w != mip_w) || (this_h != mip_h) || (this_p != mip_p)) {
        return -1;
    }

    // The layers repeat the mip chain a layer stride apart.
    if (info.layer_stride == 0) {
        return -1;
    }
    const VAddr mip_base = info.guest_address + info.mips_layout[mip].offset;
    if (guest_address < mip_base) {
        return -1;
    }
    const auto addr_diff = guest_address - mip_base;
    if ((addr_diff % info.layer_stride) != 0) {
        return -1;
    }

    return addr_diff / info.layer_stride;
}

} // namespace VideoCore
