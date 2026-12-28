// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's tile_manager.cpp, for the PS5's (gfx10) tiling: a shader a block
//               family with the element size a specialization constant, and its parameters, a mip
//               each with the tail's place in its block. One dispatch does every mip and layer, in
//               as many rows of groups as it needs. The linear side is packed, and an image that
//               can't be tiled is left to the caller.

#include <algorithm>
#include <bit>
#include <limits>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/div_ceil.h"
#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/tile_manager.h"

#include "video_core/host_shaders/tiling_depth_comp.h"
#include "video_core/host_shaders/tiling_prt_3d_comp.h"
#include "video_core/host_shaders/tiling_prt_comp.h"
#include "video_core/host_shaders/tiling_render_target_comp.h"
#include "video_core/host_shaders/tiling_standard256_comp.h"
#include "video_core/host_shaders/tiling_standard4_3d_comp.h"
#include "video_core/host_shaders/tiling_standard4_comp.h"
#include "video_core/host_shaders/tiling_standard64_3d_comp.h"
#include "video_core/host_shaders/tiling_standard64_comp.h"

#include <magic_enum/magic_enum.hpp>

namespace VideoCore {

namespace {

// The shaders' TilingInfo: std140, so each mip is 48 bytes.
struct alignas(16) TilingMip {
    u32 src_base;
    u32 dst_base;
    u32 width;
    u32 height;
    u32 pitch_bytes;
    u32 slice_bytes;
    u32 tiled_slice_bytes;
    u32 blocks_per_row;
    u32 tail_x;
    u32 tail_y;
    u32 num_texels;
};
static_assert(sizeof(TilingMip) == 48);

struct TilingInfo {
    u32 num_texels;
    std::array<u32, 3> padding;
    std::array<TilingMip, TileManager::MAX_MIPS> mips;
};

// A workgroup is 64 texels, and Vulkan guarantees this many groups along each axis.
constexpr u32 GROUP_SIZE = 64;
constexpr u32 MAX_GROUPS_X = 65535;

u32 ElementBytes(const ImageInfo& info) {
    return info.num_bits / 8;
}

u32 TexelDim(const ImageInfo& info) {
    return info.props.is_block ? 4 : 1;
}

AmdGpu::SurfaceElement ElementOf(const ImageInfo& info) {
    return {ElementBytes(info), TexelDim(info), TexelDim(info)};
}

bool TiledLayout(const ImageInfo& info, AmdGpu::SurfaceLayout& layout) {
    const u32 layers = info.props.is_volume ? 1 : info.resources.layers;
    return AmdGpu::GetSurfaceLayout(info.swizzle_mode, ElementOf(info), info.size.width,
                                    info.size.height, info.size.depth, info.resources.levels,
                                    layers, info.props.is_volume, layout);
}

AmdGpu::TileBlockFamily FamilyOf(const ImageInfo& info) {
    return AmdGpu::GetBlockFamily(info.swizzle_mode, info.props.is_volume);
}

} // namespace

TileManager::TileManager(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, StreamBuffer& stream_buffer_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, stream_buffer{stream_buffer_} {
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {{
        {
            .binding = 0,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        {
            .binding = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        {
            .binding = 2,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
    }};

    const vk::DescriptorSetLayoutCreateInfo desc_layout_ci = {
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    };
    auto desc_layout_result = device.createDescriptorSetLayoutUnique(desc_layout_ci);
    ASSERT_MSG(desc_layout_result.result == vk::Result::eSuccess,
               "Failed to create descriptor set layout: {}",
               vk::to_string(desc_layout_result.result));
    desc_layout = std::move(desc_layout_result.value);

    const vk::DescriptorSetLayout set_layout = *desc_layout;
    const vk::PipelineLayoutCreateInfo layout_info = {
        .setLayoutCount = 1U,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 0U,
        .pPushConstantRanges = nullptr,
    };
    auto [layout_result, layout] = device.createPipelineLayoutUnique(layout_info);
    ASSERT_MSG(layout_result == vk::Result::eSuccess, "Failed to create pipeline layout: {}",
               vk::to_string(layout_result));
    pl_layout = std::move(layout);
}

TileManager::~TileManager() = default;

bool TileManager::CanTile(const ImageInfo& info) {
    const u32 bytes = ElementBytes(info);
    if (!info.IsTiled() || info.num_samples != 1 || !std::has_single_bit(bytes) || bytes > 16 ||
        info.resources.levels == 0 || info.resources.levels > MAX_MIPS) {
        return false;
    }
    AmdGpu::TileBlockLayout block{};
    AmdGpu::SurfaceLayout layout{};
    // The shaders address in 32 bits.
    return AmdGpu::GetBlockLayout(FamilyOf(info), bytes, block) && TiledLayout(info, layout) &&
           layout.total_size == info.guest_size &&
           layout.total_size <= std::numeric_limits<u32>::max() &&
           GetLinearLayout(info).size <= std::numeric_limits<u32>::max();
}

TileManager::LinearLayout TileManager::GetLinearLayout(const ImageInfo& info) {
    LinearLayout layout{};
    const u32 texel_dim = TexelDim(info);
    const u32 bytes = ElementBytes(info);
    for (u32 m = 0; m < std::min<u32>(info.resources.levels, MAX_MIPS); m++) {
        auto& mip = layout.mips[m];
        mip.offset = layout.size;
        mip.width = Common::DivCeil(std::max(info.size.width >> m, 1u), texel_dim);
        mip.height = Common::DivCeil(std::max(info.size.height >> m, 1u), texel_dim);
        mip.depth =
            info.props.is_volume ? std::max(info.size.depth >> m, 1u) : info.resources.layers;
        // Copies start on a multiple of the element and of 4 bytes.
        layout.size =
            Common::AlignUp(mip.offset + u64{mip.width} * mip.height * mip.depth * bytes, u64{16});
    }
    return layout;
}

vk::Pipeline TileManager::GetTilingPipeline(const ImageInfo& info, bool is_tiler) {
    const TilingKey key{
        .family = FamilyOf(info),
        .bytes_per_element = ElementBytes(info),
        .is_tiler = is_tiler,
    };
    if (const auto it = tiling_pipelines.find(key); it != tiling_pipelines.end()) {
        return *it->second;
    }

    std::span<const u32> code;
    switch (key.family) {
    case AmdGpu::TileBlockFamily::Standard256B:
        code = TILING_STANDARD256_COMP;
        break;
    case AmdGpu::TileBlockFamily::Standard4KB:
        code = TILING_STANDARD4_COMP;
        break;
    case AmdGpu::TileBlockFamily::Standard4KB3D:
        code = TILING_STANDARD4_3D_COMP;
        break;
    case AmdGpu::TileBlockFamily::Standard64KB:
        code = TILING_STANDARD64_COMP;
        break;
    case AmdGpu::TileBlockFamily::Standard64KB3D:
        code = TILING_STANDARD64_3D_COMP;
        break;
    case AmdGpu::TileBlockFamily::Prt64KB:
        code = TILING_PRT_COMP;
        break;
    case AmdGpu::TileBlockFamily::Prt64KB3D:
        code = TILING_PRT_3D_COMP;
        break;
    case AmdGpu::TileBlockFamily::RenderTarget64KB:
        code = TILING_RENDER_TARGET_COMP;
        break;
    case AmdGpu::TileBlockFamily::Depth64KB:
        code = TILING_DEPTH_COMP;
        break;
    default:
        UNREACHABLE_MSG("No tiling shader for block family {}", static_cast<u32>(key.family));
    }

    const auto device = instance.GetDevice();
    const auto module = Vulkan::CompileSPV(code, device);
    const std::array<u32, 2> spec_data{key.bytes_per_element, u32(is_tiler)};
    static constexpr std::array<vk::SpecializationMapEntry, 2> spec_entries{{
        {0, 0, sizeof(u32)},
        {1, sizeof(u32), sizeof(u32)},
    }};
    const vk::SpecializationInfo specialization{
        .mapEntryCount = static_cast<u32>(spec_entries.size()),
        .pMapEntries = spec_entries.data(),
        .dataSize = sizeof(spec_data),
        .pData = spec_data.data(),
    };

    const auto module_name = fmt::format("{}_{} {}", magic_enum::enum_name(key.family),
                                         key.bytes_per_element * 8, is_tiler ? "tiler" : "detiler");
    LOG_INFO(Render_Vulkan, "Creating tiling pipeline {}", module_name);
    Vulkan::SetObjectName(device, module, module_name);

    const vk::PipelineShaderStageCreateInfo shader_ci = {
        .stage = vk::ShaderStageFlagBits::eCompute,
        .module = module,
        .pName = "main",
        .pSpecializationInfo = &specialization,
    };
    const vk::ComputePipelineCreateInfo compute_pipeline_ci = {
        .stage = shader_ci,
        .layout = *pl_layout,
    };

    auto [result, pipeline] =
        device.createComputePipelineUnique(VK_NULL_HANDLE, compute_pipeline_ci);
    ASSERT_MSG(result == vk::Result::eSuccess, "Detiler pipeline creation failed {}",
               vk::to_string(result));
    const auto handle = *pipeline;
    tiling_pipelines.emplace(key, std::move(pipeline));
    device.destroyShaderModule(module);
    return handle;
}

void TileManager::Dispatch(const ImageInfo& info, bool is_tiler, const Buffer* tiled,
                           u64 tiled_offset, const Buffer* linear, u64 linear_offset) {
    AmdGpu::SurfaceLayout tiled_layout{};
    AmdGpu::TileBlockLayout block{};
    const bool valid = TiledLayout(info, tiled_layout) &&
                       AmdGpu::GetBlockLayout(FamilyOf(info), ElementBytes(info), block);
    ASSERT_MSG(valid, "Can't tile image at {:#x}", info.guest_address);
    const auto linear_layout = GetLinearLayout(info);

    // Storage buffers are bound on the device's alignment; the shaders add the rest.
    const u64 alignment = std::max<u64>(instance.StorageMinAlignment(), 4);
    const u64 tiled_base = tiled_offset & (alignment - 1);
    const u64 linear_base = linear_offset & (alignment - 1);
    const u64 src_base = is_tiler ? linear_base : tiled_base;
    const u64 dst_base = is_tiler ? tiled_base : linear_base;

    const u32 bytes = block.bytes_per_element;
    TilingInfo params{};
    for (u32 m = 0; m < info.resources.levels; m++) {
        const auto& tiled_mip = tiled_layout.mips[m];
        const auto& linear_mip = linear_layout.mips[m];
        const bool tail = m >= tiled_layout.first_tail_level;
        const u64 tiled_start = tiled_mip.offset;
        const u64 linear_start = linear_mip.offset;
        const u32 texels = linear_mip.width * linear_mip.height * linear_mip.depth;
        params.mips[m] = TilingMip{
            .src_base = static_cast<u32>(src_base + (is_tiler ? linear_start : tiled_start)),
            .dst_base = static_cast<u32>(dst_base + (is_tiler ? tiled_start : linear_start)),
            .width = linear_mip.width,
            .height = linear_mip.height,
            .pitch_bytes = linear_mip.width * bytes,
            .slice_bytes = linear_mip.width * linear_mip.height * bytes,
            .tiled_slice_bytes = static_cast<u32>(tiled_layout.slice_size),
            .blocks_per_row = Common::DivCeil(tiled_mip.pitch, block.block_width),
            .tail_x = tail ? tiled_mip.tail_x : 0,
            .tail_y = tail ? tiled_mip.tail_y : 0,
            .num_texels = texels,
        };
        params.num_texels += texels;
    }

    const u32 params_size =
        static_cast<u32>(offsetof(TilingInfo, mips) + info.resources.levels * sizeof(TilingMip));
    const vk::DescriptorBufferInfo params_buffer_info{
        .buffer = stream_buffer.Handle(),
        .offset = stream_buffer.Copy(&params, params_size, instance.UniformMinAlignment()),
        .range = params_size,
    };
    const vk::DescriptorBufferInfo tiled_buffer_info{
        .buffer = tiled->Handle(),
        .offset = tiled_offset - tiled_base,
        .range = tiled_base + info.guest_size,
    };
    const vk::DescriptorBufferInfo linear_buffer_info{
        .buffer = linear->Handle(),
        .offset = linear_offset - linear_base,
        .range = linear_base + linear_layout.size,
    };

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, GetTilingPipeline(info, is_tiler));

    const std::array<vk::WriteDescriptorSet, 3> set_writes = {{
        {
            .dstSet = VK_NULL_HANDLE,
            .dstBinding = 0,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = is_tiler ? &linear_buffer_info : &tiled_buffer_info,
        },
        {
            .dstSet = VK_NULL_HANDLE,
            .dstBinding = 1,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = is_tiler ? &tiled_buffer_info : &linear_buffer_info,
        },
        {
            .dstSet = VK_NULL_HANDLE,
            .dstBinding = 2,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .pBufferInfo = &params_buffer_info,
        },
    }};
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *pl_layout, 0, set_writes);

    const u32 groups = Common::DivCeil(params.num_texels, GROUP_SIZE);
    const u32 groups_x = std::min(groups, MAX_GROUPS_X);
    instance.SetCheckpoint(cmdbuf, is_tiler ? "tiling" : "detiling", {}, {groups, 1, 1});
    cmdbuf.dispatch(groups_x, Common::DivCeil(groups, groups_x), 1);
}

std::pair<const Buffer*, u64> TileManager::DetileImage(const VideoCore::Buffer* in_buffer,
                                                       u64 in_offset, const ImageInfo& info) {
    if (!info.props.is_tiled) {
        return {in_buffer, in_offset};
    }

    const auto staging = runtime.GetStagingPool().Request(
        GetLinearLayout(info).size, MemoryType::DeviceLocal, 256, false, true);
    DetileBuffer(info, in_buffer, in_offset, staging.buffer, staging.offset);
    return {staging.buffer, staging.offset};
}

void TileManager::DetileBuffer(const ImageInfo& info, const Buffer* tiled, u64 tiled_offset,
                               const Buffer* linear, u64 linear_offset) {
    scheduler.EndRendering();
    runtime.FlushBarriers();

    Dispatch(info, false, tiled, tiled_offset, linear, linear_offset);

    runtime.AccessBuffer(tiled, tiled_offset, info.guest_size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
    runtime.AccessBuffer(linear, linear_offset, GetLinearLayout(info).size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);
}

void TileManager::TileBuffer(const ImageInfo& info, const Buffer* linear, u64 linear_offset,
                             const Buffer* tiled, u64 tiled_offset) {
    scheduler.EndRendering();
    runtime.FlushBarriers();

    Dispatch(info, true, tiled, tiled_offset, linear, linear_offset);

    runtime.AccessBuffer(linear, linear_offset, GetLinearLayout(info).size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
    runtime.AccessBuffer(tiled, tiled_offset, info.guest_size,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);
}

void TileManager::TileImage(Image& in_image, std::span<vk::BufferImageCopy> buffer_copies,
                            const VideoCore::Buffer* out_buffer, u64 out_offset) {
    const auto& info = in_image.info;
    if (!info.props.is_tiled) {
        for (auto& copy : buffer_copies) {
            copy.bufferOffset += out_offset;
        }
        runtime.DownloadImage(&in_image, out_buffer, buffer_copies);
        return;
    }

    const auto linear_size = GetLinearLayout(info).size;
    const auto staging =
        runtime.GetStagingPool().Request(linear_size, MemoryType::DeviceLocal, 256, false, true);
    for (auto& copy : buffer_copies) {
        copy.bufferOffset += staging.offset;
    }

    runtime.DownloadImage(&in_image, staging.buffer, buffer_copies);
    TileBuffer(info, staging.buffer, staging.offset, out_buffer, out_offset);
}

} // namespace VideoCore
