// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's vk_rasterizer.cpp: the constructor binds the rasterizer to the GPU
//               unless null_gpu is on, and Draw gets the draw's shader stages from the pipeline
//               cache. The destructor unbinds it, as the presenter that owns it may go before the
//               GPU does.
//   2026-12-18  All of shadPS4's vk_rasterizer.cpp, for the PS5: its color and depth targets come
//               from Regs::GetColorBuffer and GetDepthBuffer. Without the compute dispatches, their
//               HLE shaders and the image copy, clear and metadata clear detection, the fault
//               buffer and compute shared memory. The mapped ranges are a RangeSet, without Boost;
//               draws are counted by Oberon. The destructor also waits for the GPU's work, gives
//               the watched pages back to the guest, and unhooks the memory manager and the
//               scheduler's submit callback, which outlive it.
//   2026-12-18  Boost's interval set for the mapped ranges and its containers, as in shadPS4.
//   2026-12-23  shadPS4's DispatchDirect and IsComputeMetaClear. A PS5 dispatch can be sized in
//               threads. No image copy or clear detection yet.
//   2026-12-24  Geometry shaders are drawn as mesh shaders.
//   2026-12-25  shadPS4's DispatchIndirect. One sized in threads has its size read by the CPU.
//   2026-12-27  Checkpoints with the shader's hash, for a lost device.
//   2026-12-29  A DCC decompression isn't drawn: Unity's has a white pixel shader.
//   2026-12-29  The checkpoints have the buffers and images of their draw or dispatch.
//   2026-12-29  Vertex buffers are bound with their sizes in any case, and a buffer of zeros in
//               place of a missing vertex or index buffer: a draw can't read past them.
//   2026-12-29  The fault buffer, for what shaders read by address.

#include "common/div_ceil.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/kernel/kernel.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/resource.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/renderer_vulkan/oberon_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/texture_cache.h"

#include <array>
#include <atomic>
#include <cstring>
#include <fmt/ranges.h>
#include <vulkan/vulkan_format_traits.hpp>

namespace Vulkan {

static Shader::PushData MakeUserData(const AmdGpu::Regs& regs) {
    // TODO(roamic): Add support for multiple viewports and geometry shaders when ViewportIndex
    // is encountered and implemented in the recompiler.
    Shader::PushData push_data{};
    push_data.xoffset = regs.viewport_control.xoffset_enable ? regs.viewports[0].xoffset : 0.f;
    push_data.xscale = regs.viewport_control.xscale_enable ? regs.viewports[0].xscale : 1.f;
    push_data.yoffset = regs.viewport_control.yoffset_enable ? regs.viewports[0].yoffset : 0.f;
    push_data.yscale = regs.viewport_control.yscale_enable ? regs.viewports[0].yscale : 1.f;
    return push_data;
}

/// What Instance::LogDeviceLost gives for a pipeline: the hash of its compute shader, or those of
/// its vertex and pixel shaders.
static std::array<u64, 2> GetCheckpoint(const Pipeline* pipeline) {
    std::array<u64, 2> hashes{};
    for (const auto* stage : pipeline->GetStages()) {
        if (stage != nullptr) {
            hashes[stage->sw_stage == Shader::SwStage::Fragment ? 1 : 0] = stage->pgm_hash;
        }
    }
    return hashes;
}

void Rasterizer::SetCheckpointResources(const Pipeline* pipeline) {
    if (!instance.HasCheckpoints()) {
        return;
    }
    using Resource = Instance::CheckpointResource;
    boost::container::static_vector<Resource, 48> resources;
    const auto add = [&](const Resource& resource) {
        if (resources.size() < resources.capacity()) {
            resources.push_back(resource);
        }
    };
    const auto to_u64 = [](auto handle) {
        return std::bit_cast<u64>(static_cast<typename decltype(handle)::NativeType>(handle));
    };
    for (const auto& buffer : buffer_infos) {
        add({"buffer", to_u64(buffer.buffer), buffer.offset, buffer.range, {}, {}});
    }
    // With the vertices, indices and arguments.
    for (const auto& buffer : bound_buffers) {
        if (!(buffer.src_access & vk::AccessFlagBits2::eShaderRead)) {
            add({"input", to_u64(buffer.buffer->Handle()), buffer.offset, buffer.size, {}, {}});
        }
    }
    u32 index = 0;
    for (const auto* stage : pipeline->GetStages()) {
        const size_t num_images = stage ? stage->images.size() : 0;
        for (size_t i = 0; i < num_images && index < image_bindings.size(); ++i, ++index) {
            const auto& [image_id, desc] = image_bindings[index];
            if (!image_id) {
                add({"null image", 0, 0, 0, {}, {}});
                continue;
            }
            const auto& image = texture_cache.GetImage(image_id);
            const auto& size = image.info.size;
            add({"image",
                 to_u64(image.GetImage()),
                 image.info.guest_address,
                 image.info.guest_size,
                 {size.width, size.height, size.depth},
                 image.info.pixel_format});
        }
    }
    instance.SetCheckpointResources(resources);
}

Rasterizer::Rasterizer(const Instance& instance_, Scheduler& scheduler_, Runtime& runtime_,
                       AmdGpu::Oberon* oberon_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, page_manager{this},
      buffer_cache{instance, scheduler, runtime, oberon_, texture_cache, page_manager},
      texture_cache{instance, scheduler, runtime, oberon_, buffer_cache, page_manager},
      oberon{oberon_}, memory{Core::Memory::Instance()},
      pipeline_cache{instance, scheduler, oberon, buffer_cache.GetSparsePageShift()},
      host_markers_enabled{EmulatorSettings.IsVkHostMarkersEnabled()},
      guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()},
      submit_draw_interval{EmulatorSettings.GetSubmitDrawInterval()} {
    if (!EmulatorSettings.IsNullGPU()) {
        oberon->BindRasterizer(this);
    }
    memory->SetRasterizer(this);

    scheduler.SetSubmitCallback([this](Vulkan::SubmitInfo& info) {
        runtime.FlushBarriers();
        buffer_cache.SubmitPendingArenaBinds(info);
    });
}

Rasterizer::~Rasterizer() {
    // The presenter that owns the rasterizer may go before the GPU, the memory and the guest's
    // threads do: the GPU stops drawing, its work ends, and the pages the caches watch are the
    // guest's again before the caches go.
    oberon->BindRasterizer(nullptr);
    scheduler.Finish();
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        for (const auto& range : mapped_ranges) {
            page_manager.ReleasePages(range.lower(), range.upper() - range.lower());
        }
    }
    memory->SetRasterizer(nullptr);
    // The scheduler is the presenter's, and outlives the rasterizer.
    scheduler.SetSubmitCallback({});
}

bool Rasterizer::FilterDraw() {
    const auto& regs = oberon->regs;
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::EliminateFastClear) {
        // Clears the render target if FCE is launched before any draws
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::FmaskDecompress) {
        // TODO: check for a valid MRT1 to promote the draw to the resolve pass.
        LOG_TRACE(Render_Vulkan, "FMask decompression pass skipped");
        ScopedMarkerInsert("FmaskDecompress");
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::DccDecompress) {
        // The host's images have no DCC. What the pixel shader exports isn't written.
        LOG_TRACE(Render_Vulkan, "DCC decompression pass skipped");
        ScopedMarkerInsert("DccDecompress");
        DecompressDcc();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Resolve) {
        LOG_TRACE(Render_Vulkan, "Resolve pass");
        Resolve();
        return false;
    }
    if (regs.primitive_type == AmdGpu::PrimitiveType::None) {
        LOG_TRACE(Render_Vulkan, "Primitive type 'None' skipped");
        ScopedMarkerInsert("PrimitiveTypeNone");
        return false;
    }

    const bool cb_disabled =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    const auto depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.GetDepthBuffer().DepthValid() && regs.GetDepthBuffer().DepthWriteValid() &&
        regs.GetDepthBuffer().DepthAddress() != regs.GetDepthBuffer().DepthWriteAddress();
    const auto stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.GetDepthBuffer().StencilValid() &&
        regs.GetDepthBuffer().StencilWriteValid() &&
        regs.GetDepthBuffer().StencilAddress() != regs.GetDepthBuffer().StencilWriteAddress();
    const bool writes_color =
        !cb_disabled && (regs.color_target_mask.raw & regs.color_shader_mask.raw) != 0;
    if (regs.depth_render_control.Decompresses() && !depth_copy && !stencil_copy) {
        const bool clears = regs.depth_render_control.depth_clear_enable ||
                            regs.depth_render_control.stencil_clear_enable;
        // A game can also draw its depth without compression. A decompression is a rectangle.
        const bool writes_depth =
            (regs.depth_control.depth_enable && regs.depth_control.depth_write_enable) ||
            regs.depth_control.stencil_enable;
        const bool is_rect = AmdGpu::IsRectList(regs.primitive_type);
        const bool skipped = !writes_color && !clears && (is_rect || !writes_depth);
        // TODO: log less once it's known how games set these draws up.
        static std::atomic<u32> num_logged{};
        if (num_logged < 16 && num_logged++ < 16) {
            LOG_INFO(Render_Vulkan,
                     "A depth decompression, {}: render control = {:#x}, depth control = {:#x}, "
                     "color mode = {}, color mask = {:#x}, primitive = {}, vertices = {}, "
                     "inputs = {}",
                     skipped ? "skipped" : "drawn", std::bit_cast<u32>(regs.depth_render_control),
                     std::bit_cast<u32>(regs.depth_control),
                     static_cast<u32>(regs.color_control.mode),
                     regs.color_target_mask.raw & regs.color_shader_mask.raw,
                     static_cast<u32>(regs.primitive_type), regs.num_indices, u32(regs.num_interp));
        }
        if (skipped) {
            // The host's surfaces have no HTILE. The pixel shader can be the last draw's.
            ScopedMarkerInsert("DepthDecompress");
            return false;
        }
    }
    if (cb_disabled && (depth_copy || stencil_copy)) {
        // Games may disable color buffer and enable force depth/stencil dirty and valid to
        // do a copy from one depth-stencil surface to another, without a pixel shader.
        // We need to detect this case and perform the copy, otherwise it will have no effect.
        LOG_TRACE(Render_Vulkan, "Performing depth-stencil override copy");
        DepthStencilCopy(depth_copy, stencil_copy);
        return false;
    }

    return true;
}

