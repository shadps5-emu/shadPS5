// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's vk_pipeline_cache.cpp: its shader half, MapOutputs,
//               BuildRuntimeInfo, the profile, RefreshGraphicsKey's first pass,
//               RefreshGraphicsStages, CompileModule, GetProgram, GetShaderName and DumpShader. The
//               PS5's vertex shader is the geometry stage's NGG shader, its address in the export
//               stage's registers and its user data from s8. A program's size and hash come from
//               the shader map, as a PS5 program has no header. No pipelines, shader patches,
//               serialization or shader list SPIR-V yet.
//   2026-12-18  shadPS4's graphics pipelines: GetGraphicsPipeline, the descriptor heap and Vulkan
//               pipeline cache, RefreshGraphicsKey's depth, rasterization, blending and sample
//               state and its second pass over the color targets, which are the PS5's, and the
//               vertex fetch the pipelines take, with the vertex formats where the device has no
//               dynamic vertex input. The PS5 has no instance step rates. No compute pipelines or
//               serialization.
//   2026-12-23  shadPS4's compute pipelines: GetComputePipeline and the compute runtime info.
//   2026-12-23  The stages' waves of 32 lanes. A vertex stage that's a geometry shader, which makes
//               primitives of its own, has its draws skipped: it needs a mesh shader.
//   2026-12-24  A geometry shader runs as a mesh shader, or its draws are skipped if it can't.
//   2026-12-24  The dumps go to the game's folder.
//   2026-12-25  A geometry shader of two halves is skipped: the front one jumps to the back one.
//   2026-12-25  A vertex shader that culls its primitives is no geometry shader: it runs as a
//               vertex shader that keeps them.
//   2026-12-26  A shader's two halves are joined into one program.
//   2026-12-26  A compute shader that can't be translated has its dispatches skipped.
//   2026-12-27  So have the ray tracing library's shaders that build its trees.
//   2026-12-30  The shader cache on disk.
//   2026-12-31  Compute shaders that trace rays run, with rays that hit nothing.

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <ranges>

#include "common/hash.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/shader_map.h"
#include "video_core/renderer_vulkan/oberon_to_vk.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_mesh_shader.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan {

using Shader::HwStage;
using Shader::Output;
using Shader::SwStage;

constexpr static auto SpirvVersion1_6 = 0x00010600U;

constexpr static std::array DescriptorHeapSizes = {
    vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer, 512},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampledImage, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 1024},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampler, 1024},
};

// The PS5's NGG shaders have their first user data in s8.
constexpr static u32 NggUserDataSgpr = 8;

static u32 MapOutputs(std::span<Shader::OutputMap, 3> outputs, const AmdGpu::VsOutputControl& ctl) {
    u32 num_outputs = 0;

    if (ctl.vs_out_misc_enable) {
        auto& misc_vec = outputs[num_outputs++];
        misc_vec[0] = ctl.use_vtx_point_size ? Output::PointSize : Output::None;
        misc_vec[1] = ctl.use_vtx_edge_flag
                          ? Output::EdgeFlag
                          : (ctl.use_vtx_gs_cut_flag ? Output::GsCutFlag : Output::None);
        misc_vec[2] =
            ctl.use_vtx_kill_flag
                ? Output::KillFlag
                : (ctl.use_vtx_render_target_idx ? Output::RenderTargetIndex : Output::None);
        misc_vec[3] = ctl.use_vtx_viewport_idx ? Output::ViewportIndex : Output::None;
    }

    if (ctl.vs_out_ccdist0_enable) {
        auto& ccdist0 = outputs[num_outputs++];
        ccdist0[0] = ctl.IsClipDistEnabled(0)
                         ? Output::ClipDist0
                         : (ctl.IsCullDistEnabled(0) ? Output::CullDist0 : Output::None);
        ccdist0[1] = ctl.IsClipDistEnabled(1)
                         ? Output::ClipDist1
                         : (ctl.IsCullDistEnabled(1) ? Output::CullDist1 : Output::None);
        ccdist0[2] = ctl.IsClipDistEnabled(2)
                         ? Output::ClipDist2
                         : (ctl.IsCullDistEnabled(2) ? Output::CullDist2 : Output::None);
        ccdist0[3] = ctl.IsClipDistEnabled(3)
                         ? Output::ClipDist3
                         : (ctl.IsCullDistEnabled(3) ? Output::CullDist3 : Output::None);
    }

    if (ctl.vs_out_ccdist1_enable) {
        auto& ccdist1 = outputs[num_outputs++];
        ccdist1[0] = ctl.IsClipDistEnabled(4)
                         ? Output::ClipDist4
                         : (ctl.IsCullDistEnabled(4) ? Output::CullDist4 : Output::None);
        ccdist1[1] = ctl.IsClipDistEnabled(5)
                         ? Output::ClipDist5
                         : (ctl.IsCullDistEnabled(5) ? Output::CullDist5 : Output::None);
        ccdist1[2] = ctl.IsClipDistEnabled(6)
                         ? Output::ClipDist6
                         : (ctl.IsCullDistEnabled(6) ? Output::CullDist6 : Output::None);
        ccdist1[3] = ctl.IsClipDistEnabled(7)
                         ? Output::ClipDist7
                         : (ctl.IsCullDistEnabled(7) ? Output::CullDist7 : Output::None);
    }

    return num_outputs;
}

