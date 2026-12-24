// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Cut down from shadPS4's regs.h to the register array and its offsets, which the
//               PS5 shares. The named registers are the PS4's, and many moved on the PS5, so they
//               come when the renderer reads them. The sizes of the context, SH and uconfig
//               spaces are the PS5's, the uconfig one cut to what the array holds.
//   2026-12-18  The registers that compiling a draw's shaders reads, named as in shadPS4's regs.h,
//               at the PS5's offsets: the pixel and geometry stages' programs with 32 user data
//               each, the geometry stage's address in the export stage's registers, as the PS5's
//               NGG vertex shader has it, and the context registers its outputs and the pixel
//               shader's inputs and exports read.
//   2026-12-18  The registers shadPS4's rasterizer reads, at the PS5's offsets: most context
//               registers are where the PS4 has them; the color and depth targets have gfx10's
//               registers, the index type, index offset and primitive restart are uconfig
//               registers. GetColorBuffer and GetDepthBuffer gather a target's registers;
//               GetCombinedScissor is shadPS4's. The index base and size stay where shadPS4 keeps
//               the packets' values.
//   2026-12-18  SetDefaults, as shadPS4's: the context registers' values after a reset, which are
//               the PS5's hardware context defaults.
//   2026-12-23  PS_W32_EN.
//   2026-12-24  The geometry stage's registers a mesh shader's groups are sized by.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

#include "common/types.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/regs_primitive.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/regs_texture.h"
#include "video_core/amdgpu/regs_vertex.h"

namespace AmdGpu {

#define DO_CONCAT2(x, y) x##y
#define CONCAT2(x, y) DO_CONCAT2(x, y)
#define INSERT_PADDING_WORDS(num_words)                                                            \
    [[maybe_unused]] std::array<u32, num_words> CONCAT2(pad, __LINE__)

union Regs {
    static constexpr u32 NumRegs = 0xD000;
    static constexpr u32 UconfigRegWordOffset = 0xC000;
    static constexpr u32 ContextRegWordOffset = 0xA000;
    static constexpr u32 ConfigRegWordOffset = 0x2000;
    static constexpr u32 ShRegWordOffset = 0x2C00;

    static constexpr u32 NumContextRegs = 0x400;
    static constexpr u32 NumShRegs = 0x300;
    static constexpr u32 NumUconfigRegs = NumRegs - UconfigRegWordOffset;