void Rasterizer::PrepareRenderState(const GraphicsPipeline* pipeline) {
    // Prefetch render targets to handle overlaps with bound textures (e.g. mipgen)
    const auto& key = pipeline->GetGraphicsKey();
    const auto& regs = oberon->regs;
    if (regs.color_control.degamma_enable) {
        LOG_WARNING(Render_Vulkan, "Color buffers require gamma correction");
    }

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    for (s32 cb = 0; cb < std::bit_width(key.mrt_mask); ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        const auto col_buf = regs.GetColorBuffer(cb);
        const u32 target_mask =
            regs.color_target_mask.GetMask(cb) & regs.color_shader_mask.GetMask(cb);
        if (skip_cb_binding || !col_buf || !target_mask || (key.mrt_mask & (1 << cb)) == 0) {
            image_id = {};
            continue;
        }
        const auto& hint = oberon->last_cb_extent[cb];
        std::construct_at(&desc, col_buf, hint);
        image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    }

    if ((regs.depth_control.depth_enable && regs.GetDepthBuffer().DepthValid()) ||
        (regs.depth_control.stencil_enable && regs.GetDepthBuffer().StencilValid())) {
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& hint = oberon->last_db_extent;
        auto& [image_id, desc] = db_desc;
        std::construct_at(&desc, regs.GetDepthBuffer(), regs.depth_view, regs.depth_control,
                          htile_address, hint);
        image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    } else {
        db_desc.image_id = {};
    }
}

static std::pair<u32, u32> GetDrawOffsets(const AmdGpu::Regs& regs, const Shader::Info& info,
                                          const Shader::Gcn::FetchShaderData& fetch_shader,
                                          bool is_mesh) {
    u32 vertex_offset = regs.index_offset;
    u32 instance_offset = 0;
    if (!fetch_shader.Empty()) {
        if (vertex_offset == 0 && fetch_shader.vertex_offset_sgpr != -1) {
            vertex_offset = info.user_data[fetch_shader.vertex_offset_sgpr];
        }
        if (fetch_shader.instance_offset_sgpr != -1) {
            instance_offset = info.user_data[fetch_shader.instance_offset_sgpr];
        }
    }
    // The PS5's vertex shader adds these to its indices itself. The vertex input it reads instead
    // of its attributes needs them from the draw; a mesh shader reads the attributes as it does.
    if (!is_mesh) {
        if (info.first_vertex_ud >= 0) {
            vertex_offset += info.user_data[info.first_vertex_ud];
        }
        if (info.first_instance_ud >= 0) {
            instance_offset += info.user_data[info.first_instance_ud];
        }
    }
    return {vertex_offset, instance_offset};
}

void Rasterizer::EliminateFastClear() {
    const auto col_buf = oberon->regs.GetColorBuffer(0);
    if (!col_buf || !col_buf.info.fast_clear) {
        return;
    }
    VideoCore::TextureCache::ImageDesc desc(col_buf, oberon->last_cb_extent[0]);
    const auto image_id = texture_cache.FindImage(desc);
    const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
    ApplyDccClear(image_id, desc);
    if (!texture_cache.IsMetaCleared(col_buf.CmaskAddress(), col_buf.view.slice_start)) {
        return;
    }
    for (u32 slice = col_buf.view.slice_start; slice <= col_buf.view.slice_max; ++slice) {
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);
    }
    auto& image = texture_cache.GetImage(image_id);
    const auto clear_value = OberonToVK::ColorBufferClearValue(col_buf);

    ScopeMarkerBegin(fmt::format("EliminateFastClear:MRT={:#x}:M={:#x}", col_buf.Address(),
                                 col_buf.CmaskAddress()));
    runtime.ClearImage(&image, desc.view_info.range, clear_value);
    ScopeMarkerEnd();
}

// Clears the targets that are only cleared in their DCC so far.
void Rasterizer::DecompressDcc() {
    for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        const auto col_buf = oberon->regs.GetColorBuffer(cb);
        if (!col_buf || !col_buf.info.dcc_enable || !fills.contains(col_buf.DccAddress())) {
            continue;
        }
        VideoCore::TextureCache::ImageDesc desc(col_buf, oberon->last_cb_extent[cb]);
        const auto image_id = texture_cache.FindImage(desc);
        texture_cache.FindRenderTarget(image_id, desc);
        ApplyDccClear(image_id, desc);
    }
    EliminateFastClear();
}

// A byte of DCC is for 256 bytes of the image. These say that they're cleared to a color that needs
// no register: bit 7 is the first three channels', 0 or 1, and bit 6 the last one's.
static bool IsDccClear(u8 code) {
    return code == 0x00 || code == 0x40 || code == 0x80 || code == 0xC0;
}

// This one says that the color is in the first texel of each 256 bytes.
constexpr u8 DccClearToFirstTexel = 0x10;

void Rasterizer::RecordFill(VAddr address, u64 size, u32 value) {
    const u8 byte = static_cast<u8>(value);
    if (address == 0 || address % 256 != 0) {
        return;
    }
    if (value != byte * 0x01010101u) {
        // An image that was cleared by the last fill isn't any more.
        fills.erase(address);
        return;
    }
    if (fills.size() >= 4096) {
        // Most fills are of other things, and are never looked up.
        fills.clear();
    }
    fills.insert_or_assign(address, Fill{size, byte});
}

void Rasterizer::RecordFill(const Pipeline* pipeline, const std::array<u32, 3>& groups) {
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    const auto& fill = info.buffer_fill;
    if (fill.dst >= info.buffers.size()) {
        return;
    }
    u32 value = fill.value_or_offset;
    if (fill.src == Shader::BufferFill::UserData) {
        value = info.flattened_ud_buf[fill.value_or_offset];
    } else if (fill.src != Shader::BufferFill::None) {
        if (fill.src >= info.buffers.size()) {
            return;
        }
        const auto constants = info.buffers[fill.src].GetSharp(info);
        const VAddr address = constants.base_address + u64{fill.value_or_offset} * sizeof(u32);
        if ((u64{fill.value_or_offset} + 1) * sizeof(u32) > constants.GetSize() ||
            !IsMapped(address, sizeof(u32)) ||
            buffer_cache.IsRegionGpuModified(address, sizeof(u32))) {
            fills.erase(info.buffers[fill.dst].GetSharp(info).base_address);
            return;
        }
        std::memcpy(&value, std::bit_cast<const void*>(address), sizeof(value));
    }
    const auto& cs_program = oberon->regs.cs_program;
    const u64 threads = u64{groups[0]} * groups[1] * groups[2] * cs_program.num_thread_x.full *
                        cs_program.num_thread_y.full * cs_program.num_thread_z.full;
    const auto dst = info.buffers[fill.dst].GetSharp(info);
    RecordFill(dst.base_address,
               std::min<u64>(dst.GetSize(), threads * fill.num_dwords * sizeof(u32)), value);
}

void Rasterizer::ApplyDccClear(VideoCore::ImageId image_id,
                               const VideoCore::TextureCache::ImageDesc& desc) {
    const VAddr address = desc.info.meta_info.dcc_addr;
    if (address == 0 || fills.empty()) {
        return;
    }
    const auto it = fills.find(address);
    if (it == fills.end()) {
        return;
    }
    const auto [size, code] = it->second;
    auto& image = texture_cache.GetImage(image_id);
    if (image.info.props.is_depth || image.info.props.is_block) {
        return;
    }
    fills.erase(it);
    const bool is_to_texel = code == DccClearToFirstTexel;
    if (!IsDccClear(code) && !is_to_texel) {
        // 0xFF is no clear.
        static std::atomic<u32> num_others{};
        if (code != 0xFF && num_others < 8 && num_others++ < 8) {
            LOG_WARNING(Render_Vulkan, "(STUBBED) A clear by DCC: {:#x} {} {}x{}, code = {:#x}",
                        image.info.guest_address, vk::to_string(image.info.pixel_format),
                        image.info.size.width, image.info.size.height, code);
        }
        return;
    }

    const auto number_fmt = vk::componentName(image.info.pixel_format, 0) == nullptr
                                ? std::string_view{}
                                : vk::componentNumericFormat(image.info.pixel_format, 0);
    const bool is_integer = number_fmt == "UINT" || number_fmt == "SINT";
    // TODO: clear some of the slices or mips when the fill is of theirs only.
    const bool is_whole = size * 256 >= image.info.guest_size;
    // TODO: a clear of a 3D image or one with samples to its texels.
    const auto blit_features =
        vk::FormatFeatureFlagBits2::eBlitSrc | vk::FormatFeatureFlagBits2::eBlitDst;
    const bool can_spread = image.info.size.depth == 1 && image.info.num_samples == 1 &&
                            instance.IsFormatSupported(image.info.pixel_format, blit_features);
    const bool is_applied = is_whole && (is_to_texel ? can_spread : code == 0 || !is_integer);
    static std::atomic<u32> num_logged{};
    if (num_logged < 16 && num_logged++ < 16) {
        LOG_INFO(Render_Vulkan, "A clear by DCC, {}: {:#x} {} {}x{}, code = {:#x}, size = {:#x}",
                 is_applied ? "applied" : "ignored", image.info.guest_address,
                 vk::to_string(image.info.pixel_format), image.info.size.width,
                 image.info.size.height, code, size);
    }
    if (!is_applied) {
        return;
    }
    if (is_to_texel) {
        // TODO: a color for each 256 bytes. Games clear all of an image to the same.
        texture_cache.UpdateImage(image_id);
        runtime.SpreadFirstTexel(&image);
        return;
    }
    const float color = (code & 0x80) != 0 ? 1.0f : 0.0f;
    const float alpha = (code & 0x40) != 0 ? 1.0f : 0.0f;
    texture_cache.UpdateImage(image_id);
    runtime.ClearImage(
        &image, VideoCore::SubresourceRange{.base = {}, .extent = image.info.resources},
        vk::ClearValue{.color = vk::ClearColorValue{std::array{color, color, color, alpha}}});
}

void Rasterizer::ApplyStencilFill(VideoCore::ImageId image_id) {
    auto& image = texture_cache.GetImage(image_id);
    if (!image.info.props.has_stencil || fills.empty()) {
        return;
    }
    const auto it = fills.find(image.info.stencil_addr);
    if (it == fills.end()) {
        return;
    }
    const auto [size, value] = it->second;
    fills.erase(it);
    // TODO: clear some of the slices when the fill is of theirs only.
    if (size < image.info.stencil_size) {
        return;
    }
    static std::atomic<u32> num_logged{};
    if (num_logged < 4 && num_logged++ < 4) {
        LOG_INFO(Render_Vulkan, "A stencil clear by a fill: {:#x} {}x{}, value = {:#x}",
                 image.info.stencil_addr, image.info.size.width, image.info.size.height, value);
    }
    texture_cache.UpdateImage(image_id);
    runtime.ClearStencil(&image, value);
}