// A stage's program and user data, as shadPS4's AmdGpu::GetParams gives them. The program's
// size and hash, and a vertex shader's fetch, come from the shader map.
static std::optional<Shader::ShaderParams> GetParams(VAddr address,
                                                     std::span<const u32, 32> user_data) {
    const auto entry = AmdGpu::ShaderMapFind(address);
    if (!entry) {
        return std::nullopt;
    }
    return Shader::ShaderParams{
        .user_data = user_data,
        .code =
            std::span{reinterpret_cast<const u32*>(address), entry->code_size_bytes / sizeof(u32)},
        .hash = entry->hash,
        .vertex_fetch =
            {
                .attrib_table_ud = entry->attrib_table_ud,
                .buffer_table_ud = entry->buffer_table_ud,
                .input_semantics = entry->input_semantics,
            },
    };
}

const Shader::RuntimeInfo& PipelineCache::BuildRuntimeInfo(HwStage stage, SwStage l_stage) {
    auto& info = runtime_infos[u32(l_stage)];
    const auto& regs = oberon->regs;
    const auto BuildCommon = [&](const auto& program) {
        info.props.fp_denorm_mode32 = program.settings.fp_denorm_mode32;
        info.props.fp_denorm_mode16_64 = program.settings.fp_denorm_mode64;
        info.props.fp_round_mode32 = program.settings.fp_round_mode32;
        info.props.fp_round_mode16_64 = program.settings.fp_round_mode64;
        info.props.num_allocated_vgprs = program.NumVgprs();
        info.props.num_user_data = program.NumUserRegs();
        info.props.num_input_vgprs = program.settings.vgpr_comp_cnt;
        info.props.dx10_clamp = program.settings.dx10_clamp;
    };
    info.Initialize(stage, l_stage);
    switch (stage) {
    case HwStage::Vertex: {
        // The PS5's NGG vertex shader, in the geometry stage's registers.
        BuildCommon(regs.gs_program);
        info.props.num_input_vgprs = regs.gs_program.settings.gs_vgpr_comp_cnt;
        info.props.user_data_sgpr = NggUserDataSgpr;
        info.props.wave32 = regs.stage_enable.gs_w32_en;
        info.hw.vs.ngg = true;
        info.hw.vs.culls = vertices_cull;
        info.hw.vs.mesh = mesh_info;
        info.hw.vs.user_clip_plane_mask = regs.clipper_control.user_clip_plane_enable;
        info.hw.vs.num_outputs = MapOutputs(info.hw.vs.outputs, regs.vs_output_control);
        info.hw.vs.emulate_depth_negative_one_to_one =
            !instance.IsDepthClipControlSupported() &&
            regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW;
        info.hw.vs.clip_disable = regs.IsClipDisabled();
        break;
    }
    case HwStage::Fragment: {
        BuildCommon(regs.ps_program);
        info.props.wave32 = regs.ps_w32_en;
        info.hw.fs.en_flags = regs.ps_input_ena;
        info.hw.fs.addr_flags = regs.ps_input_addr;
        info.hw.fs.num_inputs = regs.num_interp;
        info.hw.fs.front_face_all_bits = regs.barycentric_control.front_face_all_bits;
        info.hw.fs.depth_before_shader = regs.depth_shader_control.depth_before_shader;
        info.hw.fs.num_samples =
            regs.ps_input_addr.sample_coverage_ena && regs.ps_input_ena.sample_coverage_ena
                ? regs.aa_config.NumSamples()
                : 1;
        info.hw.fs.z_export_format = regs.z_export_format;
        u8 stencil_ref_export_enable = regs.depth_shader_control.stencil_op_val_export_enable |
                                       regs.depth_shader_control.stencil_test_val_export_enable;
        info.hw.fs.mrtz_mask = regs.depth_shader_control.z_export_enable |
                               (stencil_ref_export_enable << 1) |
                               (regs.depth_shader_control.mask_export_enable << 2) |
                               (regs.depth_shader_control.coverage_to_mask_enable << 3);
        const u32 sample_bits = (1u << (1u << regs.aa_config.msaa_num_samples)) - 1u;
        std::array<u16, 4> aa_mask;
        for (u32 pixel = 0; pixel < 4; ++pixel) {
            aa_mask[pixel] = regs.aa_mask.pixel[pixel] & sample_bits;
        }
        info.hw.fs.aa_mask_per_pixel =
            !std::ranges::all_of(aa_mask, [&](u16 mask) { return mask == aa_mask[0]; });
        if (info.hw.fs.aa_mask_per_pixel) {
            info.hw.fs.aa_mask = aa_mask;
        }
        const auto mrt0_export_format = regs.color_export_format.GetFormat(0);
        const bool mrt0_alpha = mrt0_export_format >= AmdGpu::ShaderExportFormat::AR_32 &&
                                mrt0_export_format <= AmdGpu::ShaderExportFormat::ABGR_32;
        info.hw.fs.alpha_to_mask_enable =
            regs.alpha_to_mask.enable && !regs.depth_shader_control.alpha_to_mask_disable &&
            mrt0_alpha &&
            (regs.color_shader_mask.GetMask(0) & AmdGpu::ColorBufferMask::ComponentA) != 0;
        info.hw.fs.coverage_to_mask_enable = regs.depth_shader_control.coverage_to_mask_enable;
        if (info.hw.fs.alpha_to_mask_enable || info.hw.fs.coverage_to_mask_enable ||
            regs.depth_shader_control.mask_export_enable) {
            info.hw.fs.msaa_num_samples = regs.aa_config.msaa_num_samples;
        }
        if (regs.depth_shader_control.mask_export_enable) {
            info.hw.fs.mask_export_num_samples = regs.depth_eqaa.mask_export_num_samples;
        }
        if (info.hw.fs.alpha_to_mask_enable || info.hw.fs.coverage_to_mask_enable) {
            info.hw.fs.alpha_to_mask_num_samples =
                std::min<u32>(regs.depth_eqaa.alpha_to_mask_num_samples, 4);
            info.hw.fs.alpha_to_mask_eqaa_disable = regs.depth_eqaa.alpha_to_mask_eqaa_disable;
            u32 offsets = 0;
            for (u32 pixel = 0; pixel < 4; ++pixel) {
                offsets |= regs.alpha_to_mask.Offset(pixel) << (3 * pixel);
            }
            info.hw.fs.alpha_to_mask_offsets = offsets;
            info.hw.fs.mrt0_export_format = mrt0_export_format;
        }
        const auto& cb0_blend = regs.blend_control[0];
        if (cb0_blend.enable) {
            info.hw.fs.dual_source_blending =
                OberonToVK::IsDualSourceBlendFactor(cb0_blend.color_dst_factor) ||
                OberonToVK::IsDualSourceBlendFactor(cb0_blend.color_src_factor);
            if (cb0_blend.separate_alpha_blend) {
                info.hw.fs.dual_source_blending |=
                    OberonToVK::IsDualSourceBlendFactor(cb0_blend.alpha_dst_factor) ||
                    OberonToVK::IsDualSourceBlendFactor(cb0_blend.alpha_src_factor);
            }
        } else {
            info.hw.fs.dual_source_blending = false;
        }
        const auto& ps_inputs = regs.ps_inputs;
        for (u32 i = 0; i < regs.num_interp; i++) {
            info.hw.fs.inputs[i] = {
                .param_index = u16(ps_inputs[i].input_offset),
                .is_default = u16(ps_inputs[i].use_default),
                .is_flat = u16(ps_inputs[i].flat_shade),
                .default_value = u16(ps_inputs[i].default_value),
            };
        }
        for (u32 i = 0; i < Shader::MaxColorBuffers; i++) {
            const auto col_buf = regs.GetColorBuffer(i);
            const auto data_format = col_buf.GetDataFmt();
            const auto num_format = col_buf.GetNumberFmt();
            // Metal seems to have an issue where 8-bit unorm/snorm/sRGB outputs to render target
            // need a bias applied to round correctly; detect and set the flag for that here.
            const auto needs_unorm_fixup = profile.needs_unorm_fixup &&
                                           (num_format == AmdGpu::NumberFormat::Unorm ||
                                            num_format == AmdGpu::NumberFormat::Snorm ||
                                            num_format == AmdGpu::NumberFormat::Srgb) &&
                                           (data_format == AmdGpu::DataFormat::Format8 ||
                                            data_format == AmdGpu::DataFormat::Format8_8 ||
                                            data_format == AmdGpu::DataFormat::Format8_8_8_8);
            info.hw.fs.color_buffers[i] = Shader::PsColorBuffer{
                .swizzle = col_buf.Swizzle().raw,
                .num_class = u16(AmdGpu::GetNumberClass(num_format)),
                .num_conversion = u16(col_buf.GetNumberConversion()),
                .export_format = u16(regs.color_export_format.GetFormat(i)),
                .blend_self_scale =
                    !col_buf.info.blend_bypass && regs.blend_control[i].NeedsSelfScale(),
                .needs_unorm_fixup = needs_unorm_fixup,
            };
        }
        // Lowered user clip planes ride the same emulation path as guest-exported distances, so
        // the fragment side arms whenever the hardware vertex stage lowers them, keeping its input
        // locations in sync with the shifted vertex outputs.
        const bool lowers_user_clip_planes =
            regs.clipper_control.user_clip_plane_enable &&
            !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Geometry));
        info.hw.fs.clip_distance_emulation =
            ((regs.vs_output_control.clip_distance_enable &&
              !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Local))) ||
             lowers_user_clip_planes) &&
            profile.needs_clip_distance_emulation;
        break;
    }
    case HwStage::Compute: {
        const auto& cs_program = regs.cs_program;
        info.props.num_user_data = cs_program.settings.num_user_regs;
        info.props.num_allocated_vgprs = (cs_program.settings.num_vgprs + 1) * 4;
        info.props.fp_denorm_mode32 = cs_program.settings.fp_denorm_mode32;
        info.props.fp_denorm_mode16_64 = cs_program.settings.fp_denorm_mode64;
        info.props.fp_round_mode32 = cs_program.settings.fp_round_mode32;
        info.props.fp_round_mode16_64 = cs_program.settings.fp_round_mode64;
        info.props.dx10_clamp = cs_program.settings.dx10_clamp;
        info.props.wave32 = cs_program.IsWave32();
        info.hw.cs.workgroup_size = {cs_program.num_thread_x.full, cs_program.num_thread_y.full,
                                     cs_program.num_thread_z.full};
        info.hw.cs.tgid_enable = {cs_program.IsTgidEnabled(0), cs_program.IsTgidEnabled(1),
                                  cs_program.IsTgidEnabled(2)};
        info.hw.cs.tg_size_en = cs_program.settings.tg_size_enable;
        info.hw.cs.shared_memory_size = cs_program.SharedMemSize();
        break;
    }
    default:
        break;
    }
    switch (l_stage) {
    case SwStage::Vertex:
        // The PS5 has no instance step rates: its vertex shaders fetch their own inputs.
        info.sw.vs.step_rate_0 = 0;
        info.sw.vs.step_rate_1 = 0;
        info.sw.vs.vertex_sgpr_offset = draw_indirect_params.vertex_sgpr_offset;
        info.sw.vs.instance_sgpr_offset = draw_indirect_params.instance_sgpr_offset;
        info.sw.vs.is_indirect = draw_indirect_params.is_indirect;
        info.sw.vs.tess_emulated_primitive = AmdGpu::IsRectList(regs.primitive_type) ||
                                             regs.primitive_type == AmdGpu::PrimitiveType::QuadList;
        break;
    default:
        break;
    }
    return info;
}