    struct {
        INSERT_PADDING_WORDS(11272);
        ShaderProgram ps_program;
        INSERT_PADDING_WORDS(92);
        ShaderProgram gs_program;
        INSERT_PADDING_WORDS(28);
        u64 es_program_address; // SPI_SHADER_PGM_LO_ES and HI_ES
        INSERT_PADDING_WORDS(310);
        ComputeProgram cs_program;
        INSERT_PADDING_WORDS(29088);
        DepthRenderControl depth_render_control;
        INSERT_PADDING_WORDS(1);
        DepthView depth_view;
        DepthRenderOverride depth_render_override;
        INSERT_PADDING_WORDS(1);
        Address depth_htile_data_base;
        INSERT_PADDING_WORDS(1);
        DepthSizeXY depth_size_xy;
        float depth_bounds_min;
        float depth_bounds_max;
        u32 stencil_clear;
        float depth_clear;
        Scissor screen_scissor;
        INSERT_PADDING_WORDS(2);
        DepthBufferRegs depth_buffer;
        INSERT_PADDING_WORDS(1);
        BorderColorBuffer ta_bc_base;
        INSERT_PADDING_WORDS(94);
        WindowOffset window_offset;
        ViewportScissor window_scissor;
        INSERT_PADDING_WORDS(11);
        ColorBufferMask color_target_mask;
        ColorBufferMask color_shader_mask;
        ViewportScissor generic_scissor;
        INSERT_PADDING_WORDS(2);
        std::array<ViewportScissor, NUM_VIEWPORTS> viewport_scissors;
        std::array<ViewportDepth, NUM_VIEWPORTS> viewport_depths;
        INSERT_PADDING_WORDS(47);
        u32 primitive_restart_index;
        INSERT_PADDING_WORDS(1);
        BlendConstants blend_constants;
        INSERT_PADDING_WORDS(2);
        StencilControl stencil_control;
        StencilRefMask stencil_ref_front;
        StencilRefMask stencil_ref_back;
        INSERT_PADDING_WORDS(1);
        std::array<ViewportBounds, NUM_VIEWPORTS> viewports;
        std::array<ClipUserData, NUM_CLIP_PLANES> clip_user_data;
        INSERT_PADDING_WORDS(10);
        std::array<PsInputControl, 32> ps_inputs;
        VsOutputConfig vs_output_config;
        INSERT_PADDING_WORDS(1);
        PsInput ps_input_ena;
        PsInput ps_input_addr;
        INSERT_PADDING_WORDS(1);
        u32 num_interp : 6;
        u32 : 9;
        u32 ps_w32_en : 1; // SPI_PS_IN_CONTROL's: the pixel stage has 32 lanes to a wave
        INSERT_PADDING_WORDS(1);
        BarycentricControl barycentric_control;
        INSERT_PADDING_WORDS(10);
        ShaderPosFormat shader_pos_format;
        ShaderExportFormat z_export_format;
        ColorExportFormat color_export_format;
        INSERT_PADDING_WORDS(26);
        std::array<BlendControl, NUM_COLOR_BUFFERS> blend_control;
        INSERT_PADDING_WORDS(17);
        IndexBufferBase index_base_address; // INDEX_BASE's, as shadPS4 keeps it
        INSERT_PADDING_WORDS(1);
        u32 draw_initiator;
        INSERT_PADDING_WORDS(2);
        u32 ge_max_output_per_subgroup; // vertices
        DepthControl depth_control;
        Eqaa depth_eqaa;
        ColorControl color_control;
        DepthShaderControl depth_shader_control;
        ClipperControl clipper_control;
        PolygonControl polygon_control;
        ViewportControl viewport_control;
        VsOutputControl vs_output_control;
        INSERT_PADDING_WORDS(122);
        LineControl line_control;
        INSERT_PADDING_WORDS(15);
        ModeControl mode_control;
        INSERT_PADDING_WORDS(8);
        GsOutputPrimitiveType vgt_gs_out_prim_type;
        INSERT_PADDING_WORDS(1);
        u32 index_size; // INDEX_BUFFER_SIZE's, as shadPS4 keeps it
        u32 max_index_size;
        INSERT_PADDING_WORDS(2);
        u32 enable_primitive_id;
        INSERT_PADDING_WORDS(9);
        u32 vgt_esgs_ring_itemsize; // dwords
        INSERT_PADDING_WORDS(34);
        u32 vgt_gs_max_vert_out;
        INSERT_PADDING_WORDS(4);
        GeNggSubgroupControl ge_ngg_subgrp_cntl;
        INSERT_PADDING_WORDS(1);
        ShaderStageEnable stage_enable;
        LsHsConfig ls_hs_config;
        INSERT_PADDING_WORDS(4);
        TessellationConfig tess_config;
        AlphaToMask alpha_to_mask;
        INSERT_PADDING_WORDS(2);
        PolygonOffset poly_offset;
        GsInstances vgt_gs_instance_cnt;
        INSERT_PADDING_WORDS(19);
        AaConfig aa_config;
        INSERT_PADDING_WORDS(21);
        AaSampleMask aa_mask;
        INSERT_PADDING_WORDS(8);
        std::array<ColorBufferRegs, NUM_COLOR_BUFFERS> color_buffers;
        std::array<u32, NUM_COLOR_BUFFERS> color_base_address_ext;
        std::array<u32, NUM_COLOR_BUFFERS> color_cmask_base_address_ext;
        std::array<u32, NUM_COLOR_BUFFERS> color_fmask_base_address_ext;
        std::array<u32, NUM_COLOR_BUFFERS> color_dcc_base_address_ext;
        std::array<ColorBufferAttrib2, NUM_COLOR_BUFFERS> color_attrib2;
        std::array<ColorBufferAttrib3, NUM_COLOR_BUFFERS> color_attrib3;
        INSERT_PADDING_WORDS(7810);
        PrimitiveType primitive_type;
        IndexBufferType index_buffer_type; // VGT_INDEX_TYPE
        INSERT_PADDING_WORDS(6);
        u32 index_offset;             // GE_INDX_OFFSET
        u32 enable_primitive_restart; // GE_MULTI_PRIM_IB_RESET_EN
        u32 num_indices;
        VgtNumInstances num_instances;
        INSERT_PADDING_WORDS(13);
        GeControl ge_cntl;
    };
    std::array<u32, NumRegs> reg_array;

    // The PS5's NGG vertex shader runs as the geometry stage, its address in the export stage's
    // registers: VGT_SHADER_STAGES_EN's PRIMGEN_EN, without the hull stage.
    bool IsNggVertexStage() const {
        constexpr u32 HsEnable = 1u << 2;
        constexpr u32 PrimgenEnable = 1u << 13;
        return (stage_enable.raw & (HsEnable | PrimgenEnable)) == PrimgenEnable;
    }