void Rasterizer::Draw(bool is_indexed, u32 index_offset) {
    FlushPeriodically();
    scheduler.PopPendingOperations();

    if (!FilterDraw()) {
        return;
    }

    const auto& regs = oberon->regs;
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline();
    if (!pipeline) {
        return;
    }

    PrepareRenderState(pipeline);
    mesh_first_index = is_indexed ? std::optional{index_offset} : std::nullopt;
    if (!BindResources(pipeline)) {
        return;
    }
    const auto state = BeginRendering(pipeline);

    if (!pipeline->IsMesh()) {
        BindVertexBuffers(pipeline);
        if (is_indexed) {
            BindIndexBuffer(index_offset);
        }
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto& fetch_shader = pipeline->GetFetchShader();
    const auto [vertex_offset, instance_offset] =
        GetDrawOffsets(regs, vs_info, fetch_shader, pipeline->IsMesh());
    push_data.SetMeshDraw(Shader::MeshDrawParameter::PrimitiveCount,
                          pipeline->GetMeshInfo().NumInputPrimitives(regs.num_indices));
    push_data.SetMeshDraw(Shader::MeshDrawParameter::VertexOffset, vertex_offset);
    push_data.SetMeshDraw(Shader::MeshDrawParameter::InstanceOffset, instance_offset);

    pipeline->BindResources(set_writes, push_data);
    UpdateDynamicState(pipeline, is_indexed);
    scheduler.BeginRendering(state);

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline->Handle());
    instance.SetCheckpoint(cmdbuf, "draw", GetCheckpoint(pipeline),
                           {regs.num_indices, regs.num_instances.NumInstances(), 1});
    SetCheckpointResources(pipeline);

    if (pipeline->IsMesh()) {
        DrawMesh(pipeline);
    } else if (is_indexed) {
        cmdbuf.drawIndexed(regs.num_indices, regs.num_instances.NumInstances(), 0,
                           s32(vertex_offset), instance_offset);
    } else {
        cmdbuf.draw(regs.num_indices, regs.num_instances.NumInstances(), vertex_offset,
                    instance_offset);
    }

    ResetBindings(false);
}

void Rasterizer::DrawMesh(const GraphicsPipeline* pipeline) {
    const auto& regs = oberon->regs;
    const auto& limits = instance.GetMeshShaderProperties();
    const auto& mesh = pipeline->GetMeshInfo();
    const u32 groups =
        Common::DivCeil(mesh.NumInputPrimitives(regs.num_indices), mesh.input_primitives);
    const u32 instances = regs.num_instances.NumInstances();
    if (groups > limits.maxMeshWorkGroupCount[0] || instances > limits.maxMeshWorkGroupCount[1] ||
        u64(groups) * instances > limits.maxMeshWorkGroupTotalCount) {
        LOG_WARNING(Render_Vulkan, "A mesh shader's draw of {} groups and {} instances is skipped",
                    groups, instances);
    } else {
        scheduler.CommandBuffer().drawMeshTasksEXT(groups, instances, 1);
    }
    // The pipeline has no primitive restart state, so the next one needs it set again.
    scheduler.GetDynamicState().InvalidatePrimitiveRestart();
}

void Rasterizer::DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 stride,
                              u32 max_count, VAddr count_address, u16 vertex_sgpr_offset,
                              u16 instance_sgpr_offset) {
    if (!IsMapped(arg_address + offset, u64{stride} * max_count)) {
        LOG_ERROR(Render_Vulkan, "A draw's arguments at {:#x} aren't mapped for the GPU",
                  arg_address + offset);
        return;
    }
    if (count_address != 0 && !IsMapped(count_address, sizeof(u32))) {
        LOG_ERROR(Render_Vulkan,
                  "The count of a draw's arguments at {:#x} isn't mapped for the GPU",
                  count_address);
        return;
    }
    FlushPeriodically();
    scheduler.PopPendingOperations();

    if (!FilterDraw()) {
        return;
    }

    const DrawIndirectParams params = {
        .vertex_sgpr_offset = vertex_sgpr_offset,
        .instance_sgpr_offset = instance_sgpr_offset,
        .is_indirect = true,
    };
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline(params);
    if (!pipeline) {
        return;
    }

    PrepareRenderState(pipeline);
    if (!BindResources(pipeline)) {
        return;
    }
    const auto state = BeginRendering(pipeline);

    BindVertexBuffers(pipeline);
    if (is_indexed) {
        BindIndexBuffer(0, true);
    }

    const auto size = stride * max_count;
    const auto [buffer, base] = buffer_cache.ObtainBuffer(arg_address + offset, size);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);
    bound_buffers.emplace_back(buffer, base, size, vk::AccessFlagBits2::eIndirectCommandRead);

    const VideoCore::Buffer* count_buffer;
    u64 count_offset;
    if (count_address != 0) {
        std::tie(count_buffer, count_offset) = buffer_cache.ObtainBuffer(count_address, 4);
        needs_barrier |= runtime.IsBufferAccessed(count_buffer, count_offset, 4);
        bound_buffers.emplace_back(count_buffer, count_offset, 4,
                                   vk::AccessFlagBits2::eIndirectCommandRead);
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    pipeline->BindResources(set_writes, push_data);
    UpdateDynamicState(pipeline, is_indexed);
    scheduler.BeginRendering(state);

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline->Handle());
    instance.SetCheckpoint(cmdbuf, "indirect draw", GetCheckpoint(pipeline), {max_count, 1, 1});
    SetCheckpointResources(pipeline);

    if (is_indexed) {
        ASSERT(sizeof(VkDrawIndexedIndirectCommand) <= stride);

        if (count_address != 0) {
            cmdbuf.drawIndexedIndirectCount(buffer->Handle(), base, count_buffer->Handle(),
                                            count_offset, max_count, stride);
        } else {
            cmdbuf.drawIndexedIndirect(buffer->Handle(), base, max_count, stride);
        }
    } else {
        ASSERT(sizeof(VkDrawIndirectCommand) <= stride);

        if (count_address != 0) {
            cmdbuf.drawIndirectCount(buffer->Handle(), base, count_buffer->Handle(), count_offset,
                                     max_count, stride);
        } else {
            cmdbuf.drawIndirect(buffer->Handle(), base, max_count, stride);
        }
    }

    ResetBindings(false);
}

void Rasterizer::FlushPeriodically() {
    if (submit_draw_interval == 0) {
        return;
    }
    if (const u64 tick = scheduler.CurrentTick(); tick != last_submit_tick) {
        last_submit_tick = tick;
        draws_since_submit = 0;
    }
    if (++draws_since_submit >= submit_draw_interval) {
        scheduler.Flush();
    }
}

u64 Rasterizer::Flush() {
    const u64 current_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return current_tick;
}

void Rasterizer::Finish() {
    scheduler.Finish();
}

void Rasterizer::OnSubmit() {
    buffer_cache.TickFrame();
    texture_cache.ProcessDownloadImages();
    texture_cache.RunGarbageCollector();
    runtime.TickFrame();
}

void Rasterizer::DispatchDirect() {
    FlushPeriodically();
    scheduler.PopPendingOperations();

    const auto& cs_program = oberon->regs.cs_program;
    const std::array threads = {cs_program.num_thread_x.full, cs_program.num_thread_y.full,
                                cs_program.num_thread_z.full};
    std::array groups = {cs_program.dim_x, cs_program.dim_y, cs_program.dim_z};
    if (std::ranges::contains(threads, 0) || std::ranges::contains(groups, 0u)) {
        return;
    }
    if (cs_program.IsSizedInThreads()) {
        for (u32 i = 0; i < 3; ++i) {
            // TODO: the last group's threads past the size run too, which they don't on the PS5.
            if (groups[i] % threads[i] != 0) {
                LOG_DEBUG(Render_Vulkan, "Dispatch of {} threads in groups of {}, rounded up",
                          groups[i], threads[i]);
            }
            groups[i] = Common::DivCeil<u32>(groups[i], threads[i]);
        }
    }

    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline || !BindResources(pipeline)) {
        return;
    }
    RecordFill(pipeline, groups);

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    pipeline->BindResources(set_writes, push_data);

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline->Handle());
    instance.SetCheckpoint(cmdbuf, "dispatch", GetCheckpoint(pipeline), groups);
    SetCheckpointResources(pipeline);
    cmdbuf.dispatch(groups[0], groups[1], groups[2]);

    ResetBindings(true);
}

void Rasterizer::DispatchIndirect(VAddr address) {
    auto& cs_program = oberon->regs.cs_program;
    std::array<u32, 3> dimensions{};
    if (!IsMapped(address, sizeof(dimensions))) {
        LOG_ERROR(Render_Vulkan, "A dispatch's arguments at {:#x} aren't mapped for the GPU",
                  address);
        return;
    }
    if (cs_program.IsSizedInThreads()) {
        // Vulkan has no such dispatch: the CPU reads the threads, and works out the groups.
        // This is the GPU's thread, which can't wait for itself to run the read.
        ReadMemory(address, sizeof(dimensions), true);
        std::memcpy(dimensions.data(), std::bit_cast<const void*>(address), sizeof(dimensions));
        cs_program.dim_x = dimensions[0];
        cs_program.dim_y = dimensions[1];
        cs_program.dim_z = dimensions[2];
        return DispatchDirect();
    }

    FlushPeriodically();
    scheduler.PopPendingOperations();

    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline || !BindResources(pipeline)) {
        return;
    }

    const auto [buffer, base] = buffer_cache.ObtainBuffer(address, sizeof(dimensions));
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, sizeof(dimensions));
    bound_buffers.emplace_back(buffer, base, sizeof(dimensions),
                               vk::AccessFlagBits2::eIndirectCommandRead);
    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    pipeline->BindResources(set_writes, push_data);

    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline->Handle());
    instance.SetCheckpoint(cmdbuf, "indirect dispatch", GetCheckpoint(pipeline), {});
    SetCheckpointResources(pipeline);
    cmdbuf.dispatchIndirect(buffer->Handle(), base);

    ResetBindings(true);
}

void Rasterizer::OnFence() {
    texture_cache.ProcessDownloadImages();
}