PipelineCache::PipelineCache(const Instance& instance_, Scheduler& scheduler_,
                             AmdGpu::Oberon* oberon_, u32 sparse_page_shift)
    : instance{instance_}, scheduler{scheduler_}, oberon{oberon_},
      desc_heap{instance, scheduler.GetWorkSemaphore(), DescriptorHeapSizes} {
    const auto& vk12_props = instance.GetVk12Properties();
    profile = Shader::Profile{
        .max_viewport_width = instance.GetMaxViewportWidth(),
        .max_viewport_height = instance.GetMaxViewportHeight(),
        .max_shared_memory_size = instance.MaxComputeSharedMemorySize(),
        .supported_spirv = SpirvVersion1_6,
        .subgroup_size = instance.SubgroupSize(),
        .sparse_page_shift = sparse_page_shift,
        .support_int8 = instance.IsShaderInt8Supported(),
        .support_int16 = instance.IsShaderInt16Supported(),
        .support_int64 = instance.IsShaderInt64Supported(),
        .support_float16 = instance.IsShaderFloat16Supported(),
        .support_float64 = instance.IsShaderFloat64Supported(),
        .supports_denorm_behavior_independence =
            vk12_props.denormBehaviorIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .supports_rounding_mode_independence =
            vk12_props.roundingModeIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .support_fp16_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat16),
        .support_fp16_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat16),
        .support_fp16_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat16),
        .support_fp32_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat32),
        .support_fp32_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat32),
        .support_fp32_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat32),
        .support_fp64_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat64),
        .support_fp64_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat64),
        .support_fp64_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat64),
        .support_fp16_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat16),
        .support_fp32_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat32),
        .support_fp64_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat64),
        .supports_image_load_store_lod = instance_.IsImageLoadStoreLodSupported(),
        .supports_native_cube_calc = instance_.IsAmdGcnShaderSupported(),
        .supports_trinary_minmax = instance_.IsAmdShaderTrinaryMinMaxSupported(),
        .supports_buffer_fp32_atomic_min_max =
            instance_.IsShaderAtomicFloatBuffer32MinMaxSupported(),
        .supports_image_fp32_atomic_min_max = instance_.IsShaderAtomicFloatImage32MinMaxSupported(),
        .supports_shared_fp32_atomic_min_max =
            instance_.IsShaderAtomicFloatShared32MinMaxSupported(),
        .supports_buffer_int64_atomics = instance_.IsBufferInt64AtomicsSupported(),
        .supports_shared_int64_atomics = instance_.IsSharedInt64AtomicsSupported(),
        .supports_workgroup_explicit_memory_layout =
            instance_.IsWorkgroupMemoryExplicitLayoutSupported(),
        .supports_amd_shader_explicit_vertex_parameter =
            instance_.IsAmdShaderExplicitVertexParameterSupported(),
        .supports_fragment_shader_barycentric = instance_.IsFragmentShaderBarycentricSupported(),
        .supports_shader_subgroup_clock = instance_.IsShaderSubgroupClockSupported(),
        .needs_manual_interpolation = instance.IsFragmentShaderBarycentricSupported() &&
                                      instance.GetDriverID() == vk::DriverId::eNvidiaProprietary,
        // A wave of 64 lanes is in more than one subgroup, which don't run in step.
        .needs_lds_barriers = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ||
                              instance.GetDriverID() == vk::DriverId::eMesaKosmickrisp ||
                              instance.SubgroupSize() < 64,
        .needs_buffer_offsets = instance.StorageMinAlignment() > 4,
        .needs_unorm_fixup = instance.GetDriverID() == vk::DriverId::eMesaKosmickrisp,
        .needs_clip_distance_emulation = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary,
        .supports_shader_stencil_export = instance_.IsShaderStencilExportSupported(),
        .support_bda = instance_.IsBufferDeviceAddressSupported(),
    };

    auto [cache_result, cache] = instance.GetDevice().createPipelineCacheUnique({});
    ASSERT_MSG(cache_result == vk::Result::eSuccess, "Failed to create pipeline cache: {}",
               vk::to_string(cache_result));
    pipeline_cache = std::move(cache);
    OpenDiskCache();
}

