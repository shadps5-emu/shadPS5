// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Cut down from shadPS4's regs.h to the register array and its offsets, which the
//               PS5 shares. The named registers are the PS4's, and many moved on the PS5, so they
//               come when the renderer reads them. The sizes of the context, SH and uconfig
//               spaces are the PS5's, the uconfig one cut to what the array holds.
//   2026-12-10  The registers that compiling a draw's shaders reads, named as in shadPS4's
//               regs.h, at the PS5's offsets, the PS5's offsets: the pixel and
//               geometry stages' programs with 32 user data each, the geometry stage's address in
//               the export stage's registers, as the PS5's NGG vertex shader has it, and the
//               context registers its outputs and the pixel shader's inputs and exports read.

#pragma once

#include <array>
#include <cstddef>

#include "common/types.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/regs_primitive.h"
#include "video_core/amdgpu/regs_shader.h"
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
        INSERT_PADDING_WORDS(29636);
        ColorBufferMask color_target_mask;
        ColorBufferMask color_shader_mask;
        INSERT_PADDING_WORDS(257);
        std::array<PsInputControl, 32> ps_inputs;
        VsOutputConfig vs_output_config;
        INSERT_PADDING_WORDS(1);
        PsInput ps_input_ena;
        PsInput ps_input_addr;
        INSERT_PADDING_WORDS(1);
        u32 num_interp : 6;
        INSERT_PADDING_WORDS(1);
        BarycentricControl barycentric_control;
        INSERT_PADDING_WORDS(10);
        ShaderPosFormat shader_pos_format;
        ShaderExportFormat z_export_format;
        ColorExportFormat color_export_format;
        INSERT_PADDING_WORDS(26);
        std::array<BlendControl, NUM_COLOR_BUFFERS> blend_control;
        INSERT_PADDING_WORDS(25);
        Eqaa depth_eqaa;
        ColorControl color_control;
        DepthShaderControl depth_shader_control;
        ClipperControl clipper_control;
        PolygonControl polygon_control;
        ViewportControl viewport_control;
        VsOutputControl vs_output_control;
        INSERT_PADDING_WORDS(205);
        ShaderStageEnable stage_enable;
        INSERT_PADDING_WORDS(6);
        AlphaToMask alpha_to_mask;
        INSERT_PADDING_WORDS(27);
        AaConfig aa_config;
        INSERT_PADDING_WORDS(21);
        AaSampleMask aa_mask;
        INSERT_PADDING_WORDS(8);
        ColorBuffer color_buffers[NUM_COLOR_BUFFERS];
        INSERT_PADDING_WORDS(7858);
        PrimitiveType primitive_type;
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

    bool IsClipDisabled() const {
        return clipper_control.clip_disable || primitive_type == PrimitiveType::RectList;
    }
};

static_assert(offsetof(Regs, ps_program) == 0x2c08 * sizeof(u32));
static_assert(offsetof(Regs, gs_program) == 0x2c88 * sizeof(u32));
static_assert(offsetof(Regs, es_program_address) == 0x2cc8 * sizeof(u32));
static_assert(offsetof(Regs, color_target_mask) == 0xa08e * sizeof(u32));
static_assert(offsetof(Regs, color_shader_mask) == 0xa08f * sizeof(u32));
static_assert(offsetof(Regs, ps_inputs) == 0xa191 * sizeof(u32));
static_assert(offsetof(Regs, vs_output_config) == 0xa1b1 * sizeof(u32));
static_assert(offsetof(Regs, ps_input_ena) == 0xa1b3 * sizeof(u32));
static_assert(offsetof(Regs, ps_input_addr) == 0xa1b4 * sizeof(u32));
static_assert(offsetof(Regs, barycentric_control) == 0xa1b8 * sizeof(u32));
static_assert(offsetof(Regs, shader_pos_format) == 0xa1c3 * sizeof(u32));
static_assert(offsetof(Regs, z_export_format) == 0xa1c4 * sizeof(u32));
static_assert(offsetof(Regs, color_export_format) == 0xa1c5 * sizeof(u32));
static_assert(offsetof(Regs, blend_control) == 0xa1e0 * sizeof(u32));
static_assert(offsetof(Regs, depth_eqaa) == 0xa201 * sizeof(u32));
static_assert(offsetof(Regs, color_control) == 0xa202 * sizeof(u32));
static_assert(offsetof(Regs, depth_shader_control) == 0xa203 * sizeof(u32));
static_assert(offsetof(Regs, clipper_control) == 0xa204 * sizeof(u32));
static_assert(offsetof(Regs, polygon_control) == 0xa205 * sizeof(u32));
static_assert(offsetof(Regs, viewport_control) == 0xa206 * sizeof(u32));
static_assert(offsetof(Regs, vs_output_control) == 0xa207 * sizeof(u32));
static_assert(offsetof(Regs, stage_enable) == 0xa2d5 * sizeof(u32));
static_assert(offsetof(Regs, alpha_to_mask) == 0xa2dc * sizeof(u32));
static_assert(offsetof(Regs, aa_config) == 0xa2f8 * sizeof(u32));
static_assert(offsetof(Regs, aa_mask) == 0xa30e * sizeof(u32));
static_assert(offsetof(Regs, color_buffers) == 0xa318 * sizeof(u32));
static_assert(offsetof(Regs, primitive_type) == 0xc242 * sizeof(u32));

#undef DO_CONCAT2
#undef CONCAT2
#undef INSERT_PADDING_WORDS

} // namespace AmdGpu