bool Rasterizer::IsComputeMetaClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Most of the time when a metadata is updated with a shader it gets cleared. It means
    // we can skip the whole dispatch and update the tracked state instead. Also, it is not
    // intended to be consumed and in such rare cases (e.g. HTile introspection, CRAA) we
    // will need its full emulation anyways.
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);

    // Assume if a shader reads metadata, it is a copy shader.
    for (const auto& desc : info.buffers) {
        const VAddr address = desc.GetSharp(info).base_address;
        if (!desc.IsSpecial() && !desc.is_written && texture_cache.IsMeta(address)) {
            return false;
        }
    }

    // Metadata surfaces are tiled and thus need address calculation to be written properly.
    // If a shader wants to encode HTILE, for example, from a depth image it will have to compute
    // proper tile address from dispatch invocation id. This address calculation contains an xor
    // operation so use it as a heuristic for metadata writes that are probably not clears.
    if (!info.has_bitwise_xor) {
        // Assume if a shader writes metadata without address calculation, it is a clear shader.
        for (const auto& desc : info.buffers) {
            const VAddr address = desc.GetSharp(info).base_address;
            if (!desc.IsSpecial() && desc.is_written && texture_cache.ClearMeta(address)) {
                // Assume all slices were updates
                LOG_TRACE(Render_Vulkan, "Metadata update skipped");
                return true;
            }
        }
    }
    return false;
}

void Rasterizer::LogHitTables(const Shader::Info& info) {
    if (Shader::Gcn::FindRayCalls(info.pgm_hash).empty()) {
        return;
    }
    // What the GPU wrote isn't read back: that would wait for it in the middle of its work.
    u32 num_gpu_written = 0;
    hit_table_log.Update(info.pgm_hash, info.user_data, [&](VAddr address, u64 size) {
        if (!IsMapped(address, size)) {
            return false;
        }
        if (buffer_cache.IsRegionGpuModified(address, size)) {
            num_gpu_written++;
            return false;
        }
        return true;
    });
    if (num_gpu_written != 0 && num_gpu_written != last_gpu_written_tables) {
        last_gpu_written_tables = num_gpu_written;
        LOG_INFO(Render_Vulkan, "The GPU wrote {} of the tables and parameters of ray shader {:#x}",
                 num_gpu_written, info.pgm_hash);
    }
}

bool Rasterizer::BindResources(const Pipeline* pipeline) {
    if (IsComputeMetaClear(pipeline)) {
        return false;
    }
    if (pipeline->IsCompute() && EmulatorSettings.IsRayTracingEnabled()) {
        LogHitTables(pipeline->GetStage(Shader::SwStage::Compute));
    }

    set_write_index = 0;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    stage_image_writes.clear();

    bool uses_dma = false;
    u32 num_images = 0;

    // Bind resource buffers and textures.
    Shader::Backend::Bindings binding{};
    push_data = MakeUserData(oberon->regs);
    for (const auto* stage : pipeline->GetStages()) {
        if (!stage) {
            continue;
        }
        set_writes.resize(set_writes.size() + stage->buffers.size() + stage->images.size() +
                          stage->samplers.size());
        BindBuffers(*stage, binding, push_data);
        PrepareTextures(*stage, binding, num_images);
        uses_dma |= stage->uses_dma;
    }
    BindTextures(num_images);

    if (uses_dma) {
        buffer_cache.SynchronizeDmaBuffers();
        // Any of the memory may be read, whatever has written it.
        needs_barrier = true;
    }

    return true;
}

void Rasterizer::BindVertexBuffers(const GraphicsPipeline* pipeline) {
    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    const auto& regs = oberon->regs;
    VertexInputs<vk::VertexInputAttributeDescription2EXT> attributes;
    VertexInputs<vk::VertexInputBindingDescription2EXT> bindings;
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT> divisors;
    VertexInputs<AmdGpu::Buffer> guest_buffers;
    // The PS5 has no instance step rates: its vertex shaders fetch their own inputs.
    pipeline->GetVertexInputs(attributes, bindings, divisors, guest_buffers, 0, 0);

    if (instance.IsVertexInputDynamicState()) {
        // Update current vertex inputs.
        const auto cmdbuf = scheduler.CommandBuffer();
        cmdbuf.setVertexInputEXT(bindings, attributes);
    }

    if (bindings.empty()) {
        // If there are no bindings, there is nothing further to do.
        return;
    }

    struct BufferRange {
        VAddr base_address;
        VAddr end_address;
        const VideoCore::Buffer* buffer;
        u64 offset;

        [[nodiscard]] size_t GetSize() const {
            return end_address - base_address;
        }
    };

    // Build list of ranges covering the requested buffers
    VertexInputs<BufferRange> ranges{};
    for (const auto& buffer : guest_buffers) {
        const u64 mapped_size =
            buffer.base_address != 0 ? MappedSize(buffer.base_address, buffer.GetSize()) : 0;
        if (mapped_size != 0) {
            ranges.emplace_back(buffer.base_address, buffer.base_address + mapped_size);
        }
    }

    // Merge connecting ranges together
    VertexInputs<BufferRange> ranges_merged{};
    if (!ranges.empty()) {
        std::ranges::sort(ranges, [](const BufferRange& lhv, const BufferRange& rhv) {
            return lhv.base_address < rhv.base_address;
        });
        ranges_merged.emplace_back(ranges[0]);
        for (auto range : ranges) {
            auto& prev_range = ranges_merged.back();
            if (prev_range.end_address < range.base_address) {
                ranges_merged.emplace_back(range);
            } else {
                prev_range.end_address = std::max(prev_range.end_address, range.end_address);
            }
        }
    }

    // Map buffers for merged ranges
    for (auto& range : ranges_merged) {
        const u64 size = range.GetSize();
        std::tie(range.buffer, range.offset) = buffer_cache.ObtainBuffer(range.base_address, size);
        needs_barrier |= runtime.IsBufferAccessed(range.buffer, range.offset, size);
        bound_buffers.emplace_back(range.buffer, range.offset, size,
                                   vk::AccessFlagBits2::eVertexAttributeRead);
    }

    // Bind vertex buffers
    VertexInputs<vk::Buffer> host_buffers;
    VertexInputs<vk::DeviceSize> host_offsets;
    VertexInputs<vk::DeviceSize> host_sizes;
    VertexInputs<vk::DeviceSize> host_strides;
    for (const auto& buffer : guest_buffers) {
        const auto host_buffer_info =
            std::ranges::find_if(ranges_merged, [&](const BufferRange& range) {
                return buffer.base_address >= range.base_address &&
                       buffer.base_address < range.end_address;
            });
        const u64 mapped_size =
            buffer.base_address != 0 ? MappedSize(buffer.base_address, buffer.GetSize()) : 0;
        if (mapped_size != 0 && host_buffer_info != ranges_merged.cend()) {
            host_buffers.emplace_back(host_buffer_info->buffer->Handle());
            host_offsets.push_back(host_buffer_info->offset + buffer.base_address -
                                   host_buffer_info->base_address);
            host_sizes.push_back(mapped_size);
        } else {
            static std::atomic<u32> num_logged{};
            if (num_logged < 16 && num_logged++ < 16) {
                LOG_WARNING(Render_Vulkan,
                            "Shader {:#x} has no vertex buffer {}: address {:#x}, stride {}, "
                            "{} records",
                            GetCheckpoint(pipeline)[0], host_buffers.size(),
                            static_cast<u64>(buffer.base_address), buffer.GetStride(),
                            buffer.num_records);
            }
            const auto* null_buffer = buffer_cache.GetNullInputBuffer();
            host_buffers.emplace_back(null_buffer->Handle());
            host_offsets.push_back(0);
            host_sizes.push_back(null_buffer->SizeBytes());
        }
        host_strides.push_back(buffer.GetStride());
    }

    const auto cmdbuf = scheduler.CommandBuffer();
    const auto num_buffers = guest_buffers.size();
    // The strides are part of the vertex inputs where those are dynamic.
    cmdbuf.bindVertexBuffers2(0, num_buffers, host_buffers.data(), host_offsets.data(),
                              host_sizes.data(),
                              instance.IsVertexInputDynamicState() ? nullptr : host_strides.data());
}

void Rasterizer::BindMeshIndexBuffer(Shader::PushData& push_data) {
    const auto& regs = oberon->regs;
    const VAddr base_address = regs.index_base_address.Address<VAddr>();
    if (!mesh_first_index) {
        buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
        return;
    }
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    push_data.SetMeshDraw(Shader::MeshDrawParameter::IndexSize, index_size);

    // The shader reads the indices' dwords, whose first may start before them.
    const VAddr index_address = base_address + u64(*mesh_first_index) * index_size;
    const VAddr address = Common::AlignDown(index_address, sizeof(u32));
    const u32 num_indices = std::min(regs.num_indices, regs.max_index_size);
    const u64 requested_size =
        Common::AlignUp(index_address + u64(num_indices) * index_size - address, sizeof(u32));
    const u64 size =
        base_address != 0 && num_indices != 0 ? MappedSize(address, requested_size) : 0;
    if (size == 0) {
        buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
        return;
    }
    const auto [buffer, offset] = buffer_cache.ObtainBuffer(address, size);
    const u64 offset_aligned = Common::AlignDown(offset, instance.StorageMinAlignment());
    const u64 adjust = offset - offset_aligned;
    push_data.SetMeshDraw(Shader::MeshDrawParameter::IndexOffset,
                          static_cast<u32>(adjust + index_address - address));
    buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
    needs_barrier |= runtime.IsBufferAccessed(buffer, offset, size);
    bound_buffers.emplace_back(buffer, offset, size, vk::AccessFlagBits2::eShaderRead);
}

void Rasterizer::BindIndexBuffer(u32 index_offset, bool is_indirect) {
    const auto& regs = oberon->regs;

    // Figure out index type and size.
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const vk::IndexType index_type = is_index16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    const VAddr base_address = regs.index_base_address.Address<VAddr>();
    const VAddr index_address = base_address + u64(index_offset) * index_size;

    // Bind index buffer.
    const u32 num_indices =
        is_indirect ? regs.max_index_size : std::min(regs.num_indices, regs.max_index_size);
    const u64 requested_size = u64(num_indices) * index_size;
    const u64 mapped_size = base_address != 0 ? MappedSize(index_address, requested_size) : 0;
    u32 index_buffer_size = static_cast<u32>(Common::AlignDown(mapped_size, index_size));
    vk::Buffer index_buffer{};
    u64 buffer_offset{};
    if (index_buffer_size != 0) {
        const auto [buffer, offset] = buffer_cache.ObtainBuffer(index_address, index_buffer_size);
        needs_barrier |= runtime.IsBufferAccessed(buffer, offset, index_buffer_size);
        bound_buffers.emplace_back(buffer, offset, index_buffer_size,
                                   vk::AccessFlagBits2::eIndexRead);
        index_buffer = buffer->Handle();
        buffer_offset = offset;
    } else {
        static std::atomic<u32> num_logged{};
        if (num_logged < 16 && num_logged++ < 16) {
            LOG_WARNING(Render_Vulkan, "A draw has no index buffer: address {:#x}, {} indices",
                        index_address, num_indices);
        }
        const auto* null_buffer = buffer_cache.GetNullInputBuffer();
        index_buffer_size = static_cast<u32>(null_buffer->SizeBytes());
        needs_barrier |= runtime.IsBufferAccessed(null_buffer, 0, index_buffer_size);
        bound_buffers.emplace_back(null_buffer, 0, index_buffer_size,
                                   vk::AccessFlagBits2::eIndexRead);
        index_buffer = null_buffer->Handle();
    }

    const auto cmdbuf = scheduler.CommandBuffer();
    if (instance.IsMaintenance5Supported()) {
        cmdbuf.bindIndexBuffer2KHR(index_buffer, buffer_offset, index_buffer_size, index_type);
    } else {
        cmdbuf.bindIndexBuffer(index_buffer, buffer_offset, index_type);
    }
}