PipelineCache::~PipelineCache() {
    DestroyModules();
}

void PipelineCache::DestroyModules() {
    const auto device = instance.GetDevice();
    for (const auto& [_, program] : program_cache) {
        for (const auto& module : program->modules) {
            device.destroyShaderModule(module.module);
        }
    }
}

const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const DrawIndirectParams params) {
    draw_indirect_params = params;
    if (!RefreshGraphicsKey()) {
        return nullptr;
    }
    const auto [it, is_new] = graphics_pipelines.try_emplace(graphics_key);
    if (is_new) {
        const auto pipeline_hash = std::hash<GraphicsPipelineKey>{}(graphics_key);
        LOG_INFO(Render_Vulkan, "Compiling graphics pipeline {:#x}", pipeline_hash);

        GraphicsPipeline::SerializationSupport sdata{};
        it.value() = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, graphics_key, *pipeline_cache, infos,
            runtime_infos, fetch_shader, modules, sdata, false);
        SaveGraphicsPipeline(sdata);
    }
    return it->second.get();
}

// The shaders of the ray tracing library that sort a scene's triangles and build the tree that rays
// go through. Only shaders that trace rays read the tree, so they're skipped unless ray tracing is
// on.
// TODO: Other versions of the library may have other hashes.
static constexpr std::array<u64, 9> RayTreeBuilders = {
    0x07359F0383CA0961, // the triangles' vertices
    0x2E9433E4F8D41447, // the bounds of indexed triangles
    0xF1BAC35241C314E9, // the bounds of vertices
    0x8B946F6934CDA6D1, // the triangles' sort keys
    0x4725F9F7DE8FB155, // sorts them
    0x96894200BED955DA, // links the tree's nodes
    0x61DA896389C8F65F, // the nodes' bounds, walking up from the leaves
    0x213DFFE426B387DC, // makes nodes of four children out of nodes of two
    0x2D8482F130EB45C7, // copies the triangles
};