    // The NGG vertex shader's program, from the geometry stage's registers and the export
    // stage's address.
    ShaderProgram NggVertexProgram() const {
        ShaderProgram program = gs_program;
        program.address = es_program_address & 0xFFFFFFFFFFULL;
        return program;
    }

    // A color target's registers, its block and the ones in the arrays after the blocks.
    ColorBuffer GetColorBuffer(u32 index) const {
        ColorBuffer buffer{};
        static_cast<ColorBufferRegs&>(buffer) = color_buffers[index];
        buffer.base_address_ext = color_base_address_ext[index];
        buffer.cmask_base_address_ext = color_cmask_base_address_ext[index];
        buffer.fmask_base_address_ext = color_fmask_base_address_ext[index];
        buffer.dcc_base_address_ext = color_dcc_base_address_ext[index];
        buffer.attrib2 = color_attrib2[index];
        buffer.attrib3 = color_attrib3[index];
        return buffer;
    }

    // The depth target's registers and its size.
    DepthBuffer GetDepthBuffer() const {
        DepthBuffer buffer{};
        static_cast<DepthBufferRegs&>(buffer) = depth_buffer;
        buffer.depth_size = depth_size_xy;
        return buffer;
    }

    /// Screen, window and generic scissors combined, with the window offset applied and
    /// negative values clamped to 0.
    Scissor GetCombinedScissor() const {
        const bool enable_offset = !window_scissor.window_offset_disable;
        const s16 x_offset = enable_offset ? window_offset.window_x_offset : 0;
        const s16 y_offset = enable_offset ? window_offset.window_y_offset : 0;
        const auto top_left = [](s16 scr, s16 win, s16 gen, s16 offset) {
            return Scissor::Clamp(std::max({scr, s16(win + offset), s16(gen + offset)}));
        };
        const auto bottom_right = [](s16 scr, s16 win, s16 gen, s16 offset) {
            return Scissor::Clamp(std::min({scr, s16(win + offset), s16(gen + offset)}));
        };
        Scissor scissor{};
        scissor.top_left_x = top_left(screen_scissor.top_left_x, window_scissor.top_left_x,
                                      generic_scissor.top_left_x, x_offset);
        scissor.top_left_y = top_left(screen_scissor.top_left_y, window_scissor.top_left_y,
                                      generic_scissor.top_left_y, y_offset);
        scissor.bottom_right_x =
            bottom_right(screen_scissor.bottom_right_x, window_scissor.bottom_right_x,
                         generic_scissor.bottom_right_x, x_offset);
        scissor.bottom_right_y =
            bottom_right(screen_scissor.bottom_right_y, window_scissor.bottom_right_y,
                         generic_scissor.bottom_right_y, y_offset);
        return scissor;
    }

    // The context registers' values after a reset, the PS5's hardware context defaults: color
    // writes on with a copy, blending of one and zero, unit viewport scales, scissors at 16384,
    // the viewport transform and scissor on, guard bands of 1, a depth bounds maximum of 1, a
    // line width of 1, and every sample written; the viewports' depth ranges end at 1, as
    // shadPS4's defaults have them. The others are zero.
    void SetDefaults() {
        constexpr u32 FloatOne = 0x3f800000u;
        constexpr u32 ScissorMax = 0x40004000u;
        const auto set = [this](u32 offset, u32 value) {
            reg_array[ContextRegWordOffset + offset] = value;
        };
        set(0x009, FloatOne);   // DB_DEPTH_BOUNDS_MAX
        set(0x00D, ScissorMax); // PA_SC_SCREEN_SCISSOR_BR
        set(0x082, ScissorMax); // PA_SC_WINDOW_SCISSOR_BR
        set(0x091, ScissorMax); // PA_SC_GENERIC_SCISSOR_BR
        for (u32 i = 0; i < NUM_VIEWPORTS; ++i) {
            set(0x095 + i * 2, ScissorMax); // PA_SC_VPORT_SCISSOR_n_BR
            set(0x0B5 + i * 2, FloatOne);   // PA_SC_VPORT_ZMAX_n
            set(0x10F + i * 6, FloatOne);   // PA_CL_VPORT_XSCALE_n
            set(0x111 + i * 6, FloatOne);   // PA_CL_VPORT_YSCALE_n
            set(0x113 + i * 6, FloatOne);   // PA_CL_VPORT_ZSCALE_n
        }
        for (u32 i = 0; i < NUM_COLOR_BUFFERS; ++i) {
            // CB_BLENDn_CONTROL: one and zero, the alpha's separate.
            set(0x1E0 + i, 0x20010001u);
        }
        set(0x202, 0x00CC0010u); // CB_COLOR_CONTROL: normal, copy
        set(0x206, 0x0000043Fu); // PA_CL_VTE_CNTL
        set(0x282, 0x00000008u); // PA_SU_LINE_CNTL: width 1
        set(0x292, 0x00000002u); // PA_SC_MODE_CNTL_0: viewport scissor on
        for (u32 i = 0; i < 4; ++i) {
            set(0x2FA + i, FloatOne); // PA_CL_GB_*_ADJ
        }
        set(0x30E, 0xFFFFFFFFu); // PA_SC_AA_MASK_X0Y0_X1Y0
        set(0x30F, 0xFFFFFFFFu); // PA_SC_AA_MASK_X0Y1_X1Y1
    }