void Rasterizer::ResetBindings(bool is_compute) {
    for (auto& image_id : bound_images) {
        auto& image = texture_cache.GetImage(image_id);
        if (image.binding.is_target || image.binding.is_storage) {
            image.InvalidateSubrects();
        }
        image.binding = {};
    }
    for (const auto [buffer, offset, size, src_access] : bound_buffers) {
        const auto dst_stage = is_compute ? vk::PipelineStageFlagBits2::eComputeShader
                                          : vk::PipelineStageFlagBits2::eAllGraphics;
        runtime.AccessBuffer(buffer, offset, size, dst_stage, src_access);
    }
    bound_images.clear();
    bound_buffers.clear();
    needs_barrier = false;
}

void Rasterizer::BindBuffers(const Shader::Info& stage, Shader::Backend::Bindings& binding,
                             Shader::PushData& push_data) {
    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    const u64 alignment = instance.StorageMinAlignment();
    for (const auto& desc : stage.buffers) {
        const auto src_access =
            vk::AccessFlagBits2::eShaderRead |
            (desc.is_written ? vk::AccessFlagBits2::eShaderWrite : vk::AccessFlagBits2::eNone);
        if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::GdsBuffer) {
                const auto* gds_buf = buffer_cache.GetGdsBuffer();
                buffer_infos.emplace_back(gds_buf->Handle(), 0, gds_buf->SizeBytes());
                needs_barrier |=
                    runtime.IsBufferAccessed(gds_buf, 0, gds_buf->SizeBytes(), desc.is_written);
                bound_buffers.emplace_back(gds_buf, 0, gds_buf->SizeBytes(), src_access);
            } else if (desc.buffer_type == Shader::BufferType::Flatbuf) {
                auto& vk_buffer = buffer_cache.GetStreamBuffer();
                const u32 ubo_size = stage.flattened_ud_buf.size() * sizeof(u32);
                const u64 offset =
                    vk_buffer.Copy(stage.flattened_ud_buf.data(), ubo_size, alignment);
                buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
            } else if (desc.buffer_type == Shader::BufferType::ClipPlanes) {
                // Permutations compiled without enabled planes never read the buffer, so the
                // declared binding is satisfied with a null descriptor instead of a copy.
                if (oberon->regs.clipper_control.user_clip_plane_enable == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else {
                    auto& vk_buffer = buffer_cache.GetStreamBuffer();
                    std::array<float, AmdGpu::NUM_CLIP_PLANES * 4> planes{};
                    for (u32 i = 0; i < AmdGpu::NUM_CLIP_PLANES; ++i) {
                        const auto& plane = oberon->regs.clip_user_data[i];
                        planes[i * 4 + 0] = std::bit_cast<float>(plane.data_x);
                        planes[i * 4 + 1] = std::bit_cast<float>(plane.data_y);
                        planes[i * 4 + 2] = std::bit_cast<float>(plane.data_z);
                        planes[i * 4 + 3] = std::bit_cast<float>(plane.data_w);
                    }
                    const u32 ubo_size = static_cast<u32>(sizeof(planes));
                    const u64 offset = vk_buffer.Copy(planes.data(), ubo_size, alignment);
                    buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
                }
            } else if (desc.buffer_type == Shader::BufferType::BdaPagetable) {
                const auto* bda_buffer = buffer_cache.GetBdaPageTableBuffer();
                // Some devices can't bind all of it. The pages past the end are missing then.
                buffer_infos.emplace_back(
                    bda_buffer->Handle(), 0,
                    std::min<u64>(bda_buffer->SizeBytes(), instance.StorageBufferMaxSize()));
            } else if (desc.buffer_type == Shader::BufferType::FaultBuffer) {
                const auto* fault_buffer = buffer_cache.GetFaultBuffer();
                buffer_infos.emplace_back(fault_buffer->Handle(), 0, fault_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::IndexBuffer) {
                BindMeshIndexBuffer(push_data);
            } else if (desc.buffer_type == Shader::BufferType::OrderedCountUtility) {
                auto& ordered_count_buffer = buffer_cache.GetStreamBuffer();
                const u32 scratch_size = OrderedCount::UtilityBufferSize;
                const auto [data, offset] = ordered_count_buffer.Map(scratch_size, alignment);
                std::memset(data, 0, scratch_size);
                ordered_count_buffer.Commit();
                buffer_infos.emplace_back(ordered_count_buffer.Handle(), offset, scratch_size);
            } else {
                UNREACHABLE_MSG("Unexpected buffer type {}", u32(desc.buffer_type));
            }
        } else {
            const auto vsharp = desc.GetSharp(stage);
            const u64 size =
                vsharp.base_address != 0 ? MappedSize(vsharp.base_address, vsharp.GetSize()) : 0;
            if (size == 0) {
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else {
                if (size != vsharp.GetSize()) {
                    LOG_DEBUG(Render, "Clamped size from {} to {} for stage {:#x}",
                              vsharp.GetSize(), size, stage.pgm_hash);
                }
                VideoCore::ObtainBufferFlags flags = {};
                if (desc.is_written) {
                    flags |= VideoCore::ObtainBufferFlags::IsWritten;
                }
                if (desc.is_formatted) {
                    flags |= VideoCore::ObtainBufferFlags::IsTexelBuffer;
                }
                const auto [buffer, offset] =
                    buffer_cache.ObtainBuffer(vsharp.base_address, size, flags);
                const u64 offset_aligned = Common::AlignDown(offset, alignment);
                const u64 adjust = offset - offset_aligned;
                if (adjust % 4 != 0) {
                    LOG_WARNING(Render_Vulkan, "Buffer binding in shader {:#x} isn't dword aligned",
                                stage.pgm_hash);
                }
                push_data.AddOffset(binding.buffer, adjust);
                buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
                bound_buffers.emplace_back(buffer, offset, size, src_access);
                if (desc.is_written) {
                    // Raw storage-buffer writes can also make an aliased cached image stale.
                    texture_cache.InvalidateMemoryFromGPU(vsharp.base_address, size);
                }
                needs_barrier |= runtime.IsBufferAccessed(buffer, offset, size, desc.is_written);
            }
        }

        auto& set_write = set_writes[set_write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eStorageBuffer;
        set_write.pBufferInfo = &buffer_infos.back();
        ++binding.buffer;
    }
}

void Rasterizer::PrepareTextures(const Shader::Info& stage, Shader::Backend::Bindings& binding,
                                 u32& num_images) {
    auto& stage_writes = stage_image_writes.emplace_back(StageImageWrites{
        .first_image_binding = num_images,
        .first_set_write = set_write_index,
        .num_set_writes = static_cast<u32>(stage.images.size()),
    });
    set_write_index += stage_writes.num_set_writes;

    // To emulate storing to explicit mip levels, build a descriptor array with each mip level.
    const auto write_image_descriptor = [&](u32 image_idx, u32 array_size, bool is_storage) {
        auto& set_write = set_writes[stage_writes.first_set_write + image_idx];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = array_size;
        set_write.descriptorType =
            is_storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eSampledImage;
        binding.unified += array_size;
    };

    for (u32 image_idx = 0; image_idx < stage.images.size(); ++image_idx) {
        const auto& image_desc = stage.images[image_idx];
        const auto tsharp = image_desc.GetSharp(stage);
        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid) {
            image_bindings[num_images++].image_id = {};
            write_image_descriptor(image_idx, 1, image_desc.is_written);
            continue;
        }

        if (!memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !magic_enum::enum_contains(data_fmt) || !magic_enum::enum_contains(num_fmt)) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid T# address={:#x}, width={}, "
                        "data_format={}, num_format={}",
                        tsharp.Address(), tsharp.Width() + 1, static_cast<u32>(data_fmt),
                        static_cast<u32>(num_fmt));
            image_bindings[num_images++].image_id = {};
            write_image_descriptor(image_idx, 1, image_desc.is_written);
            continue;
        }

        if (!OberonToVK::HasSurfaceFormat(data_fmt, num_fmt)) {
            static std::atomic<u32> num_logged{};
            if (num_logged < 16 && num_logged++ < 16) {
                std::array<u32, 8> words;
                static_assert(sizeof(words) == sizeof(tsharp));
                std::memcpy(words.data(), &tsharp, sizeof(words));
                LOG_ERROR(Render_Vulkan,
                          "Image {} of {} shader {:#x} has a format that isn't supported, {} {}: "
                          "it's left out. Its descriptor: {:08x}, user data: {:08x}",
                          image_idx, stage.hw_stage, stage.pgm_hash, static_cast<u32>(data_fmt),
                          static_cast<u32>(num_fmt), fmt::join(words, " "),
                          fmt::join(stage.user_data, " "));
            }
            image_bindings[num_images++].image_id = {};
            write_image_descriptor(image_idx, 1, image_desc.is_written);
            continue;
        }

        const Shader::MipStorageFallbackMode mip_fallback_mode = image_desc.mip_fallback_mode;
        const u32 num_bindings = image_desc.NumBindings(stage);

        for (auto i = 0; i < num_bindings; i++) {
            auto& [image_id, desc] = image_bindings[num_images++];
            std::construct_at(&desc, tsharp, image_desc);

            if (mip_fallback_mode == Shader::MipStorageFallbackMode::ConstantIndex) {
                ASSERT(num_bindings == 1);
                desc.view_info.range.base.level += image_desc.constant_mip_index;
                desc.view_info.range.extent.levels = 1;
            } else if (mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex) {
                desc.view_info.range.base.level += i;
                desc.view_info.range.extent.levels = 1;
            }

            image_id = texture_cache.FindImage(desc);
            auto* image = &texture_cache.GetImage(image_id);
            if (auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
                // If this image has an associated depth image, it's a stencil attachment.
                // Redirect the access to the actual depth-stencil buffer.
                image_id = depth_image_id;
                image = &texture_cache.GetImage(image_id);
            }
            if (desc.IsSubrectTexture(image->info)) {
                continue;
            }
            if (image->binding.is_bound) {
                // The image is already bound. In case if it is about to be used as storage we
                // need to force general layout on it.
                image->binding.force_general |= image_desc.is_written;
            }
            image->binding.is_bound = 1u;
        }

        write_image_descriptor(image_idx, num_bindings, image_desc.is_written);
    }

    for (const auto& sampler : stage.samplers) {
        auto ssharp = sampler.GetSharp(stage);
        if (ssharp.border_color_type.Value() == AmdGpu::BorderColor::Custom &&
            oberon->regs.ta_bc_base.Address() == 0) {
            LOG_DEBUG(Render_Vulkan,
                      "Rejecting invalid S# max_aniso={}, filter_mode={}, mip_filter={}, "
                      "border_color_type={}, border_color_base={:#x}",
                      static_cast<u32>(ssharp.max_aniso.Value()),
                      static_cast<u32>(ssharp.filter_mode.Value()),
                      static_cast<u32>(ssharp.mip_filter.Value()),
                      static_cast<u32>(ssharp.border_color_type.Value()),
                      oberon->regs.ta_bc_base.Address());
            ssharp = AmdGpu::Sampler{};
        }
        const auto vk_sampler =
            texture_cache.GetSampler(ssharp, oberon->regs.ta_bc_base, sampler.is_depth);
        image_infos.emplace_back(vk_sampler, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        auto& set_write = set_writes[set_write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eSampler;
        set_write.pImageInfo = &image_infos.back();
    }
}

void Rasterizer::BindTextures(u32 num_images) {
    const u32 first_image_info = image_infos.size();

    for (u32 i = 0; i < num_images; ++i) {
        auto& [image_id, desc] = image_bindings[i];
        if (!image_id) {
            continue;
        }
        auto& image = texture_cache.GetImage(image_id);
        if (!image.IsRegistered()) {
            image.binding = {};
            image_id = texture_cache.FindImage(desc);
        }
        ApplyDccClear(image_id, desc);
        ApplyStencilFill(image_id);
    }

    for (u32 i = 0; i < num_images; ++i) {
        auto& [image_id, desc] = image_bindings[i];
        if (!image_id) {
            continue;
        }
        auto& image = texture_cache.GetImage(image_id);
        if (desc.IsSubrectTexture(image.info)) {
            texture_cache.UpdateImage(image_id);
            runtime.RefreshSubrect(image, desc.info);
        }
    }

    for (u32 i = 0; i < num_images; ++i) {
        auto& [image_id, desc] = image_bindings[i];
        bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        if (!image_id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        } else {
            bound_images.emplace_back(image_id);

            auto& image = texture_cache.GetImage(image_id);
            DEBUG_ASSERT(image.IsRegistered());

            if (desc.IsSubrectTexture(image.info)) {
                auto& backing = image.FindBacking({desc.info.size.width, desc.info.size.height, 1},
                                                  desc.info.num_samples);
                ASSERT(backing.subrect_valid);
                auto& view = image.FindView(desc.view_info, backing);
                needs_barrier |= runtime.Transit(
                    &image, &backing, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead);
                image_infos.emplace_back(VK_NULL_HANDLE, *view.image_view,
                                         vk::ImageLayout::eShaderReadOnlyOptimal);
                continue;
            }
            auto& image_view = texture_cache.FindTexture(image_id, desc);
            image.binding.is_storage |= is_storage;
            const auto binding = image.binding;

            // The image is either bound as storage in a separate descriptor or bound as render
            // target in feedback loop. Depth images are excluded because they can't be bound as
            // storage and feedback loop doesn't make sense for them
            if ((binding.force_general || binding.is_target) && !image.info.props.is_depth) {
                if (instance.IsAttachmentFeedbackLoopLayoutSupported() && image.binding.is_target) {
                    needs_barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT,
                        vk::PipelineStageFlagBits2::eAllGraphics, vk::AccessFlagBits2::eShaderRead);
                } else {
                    needs_barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                        desc.view_info.range);
                }
            } else {
                if (is_storage) {
                    needs_barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                        desc.view_info.range);
                } else {
                    const auto new_layout = image.info.props.is_depth
                                                ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                                : vk::ImageLayout::eShaderReadOnlyOptimal;
                    needs_barrier |= runtime.Transit(
                        &image, new_layout, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead, desc.view_info.range);
                }
            }
            image.usage.storage |= is_storage;
            image.usage.texture |= !is_storage;

            image_infos.emplace_back(VK_NULL_HANDLE, *image_view.image_view,
                                     image.backing->state.layout);
        }
    }

    for (const auto& stage_writes : stage_image_writes) {
        u32 image_binding_idx = stage_writes.first_image_binding;
        for (u32 i = 0; i < stage_writes.num_set_writes; ++i) {
            auto& set_write = set_writes[stage_writes.first_set_write + i];
            set_write.pImageInfo = &image_infos[first_image_info + image_binding_idx];
            image_binding_idx += set_write.descriptorCount;
        }
    }
}