const ComputePipeline* PipelineCache::GetComputePipeline() {
    const auto& cs_program = oberon->regs.cs_program;
    const auto params = GetParams(cs_program.Address<VAddr>(), cs_program.user_data);
    if (!params) {
        LOG_ERROR(Render_Vulkan, "No compute shader at {:#x}", cs_program.Address<VAddr>());
        return nullptr;
    }
    const auto [seen, is_new_program] = skipped_compute_programs.try_emplace(params->hash, false);
    if (is_new_program) {
        const bool skips_builder = !EmulatorSettings.IsRayTracingEnabled() &&
                                   std::ranges::contains(RayTreeBuilders, params->hash);
        const std::string_view problem =
            skips_builder ? std::string_view{"it builds a tree for ray tracing, which is off"}
                          : Shader::FindUnsupported(params->code, params->hash);
        if (!problem.empty()) {
            LOG_WARNING(Render_Vulkan, "Compute shader {:#x} can't run, as {}: it's skipped",
                        params->hash, problem);
            seen.value() = true;
        }
    }
    if (seen->second) {
        return nullptr;
    }
    Shader::Backend::Bindings binding{};
    const auto [info, module, hash] =
        GetProgram(HwStage::Compute, SwStage::Compute, *params, binding);
    const ComputePipelineKey key{hash};
    const auto [it, is_new] = compute_pipelines.try_emplace(key);
    if (is_new) {
        LOG_INFO(Render_Vulkan, "Compiling compute pipeline {:#x}",
                 std::hash<ComputePipelineKey>{}(key));
        it.value() = std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile,
                                                       *pipeline_cache, key, *info, module,
                                                       cs_program.IsWave32());
        SaveComputePipeline(key, *info, cs_program.IsWave32());
    }
    return it->second.get();
}