    bool IsClipDisabled() const {
        return clipper_control.clip_disable || IsRectList(primitive_type);
    }
};

static_assert(offsetof(Regs, ps_program) == 0x2c08 * sizeof(u32));
static_assert(offsetof(Regs, gs_program) == 0x2c88 * sizeof(u32));
static_assert(offsetof(Regs, es_program_address) == 0x2cc8 * sizeof(u32));
static_assert(offsetof(Regs, cs_program) == 0x2e00 * sizeof(u32));
static_assert(offsetof(Regs, cs_program.user_data) == 0x2e40 * sizeof(u32));
static_assert(offsetof(Regs, depth_render_control) == 0xa000 * sizeof(u32));
static_assert(offsetof(Regs, depth_view) == 0xa002 * sizeof(u32));
static_assert(offsetof(Regs, depth_render_override) == 0xa003 * sizeof(u32));
static_assert(offsetof(Regs, depth_htile_data_base) == 0xa005 * sizeof(u32));
static_assert(offsetof(Regs, depth_size_xy) == 0xa007 * sizeof(u32));
static_assert(offsetof(Regs, depth_bounds_min) == 0xa008 * sizeof(u32));
static_assert(offsetof(Regs, depth_bounds_max) == 0xa009 * sizeof(u32));
static_assert(offsetof(Regs, stencil_clear) == 0xa00a * sizeof(u32));
static_assert(offsetof(Regs, depth_clear) == 0xa00b * sizeof(u32));
static_assert(offsetof(Regs, screen_scissor) == 0xa00c * sizeof(u32));
static_assert(offsetof(Regs, depth_buffer) == 0xa010 * sizeof(u32));
static_assert(offsetof(Regs, ta_bc_base) == 0xa020 * sizeof(u32));
static_assert(offsetof(Regs, window_offset) == 0xa080 * sizeof(u32));
static_assert(offsetof(Regs, window_scissor) == 0xa081 * sizeof(u32));
static_assert(offsetof(Regs, color_target_mask) == 0xa08e * sizeof(u32));
static_assert(offsetof(Regs, color_shader_mask) == 0xa08f * sizeof(u32));
static_assert(offsetof(Regs, generic_scissor) == 0xa090 * sizeof(u32));
static_assert(offsetof(Regs, viewport_scissors) == 0xa094 * sizeof(u32));
static_assert(offsetof(Regs, viewport_depths) == 0xa0b4 * sizeof(u32));
static_assert(offsetof(Regs, primitive_restart_index) == 0xa103 * sizeof(u32));
static_assert(offsetof(Regs, blend_constants) == 0xa105 * sizeof(u32));
static_assert(offsetof(Regs, stencil_control) == 0xa10b * sizeof(u32));
static_assert(offsetof(Regs, stencil_ref_front) == 0xa10c * sizeof(u32));
static_assert(offsetof(Regs, stencil_ref_back) == 0xa10d * sizeof(u32));
static_assert(offsetof(Regs, viewports) == 0xa10f * sizeof(u32));
static_assert(offsetof(Regs, clip_user_data) == 0xa16f * sizeof(u32));
static_assert(offsetof(Regs, ps_inputs) == 0xa191 * sizeof(u32));
static_assert(offsetof(Regs, vs_output_config) == 0xa1b1 * sizeof(u32));
static_assert(offsetof(Regs, ps_input_ena) == 0xa1b3 * sizeof(u32));
static_assert(offsetof(Regs, ps_input_addr) == 0xa1b4 * sizeof(u32));
static_assert(offsetof(Regs, barycentric_control) == 0xa1b8 * sizeof(u32));
static_assert(offsetof(Regs, shader_pos_format) == 0xa1c3 * sizeof(u32));
static_assert(offsetof(Regs, z_export_format) == 0xa1c4 * sizeof(u32));
static_assert(offsetof(Regs, color_export_format) == 0xa1c5 * sizeof(u32));
static_assert(offsetof(Regs, blend_control) == 0xa1e0 * sizeof(u32));
static_assert(offsetof(Regs, index_base_address) == 0xa1f9 * sizeof(u32));
static_assert(offsetof(Regs, draw_initiator) == 0xa1fc * sizeof(u32));
static_assert(offsetof(Regs, ge_max_output_per_subgroup) == 0xa1ff * sizeof(u32));
static_assert(offsetof(Regs, depth_control) == 0xa200 * sizeof(u32));
static_assert(offsetof(Regs, depth_eqaa) == 0xa201 * sizeof(u32));
static_assert(offsetof(Regs, color_control) == 0xa202 * sizeof(u32));
static_assert(offsetof(Regs, depth_shader_control) == 0xa203 * sizeof(u32));
static_assert(offsetof(Regs, clipper_control) == 0xa204 * sizeof(u32));
static_assert(offsetof(Regs, polygon_control) == 0xa205 * sizeof(u32));
static_assert(offsetof(Regs, viewport_control) == 0xa206 * sizeof(u32));
static_assert(offsetof(Regs, vs_output_control) == 0xa207 * sizeof(u32));
static_assert(offsetof(Regs, line_control) == 0xa282 * sizeof(u32));
static_assert(offsetof(Regs, mode_control) == 0xa292 * sizeof(u32));
static_assert(offsetof(Regs, vgt_gs_out_prim_type) == 0xa29b * sizeof(u32));
static_assert(offsetof(Regs, index_size) == 0xa29d * sizeof(u32));
static_assert(offsetof(Regs, max_index_size) == 0xa29e * sizeof(u32));
static_assert(offsetof(Regs, enable_primitive_id) == 0xa2a1 * sizeof(u32));
static_assert(offsetof(Regs, vgt_esgs_ring_itemsize) == 0xa2ab * sizeof(u32));
static_assert(offsetof(Regs, vgt_gs_max_vert_out) == 0xa2ce * sizeof(u32));
static_assert(offsetof(Regs, ge_ngg_subgrp_cntl) == 0xa2d3 * sizeof(u32));
static_assert(offsetof(Regs, stage_enable) == 0xa2d5 * sizeof(u32));
static_assert(offsetof(Regs, ls_hs_config) == 0xa2d6 * sizeof(u32));
static_assert(offsetof(Regs, tess_config) == 0xa2db * sizeof(u32));
static_assert(offsetof(Regs, alpha_to_mask) == 0xa2dc * sizeof(u32));
static_assert(offsetof(Regs, poly_offset) == 0xa2df * sizeof(u32));
static_assert(offsetof(Regs, vgt_gs_instance_cnt) == 0xa2e4 * sizeof(u32));
static_assert(offsetof(Regs, aa_config) == 0xa2f8 * sizeof(u32));
static_assert(offsetof(Regs, aa_mask) == 0xa30e * sizeof(u32));
static_assert(offsetof(Regs, color_buffers) == 0xa318 * sizeof(u32));
static_assert(offsetof(Regs, color_base_address_ext) == 0xa390 * sizeof(u32));
static_assert(offsetof(Regs, color_cmask_base_address_ext) == 0xa398 * sizeof(u32));
static_assert(offsetof(Regs, color_fmask_base_address_ext) == 0xa3a0 * sizeof(u32));
static_assert(offsetof(Regs, color_dcc_base_address_ext) == 0xa3a8 * sizeof(u32));
static_assert(offsetof(Regs, color_attrib2) == 0xa3b0 * sizeof(u32));
static_assert(offsetof(Regs, color_attrib3) == 0xa3b8 * sizeof(u32));
static_assert(offsetof(Regs, primitive_type) == 0xc242 * sizeof(u32));
static_assert(offsetof(Regs, index_buffer_type) == 0xc243 * sizeof(u32));
static_assert(offsetof(Regs, index_offset) == 0xc24a * sizeof(u32));
static_assert(offsetof(Regs, enable_primitive_restart) == 0xc24b * sizeof(u32));
static_assert(offsetof(Regs, num_indices) == 0xc24c * sizeof(u32));
static_assert(offsetof(Regs, num_instances) == 0xc24d * sizeof(u32));
static_assert(offsetof(Regs, ge_cntl) == 0xc25b * sizeof(u32));

#undef DO_CONCAT2
#undef CONCAT2
#undef INSERT_PADDING_WORDS

} // namespace AmdGpu