RenderState Rasterizer::BeginRendering(const GraphicsPipeline* pipeline) {
    attachment_feedback_loop = false;
    const auto& regs = oberon->regs;
    const auto& key = pipeline->GetGraphicsKey();
    RenderState state;
    state.width = instance.GetMaxFramebufferWidth();
    state.height = instance.GetMaxFramebufferHeight();
    state.num_layers = std::numeric_limits<u16>::max();
    state.num_color_attachments = std::bit_width(key.mrt_mask);
    bool has_attachment = false;
    for (auto cb = 0u; cb < state.num_color_attachments; ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        if (!image_id) {
            state.color_attachments[cb] = {};
            continue;
        }
        has_attachment = true;
        auto* image = &texture_cache.GetImage(image_id);
        if (!image->IsRegistered()) {
            image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
            image = &texture_cache.GetImage(image_id);
        }
        texture_cache.UpdateImage(image_id);
        runtime.SetBackingSamples(image, key.color_samples[cb]);
        ApplyDccClear(image_id, desc);
        const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
        const auto slice = image_view.info.range.base.layer;
        const auto mip = image_view.info.range.base.level;

        const auto col_buf = regs.GetColorBuffer(cb);
        const bool is_clear = texture_cache.IsMetaCleared(col_buf.CmaskAddress(), slice);
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);

        if (image->binding.is_bound) {
            ASSERT_MSG(!image->binding.force_general,
                       "Having image both as storage and render target is unsupported");
            runtime.FlushBarriers();
            needs_barrier |=
                runtime.Transit(image,
                                instance.IsAttachmentFeedbackLoopLayoutSupported()
                                    ? vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT
                                    : vk::ImageLayout::eGeneral,
                                vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                vk::AccessFlagBits2::eColorAttachmentWrite |
                                    vk::AccessFlagBits2::eColorAttachmentRead);
            attachment_feedback_loop = true;
        } else {
            needs_barrier |= runtime.Transit(image, vk::ImageLayout::eColorAttachmentOptimal,
                                             vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                             vk::AccessFlagBits2::eColorAttachmentWrite |
                                                 vk::AccessFlagBits2::eColorAttachmentRead,
                                             desc.view_info.range);
        }

        state.width = std::min<u32>(state.width, std::max(image->info.size.width >> mip, 1u));
        state.height = std::min<u32>(state.height, std::max(image->info.size.height >> mip, 1u));
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        const auto clear_value =
            is_clear ? OberonToVK::ColorBufferClearValue(col_buf) : vk::ClearValue{};
        auto& attachment = state.color_attachments[cb];
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = image->backing->state.layout;
        attachment.clear_value = clear_value.color.uint32;
        attachment.is_clear = is_clear;

        image->usage.render_target = 1u;
    }
    for (u32 cb = state.num_color_attachments; cb < state.color_attachments.size(); ++cb) {
        state.color_attachments[cb] = {};
    }

    if (auto image_id = db_desc.image_id; image_id) {
        has_attachment = true;
        auto& desc = db_desc.desc;
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& image_view = texture_cache.FindDepthTarget(image_id, desc);
        ApplyStencilFill(image_id);
        auto& image = texture_cache.GetImage(image_id);

        const auto slice = image_view.info.range.base.layer;
        const bool is_depth_clear =
            (regs.depth_render_control.depth_clear_enable && regs.depth_control.depth_enable &&
             regs.depth_control.depth_write_enable) ||
            texture_cache.IsMetaCleared(htile_address, slice);
        const bool is_stencil_clear = regs.depth_render_control.stencil_clear_enable;
        texture_cache.TouchMeta(htile_address, slice, false);
        ASSERT(desc.view_info.range.extent.levels == 1 && image.IsRegistered());

        const bool has_stencil = image.info.props.has_stencil;
        // Stencil writes can be enabled while depth writes are off.
        const bool stencil_write =
            has_stencil && regs.depth_control.stencil_enable && !desc.view_info.is_storage;
        const auto new_layout = desc.view_info.is_storage
                                    ? has_stencil ? vk::ImageLayout::eDepthStencilAttachmentOptimal
                                                  : vk::ImageLayout::eDepthAttachmentOptimal
                                : stencil_write
                                    ? vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal
                                : has_stencil ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                              : vk::ImageLayout::eDepthReadOnlyOptimal;
        needs_barrier |= runtime.Transit(&image, new_layout,
                                         vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                             vk::PipelineStageFlagBits2::eLateFragmentTests,
                                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                                             vk::AccessFlagBits2::eDepthStencilAttachmentRead,
                                         desc.view_info.range);

        state.width = std::min<u32>(state.width, image.info.size.width);
        state.height = std::min<u32>(state.height, image.info.size.height);
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        auto& attachment = state.depth_stencil_attachment;
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = image.backing->state.layout;
        attachment.clear_value = {};
        attachment.is_clear = 0;

        if (regs.GetDepthBuffer().DepthValid()) {
            attachment.clear_value[0] = is_depth_clear ? std::bit_cast<u32>(regs.depth_clear) : 0u;
            attachment.has_depth = true;
            attachment.depth_clear = is_depth_clear;
        }
        if (regs.GetDepthBuffer().StencilValid()) {
            attachment.clear_value[1] = is_stencil_clear ? regs.stencil_clear : 0u;
            attachment.has_stencil = true;
            attachment.stencil_clear = is_stencil_clear;
        }

        image.usage.depth_target = true;
    } else {
        state.depth_stencil_attachment = {};
    }

    // Without attachments the area stays at the max framebuffer size. Draws cannot pass the
    // scissors, so bound it by them.
    if (!has_attachment) {
        state.num_layers = 1;
        const AmdGpu::Scissor scissor = regs.GetCombinedScissor();
        if (scissor.bottom_right_x > 0 && scissor.bottom_right_y > 0) {
            state.width = std::min<u32>(state.width, scissor.bottom_right_x);
            state.height = std::min<u32>(state.height, scissor.bottom_right_y);
        }
    }

    return state;
}