bool PipelineCache::RefreshGraphicsKey() {
    std::memset(&graphics_key, 0, sizeof(GraphicsPipelineKey));
    const auto& regs = oberon->regs;
    auto& key = graphics_key;

    const auto depth_buffer = regs.GetDepthBuffer();
    const bool db_enabled = depth_buffer.DepthValid() || depth_buffer.StencilValid();

    key.z_format = depth_buffer.DepthValid() ? depth_buffer.z_info.format
                                             : AmdGpu::DepthBuffer::ZFormat::Invalid;
    key.stencil_format = depth_buffer.StencilValid() ? depth_buffer.stencil_info.format
                                                     : AmdGpu::DepthBuffer::StencilFormat::Invalid;
    key.depth_clamp_enable = !regs.depth_render_override.disable_viewport_clamp;
    key.depth_clip_enable = regs.clipper_control.ZclipEnable();
    key.clip_space = regs.clipper_control.clip_space;
    key.provoking_vtx_last = regs.polygon_control.provoking_vtx_last;
    key.prim_type = regs.primitive_type;
    key.polygon_mode = regs.polygon_control.PolyMode();
    key.patch_control_points =
        regs.stage_enable.hs_en ? regs.ls_hs_config.hs_input_control_points : 0;
    key.logic_op = regs.color_control.rop3;
    key.depth_samples = db_enabled ? depth_buffer.NumSamples() : 1;
    key.num_samples = key.depth_samples;
    key.sample_mask = 0;
    for (const u16 pixel_mask : regs.aa_mask.pixel) {
        key.sample_mask |= pixel_mask;
    }
    key.cb_shader_mask = regs.color_shader_mask;

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;

    // First pass to fill render target information needed by shader recompiler
    for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
        const auto col_buf = regs.GetColorBuffer(cb);
        if (!col_buf ||
            !(regs.color_target_mask.GetMask(cb) & regs.color_shader_mask.GetMask(cb))) {
            // No attachment bound or writing to it is disabled.
            continue;
        }

        // Fill color target information
        key.color_buffers[cb] = ColorBuffer{
            .data_format = u16(col_buf.GetDataFmt()),
            .num_format = u16(col_buf.GetNumberFmt()),
            .blend_self_scale =
                !col_buf.info.blend_bypass && regs.blend_control[cb].NeedsSelfScale(),
        };
    }

    // Compile and bind shader stages
    if (!RefreshGraphicsStages()) {
        return false;
    }

    // Second pass to mask out render targets not written by shader and fill remaining info
    u8 color_samples = 0;
    bool all_color_samples_same = true;
    for (s32 cb = 0; cb < key.num_color_attachments && !skip_cb_binding; ++cb) {
        const auto col_buf = regs.GetColorBuffer(cb);
        const u32 target_mask =
            regs.color_target_mask.GetMask(cb) & regs.color_shader_mask.GetMask(cb);
        if (!col_buf || !target_mask) {
            continue;
        }
        if ((key.mrt_mask & (1u << cb)) == 0) {
            key.color_buffers[cb] = {};
            continue;
        }

        // Fill color blending information
        if (regs.blend_control[cb].enable && !col_buf.info.blend_bypass) {
            key.blend_controls[cb] = regs.blend_control[cb];
        }

        // Apply swizzle to target mask
        key.write_masks[cb] = vk::ColorComponentFlags{col_buf.Swizzle().ApplyMask(target_mask)};

        // Fill color samples
        const u8 prev_color_samples = std::exchange(color_samples, col_buf.NumSamples());
        all_color_samples_same &= color_samples == prev_color_samples || prev_color_samples == 0;
        key.color_samples[cb] = color_samples;
        key.num_samples = std::max(key.num_samples, color_samples);
    }

    // Force all color samples to match depth samples to avoid unsupported MSAA configuration
    if (color_samples != 0) {
        const bool depth_mismatch = db_enabled && color_samples != key.depth_samples;
        if (!all_color_samples_same && !instance.IsMixedAnySamplesSupported() ||
            all_color_samples_same && depth_mismatch && !instance.IsMixedDepthSamplesSupported()) {
            key.color_samples.fill(key.depth_samples);
            key.num_samples = key.depth_samples;
        }
    }

    return true;
}