void Rasterizer::Resolve() {
    const auto& mrt0_hint = oberon->last_cb_extent[0];
    const auto& mrt1_hint = oberon->last_cb_extent[1];
    VideoCore::TextureCache::ImageDesc mrt0_desc{oberon->regs.GetColorBuffer(0), mrt0_hint};
    VideoCore::TextureCache::ImageDesc mrt1_desc{oberon->regs.GetColorBuffer(1), mrt1_hint};
    auto& mrt0_image = texture_cache.GetImage(texture_cache.FindImage(mrt0_desc, true));
    auto& mrt1_image = texture_cache.GetImage(texture_cache.FindImage(mrt1_desc, true));

    ScopeMarkerBegin(fmt::format("Resolve:MRT0={:#x}:MRT1={:#x}",
                                 oberon->regs.GetColorBuffer(0).Address(),
                                 oberon->regs.GetColorBuffer(1).Address()));
    runtime.ResolveImage(&mrt0_image, &mrt1_image, mrt0_desc.view_info.range,
                         mrt1_desc.view_info.range);
    ScopeMarkerEnd();
}

void Rasterizer::DepthStencilCopy(bool is_depth, bool is_stencil) {
    auto& regs = oberon->regs;

    auto read_desc = VideoCore::TextureCache::ImageDesc(
        regs.GetDepthBuffer(), regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), oberon->last_db_extent, false);
    auto write_desc = VideoCore::TextureCache::ImageDesc(
        regs.GetDepthBuffer(), regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), oberon->last_db_extent, true);

    auto& read_image = texture_cache.GetImage(texture_cache.FindImage(read_desc));
    const auto write_id = texture_cache.FindImage(write_desc);
    auto& write_image = texture_cache.GetImage(write_id);
    // The copy destination is never bound as a target, so its stencil plane is linked here.
    texture_cache.AssociateStencil(write_id, write_desc.info);

    VideoCore::SubresourceRange sub_range;
    sub_range.base.layer = oberon->regs.depth_view.slice_start;
    sub_range.extent.layers = oberon->regs.depth_view.NumSlices() - sub_range.base.layer;

    ScopeMarkerBegin(fmt::format(
        "DepthStencilCopy:DR={:#x}:SR={:#x}:DW={:#x}:SW={:#x}",
        regs.GetDepthBuffer().DepthAddress(), regs.GetDepthBuffer().StencilAddress(),
        regs.GetDepthBuffer().DepthWriteAddress(), regs.GetDepthBuffer().StencilWriteAddress()));

    runtime.CopyDepthStencil(&read_image, &write_image, sub_range);

    ScopeMarkerEnd();
}

void Rasterizer::FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds) {
    ASSERT_MSG(address % 4 == 0 && num_bytes % 4 == 0,
               "FillBuffer address and size must be a multiple of 4 bytes");
    if (!is_gds) {
        texture_cache.ClearMeta(address);
        RecordFill(address, num_bytes, value);
        if (!buffer_cache.IsRegionGpuModified(address, num_bytes)) {
            u32* buffer = std::bit_cast<u32*>(address);
            std::fill(buffer, buffer + (num_bytes / sizeof(u32)), value);
            return;
        }
    }
    const auto [buffer, offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (is_gds) {
            return {buffer_cache.GetGdsBuffer(), address};
        }
        return buffer_cache.ObtainBuffer(address, num_bytes,
                                         VideoCore::ObtainBufferFlags::IsWritten);
    }();
    runtime.FillBuffer(buffer, offset, num_bytes, value);
}

void Rasterizer::CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds) {
    if (!dst_gds && !buffer_cache.IsRegionGpuModified(dst, num_bytes)) {
        if (!src_gds && !buffer_cache.IsRegionGpuModified(src, num_bytes) &&
            !texture_cache.FindImageFromRange(src, num_bytes)) {
            // Both buffers were not transferred to GPU yet. Can safely copy in host memory.
            std::memcpy(std::bit_cast<void*>(dst), std::bit_cast<void*>(src), num_bytes);
            return;
        }
    }
    texture_cache.InvalidateMemoryFromGPU(dst, num_bytes);
    const auto* gds_buffer = buffer_cache.GetGdsBuffer();
    const auto [src_buffer, src_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (src_gds) {
            return {gds_buffer, src};
        }
        return buffer_cache.ObtainBuffer(src, num_bytes,
                                         VideoCore::ObtainBufferFlags::IsTexelBuffer);
    }();
    const auto [dst_buffer, dst_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (dst_gds) {
            return {gds_buffer, dst};
        }
        return buffer_cache.ObtainBuffer(dst, num_bytes,
                                         VideoCore::ObtainBufferFlags::IsWritten |
                                             VideoCore::ObtainBufferFlags::IsTexelBuffer);
    }();
    const vk::BufferCopy copy = {
        .srcOffset = src_offset,
        .dstOffset = dst_offset,
        .size = num_bytes,
    };
    runtime.CopyBuffer(src_buffer, dst_buffer, std::span{&copy, 1});
    if (!dst_gds) {
        buffer_cache.AddCopy(dst, num_bytes);
    }
}

void Rasterizer::DownloadCopies() {
    buffer_cache.DownloadCopies();
}

u32 Rasterizer::ReadDataFromGds(u32 gds_offset) {
    auto* gds_buf = buffer_cache.GetGdsBuffer();
    u32 value;
    std::memcpy(&value, gds_buf->mapped_data.data() + gds_offset, sizeof(u32));
    return value;
}

bool Rasterizer::InvalidateMemory(VAddr addr, u64 size, bool assume_locks) {
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    buffer_cache.InvalidateMemory(addr, size, assume_locks);
    texture_cache.InvalidateMemory(addr, size);
    return true;
}

bool Rasterizer::ReadMemory(VAddr addr, u64 size, bool assume_locks) {
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    buffer_cache.ReadMemory(addr, size, false, false, assume_locks);
    return true;
}

bool Rasterizer::IsMapped(VAddr addr, u64 size) {
    if (size == 0) {
        // There is no memory, so not mapped.
        return false;
    }
    if (static_cast<u64>(addr) > std::numeric_limits<u64>::max() - size) {
        // Memory range wrapped the address space, cannot be mapped.
        return false;
    }
    const auto range = decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);

    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    return boost::icl::contains(mapped_ranges, range);
}

u64 Rasterizer::MappedSize(VAddr addr, u64 size) {
    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    const auto it = mapped_ranges.find(addr);
    if (it == mapped_ranges.end()) {
        return 0;
    }
    return std::min<u64>(size, it->upper() - addr);
}