bool PipelineCache::RefreshGraphicsStages() {
    const auto& regs = oberon->regs;
    auto& key = graphics_key;
    fetch_shader = nullptr;

    Shader::Backend::Bindings binding{};
    const auto bind_stage = [&](HwStage stage_in, SwStage stage_out, VAddr address,
                                std::span<const u32, 32> user_data) -> bool {
        const auto stage_out_idx = static_cast<u32>(stage_out);
        if (address == 0) {
            key.stage_hashes[stage_out_idx] = 0;
            infos[stage_out_idx] = nullptr;
            return false;
        }
        auto params = GetParams(address, user_data);
        if (!params) {
            LOG_ERROR(Render_Vulkan, "The game made no {} shader at {:#x}", stage_in, address);
            key.stage_hashes[stage_out_idx] = 0;
            infos[stage_out_idx] = nullptr;
            return false;
        }
        mesh_info = {};
        vertices_cull = false;
        if (stage_in == HwStage::Vertex) {
            if (const auto entry = AmdGpu::ShaderMapFind(address);
                entry && entry->is_front_half && !JoinHalves(*params)) {
                SkipGeometryProgram(*params, "its two halves can't be joined");
                return false;
            }
        }
        // A vertex shader only uses shared memory to find the primitives that can't be seen.
        vertices_cull = stage_in == HwStage::Vertex && !regs.stage_enable.gs_en &&
                        regs.stage_enable.gs_fast_launch == 0 && IsGeometryProgram(*params);
        if (stage_in == HwStage::Vertex && !vertices_cull && IsGeometryProgram(*params)) {
            if (draw_indirect_params.is_indirect) {
                SkipGeometryProgram(*params, "the draw is indirect");
                return false;
            }
            if (const auto problem = GetMeshRuntimeInfo(regs, instance, mesh_info);
                !problem.empty()) {
                SkipGeometryProgram(*params, problem);
                return false;
            }
        }
        std::tie(infos[stage_out_idx], modules[stage_out_idx], key.stage_hashes[stage_out_idx]) =
            GetProgram(stage_in, stage_out, *params, binding);
        if (mesh_info.threads != 0) {
            const auto problem = FindMeshProgramProblem(*infos[stage_out_idx],
                                                        regs.stage_enable.gs_w32_en, instance);
            if (!problem.empty()) {
                SkipGeometryProgram(*params, problem);
                return false;
            }
        }
        return true;
    };

    infos.fill(nullptr);
    modules.fill(nullptr);

    bind_stage(HwStage::Fragment, SwStage::Fragment, regs.ps_program.Address<VAddr>(),
               regs.ps_program.user_data);

    const auto* fs_info = infos[static_cast<u32>(SwStage::Fragment)];
    key.mrt_mask = fs_info ? fs_info->mrt_mask : 0u;
    key.num_color_attachments = std::bit_width(key.mrt_mask);

    // The PS5's vertex shader is the geometry stage's NGG shader.
    if (!regs.IsNggVertexStage()) {
        LOG_WARNING(Render_Vulkan, "unimplemented shader stages {:#x}",
                    static_cast<u32>(regs.stage_enable.raw));
        return false;
    }
    if (!bind_stage(HwStage::Vertex, SwStage::Vertex, regs.NggVertexProgram().Address<VAddr>(),
                    regs.gs_program.user_data)) {
        return false;
    }

    const auto* vs_info = infos[static_cast<u32>(SwStage::Vertex)];
    if (vs_info && fetch_shader && !instance.IsVertexInputDynamicState() &&
        mesh_info.threads == 0) {
        // Without vertex input dynamic state, the pipeline needs to specialize on format.
        // Stride will still be handled outside the pipeline using dynamic state.
        u32 vertex_binding = 0;
        for (const auto& attrib : fetch_shader->attributes) {
            const auto& buffer = attrib.GetSharp(*vs_info);
            ASSERT_MSG(vertex_binding < MaxVertexBufferCount,
                       "Vertex attribute binding count exceeded limit: {} >= {}", vertex_binding,
                       MaxVertexBufferCount);
            key.vertex_buffer_formats[vertex_binding++] =
                Vulkan::OberonToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
        }
    }

    return true;
}

bool PipelineCache::JoinHalves(Shader::ShaderParams& params) {
    const auto& regs = oberon->regs;
    const auto address = regs.gs_program.Address<VAddr>();
    const auto back = AmdGpu::ShaderMapFind(address);
    if (!back || !regs.stage_enable.gs_en) {
        return false;
    }
    const u64 hash = HashCombine(params.hash, back->hash);
    const auto [it, is_new] = joined_programs.try_emplace(hash);
    if (is_new) {
        it->second = Shader::JoinShaderHalves(
            params.code, {reinterpret_cast<const u32*>(address), back->code_size_bytes / 4});
    }
    if (it->second.empty()) {
        return false;
    }
    params.code = it->second;
    params.hash = hash;
    return true;
}

bool PipelineCache::IsGeometryProgram(const Shader::ShaderParams& params) {
    if (geometry_programs.contains(params.hash)) {
        return true;
    }
    if (program_cache.contains(params.hash) || !Shader::UsesSharedMemory(params.code)) {
        return false;
    }
    geometry_programs.insert(params.hash);
    return true;
}

void PipelineCache::SkipGeometryProgram(const Shader::ShaderParams& params,
                                        std::string_view reason) {
    if (!skipped_geometry_programs.insert(params.hash).second) {
        return;
    }
    LOG_WARNING(Render_Vulkan,
                "Geometry shader {:#x} can't run as a mesh shader, as {}: its draws are skipped",
                params.hash, reason);
    DumpShader(params.code, params.hash, HwStage::Geometry, 0, "bin");
}

vk::ShaderModule PipelineCache::CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                              const std::span<const u32>& code, size_t perm_idx,
                                              Shader::Backend::Bindings& binding,
                                              std::vector<u32>& spv) {
    LOG_INFO(Render_Vulkan, "Compiling {} shader {:#x} {}", info.hw_stage, info.pgm_hash,
             perm_idx != 0 ? "(permutation)" : "");
    DumpShader(code, info.pgm_hash, info.hw_stage, perm_idx, "bin");

    const auto ir_program = Shader::TranslateProgram(code, pools, info, runtime_info, profile);
    spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, ir_program, binding);
    DumpShader(spv, info.pgm_hash, info.hw_stage, perm_idx, "spv");

    const auto errors = ValidationErrorCount();
    const vk::ShaderModule module = CompileSPV(spv, instance.GetDevice());
    if (ValidationErrorCount() != errors) {
        LOG_ERROR(Render_Vulkan, "The validation layer rejected {} shader {:#x}", info.hw_stage,
                  info.pgm_hash);
    }
    ++num_modules;

    const auto name = GetShaderName(info.hw_stage, info.pgm_hash, perm_idx);
    Vulkan::SetObjectName(instance.GetDevice(), module, name);
    return module;
}

PipelineCache::Result PipelineCache::GetProgram(HwStage hw_stage, SwStage sw_stage,
                                                const Shader::ShaderParams& params,
                                                Shader::Backend::Bindings& binding) {
    auto runtime_info = BuildRuntimeInfo(hw_stage, sw_stage);
    std::vector<u32> spv;
    auto [it_pgm, new_program] = program_cache.try_emplace(params.hash);
    if (new_program) {
        it_pgm.value() = std::make_unique<Program>(hw_stage, sw_stage, params);
        auto& program = it_pgm.value();
        auto start = binding;
        const auto module =
            CompileModule(program->info, runtime_info, params.code, 0, binding, spv);
        auto spec = Shader::StageSpecialization(program->info, runtime_info, profile, start);
        const auto perm_hash = HashCombine(params.hash, 0);
        program->AddPermut(module, std::move(spec));
        SaveModule(*program, 0, spv);
        if (auto& fetch = program->modules[0].spec.fetch_shader_data; !fetch.Empty()) {
            fetch_shader = &fetch;
        }
        return std::make_tuple(&program->info, module, perm_hash);
    }

    auto& program = it_pgm.value();
    auto& info = program->info;
    info.pgm_base = params.Base(); // Needs to be actualized for inline cbuffer address fixup
    info.user_data = params.user_data;
    info.vertex_fetch = params.vertex_fetch;
    info.RefreshFlatBuf();
    auto spec = Shader::StageSpecialization(info, runtime_info, profile, binding);

    size_t perm_idx = program->modules.size();
    u64 perm_hash = HashCombine(params.hash, perm_idx);

    vk::ShaderModule module{};

    const auto it = std::ranges::find(program->modules, spec, &Program::Module::spec);
    if (it == program->modules.end()) {
        auto new_info = Shader::Info(hw_stage, sw_stage, params);
        module = CompileModule(new_info, runtime_info, params.code, perm_idx, binding, spv);
        program->AddPermut(module, std::move(spec));
        SaveModule(*program, perm_idx, spv);
    } else {
        info.AddBindings(binding);
        module = it->module;
        perm_idx = std::distance(program->modules.begin(), it);
        perm_hash = HashCombine(params.hash, perm_idx);
    }
    if (auto& fetch = program->modules[perm_idx].spec.fetch_shader_data; !fetch.Empty()) {
        fetch_shader = &fetch;
    }
    return std::make_tuple(&program->info, module, perm_hash);
}

std::string PipelineCache::GetShaderName(Shader::HwStage stage, u64 hash,
                                         std::optional<size_t> perm) {
    if (perm) {
        return fmt::format("{}_{:#018x}_{}", stage, hash, *perm);
    }
    return fmt::format("{}_{:#018x}", stage, hash);
}

void PipelineCache::DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage,
                               size_t perm_idx, std::string_view ext) {
    if (!EmulatorSettings.IsDumpShaders()) {
        return;
    }

    using namespace Common::FS;
    const auto dump_dir = MakeShaderDumpDir();
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    const auto file = IOFile{dump_dir / filename, FileAccessMode::Create};
    file.WriteSpan(code);
}

} // namespace Vulkan