void Rasterizer::MapMemory(VAddr addr, u64 size) {
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges += decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::RegisterMemory(VAddr addr, u64 size) {
    page_manager.OnGpuMap(addr, size);
}

void Rasterizer::UnmapMemory(VAddr addr, u64 size) {
    buffer_cache.InvalidateMemory(addr, size);
    oberon->SendCommand<true>([this, addr, size] { texture_cache.UnmapMemory(addr, size); });
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges -= decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::UpdateDynamicState(const GraphicsPipeline* pipeline, const bool is_indexed) const {
    UpdateViewportScissorState();
    UpdateDepthStencilState();
    UpdatePrimitiveState(pipeline, is_indexed);
    UpdateRasterizationState();
    UpdateColorBlendingState(pipeline);

    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.Commit(instance, scheduler.CommandBuffer());
}

void Rasterizer::UpdateViewportScissorState() const {
    const auto& regs = oberon->regs;

    const AmdGpu::Scissor scsr = regs.GetCombinedScissor();

    boost::container::static_vector<vk::Viewport, AmdGpu::NUM_VIEWPORTS> viewports;
    boost::container::static_vector<vk::Rect2D, AmdGpu::NUM_VIEWPORTS> scissors;

    if (regs.polygon_control.enable_window_offset &&
        (regs.window_offset.window_x_offset != 0 || regs.window_offset.window_y_offset != 0)) {
        LOG_ERROR(Render_Vulkan,
                  "PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE support is not yet implemented.");
    }

    const auto& vp_ctl = regs.viewport_control;
    for (u32 i = 0; i < AmdGpu::NUM_VIEWPORTS; i++) {
        const auto& vp = regs.viewports[i];
        const auto& vp_d = regs.viewport_depths[i];
        if (vp.xscale == 0) {
            continue;
        }

        const auto zoffset = vp_ctl.zoffset_enable ? vp.zoffset : 0.f;
        const auto zscale = vp_ctl.zscale_enable ? vp.zscale : 1.f;

        vk::Viewport viewport{};

        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_pipeline_graphics.c#L688-689
        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_cmd_buffer.c#L3103-3109
        // When the clip space is ranged [-1...1], the zoffset is centered.
        // By reversing the above viewport calculations, we get the following:
        if (regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW) {
            viewport.minDepth = zoffset - zscale;
            viewport.maxDepth = zoffset + zscale;
        } else {
            viewport.minDepth = zoffset;
            viewport.maxDepth = zoffset + zscale;
        }

        if (!instance.IsDepthRangeUnrestrictedSupported()) {
            // Unrestricted depth range not supported by device. Restrict to valid range.
            viewport.minDepth = std::max(viewport.minDepth, 0.f);
            viewport.maxDepth = std::min(viewport.maxDepth, 1.f);
        }

        if (regs.IsClipDisabled()) {
            // In case if clipping is disabled we patch the shader to convert vertex position
            // from screen space coordinates to NDC by defining a render space as full hardware
            // window range [0..16383, 0..16383] and setting the viewport to its size.
            viewport.x = 0.f;
            viewport.y = 0.f;
            viewport.width = float(std::min<u32>(instance.GetMaxViewportWidth(), 16_KB));
            viewport.height = float(std::min<u32>(instance.GetMaxViewportHeight(), 16_KB));
        } else {
            const auto xoffset = vp_ctl.xoffset_enable ? vp.xoffset : 0.f;
            const auto xscale = vp_ctl.xscale_enable ? vp.xscale : 1.f;
            const auto yoffset = vp_ctl.yoffset_enable ? vp.yoffset : 0.f;
            const auto yscale = vp_ctl.yscale_enable ? vp.yscale : 1.f;

            viewport.x = xoffset - xscale;
            viewport.y = yoffset - yscale;
            viewport.width = xscale * 2.0f;
            viewport.height = yscale * 2.0f;
        }

        viewports.push_back(viewport);

        auto vp_scsr = scsr;
        if (regs.mode_control.vport_scissor_enable) {
            vp_scsr.top_left_x =
                std::max(vp_scsr.top_left_x, s16(regs.viewport_scissors[i].top_left_x));
            vp_scsr.top_left_y =
                std::max(vp_scsr.top_left_y, s16(regs.viewport_scissors[i].top_left_y));
            vp_scsr.bottom_right_x =
                std::min(vp_scsr.bottom_right_x, s16(regs.viewport_scissors[i].bottom_right_x));
            vp_scsr.bottom_right_y =
                std::min(vp_scsr.bottom_right_y, s16(regs.viewport_scissors[i].bottom_right_y));
        }
        scissors.push_back({
            .offset = {vp_scsr.top_left_x, vp_scsr.top_left_y},
            .extent = {vp_scsr.GetWidth(), vp_scsr.GetHeight()},
        });
    }

    if (viewports.empty()) {
        // Vulkan requires providing at least one viewport.
        constexpr vk::Viewport empty_viewport = {
            .x = -1.0f,
            .y = -1.0f,
            .width = 1.0f,
            .height = 1.0f,
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        constexpr vk::Rect2D empty_scissor = {
            .offset = {0, 0},
            .extent = {1, 1},
        };
        viewports.push_back(empty_viewport);
        scissors.push_back(empty_scissor);
    }

    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetViewports(viewports);
    dynamic_state.SetScissors(scissors);
}

void Rasterizer::UpdateDepthStencilState() const {
    const auto& regs = oberon->regs;
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto depth_test_enabled =
        regs.depth_control.depth_enable && regs.GetDepthBuffer().DepthValid();
    dynamic_state.SetDepthTestEnabled(depth_test_enabled);
    if (depth_test_enabled) {
        dynamic_state.SetDepthWriteEnabled(regs.depth_control.depth_write_enable &&
                                           !regs.depth_render_control.depth_clear_enable);
        dynamic_state.SetDepthCompareOp(OberonToVK::CompareOp(regs.depth_control.depth_func));
    }

    const auto depth_bounds_test_enabled = regs.depth_control.depth_bounds_enable;
    dynamic_state.SetDepthBoundsTestEnabled(depth_bounds_test_enabled);
    if (depth_bounds_test_enabled) {
        dynamic_state.SetDepthBounds(regs.depth_bounds_min, regs.depth_bounds_max);
    }

    const auto depth_bias_enabled = regs.polygon_control.NeedsBias();
    dynamic_state.SetDepthBiasEnabled(depth_bias_enabled);
    if (depth_bias_enabled) {
        const bool front = regs.polygon_control.enable_polygon_offset_front;
        dynamic_state.SetDepthBias(
            front ? regs.poly_offset.front_offset : regs.poly_offset.back_offset,
            regs.poly_offset.depth_bias,
            (front ? regs.poly_offset.front_scale : regs.poly_offset.back_scale) / 16.f);
    }

    const auto stencil_test_enabled =
        regs.depth_control.stencil_enable && regs.GetDepthBuffer().StencilValid();
    dynamic_state.SetStencilTestEnabled(stencil_test_enabled);
    if (stencil_test_enabled) {
        const StencilOps front_ops{
            .fail_op = OberonToVK::StencilOp(regs.stencil_control.stencil_fail_front),
            .pass_op = OberonToVK::StencilOp(regs.stencil_control.stencil_zpass_front),
            .depth_fail_op = OberonToVK::StencilOp(regs.stencil_control.stencil_zfail_front),
            .compare_op = OberonToVK::CompareOp(regs.depth_control.stencil_ref_func),
        };
        const StencilOps back_ops = regs.depth_control.backface_enable ? StencilOps{
            .fail_op = OberonToVK::StencilOp(regs.stencil_control.stencil_fail_back),
            .pass_op = OberonToVK::StencilOp(regs.stencil_control.stencil_zpass_back),
            .depth_fail_op = OberonToVK::StencilOp(regs.stencil_control.stencil_zfail_back),
            .compare_op = OberonToVK::CompareOp(regs.depth_control.stencil_bf_func),
        } : front_ops;
        dynamic_state.SetStencilOps(front_ops, back_ops);

        const bool stencil_clear = regs.depth_render_control.stencil_clear_enable;
        const auto front = regs.stencil_ref_front;
        const auto back =
            regs.depth_control.backface_enable ? regs.stencil_ref_back : regs.stencil_ref_front;
        // GCN REPLACE_OP writes DB_STENCILREFMASK.STENCILOPVAL, so a face whose stencil ops
        // include ReplaceOp takes its Vulkan reference from op_val.
        const auto& sc = regs.stencil_control;
        const auto uses_op_val = [](AmdGpu::StencilFunc fail, AmdGpu::StencilFunc zpass,
                                    AmdGpu::StencilFunc zfail) {
            return fail == AmdGpu::StencilFunc::ReplaceOp ||
                   zpass == AmdGpu::StencilFunc::ReplaceOp ||
                   zfail == AmdGpu::StencilFunc::ReplaceOp;
        };
        const bool front_op =
            uses_op_val(sc.stencil_fail_front, sc.stencil_zpass_front, sc.stencil_zfail_front);
        const bool back_op =
            regs.depth_control.backface_enable
                ? uses_op_val(sc.stencil_fail_back, sc.stencil_zpass_back, sc.stencil_zfail_back)
                : front_op;
        const auto ref_conflict = [](AmdGpu::CompareFunc func, const AmdGpu::StencilRefMask& ref) {
            return func != AmdGpu::CompareFunc::Always && func != AmdGpu::CompareFunc::Never &&
                   ref.stencil_test_val != ref.stencil_op_val;
        };
        if ((front_op && ref_conflict(regs.depth_control.stencil_ref_func, front)) ||
            (back_op && regs.depth_control.backface_enable &&
             ref_conflict(regs.depth_control.stencil_bf_func, back))) {
            LOG_WARNING(Render_Vulkan, "Stencil test requires test_val while ReplaceOp requires "
                                       "op_val; the stencil test will use op_val");
        }
        dynamic_state.SetStencilReferences(front_op ? front.stencil_op_val : front.stencil_test_val,
                                           back_op ? back.stencil_op_val : back.stencil_test_val);
        dynamic_state.SetStencilWriteMasks(!stencil_clear ? front.stencil_write_mask : 0U,
                                           !stencil_clear ? back.stencil_write_mask : 0U);
        dynamic_state.SetStencilCompareMasks(front.stencil_mask, back.stencil_mask);
    }
}

void Rasterizer::UpdatePrimitiveState(const GraphicsPipeline* pipeline,
                                      const bool is_indexed) const {
    const auto& regs = oberon->regs;
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto is_list_topology = [](const AmdGpu::PrimitiveType type) {
        const auto topology = OberonToVK::PrimitiveType(type);
        return topology == vk::PrimitiveTopology::ePointList ||
               topology == vk::PrimitiveTopology::eLineList ||
               topology == vk::PrimitiveTopology::eTriangleList ||
               topology == vk::PrimitiveTopology::eLineListWithAdjacency ||
               topology == vk::PrimitiveTopology::eTriangleListWithAdjacency;
    };
    const auto is_patch_list_topology = [](const AmdGpu::PrimitiveType type) {
        // Quad and rect lists are emulated using tessellation.
        return type == AmdGpu::PrimitiveType::PatchPrimitive ||
               type == AmdGpu::PrimitiveType::QuadList || AmdGpu::IsRectList(type);
    };

    const auto prim_restart =
        (regs.enable_primitive_restart & 1) != 0 &&
        (instance.IsListRestartSupported() || !is_list_topology(regs.primitive_type)) &&
        (instance.IsPatchListRestartSupported() || !is_patch_list_topology(regs.primitive_type));
    ASSERT_MSG(!is_indexed || !prim_restart || pipeline->IsMesh() ||
                   regs.primitive_restart_index == 0xFFFF ||
                   regs.primitive_restart_index == 0xFFFFFFFF,
               "Primitive restart index other than -1 is not supported yet");

    // A mesh shader's primitives are triangles, whatever the draw's are.
    const auto cull_mode = pipeline->IsMesh() || OberonToVK::IsPrimitiveCulled(regs.primitive_type)
                               ? OberonToVK::CullMode(regs.polygon_control.CullingMode())
                               : vk::CullModeFlagBits::eNone;
    const auto front_face = OberonToVK::FrontFace(regs.polygon_control.front_face);

    dynamic_state.SetPrimitiveRestartEnabled(prim_restart);
    dynamic_state.SetRasterizerDiscardEnabled(regs.clipper_control.dx_rasterization_kill);
    dynamic_state.SetCullMode(cull_mode);
    dynamic_state.SetFrontFace(front_face);
}

void Rasterizer::UpdateRasterizationState() const {
    const auto& regs = oberon->regs;
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetLineWidth(regs.line_control.Width());
}

void Rasterizer::UpdateColorBlendingState(const GraphicsPipeline* pipeline) const {
    const auto& regs = oberon->regs;
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetBlendConstants(regs.blend_constants);
    dynamic_state.SetColorWriteMasks(pipeline->GetGraphicsKey().write_masks);
    dynamic_state.SetAttachmentFeedbackLoopEnabled(attachment_feedback_loop);
}

void Rasterizer::ScopeMarkerBegin(const std::string_view& str, bool from_guest) {
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopeMarkerEnd(bool from_guest) {
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.endDebugUtilsLabelEXT();
}

void Rasterizer::ScopedMarkerInsert(const std::string_view& str, bool from_guest) {
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                         bool from_guest) {
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
        .color = std::array<f32, 4>(
            {(f32)((color >> 16) & 0xff) / 255.0f, (f32)((color >> 8) & 0xff) / 255.0f,
             (f32)(color & 0xff) / 255.0f, (f32)((color >> 24) & 0xff) / 255.0f})});
}

std::thread::id Rasterizer::GetGpuCommandProcessorThread() {
    return oberon->GetGpuCommandProcessorThread();
}

#ifdef __linux__
u32 Rasterizer::GetGpuCommandProcessorThreadId() {
    return oberon->GetGpuCommandProcessorThreadId();
}
#endif

} // namespace Vulkan
