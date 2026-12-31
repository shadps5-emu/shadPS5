// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  The PS5's user data start at the SGPR the runtime info gives, and its NGG vertex
//               shader gets the vertex and instance indices and wave counts the PS5 gives it.
//   2026-12-18  The PS5's vertex fetch: ScanVertexFetch finds the vertex shader's buffer loads of
//               its attributes, and EmitVertexFetchLoad makes each read the vertex input, as
//               EmitFetch does for a PS4 fetch shader.
//   2026-12-23  The PS5's waves of 32 lanes: their masks are one SGPR, EXEC_LO is written alone,
//               and an NGG subgroup has 32 vertices. DPP's row shifts.
//   2026-12-24  The PS5's geometry shader's start and vertex fetch, as a mesh shader.
//   2026-12-24  SDWA: operands read, and results are written to, a byte or a half of a register.
//   2026-12-24  ScanVertexFetch follows the SGPRs a shader puts away in a VGPR's lanes.
//   2026-12-24  A fetch shader's dump goes to the game's folder.
//   2026-12-25  A 16-bit float instruction's literal is a 16-bit float.
//   2026-12-25  All of DPP: the quads' and rows' permutations, and the lanes that don't write.
//   2026-12-26  DPP8.
//   2026-12-25  The PS5's indirect draws have their first vertex and instance in user data.
//   2026-12-25  The PS5's null register: zero, and nothing's written to it.
//   2026-12-25  A vertex shader that culls its primitives keeps them all. ScanVertexFetch knows
//               what the SGPRs have on both sides of a branch.
//   2026-12-26  ScanVertexFetch finds the user data with a draw's first vertex and instance.
//   2026-12-29  The mixed precision instructions read VCC_HI and M0.
//   2026-12-29  A packed instruction's literal has both halves.

#include "common/div_ceil.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/hit_shader.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/ir/condition.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/reinterpret.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/resource.h"

#include <algorithm>
#include <bitset>
#include <map>
#include <numbers>
#include <utility>
#include <magic_enum/magic_enum.hpp>

namespace Shader::Gcn {

static IR::VectorReg IterateBarycentrics(const RuntimeInfo& runtime_info, auto&& set_attribute) {
    if (runtime_info.hw_stage != HwStage::Fragment) {
        return IR::VectorReg::V0;
    }
    u32 dst_vreg{};
    const auto addr_flags = runtime_info.hw.fs.addr_flags;
    if (addr_flags.persp_sample_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothSample, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothSample, 1); // J
    }
    if (addr_flags.persp_center_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmooth, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmooth, 1); // J
    }
    if (addr_flags.persp_centroid_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothCentroid, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothCentroid, 1); // J
    }
    if (addr_flags.persp_pull_model_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordPullModel, 0); // I/W
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordPullModel, 1); // J/W
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordPullModel, 2); // 1/W
    }
    if (addr_flags.linear_sample_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspSample, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspSample, 1); // J
    }
    if (addr_flags.linear_center_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPersp, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPersp, 1); // J
    }
    if (addr_flags.linear_centroid_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspCentroid, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspCentroid, 1); // J
    }
    if (addr_flags.line_stipple_tex_ena) {
        ++dst_vreg;
    }
    return IR::VectorReg(dst_vreg);
}

static s8 UdRegFromShOffset(u16 sgpr_offset, HwStage hw_stage) {
    static constexpr std::array indirect_sgpr_offsets{0u, 0x4cu, 0u, 0xccu, 0u, 0x14cu};
    if (sgpr_offset) {
        const u32 ud_reg = sgpr_offset - indirect_sgpr_offsets[u32(hw_stage)];
        ASSERT_MSG(ud_reg < 16, "Out of bounds indirect SGPR copy");
        return ud_reg;
    }
    return -1;
}

Translator::Translator(Info& info_, const RuntimeInfo& runtime_info_, const Profile& profile_)
    : info{info_}, runtime_info{runtime_info_}, profile{profile_},
      next_vgpr_num{runtime_info.props.num_allocated_vgprs} {
    IterateBarycentrics(runtime_info, [this](u32 vreg, IR::Attribute attrib, u32) {
        vgpr_to_interp[vreg] = attrib;
    });
}

void Translator::EmitPrologue(IR::Block* first_block) {
    ir = IR::IREmitter(*first_block, first_block->begin());

    ir.Prologue();
    ir.SetExec(ir.Imm1(true));

    // Initialize user data.
    IR::ScalarReg dst_sreg = IR::ScalarReg(runtime_info.props.user_data_sgpr);
    for (u32 i = 0; i < runtime_info.props.num_user_data; i++) {
        ir.SetScalarReg(dst_sreg, ir.GetUserData(IR::ScalarReg(i)));
        ++dst_sreg;
    }

    if (runtime_info.props.callable) {
        for (u32 i = 0; i < HitPayloadVgprs; i++) {
            ir.SetVectorReg(IR::VectorReg(i), ir.GetPayloadU32(i));
        }
        for (u32 i = 0; i < 2; i++) {
            ir.SetScalarReg(IR::ScalarReg(HitParamsSgpr + i),
                            ir.GetPayloadU32(HitPayloadParams + i));
        }
        return;
    }

    IR::VectorReg dst_vreg = IR::VectorReg::V0;
    switch (info.sw_stage) {
    case SwStage::Vertex: {
        if (runtime_info.IsMesh()) {
            EmitMeshPrologue();
            break;
        }
        if (runtime_info.hw.vs.ngg) {
            // The PS5's vertex shader: Vulkan assembles the primitives, so
            // each wave is one NGG subgroup of a full wave of vertices and no primitives. s2 has
            // the subgroup's vertex count in bits 12 to 20, s3 the wave's in bits 0 to 7 and the
            // subgroup's wave count in 28 to 31. v5 has the vertex index and v8 the instance.
            if (CullsPrimitives()) {
                // One vertex, and one primitive made of it.
                ir.SetScalarReg(IR::ScalarReg::S2, ir.Imm32((1u << 12) | (1u << 22)));
                ir.SetScalarReg(IR::ScalarReg::S3, ir.Imm32(1u | (1u << 8) | (1u << 28)));
                ir.SetVectorReg(IR::VectorReg::V0, ir.Imm32(0u));
                ir.SetVectorReg(IR::VectorReg::V1, ir.Imm32(0u));
            } else {
                const u32 wave_size = runtime_info.props.wave32 ? 32 : 64;
                ir.SetScalarReg(IR::ScalarReg::S2, ir.Imm32(wave_size << 12));
                ir.SetScalarReg(IR::ScalarReg::S3, ir.Imm32(wave_size | (1u << 28)));
            }
            IR::U32 vertex_id = ir.GetAttributeU32(IR::Attribute::VertexId);
            IR::U32 instance_id = ir.GetAttributeU32(IR::Attribute::InstanceId);
            if (runtime_info.sw.vs.is_indirect) {
                // An indirect draw's first vertex and instance go to user data, if the game says
                // so, and the shader adds them.
                const IR::U32 base_vertex = ir.GetAttributeU32(IR::Attribute::BaseVertex);
                const IR::U32 base_instance = ir.GetAttributeU32(IR::Attribute::BaseInstance);
                const auto set_user_data = [&](u32 reg, const IR::U32& value) {
                    constexpr u32 FirstRegister = 0x8C;
                    if (reg != 0) {
                        ir.SetScalarReg(IR::ScalarReg(runtime_info.props.user_data_sgpr) +
                                            static_cast<int>(reg - FirstRegister),
                                        value);
                    }
                };
                set_user_data(runtime_info.sw.vs.vertex_sgpr_offset, base_vertex);
                set_user_data(runtime_info.sw.vs.instance_sgpr_offset, base_instance);
                vertex_id = ir.ISub(vertex_id, base_vertex);
                instance_id = ir.ISub(instance_id, base_instance);
            } else {
                // The draw is given what the user data have, for the vertex input, and the shader
                // adds it again.
                const auto subtract = [&](const IR::U32& index, s8 ud) -> IR::U32 {
                    if (ud < 0) {
                        return index;
                    }
                    return ir.ISub(index, ir.GetUserData(IR::ScalarReg(ud)));
                };
                vertex_id = subtract(vertex_id, info.first_vertex_ud);
                instance_id = subtract(instance_id, info.first_instance_ud);
            }
            ir.SetVectorReg(IR::VectorReg::V5, vertex_id);
            ir.SetVectorReg(IR::VectorReg::V8, instance_id);
            break;
        }
        const s8 base_vertex_sgpr =
            UdRegFromShOffset(runtime_info.sw.vs.vertex_sgpr_offset, info.hw_stage);
        if (base_vertex_sgpr != -1) {
            ir.SetScalarReg(IR::ScalarReg(base_vertex_sgpr),
                            ir.GetAttributeU32(IR::Attribute::BaseVertex));
        }
        const s8 base_instance_sgpr =
            UdRegFromShOffset(runtime_info.sw.vs.instance_sgpr_offset, info.hw_stage);
        if (base_instance_sgpr != -1) {
            ir.SetScalarReg(IR::ScalarReg(base_instance_sgpr),
                            ir.GetAttributeU32(IR::Attribute::BaseInstance));
        }

        const bool is_indirect = runtime_info.sw.vs.is_indirect;

        IR::U32 vertex_id = ir.GetAttributeU32(IR::Attribute::VertexId);
        if (is_indirect && (fetch_data.Empty() || fetch_data.vertex_offset_sgpr == -1)) {
            vertex_id = ir.ISub(vertex_id, ir.GetAttributeU32(IR::Attribute::BaseVertex));
        } else if (base_vertex_sgpr != -1) {
            ASSERT_MSG(fetch_data.vertex_offset_sgpr == base_vertex_sgpr,
                       "Fetch shader in indirect draw uses wrong base vertex");
        }

        IR::U32 instance_id = ir.GetAttributeU32(IR::Attribute::InstanceId);
        if (is_indirect && (fetch_data.Empty() || fetch_data.instance_offset_sgpr == -1)) {
            instance_id = ir.ISub(instance_id, ir.GetAttributeU32(IR::Attribute::BaseInstance));
        } else if (base_instance_sgpr != -1) {
            ASSERT_MSG(fetch_data.instance_offset_sgpr == base_instance_sgpr,
                       "Fetch shader in indirect draw uses wrong base instance");
        }

        // v0: vertex ID, always present
        ir.SetVectorReg(dst_vreg++, vertex_id);

        if (info.hw_stage == HwStage::Local) {
            // v1: rel patch ID
            if (runtime_info.props.num_input_vgprs > 0) {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
            // v2: unknown
            if (runtime_info.props.num_input_vgprs > 1) {
                ++dst_vreg;
            }
        } else {
            // v1: instance ID, step rate 0
            if (runtime_info.props.num_input_vgprs > 0) {
                if (runtime_info.sw.vs.step_rate_0 != 0) {
                    ir.SetVectorReg(dst_vreg++,
                                    ir.IDiv(instance_id, ir.Imm32(runtime_info.sw.vs.step_rate_0)));
                } else {
                    ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
                }
            }
            // v2: instance ID, step rate 1
            if (runtime_info.props.num_input_vgprs > 1) {
                if (runtime_info.sw.vs.step_rate_1 != 0) {
                    ir.SetVectorReg(dst_vreg++,
                                    ir.IDiv(instance_id, ir.Imm32(runtime_info.sw.vs.step_rate_1)));
                } else {
                    ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
                }
            }
        }

        // v3: instance ID, plain
        if (runtime_info.props.num_input_vgprs > 2) {
            ir.SetVectorReg(dst_vreg++, instance_id);
        }
        break;
    }
    case SwStage::Fragment: {
        dst_vreg =
            IterateBarycentrics(runtime_info, [this](u32 vreg, IR::Attribute attrib, u32 comp) {
                if (profile.supports_amd_shader_explicit_vertex_parameter ||
                    profile.supports_fragment_shader_barycentric) {
                    ir.SetVectorReg(IR::VectorReg(vreg), ir.GetAttribute(attrib, comp));
                }
            });
        const auto addr_flags = runtime_info.hw.fs.addr_flags;
        const auto en_flags = runtime_info.hw.fs.en_flags;
        IR::U32 aa_mask;
        if (runtime_info.hw.fs.aa_mask_per_pixel) {
            const auto& masks = runtime_info.hw.fs.aa_mask;
            const IR::U32 x{ir.ConvertFToU(32, ir.GetAttribute(IR::Attribute::FragCoord, 0))};
            const IR::U32 y{ir.ConvertFToU(32, ir.GetAttribute(IR::Attribute::FragCoord, 1))};
            const IR::U32 row{ir.Select(ir.IEqual(ir.BitwiseAnd(y, ir.Imm32(1u)), ir.Imm32(0u)),
                                        ir.Imm32(u32{masks[0]} | (u32{masks[1]} << 16)),
                                        ir.Imm32(u32{masks[2]} | (u32{masks[3]} << 16)))};
            const IR::U32 offset{ir.ShiftLeftLogical(ir.BitwiseAnd(x, ir.Imm32(1u)), ir.Imm32(4u))};
            aa_mask = ir.BitFieldExtract(row, offset, ir.Imm32(16u));
            ir.Discard(ir.IEqual(aa_mask, ir.Imm32(0u)));
        }
        if (addr_flags.pos_x_float_ena) {
            if (en_flags.pos_x_float_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttribute(IR::Attribute::FragCoord, 0));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.pos_y_float_ena) {
            if (en_flags.pos_y_float_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttribute(IR::Attribute::FragCoord, 1));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.pos_z_float_ena) {
            if (en_flags.pos_z_float_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttribute(IR::Attribute::FragCoord, 2));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.pos_w_float_ena) {
            if (en_flags.pos_w_float_ena) {
                ir.SetVectorReg(dst_vreg++,
                                ir.FPRecip(ir.GetAttribute(IR::Attribute::FragCoord, 3)));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.front_face_ena) {
            if (en_flags.front_face_ena) {
                const IR::U1 front_face = ir.GetAttributeU1(IR::Attribute::IsFrontFace);
                if (runtime_info.hw.fs.front_face_all_bits) {
                    ir.SetVectorReg(dst_vreg++,
                                    IR::U32{ir.Select(front_face, ir.Imm32(1), ir.Imm32(0))});
                } else {
                    ir.SetVectorReg(dst_vreg++, IR::F32{ir.Select(front_face, ir.Imm32(1.0f),
                                                                  ir.Imm32(-1.0f))});
                }
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
        }
        if (addr_flags.ancillary_ena) {
            if (en_flags.ancillary_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::PackedAncillary));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
        }
        if (addr_flags.sample_coverage_ena) {
            if (en_flags.sample_coverage_ena) {
                const u32 num_samples = std::clamp<u32>(runtime_info.hw.fs.num_samples, 1U, 16U);
                IR::U32 coverage = ir.Imm32(1U);
                if (num_samples > 1) {
                    const u32 valid_samples = (1U << num_samples) - 1U;
                    coverage = ir.BitwiseAnd(ir.GetAttributeU32(IR::Attribute::SampleMask),
                                             ir.Imm32(valid_samples));
                }
                if (!aa_mask.IsEmpty()) {
                    coverage = ir.BitwiseAnd(coverage, aa_mask);
                }
                const IR::U1 is_helper = ir.GetAttributeU1(IR::Attribute::IsHelperInvocation);
                ir.SetVectorReg(dst_vreg++, IR::U32{ir.Select(is_helper, ir.Imm32(0U), coverage)});
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
        }
        if (!aa_mask.IsEmpty()) {
            ir.SetAttribute(IR::Attribute::SampleMask, ir.BitCast<IR::F32>(aa_mask));
        }
        break;
    }
    case SwStage::TessellationControl: {
        ir.SetVectorReg(IR::VectorReg::V0, ir.GetAttributeU32(IR::Attribute::PrimitiveId));
        // Should be laid out like:
        // [0:8]: patch id within VGT
        // [8:12]: output control point id
        ir.SetVectorReg(IR::VectorReg::V1,
                        ir.GetAttributeU32(IR::Attribute::PackedHullInvocationInfo));

        if (runtime_info.sw.tcs.offchip_lds_enable) {
            // No off-chip tessellation has been observed yet. If this survives dead code elim,
            // revisit
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::OffChipLdsBase));
        }
        ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::TessFactorsBufferBase));

        break;
    }
    case SwStage::TessellationEval:
        ir.SetVectorReg(IR::VectorReg::V0,
                        ir.GetAttribute(IR::Attribute::TessellationEvaluationPointU));
        ir.SetVectorReg(IR::VectorReg::V1,
                        ir.GetAttribute(IR::Attribute::TessellationEvaluationPointV));
        // V2 is similar to PrimitiveID but not the same. It seems to only be used in
        // compiler-generated address calculations. Its probably the patch id within the
        // patches running locally on a given VGT (or CU, whichever is the granularity of LDS
        // memory)
        // Set to 0. See explanation in comment describing hull/domain passes
        ir.SetVectorReg(IR::VectorReg::V2, ir.Imm32(0u));
        // V3 is the actual PrimitiveID as intended by the shader author.
        ir.SetVectorReg(IR::VectorReg::V3, ir.GetAttributeU32(IR::Attribute::PrimitiveId));
        break;
    case SwStage::Compute:
        ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 0));
        ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 1));
        ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 2));

        if (runtime_info.hw.cs.tgid_enable[0]) {
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::WorkgroupId, 0));
        }
        if (runtime_info.hw.cs.tgid_enable[1]) {
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::WorkgroupId, 1));
        }
        if (runtime_info.hw.cs.tgid_enable[2]) {
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::WorkgroupId, 2));
        }
        if (runtime_info.hw.cs.tg_size_en) {
            // {first_wavefront, 14’b0000, ordered_append_term[10:0],
            // threadgroup_size_in_wavefronts[5:0]}
            const auto [size_x, size_y, size_z] = runtime_info.hw.cs.workgroup_size;
            const u32 num_waves =
                Common::DivCeil(size_x * size_y * size_z, runtime_info.props.wave32 ? 32u : 64u);
            ASSERT(num_waves < (1 << 6));
            IR::U32 threadgroup_info = ir.Imm32(num_waves);

            const IR::U32 workgroup_index{ir.GetAttributeU32(IR::Attribute::WorkgroupIndex)};
            const IR::U32 wave_id{runtime_info.props.wave32 ? ir.SubgroupId() : ir.WaveId()};
            const IR::U32 append_term{
                ir.IAdd(wave_id, ir.IMul(workgroup_index, ir.Imm32(num_waves)))};
            threadgroup_info =
                ir.BitFieldInsert(threadgroup_info, append_term, ir.Imm32(6), ir.Imm32(11));

            const IR::U32 first_wave{
                ir.Select(ir.IEqual(wave_id, ir.Imm32(0u)), ir.Imm32(1), ir.Imm32(0))};
            threadgroup_info =
                ir.BitFieldInsert(threadgroup_info, first_wave, ir.Imm32(31), ir.Imm32(1));

            ir.SetScalarReg(dst_sreg++, threadgroup_info);
        }
        break;
    case SwStage::Geometry:
        // The GS wave receives one ES vertex offset per input primitive vertex in V0-V6, with
        // the primitive id in V2. The offset count is a property of the input primitive type;
        // adjacency primitives carry up to 6 vertices.
        switch (runtime_info.hw.gs.in_primitive) {
        case AmdGpu::PrimitiveType::AdjTriangleList:
        case AmdGpu::PrimitiveType::AdjTriangleStrip:
            ir.SetVectorReg(IR::VectorReg::V6, ir.Imm32(5u)); // vertex 5
            ir.SetVectorReg(IR::VectorReg::V5, ir.Imm32(4u)); // vertex 4
            [[fallthrough]];
        case AmdGpu::PrimitiveType::AdjLineList:
        case AmdGpu::PrimitiveType::AdjLineStrip:
            ir.SetVectorReg(IR::VectorReg::V4, ir.Imm32(3u)); // vertex 3
            [[fallthrough]];
        case AmdGpu::PrimitiveType::TriangleList:
        case AmdGpu::PrimitiveType::TriangleStrip:
        case AmdGpu::PrimitiveType::RectList:
        case AmdGpu::PrimitiveType::RectList2D:
            ir.SetVectorReg(IR::VectorReg::V3, ir.Imm32(2u)); // vertex 2
            [[fallthrough]];
        case AmdGpu::PrimitiveType::LineList:
        case AmdGpu::PrimitiveType::LineStrip:
            ir.SetVectorReg(IR::VectorReg::V1, ir.Imm32(1u)); // vertex 1
            [[fallthrough]];
        default:
            ir.SetVectorReg(IR::VectorReg::V0, ir.Imm32(0u)); // vertex 0
            break;
        }
        ir.SetVectorReg(IR::VectorReg::V2, ir.GetAttributeU32(IR::Attribute::PrimitiveId));
        break;
    default:
        UNREACHABLE_MSG("Unknown shader stage");
    }
}

IR::VectorReg Translator::GetScratchVgpr(u32 offset) {
    const auto [it, is_new] = vgpr_map.try_emplace(offset);
    if (is_new) {
        ASSERT_MSG(next_vgpr_num < 256, "Out of VGPRs");
        const auto new_vgpr = static_cast<IR::VectorReg>(next_vgpr_num++);
        it->second = new_vgpr;
    }
    return it->second;
}

// Where an SDWA operand's byte or half starts, and its bits: all 32 without one.
static std::pair<u32, u32> SubDwordBits(SdwaSelector selector) {
    const u32 index = static_cast<u32>(selector);
    if (selector <= SdwaSelector::Byte3) {
        return {index * 8, 8};
    }
    if (selector <= SdwaSelector::Word1) {
        return {(index - static_cast<u32>(SdwaSelector::Word0)) * 16, 16};
    }
    return {0, 32};
}

IR::U32 Translator::SelectSubDword(const InstOperand& operand, const IR::U32& value) {
    const auto [offset, width] = SubDwordBits(operand.sdwa_sel);
    if (width == 32) {
        return value;
    }
    return ir.BitFieldExtract(value, ir.Imm32(offset), ir.Imm32(width),
                              operand.input_modifier.sext);
}

IR::U32 Translator::InsertSubDword(const InstOperand& operand, const IR::U32& value) {
    const auto [offset, width] = SubDwordBits(operand.sdwa_sel);
    if (width == 32) {
        return value;
    }
    switch (operand.sdwa_dst) {
    case SdwaDstUnused::Pad:
        return ir.ShiftLeftLogical(ir.BitFieldExtract(value, ir.Imm32(0u), ir.Imm32(width)),
                                   ir.Imm32(offset));
    case SdwaDstUnused::Sext:
        return ir.ShiftLeftLogical(ir.BitFieldExtract(value, ir.Imm32(0u), ir.Imm32(width), true),
                                   ir.Imm32(offset));
    case SdwaDstUnused::Preserve:
        ASSERT(operand.field == OperandField::VectorGPR);
        return ir.BitFieldInsert(ir.GetVectorReg(IR::VectorReg(operand.code)), value,
                                 ir.Imm32(offset), ir.Imm32(width));
    default:
        UNREACHABLE_MSG("Invalid SDWA destination");
    }
}

template <typename T>
T Translator::GetSrc(const InstOperand& operand) {
    constexpr bool is_float = std::is_same_v<T, IR::F32>;

    const auto get_imm = [&](auto value) -> T {
        if constexpr (is_float) {
            return ir.Imm32(std::bit_cast<float>(value));
        } else {
            return ir.Imm32(std::bit_cast<u32>(value));
        }
    };

    T value{};
    switch (operand.field) {
    case OperandField::ScalarGPR:
        value = ir.GetScalarReg<T>(IR::ScalarReg(operand.code));
        break;
    case OperandField::VectorGPR:
        value = ir.GetVectorReg<T>(IR::VectorReg(operand.code));
        if (operand.dpp) {
            if constexpr (is_float) {
                value = ir.BitCast<IR::F32>(ReadDpp(ir.BitCast<IR::U32>(value), *operand.dpp));
            } else {
                value = ReadDpp(value, *operand.dpp);
            }
        }
        break;
    case OperandField::Null:
    case OperandField::ConstZero:
        value = get_imm(0U);
        break;
    case OperandField::SignedConstIntPos:
        value = get_imm(operand.code - SignedConstIntPosMin + 1);
        break;
    case OperandField::SignedConstIntNeg:
        value = get_imm(-s32(operand.code) + SignedConstIntNegMin - 1);
        break;
    case OperandField::LiteralConst:
        value = get_imm(operand.code);
        break;
    case OperandField::ConstFloatPos_1_0:
        value = get_imm(1.f);
        break;
    case OperandField::ConstFloatPos_0_5:
        value = get_imm(0.5f);
        break;
    case OperandField::ConstFloatPos_2_0:
        value = get_imm(2.0f);
        break;
    case OperandField::ConstFloatPos_4_0:
        value = get_imm(4.0f);
        break;
    case OperandField::ConstFloatNeg_0_5:
        value = get_imm(-0.5f);
        break;
    case OperandField::ConstFloatNeg_1_0:
        value = get_imm(-1.0f);
        break;
    case OperandField::ConstFloatNeg_2_0:
        value = get_imm(-2.0f);
        break;
    case OperandField::ConstFloatNeg_4_0:
        value = get_imm(-4.0f);
        break;
    case OperandField::Inv2Pi:
        value = get_imm(static_cast<float>(1.0f / (2.0f * std::numbers::pi)));
        break;
    case OperandField::Sdwa:
        UNREACHABLE_MSG("unhandled SDWA");
    case OperandField::Dpp:
        UNREACHABLE_MSG("unhandled DPP");
    case OperandField::VccLo:
        if constexpr (is_float) {
            value = ir.BitCast<IR::F32>(ir.GetVccLo());
        } else {
            value = ir.GetVccLo();
        }
        break;
    case OperandField::VccHi:
        if constexpr (is_float) {
            value = ir.BitCast<IR::F32>(ir.GetVccHi());
        } else {
            value = ir.GetVccHi();
        }
        break;
    case OperandField::M0:
        if constexpr (is_float) {
            value = ir.BitCast<IR::F32>(ir.GetM0());
        } else {
            value = ir.GetM0();
        }
        break;
    case OperandField::Scc:
        if constexpr (is_float) {
            value =
                ir.BitCast<IR::F32>(IR::U32{ir.Select(ir.GetScc(), ir.Imm32(1u), ir.Imm32(0u))});
        } else {
            value = IR::U32{ir.Select(ir.GetScc(), ir.Imm32(1u), ir.Imm32(0u))};
        }
        break;
    case OperandField::ExecLo:
        if constexpr (is_float) {
            value = ir.BitCast<IR::F32>(
                IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(ir.Ballot(ir.GetExec())), 0)});
        } else {
            value = IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(ir.Ballot(ir.GetExec())), 0)};
        }
        break;
    case OperandField::ExecHi:
        if constexpr (is_float) {
            value = ir.BitCast<IR::F32>(
                IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(ir.Ballot(ir.GetExec())), 1)});
        } else {
            value = IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(ir.Ballot(ir.GetExec())), 1)};
        }
        break;
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }

    if constexpr (is_float) {
        if (operand.sdwa_sel < SdwaSelector::Dword) {
            value = ir.BitCast<IR::F32>(SelectSubDword(operand, ir.BitCast<IR::U32>(value)));
        }
        if (operand.input_modifier.abs) {
            value = ir.FPAbs(value);
        }
        if (operand.input_modifier.neg) {
            value = ir.FPNeg(value);
        }
    } else {
        value = SelectSubDword(operand, value);
        // A 16-bit float that a half has keeps its sign below the register's.
        const bool is_half =
            operand.sdwa_sel == SdwaSelector::Word0 || operand.sdwa_sel == SdwaSelector::Word1;
        const u32 sign = is_half ? 0x8000u : 0x80000000u;
        if (operand.input_modifier.abs) {
            value = ir.BitwiseAnd(value, ir.Imm32(sign - 1));
        }
        if (operand.input_modifier.neg) {
            value = ir.BitwiseXor(value, ir.Imm32(sign));
        }
    }
    return value;
}

template IR::U32 Translator::GetSrc<IR::U32>(const InstOperand&);
template IR::F32 Translator::GetSrc<IR::F32>(const InstOperand&);

template <typename T, bool is_signed>
T Translator::GetSrc16(const InstOperand& operand) {
    constexpr bool is_float = std::is_same_v<T, IR::F32>;

    const auto get_imm = [&](auto value) -> T {
        if constexpr (is_float) {
            return ir.Imm32(std::bit_cast<float>(value));
        } else {
            return ir.Imm32(std::bit_cast<u32>(value));
        }
    };

    const auto number_format = []() -> AmdGpu::NumberFormat {
        if constexpr (is_float) {
            return AmdGpu::NumberFormat::Float;
        } else {
            return AmdGpu::NumberFormat::Uint;
        }
    }();

    const auto bitcast_to_u = [&](auto value) -> IR::U32 {
        if constexpr (is_float) {
            return ir.BitCast<IR::U32>(value);
        } else {
            return value;
        }
    };

    const auto cast = [&](auto value) -> T {
        if constexpr (is_float) {
            return value;
        } else {
            return ir.BitFieldExtract(ir.BitCast<IR::U32>(value), ir.Imm32(0), ir.Imm32(16),
                                      is_signed);
        }
    };

    const auto op_sel = operand.op_sel.op_sel;

    T value{};
    switch (operand.field) {
    case OperandField::ScalarGPR: {
        const auto f = ir.GetScalarReg<T>(IR::ScalarReg(operand.code));
        value = cast(IR::F32{ir.CompositeExtract(
            ir.Unpack2x16(number_format, SelectSubDword(operand, bitcast_to_u(f))),
            op_sel ? 1 : 0)});
        break;
    }
    case OperandField::VectorGPR: {
        IR::U32 v = bitcast_to_u(ir.GetVectorReg<T>(IR::VectorReg(operand.code)));
        if (operand.dpp) {
            v = ReadDpp(v, *operand.dpp);
        }
        value = cast(IR::F32{ir.CompositeExtract(
            ir.Unpack2x16(number_format, SelectSubDword(operand, v)), op_sel ? 1 : 0)});
        break;
    }
    case OperandField::ConstZero:
        value = get_imm(0U);
        break;
    case OperandField::SignedConstIntPos:
        value = get_imm(operand.code - SignedConstIntPosMin + 1);
        break;
    case OperandField::SignedConstIntNeg:
        value = get_imm(-s32(operand.code) + SignedConstIntNegMin - 1);
        break;
    case OperandField::LiteralConst:
        if constexpr (is_float) {
            // It's a 16-bit float too.
            value = IR::F32{
                ir.CompositeExtract(ir.Unpack2x16(number_format, ir.Imm32(operand.code)), 0)};
        } else {
            value = get_imm(operand.code);
        }
        break;
    case OperandField::ConstFloatPos_1_0:
        value = get_imm(1.f);
        break;
    case OperandField::ConstFloatPos_0_5:
        value = get_imm(0.5f);
        break;
    case OperandField::ConstFloatPos_2_0:
        value = get_imm(2.0f);
        break;
    case OperandField::ConstFloatPos_4_0:
        value = get_imm(4.0f);
        break;
    case OperandField::ConstFloatNeg_0_5:
        value = get_imm(-0.5f);
        break;
    case OperandField::ConstFloatNeg_1_0:
        value = get_imm(-1.0f);
        break;
    case OperandField::ConstFloatNeg_2_0:
        value = get_imm(-2.0f);
        break;
    case OperandField::ConstFloatNeg_4_0:
        value = get_imm(-4.0f);
        break;
    case OperandField::Inv2Pi:
        value = get_imm(static_cast<float>(1.0f / (2.0f * std::numbers::pi)));
        break;
    case OperandField::Sdwa:
        LOG_ERROR(Render_Recompiler, "unhandled SDWA");
        value = get_imm(0U);
        break;
    case OperandField::Dpp:
        LOG_ERROR(Render_Recompiler, "unhandled DPP");
        value = get_imm(0U);
        break;
    case OperandField::VccLo:
        if constexpr (is_float) {
            value = IR::F32{
                ir.CompositeExtract(ir.Unpack2x16(number_format, ir.GetVccLo()), op_sel ? 1 : 0)};
        } else {
            value = cast(IR::F32{ir.CompositeExtract(
                ir.Unpack2x16(number_format, bitcast_to_u(ir.GetVccLo())), op_sel ? 1 : 0)});
        }
        break;
    case OperandField::VccHi:
        if constexpr (is_float) {
            value = IR::F32{
                ir.CompositeExtract(ir.Unpack2x16(number_format, ir.GetVccHi()), op_sel ? 1 : 0)};
        } else {
            value = cast(IR::F32{ir.CompositeExtract(
                ir.Unpack2x16(number_format, bitcast_to_u(ir.GetVccHi())), op_sel ? 1 : 0)});
        }
        break;
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }

    if constexpr (is_float) {
        if (operand.input_modifier.abs) {
            value = ir.FPAbs(value);
        }
        if (operand.input_modifier.neg) {
            value = ir.FPNeg(value);
        }
    } else {
        if (operand.input_modifier.abs) {
            value = ir.BitwiseAnd(value, ir.Imm32(0x7FFFFFFFu));
        }
        if (operand.input_modifier.neg) {
            value = ir.BitwiseXor(value, ir.Imm32(0x80000000u));
        }
    }
    return value;
}

template IR::U32 Translator::GetSrc16<IR::U32, false>(const InstOperand&);
template IR::U32 Translator::GetSrc16<IR::U32, true>(const InstOperand&);
template IR::F32 Translator::GetSrc16<IR::F32, false>(const InstOperand&);

IR::F32 Translator::GetSrcMix(const InstOperand& operand) {
    const auto get_imm = [&](auto value) -> IR::F32 {
        return ir.Imm32(std::bit_cast<float>(value));
    };

    const auto extract = [&](auto value) -> IR::F32 {
        const auto getter_u = [&]() {
            if constexpr (std::same_as<decltype(value), IR::ScalarReg>) {
                return ir.GetScalarReg<IR::U32>(value);
            } else {
                return ir.GetVectorReg<IR::U32>(value);
            }
        }();
        if (!operand.op_sel.op_sel_hi) {
            if constexpr (std::same_as<decltype(value), IR::ScalarReg>) {
                return ir.GetScalarReg<IR::F32>(value);
            } else {
                return ir.GetVectorReg<IR::F32>(value);
            }
        } else if (operand.op_sel.op_sel) {
            return IR::F32{
                ir.CompositeExtract(ir.Unpack2x16(AmdGpu::NumberFormat::Float, getter_u), 1)};
        } else {
            return IR::F32{
                ir.CompositeExtract(ir.Unpack2x16(AmdGpu::NumberFormat::Float, getter_u), 0)};
        }
    };

    const auto extract_special = [&](const IR::U32& value) -> IR::F32 {
        if (!operand.op_sel.op_sel_hi) {
            return ir.BitCast<IR::F32>(value);
        }
        const u32 half = operand.op_sel.op_sel ? 1 : 0;
        return IR::F32{
            ir.CompositeExtract(ir.Unpack2x16(AmdGpu::NumberFormat::Float, value), half)};
    };

    IR::F32 value{};
    switch (operand.field) {
    case OperandField::ScalarGPR:
        value = extract(IR::ScalarReg(operand.code));
        break;
    case OperandField::VectorGPR:
        value = extract(IR::VectorReg(operand.code));
        break;
    case OperandField::ConstZero:
        value = get_imm(0U);
        break;
    case OperandField::SignedConstIntPos:
        value = get_imm(operand.code - SignedConstIntPosMin + 1);
        break;
    case OperandField::SignedConstIntNeg:
        value = get_imm(-s32(operand.code) + SignedConstIntNegMin - 1);
        break;
    case OperandField::LiteralConst:
        value = extract_special(ir.Imm32(operand.code));
        break;
    case OperandField::ConstFloatPos_1_0:
        value = get_imm(1.f);
        break;
    case OperandField::ConstFloatPos_0_5:
        value = get_imm(0.5f);
        break;
    case OperandField::ConstFloatPos_2_0:
        value = get_imm(2.0f);
        break;
    case OperandField::ConstFloatPos_4_0:
        value = get_imm(4.0f);
        break;
    case OperandField::ConstFloatNeg_0_5:
        value = get_imm(-0.5f);
        break;
    case OperandField::ConstFloatNeg_1_0:
        value = get_imm(-1.0f);
        break;
    case OperandField::ConstFloatNeg_2_0:
        value = get_imm(-2.0f);
        break;
    case OperandField::ConstFloatNeg_4_0:
        value = get_imm(-4.0f);
        break;
    case OperandField::VccLo:
        value = extract_special(ir.GetVccLo());
        break;
    case OperandField::VccHi:
        value = extract_special(ir.GetVccHi());
        break;
    case OperandField::M0:
        value = extract_special(ir.GetM0());
        break;
    case OperandField::Scc:
        UNREACHABLE();
        break;
    case OperandField::Inv2Pi:
        value = get_imm(static_cast<float>(1.0f / (2.0f * std::numbers::pi)));
        break;
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }

    if (operand.input_modifier.neg_hi) {
        value = ir.FPAbs(value);
    }
    if (operand.input_modifier.neg) {
        value = ir.FPNeg(value);
    }
    return value;
}

template <typename T>
T Translator::GetSrc64(const InstOperand& operand) {
    constexpr bool is_float = std::is_same_v<T, IR::F64>;

    const auto get_imm = [&](auto value) -> T {
        if constexpr (is_float) {
            return ir.Imm64(std::bit_cast<double>(value));
        } else {
            return ir.Imm64(std::bit_cast<u64>(value));
        }
    };

    T value{};
    switch (operand.field) {
    case OperandField::ScalarGPR: {
        const auto value_lo = ir.GetScalarReg(IR::ScalarReg(operand.code));
        const auto value_hi = ir.GetScalarReg(IR::ScalarReg(operand.code + 1));
        if constexpr (is_float) {
            value = ir.PackDouble2x32(ir.CompositeConstruct(value_lo, value_hi));
        } else {
            value = ir.PackUint2x32(ir.CompositeConstruct(value_lo, value_hi));
        }
        break;
    }
    case OperandField::VectorGPR: {
        const auto value_lo = ir.GetVectorReg(IR::VectorReg(operand.code));
        const auto value_hi = ir.GetVectorReg(IR::VectorReg(operand.code + 1));
        if constexpr (is_float) {
            value = ir.PackDouble2x32(ir.CompositeConstruct(value_lo, value_hi));
        } else {
            value = ir.PackUint2x32(ir.CompositeConstruct(value_lo, value_hi));
        }
        break;
    }
    case OperandField::Null:
    case OperandField::ConstZero:
        value = get_imm(0ULL);
        break;
    case OperandField::SignedConstIntPos:
        value = get_imm(s64(operand.code) - SignedConstIntPosMin + 1);
        break;
    case OperandField::SignedConstIntNeg:
        value = get_imm(-s64(operand.code) + SignedConstIntNegMin - 1);
        break;
    case OperandField::LiteralConst:
        if constexpr (is_float) {
            value = get_imm(u64(operand.code) << 32);
        } else {
            value = get_imm(u64(operand.code));
        }
        break;
    case OperandField::ConstFloatPos_1_0:
        value = get_imm(1.0);
        break;
    case OperandField::ConstFloatPos_0_5:
        value = get_imm(0.5);
        break;
    case OperandField::ConstFloatPos_2_0:
        value = get_imm(2.0);
        break;
    case OperandField::ConstFloatPos_4_0:
        value = get_imm(4.0);
        break;
    case OperandField::ConstFloatNeg_0_5:
        value = get_imm(-0.5);
        break;
    case OperandField::ConstFloatNeg_1_0:
        value = get_imm(-1.0);
        break;
    case OperandField::ConstFloatNeg_2_0:
        value = get_imm(-2.0);
        break;
    case OperandField::ConstFloatNeg_4_0:
        value = get_imm(-4.0);
        break;
    case OperandField::VccLo:
        if constexpr (is_float) {
            value = ir.PackDouble2x32(ir.CompositeConstruct(ir.GetVccLo(), ir.GetVccHi()));
        } else {
            value = ir.PackUint2x32(ir.CompositeConstruct(ir.GetVccLo(), ir.GetVccHi()));
        }
        break;
    case OperandField::ExecLo:
        if constexpr (is_float) {
            UNREACHABLE();
        } else {
            value = ir.Ballot(ir.GetExec());
        }
        break;
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }

    if constexpr (is_float) {
        if (operand.input_modifier.abs) {
            value = ir.FPAbs(value);
        }
        if (operand.input_modifier.neg) {
            value = ir.FPNeg(value);
        }
    } else {
        // GCN VOP3 abs/neg modifier bits operate on the sign bit (bit 63 for
        // 64-bit values). Unpack, modify the high dword's bit 31, repack.
        if (operand.input_modifier.abs) {
            const auto unpacked = ir.UnpackUint2x32(value);
            const auto lo = IR::U32{ir.CompositeExtract(unpacked, 0)};
            const auto hi = IR::U32{ir.CompositeExtract(unpacked, 1)};
            const auto hi_abs = ir.BitwiseAnd(hi, ir.Imm32(0x7FFFFFFFu));
            value = ir.PackUint2x32(ir.CompositeConstruct(lo, hi_abs));
        }
        if (operand.input_modifier.neg) {
            const auto unpacked = ir.UnpackUint2x32(value);
            const auto lo = IR::U32{ir.CompositeExtract(unpacked, 0)};
            const auto hi = IR::U32{ir.CompositeExtract(unpacked, 1)};
            const auto hi_neg = ir.BitwiseXor(hi, ir.Imm32(0x80000000u));
            value = ir.PackUint2x32(ir.CompositeConstruct(lo, hi_neg));
        }
    }
    return value;
}

template IR::U64 Translator::GetSrc64<IR::U64>(const InstOperand&);
template IR::F64 Translator::GetSrc64<IR::F64>(const InstOperand&);

template <typename T, bool is_signed>
pk_type<T> Translator::GetSrcPk(const InstOperand& operand) {
    constexpr bool is_float = std::is_same_v<T, IR::F32>;

    constexpr auto number_format = [&]() {
        if constexpr (is_float) {
            return AmdGpu::NumberFormat::Float;
        } else {
            return AmdGpu::NumberFormat::Uint;
        }
    }();

    const auto cast = [&](auto value) -> T {
        if constexpr (is_float) {
            return value;
        } else {
            return ir.BitFieldExtract(ir.BitCast<IR::U32>(value), ir.Imm32(0), ir.Imm32(16),
                                      is_signed);
        }
    };

    const auto extract = [&](auto value) -> pk_type<T> {
        auto v_unpacked = ir.Unpack2x16(number_format, value);
        return {cast(IR::F32{ir.CompositeExtract(v_unpacked, operand.op_sel.op_sel)}),
                cast(IR::F32{ir.CompositeExtract(v_unpacked, operand.op_sel.op_sel_hi)})};
    };

    // An inline constant: a 16-bit float with zeros above it, or 32 bits.
    const auto get_imm = [&](auto value) -> pk_type<T> {
        if constexpr (is_float) {
            auto imm = ir.Imm32(std::bit_cast<float>(value));
            return {operand.op_sel.op_sel ? ir.Imm32(0.f) : imm,
                    operand.op_sel.op_sel_hi ? ir.Imm32(0.f) : imm};
        } else {
            return extract(ir.Imm32(std::bit_cast<u32>(value)));
        }
    };

    pk_type<T> value{};
    switch (operand.field) {
    case OperandField::ScalarGPR: {
        value = extract(ir.GetScalarReg<IR::U32>(IR::ScalarReg(operand.code)));
        break;
    }
    case OperandField::VectorGPR: {
        value = extract(ir.GetVectorReg<IR::U32>(IR::VectorReg(operand.code)));
        break;
    }
    case OperandField::ConstZero: {
        value = get_imm(0U);
        break;
    }
    case OperandField::SignedConstIntPos: {
        value = get_imm(operand.code - SignedConstIntPosMin + 1);
        break;
    }
    case OperandField::SignedConstIntNeg: {
        value = get_imm(-s32(operand.code) + SignedConstIntNegMin - 1);
        break;
    }
    case OperandField::LiteralConst: {
        // It has both halves.
        value = extract(ir.Imm32(operand.code));
        break;
    }
    case OperandField::ConstFloatPos_1_0: {
        value = get_imm(1.f);
        break;
    }
    case OperandField::ConstFloatPos_0_5: {
        value = get_imm(0.5f);
        break;
    }
    case OperandField::ConstFloatPos_2_0: {
        value = get_imm(2.0f);
        break;
    }
    case OperandField::ConstFloatPos_4_0: {
        value = get_imm(4.0f);
        break;
    }
    case OperandField::ConstFloatNeg_0_5: {
        value = get_imm(-0.5f);
        break;
    }
    case OperandField::ConstFloatNeg_1_0: {
        value = get_imm(-1.0f);
        break;
    }
    case OperandField::ConstFloatNeg_2_0: {
        value = get_imm(-2.0f);
        break;
    }
    case OperandField::ConstFloatNeg_4_0: {
        value = get_imm(-4.0f);
        break;
    }
    case OperandField::Inv2Pi: {
        value = get_imm(1.0f / (2.0f * std::numbers::pi_v<float>));
        break;
    }
    case OperandField::VccLo:
        value = extract(ir.GetVccLo());
        break;
    case OperandField::VccHi:
        value = extract(ir.GetVccHi());
        break;
    case OperandField::M0:
        value = extract(ir.GetM0());
        break;
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }

    if constexpr (is_float) {
        if (operand.input_modifier.neg) {
            value.first = ir.FPNeg(value.first);
        }
        if (operand.input_modifier.neg_hi) {
            value.second = ir.FPNeg(value.second);
        }
    } else {
        if (operand.input_modifier.neg) {
            value.first = ir.INeg(value.first);
        }
        if (operand.input_modifier.neg_hi) {
            value.second = ir.INeg(value.second);
        }
    }
    return value;
}

template pk_type<IR::U32> Translator::GetSrcPk<IR::U32, true>(const InstOperand&);
template pk_type<IR::U32> Translator::GetSrcPk<IR::U32, false>(const InstOperand&);
template pk_type<IR::F32> Translator::GetSrcPk<IR::F32, false>(const InstOperand&);

void Translator::SetDst(const InstOperand& operand, const IR::U32F32& value) {
    IR::U32F32 result = value;
    if (value.Type() == IR::Type::F32) {
        if (operand.output_modifier.multiplier != 0.f) {
            result = ir.FPMul(result, ir.Imm32(operand.output_modifier.multiplier));
        }
        if (operand.output_modifier.clamp) {
            if (runtime_info.props.dx10_clamp) {
                result = ir.FPSaturate(result);
            } else {
                result = ir.FPClamp(result, ir.Imm32(0.f), ir.Imm32(1.f));
            }
        }
    }

    if (operand.sdwa_dst != SdwaDstUnused::Invalid && operand.sdwa_sel < SdwaSelector::Dword) {
        const IR::U32 bits{value.Type() == IR::Type::F32 ? ir.BitCast<IR::U32>(IR::F32{result})
                                                         : IR::U32{result}};
        result = InsertSubDword(operand, bits);
    }

    switch (operand.field) {
    case OperandField::Null:
        return;
    case OperandField::ScalarGPR:
        return ir.SetScalarReg(IR::ScalarReg(operand.code), result);
    case OperandField::VectorGPR:
        return ir.SetVectorReg(IR::VectorReg(operand.code), result);
    case OperandField::VccLo:
        return ir.SetVccLo(result);
    case OperandField::VccHi:
        return ir.SetVccHi(result);
    case OperandField::M0:
        return ir.SetM0(result);
    case OperandField::ExecLo: {
        const IR::U32 lo{value.Type() == IR::Type::F32 ? ir.BitCast<IR::U32>(IR::F32{result})
                                                       : IR::U32{result}};
        // A wave of 64 lanes keeps EXEC_HI.
        const IR::U32 hi =
            runtime_info.props.wave32
                ? lo
                : IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(ir.Ballot(ir.GetExec())), 1)};
        return ir.SetExec(ir.InverseBallot(ir.PackUint2x32(ir.CompositeConstruct(lo, hi))));
    }
    default:
        UNREACHABLE_MSG("Unknown field {}", u32(operand.field));
    }
}

template <bool is_signed>
void Translator::SetDst16(const InstOperand& operand, const IR::U32F32& value) {
    IR::U32F32 result = value;
    if (value.Type() == IR::Type::F32) {
        if (operand.output_modifier.multiplier != 0.f) {
            result = ir.FPMul(result, ir.Imm32(operand.output_modifier.multiplier));
        }
        if (operand.output_modifier.clamp) {
            if (runtime_info.props.dx10_clamp) {
                result = ir.FPSaturate(result);
            } else {
                result = ir.FPClamp(result, ir.Imm32(0.f), ir.Imm32(1.f));
            }
        }
    } else {
        if (operand.output_modifier.clamp) {
            if constexpr (is_signed) {
                result = ir.SClamp(result, ir.Imm32(-32768), ir.Imm32(32767));
            } else {
                result = ir.UMin(result, ir.Imm32(0xFFFF));
            }
        }
    }

    const auto cast = [&](auto value) -> IR::U32 {
        if (value.Type() == IR::Type::F32) {
            return ir.UConvert(32, ir.BitCast<IR::U16>(IR::F16{ir.FPConvert(16, value)}));
        } else if (value.Type() == IR::Type::U32) {
            return value;
        } else {
            UNREACHABLE();
        }
    };

    const auto op_sel = operand.op_sel.op_sel;

    switch (operand.field) {
    case OperandField::ScalarGPR: {
        const auto prev_dst = ir.GetScalarReg<IR::U32>(IR::ScalarReg(operand.code));
        const auto result_16 = cast(result);
        const auto new_dst =
            ir.BitFieldInsert(prev_dst, result_16, ir.Imm32(op_sel ? 16 : 0), ir.Imm32(16));
        return ir.SetScalarReg(IR::ScalarReg(operand.code), new_dst);
    }
    case OperandField::VectorGPR: {
        const auto result_16 = cast(result);
        if (operand.sdwa_dst != SdwaDstUnused::Invalid) {
            // The whole register gets the result with zeros above it.
            const IR::U32 bits = ir.BitFieldExtract(result_16, ir.Imm32(0u), ir.Imm32(16u));
            return ir.SetVectorReg(IR::VectorReg(operand.code), InsertSubDword(operand, bits));
        }
        const auto prev_dst = ir.GetVectorReg<IR::U32>(IR::VectorReg(operand.code));
        const auto new_dst =
            ir.BitFieldInsert(prev_dst, result_16, ir.Imm32(op_sel ? 16 : 0), ir.Imm32(16));
        return ir.SetVectorReg(IR::VectorReg(operand.code), new_dst);
    }
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }
}

template void Translator::SetDst16<false>(const InstOperand&, const IR::U32F32& value);
template void Translator::SetDst16<true>(const InstOperand&, const IR::U32F32& value);

// The other half of the register stays.
void Translator::SetVectorRegPart(IR::VectorReg reg, const IR::U32& value, RegPart part) {
    if (part == RegPart::All) {
        return ir.SetVectorReg(reg, value);
    }
    ir.SetVectorReg(reg,
                    ir.BitFieldInsert(ir.GetVectorReg<IR::U32>(reg), value,
                                      ir.Imm32(part == RegPart::High ? 16u : 0u), ir.Imm32(16u)));
}

void Translator::SetDst64(const InstOperand& operand, const IR::U64F64& value_raw) {
    IR::U64F64 value_untyped = value_raw;

    const bool is_float = value_raw.Type() == IR::Type::F64 || value_raw.Type() == IR::Type::F32;
    if (is_float) {
        if (operand.output_modifier.multiplier != 0.f) {
            value_untyped =
                ir.FPMul(value_untyped, ir.Imm64(f64(operand.output_modifier.multiplier)));
        }
        if (operand.output_modifier.clamp) {
            if (runtime_info.props.dx10_clamp) {
                value_untyped = ir.FPSaturate(value_untyped);
            } else {
                value_untyped = ir.FPClamp(value_untyped, ir.Imm32(0.f), ir.Imm32(1.f));
            }
        }
    }

    const auto split = [&] -> std::pair<IR::U32, IR::U32> {
        const IR::Value unpacked{is_float ? ir.UnpackDouble2x32(IR::F64{value_untyped})
                                          : ir.UnpackUint2x32(IR::U64{value_untyped})};
        const IR::U32 lo{ir.CompositeExtract(unpacked, 0U)};
        const IR::U32 hi{ir.CompositeExtract(unpacked, 1U)};
        return {lo, hi};
    };
    switch (operand.field) {
    case OperandField::Null:
        return;
    case OperandField::ScalarGPR: {
        const auto [lo, hi] = split();
        ir.SetScalarReg(IR::ScalarReg(operand.code + 1), hi);
        ir.SetScalarReg(IR::ScalarReg(operand.code), lo);
        break;
    }
    case OperandField::VectorGPR: {
        const auto [lo, hi] = split();
        ir.SetVectorReg(IR::VectorReg(operand.code + 1), hi);
        ir.SetVectorReg(IR::VectorReg(operand.code), lo);
        break;
    }
    case OperandField::VccLo: {
        const auto [lo, hi] = split();
        ir.SetVccLo(lo);
        ir.SetVccHi(hi);
        break;
    }
    case OperandField::ExecLo:
        ir.SetExec(ir.InverseBallot(value_untyped));
        break;
    default:
        UNREACHABLE_MSG("Unexpected operand: {}", std::to_underlying(operand.field));
    }
}

IR::U64 Translator::GetMask32(const InstOperand& operand) {
    // The SGPR twice: each lane finds its bit, on a device with waves of 64 lanes too.
    const IR::U32 mask{GetSrc(operand)};
    return ir.PackUint2x32(ir.CompositeConstruct(mask, mask));
}

IR::U64 Translator::GetMask(const InstOperand& operand) {
    return runtime_info.props.wave32 ? GetMask32(operand) : GetSrc64(operand);
}

void Translator::SetMask(const InstOperand& operand, const IR::U1& lane_bit) {
    const IR::U64 mask{ir.Ballot(lane_bit)};
    if (runtime_info.props.wave32) {
        // The next SGPR isn't part of it.
        SetDst(operand, IR::U32{ir.CompositeExtract(ir.UnpackUint2x32(mask), 0)});
    } else {
        SetDst64(operand, mask);
    }
}

IR::U1 Translator::IsLaneOn(const IR::U32& lane) {
    const IR::U64 exec{ir.Ballot(ir.GetExec())};
    const IR::Value from_lane{ir.UnpackUint2x32(ir.ShiftRightLogical(exec, lane))};
    const IR::U32 is_on{ir.BitwiseAnd(IR::U32{ir.CompositeExtract(from_lane, 0)}, ir.Imm32(1u))};
    return ir.INotEqual(is_on, ir.Imm32(0u));
}

// The lane that a lane reads with DPP, in its quad or its row of 16, and whether it's there and on.
std::pair<IR::U32, IR::U1> Translator::DppSource(const DppOperation& dpp) {
    constexpr u32 RowSize = 16;
    const IR::U32 lane{ir.LaneId()};
    const IR::U32 lane_in_row{ir.BitwiseAnd(lane, ir.Imm32(RowSize - 1))};
    const IR::U32 amount{ir.Imm32(u32{dpp.value})};
    IR::U32 source{lane};
    IR::U1 in_row{ir.Imm1(true)};
    const auto in_same_row = [&](const IR::U32& index) {
        return ir.BitwiseOr(ir.BitwiseAnd(lane, ir.Imm32(~(RowSize - 1))), index);
    };
    switch (dpp.op) {
    case DppCtrl::DppQuadPerm: {
        const IR::U32 shift{ir.ShiftLeftLogical(ir.BitwiseAnd(lane, ir.Imm32(3u)), ir.Imm32(1u))};
        source = ir.BitwiseOr(ir.BitwiseAnd(lane, ir.Imm32(~3u)),
                              ir.BitFieldExtract(amount, shift, ir.Imm32(2u)));
        break;
    }
    case DppCtrl::DppRowShl:
        source = ir.IAdd(lane, amount);
        in_row = ir.ILessThan(lane_in_row, ir.Imm32(RowSize - dpp.value), false);
        break;
    case DppCtrl::DppRowShr:
        source = ir.ISub(lane, amount);
        in_row = ir.IGreaterThanEqual(lane_in_row, amount, false);
        break;
    case DppCtrl::DppRowRor:
        source = in_same_row(ir.BitwiseAnd(ir.ISub(lane, amount), ir.Imm32(RowSize - 1)));
        break;
    case DppCtrl::DppRowMirror:
        source = ir.BitwiseXor(lane, ir.Imm32(15u));
        break;
    case DppCtrl::DppRowHalfMirror:
        source = ir.BitwiseXor(lane, ir.Imm32(7u));
        break;
    case DppCtrl::DppRowShare:
        source = in_same_row(amount);
        break;
    case DppCtrl::DppRowXmask:
        source = ir.BitwiseXor(lane, amount);
        break;
    case DppCtrl::Dpp8: {
        const IR::U32 shift{ir.IMul(ir.BitwiseAnd(lane, ir.Imm32(7u)), ir.Imm32(3u))};
        source = ir.BitwiseOr(ir.BitwiseAnd(lane, ir.Imm32(~7u)),
                              ir.BitFieldExtract(amount, shift, ir.Imm32(3u)));
        break;
    }
    }
    // Outside of the row the lane reads itself, as the device may have no such lane.
    source = IR::U32{ir.Select(in_row, source, lane)};
    // A pixel shader's quads have lanes that are only there for the others to read.
    const bool is_pixel_quad = info.hw_stage == HwStage::Fragment && dpp.IsInQuad();
    if (dpp.fi || is_pixel_quad) {
        return {source, in_row};
    }
    return {source, ir.LogicalAnd(in_row, IsLaneOn(source))};
}

// What a lane reads with DPP: zero from one that isn't there or is off.
IR::U32 Translator::ReadDpp(const IR::U32& value, const DppOperation& dpp) {
    if (dpp.IsIdentity()) {
        return value;
    }
    const auto [source, is_valid] = DppSource(dpp);
    return IR::U32{ir.Select(is_valid, ir.Shuffle(value, source), ir.Imm32(0u))};
}

// Whether a lane writes its result with DPP: its row and bank are in the masks, and, but for those
// that are to read zero, the lane it reads is there.
IR::U1 Translator::DppWrites(const DppOperation& dpp) {
    const IR::U32 lane{ir.LaneId()};
    const auto is_in = [&](u32 mask, const IR::U32& bit) {
        return ir.INotEqual(ir.BitFieldExtract(ir.Imm32(mask), bit, ir.Imm32(1u)), ir.Imm32(0u));
    };
    IR::U1 writes{ir.Imm1(true)};
    if (dpp.row_mask != 0xF) {
        const u32 last_row = runtime_info.props.wave32 ? 1 : 3;
        const IR::U32 row{
            ir.BitwiseAnd(ir.ShiftRightLogical(lane, ir.Imm32(4u)), ir.Imm32(last_row))};
        writes = is_in(dpp.row_mask, row);
    }
    if (dpp.bank_mask != 0xF) {
        writes = ir.LogicalAnd(writes, is_in(dpp.bank_mask, ir.BitwiseAnd(lane, ir.Imm32(3u))));
    }
    if (!dpp.bc && !dpp.IsIdentity()) {
        writes = ir.LogicalAnd(writes, DppSource(dpp).second);
    }
    return writes;
}

void Translator::EmitVectorAluDpp(const GcnInst& inst) {
    const auto& dst = inst.dst[0];
    if (dst.field != OperandField::VectorGPR) {
        LOG_ERROR(Render_Recompiler, "{} writes every lane, though its DPP masks some",
                  magic_enum::enum_name(inst.opcode));
        return EmitVectorAlu(inst);
    }
    const IR::VectorReg reg{dst.code};
    const IR::U1 writes{DppWrites(*inst.src[0].dpp)};
    const IR::U32 old_value{ir.GetVectorReg(reg)};
    EmitVectorAlu(inst);
    ir.SetVectorReg(reg, IR::U32{ir.Select(writes, ir.GetVectorReg(reg), old_value)});
}

template <typename T, bool is_signed>
void Translator::SetDstPk(const InstOperand& operand, const pk_type<T>& value) {
    pk_type<T> v = value;

    if constexpr (std::is_same_v<T, IR::F32>) {
        if (operand.output_modifier.clamp) {
            if (runtime_info.props.dx10_clamp) {
                v = {ir.FPSaturate(v.first), ir.FPSaturate(v.second)};
            } else {
                v = {ir.FPClamp(v.first, ir.Imm32(0.f), ir.Imm32(1.f)),
                     ir.FPClamp(v.second, ir.Imm32(0.f), ir.Imm32(1.f))};
            }
        }
    } else {
        if (operand.output_modifier.clamp) {
            if constexpr (is_signed) {
                auto lower = ir.Imm32(-32768);
                auto upper = ir.Imm32(32767);
                v = {ir.SClamp(v.first, lower, upper), ir.SClamp(v.second, lower, upper)};
            } else {
                auto imm = ir.Imm32(0xFFFF);
                v = {ir.UMin(v.first, imm), ir.UMin(v.second, imm)};
            }
        }
    }

    IR::U32 value_raw{};
    if constexpr (std::is_same_v<T, IR::F32>) {
        value_raw =
            ir.Pack2x16(AmdGpu::NumberFormat::Float, ir.CompositeConstruct(v.first, v.second));
    } else {
        value_raw = ir.Pack2x16(AmdGpu::NumberFormat::Uint,
                                ir.CompositeConstruct(ir.BitCast<IR::F32, IR::U32>(v.first),
                                                      ir.BitCast<IR::F32, IR::U32>(v.second)));
    }
    SetDst(operand, value_raw);
}

template void Translator::SetDstPk<IR::U32, false>(const InstOperand& operand,
                                                   const pk_type<IR::U32>& value);
template void Translator::SetDstPk<IR::U32, true>(const InstOperand& operand,
                                                  const pk_type<IR::U32>& value);
template void Translator::SetDstPk<IR::F32, false>(const InstOperand& operand,
                                                   const pk_type<IR::F32>& value);

void Translator::EmitFetch(const GcnInst& inst) {
    const auto code_sgpr_base = inst.src[0].code;

    if (EmulatorSettings.IsInlineFetchShader()) {
        // Translate fetch shader inline using regular buffer bindings; useful for debugging.
        const auto* code = GetFetchShaderCode(info, code_sgpr_base);
        GcnCodeSlice slice(code, code + std::numeric_limits<u32>::max());
        GcnDecodeContext decoder;

        // Decode and save instructions
        while (!slice.atEnd()) {
            const auto sub_inst = decoder.decodeInstruction(slice);
            if (sub_inst.opcode == Opcode::S_SETPC_B64) {
                // Assume we're swapping back to the main shader.
                break;
            }
            TranslateInstruction(sub_inst);
        }
        return;
    }

    info.has_fetch_shader = true;
    info.fetch_shader_sgpr_base = code_sgpr_base;
    ASSERT(ParseFetchShader(info, fetch_data));

    if (EmulatorSettings.IsDumpShaders()) {
        using namespace Common::FS;
        const auto dump_dir = MakeShaderDumpDir();
        const auto filename = fmt::format("vs_{:#018x}.fetch.bin", info.pgm_hash);
        const auto file = IOFile{dump_dir / filename, FileAccessMode::Create};
        const auto* code = GetFetchShaderCode(info, code_sgpr_base);
        file.WriteRaw<u8>(code, fetch_data.size);
    }

    for (u32 semantic = 0; semantic < fetch_data.attributes.size(); ++semantic) {
        const auto& attrib = fetch_data.attributes[semantic];
        const IR::Attribute attr{IR::Attribute::Param0 + semantic};
        IR::VectorReg dst_reg{attrib.dest_vgpr};

        // Read the V# of the attribute to figure out component number and type.
        const auto buffer = attrib.GetSharp(info);
        const bool is_integer = AmdGpu::IsInteger(buffer.GetNumberFmt());
        const auto values =
            ir.CompositeConstruct(ir.GetAttribute(attr, 0), ir.GetAttribute(attr, 1),
                                  ir.GetAttribute(attr, 2), ir.GetAttribute(attr, 3));
        const auto converted =
            IR::ApplyReadNumberConversionVec4(ir, values, buffer.GetNumberConversion());
        const auto swizzled = ApplySwizzle(ir, converted, buffer.LoadSwizzle(), is_integer);
        for (u32 i = 0; i < attrib.num_elements; i++) {
            ir.SetVectorReg(dst_reg++, IR::F32{ir.CompositeExtract(swizzled, i)});
        }
    }
}

namespace {

// What the PS5's vertex fetch scan knows an SGPR holds: a half of a table's address, a dword of
// the attribute table, something worked out from one, or a dword of an attribute's V#.
struct FetchValue {
    enum class Kind : u8 { None, AttribTable, BufferTable, AttribWord, Derived, Sharp };
    Kind kind = Kind::None;
    u32 semantic = 0;
};

// The SGPRs the scan follows: s0 to s105, then VCC_LO and VCC_HI.
constexpr u32 FetchSlots = 108;

s32 FetchSlot(const InstOperand& operand) {
    switch (operand.field) {
    case OperandField::ScalarGPR:
        return operand.code < 106 ? static_cast<s32>(operand.code) : -1;
    case OperandField::VccLo:
        return 106;
    case OperandField::VccHi:
        return 107;
    default:
        return -1;
    }
}

// The SGPR an instruction adds to a VGPR in place, or none. The shaders add with V_SAD_U32 too,
// whose second operand is 0 then.
std::optional<u32> AddedSgpr(const GcnInst& inst, u32 vgpr) {
    const auto is_vgpr = [&](const InstOperand& operand) {
        return operand.field == OperandField::VectorGPR && operand.code == vgpr;
    };
    const InstOperand* other{};
    switch (inst.opcode) {
    case Opcode::V_ADD_I32:
    case Opcode::V_ADD_NC_U32:
        other = is_vgpr(inst.src[0]) ? &inst.src[1] : &inst.src[0];
        if (!is_vgpr(inst.src[0]) && !is_vgpr(inst.src[1])) {
            return std::nullopt;
        }
        break;
    case Opcode::V_SAD_U32:
        if (!is_vgpr(inst.src[2])) {
            return std::nullopt;
        }
        if (inst.src[1].field == OperandField::ConstZero) {
            other = &inst.src[0];
        } else if (inst.src[0].field == OperandField::ConstZero) {
            other = &inst.src[1];
        } else {
            return std::nullopt;
        }
        break;
    default:
        return std::nullopt;
    }
    if (!is_vgpr(inst.dst[0]) || other->field != OperandField::ScalarGPR) {
        return std::nullopt;
    }
    return other->code;
}

// The lane V_READLANE_B32 or V_WRITELANE_B32 names, or none when it's in an SGPR.
std::optional<u32> ConstantLane(const InstOperand& operand) {
    switch (operand.field) {
    case OperandField::ConstZero:
        return 0;
    case OperandField::SignedConstIntPos:
        return operand.code - static_cast<u32>(OperandField::ConstZero);
    default:
        return std::nullopt;
    }
}

u32 OperandDwords(const InstOperand& operand) {
    const bool is_64 = operand.type == ScalarType::Uint64 || operand.type == ScalarType::Sint64 ||
                       operand.type == ScalarType::Float64;
    return is_64 ? 2 : 1;
}

bool IsFetchLoad(Opcode opcode) {
    return opcode == Opcode::BUFFER_LOAD_FORMAT_X || opcode == Opcode::BUFFER_LOAD_FORMAT_XY ||
           opcode == Opcode::BUFFER_LOAD_FORMAT_XYZ || opcode == Opcode::BUFFER_LOAD_FORMAT_XYZW;
}

u32 FetchLoadDwords(Opcode opcode) {
    switch (opcode) {
    case Opcode::BUFFER_LOAD_FORMAT_X:
        return 1;
    case Opcode::BUFFER_LOAD_FORMAT_XY:
        return 2;
    case Opcode::BUFFER_LOAD_FORMAT_XYZ:
        return 3;
    default:
        return 4;
    }
}

} // namespace

void Translator::ScanLaneRegisters(std::span<const GcnInst> inst_list) {
    constexpr u32 NumVgprs = 256;
    std::bitset<NumVgprs> by_number;
    std::bitset<NumVgprs> has_other_uses;
    const auto use = [&](u32 reg, u32 num_dwords) {
        for (u32 i = reg; i < std::min(reg + num_dwords, NumVgprs); i++) {
            has_other_uses.set(i);
        }
    };
    for (const auto& inst : inst_list) {
        const bool is_write = inst.opcode == Opcode::V_WRITELANE_B32;
        if (is_write || inst.opcode == Opcode::V_READLANE_B32) {
            const auto field = inst.src[1].field;
            if (field == OperandField::ScalarGPR || field == OperandField::M0) {
                by_number.set(is_write ? inst.dst[0].code : inst.src[0].code);
            }
            continue;
        }
        // The operands of memory are of up to four dwords, whatever their types say.
        const bool is_alu = inst.category == InstCategory::VectorALU;
        const auto use_all = [&](const auto& operands) {
            for (const auto& operand : operands) {
                if (operand.field == OperandField::VectorGPR) {
                    use(operand.code, is_alu ? OperandDwords(operand) : 4);
                }
            }
        };
        use_all(inst.src);
        use_all(inst.dst);
        for (u32 i = 0; i < inst.mimg_num_vaddr; i++) {
            use(inst.mimg_vaddr[i], 1);
        }
    }
    const u32 num_lanes = runtime_info.props.wave32 ? 32 : 64;
    for (u32 reg = 0; reg < NumVgprs; reg++) {
        if (by_number[reg] && !has_other_uses[reg]) {
            lane_registers.emplace(reg, info.num_private_dwords);
            info.num_private_dwords += num_lanes;
        }
    }
}

std::span<const RayCall> FindRayCalls(u64 pgm_hash) {
    // Unreal Engine's ray traced reflections: what sorted rays hit, whether what one that's traced
    // again hit counts, what that one hit, and a miss. Then the rays from there, which only need
    // whether a hit counts and a miss.
    static constexpr std::array<RayCall, 6> Reflections = {{
        {.pc = 0x434, .distance_vgpr = 16},
        {.pc = 0x894, .accepts_sgpr = 16},
        {.pc = 0xC78, .distance_vgpr = 16},
        {.pc = 0xD24, .distance_vgpr = 10},
        {.pc = 0x16B4, .accepts_sgpr = 16},
        {.pc = 0x1A14, .distance_vgpr = 10},
    }};
    if (pgm_hash == 0x78CEC558CB42EB67) {
        return Reflections;
    }
    return {};
}

void Translator::ScanRayTracing(std::span<const GcnInst> inst_list) {
    traces_rays = std::ranges::any_of(inst_list, [](const GcnInst& inst) {
        return inst.opcode == Opcode::IMAGE_BVH_INTERSECT_RAY ||
               inst.opcode == Opcode::IMAGE_BVH64_INTERSECT_RAY;
    });
    if (!traces_rays && !runtime_info.props.callable) {
        return;
    }
    can_hit = EmulatorSettings.IsRayTracingEnabled() &&
              EmulatorSettings.IsDirectMemoryAccessEnabled() && profile.support_bda;
    if (!can_hit && traces_rays) {
        LOG_WARNING(Render_Recompiler,
                    "Shader {:#x} traces rays: they hit nothing without the settings "
                    "ray_tracing_enabled and direct_memory_access_enabled",
                    info.pgm_hash);
        return;
    }
    // A thread's scratch memory: past the furthest place that an instruction has of its own, there
    // are the nodes that a ray still has to go to, up to 64 of them with those in shared memory.
    constexpr u32 MaxNodes = 64;
    u32 last_offset = 0;
    bool uses_scratch = false;
    for (const auto& inst : inst_list) {
        const auto& flat = inst.control.flat;
        if ((inst.opcode == Opcode::FLAT_STORE_DWORD || inst.opcode == Opcode::FLAT_LOAD_DWORD) &&
            flat.segment == InstControlFLAT::Scratch) {
            uses_scratch = true;
            last_offset = std::max(last_offset, static_cast<u32>(std::max<s32>(flat.offset, 0)));
        }
    }
    info.num_private_dwords = uses_scratch ? last_offset / 4 + MaxNodes : 0;
    if (!FindRayCalls(info.pgm_hash).empty()) {
        LOG_WARNING(Render_Recompiler,
                    "(STUBBED) Shader {:#x} can't run the shaders of what rays hit: they miss",
                    info.pgm_hash);
    }
}

// The PS5's vertex shader fetches its attributes itself: it loads an attribute's dword from the
// attribute table, works out the offset of the attribute's V# in the buffer table from it, loads
// the V#, changes its format and loads the attribute with it. Following the SGPRs through the
// program finds each load and its attribute's semantic, so the loads can read the vertex input
// instead, as a PS4 fetch shader's do.
void Translator::ScanVertexFetch(std::span<const GcnInst> inst_list) {
    if (!info.vertex_fetch.Valid() || info.sw_stage != SwStage::Vertex) {
        return;
    }
    ASSERT(ParseFetchShader(info, fetch_data));

    using Kind = FetchValue::Kind;
    std::array<FetchValue, FetchSlots> sgprs{};
    const u32 ud_sgpr = runtime_info.props.user_data_sgpr;
    const auto mark_table = [&](s8 ud, Kind kind) {
        const u32 sgpr = ud_sgpr + static_cast<u32>(ud);
        if (sgpr + 1 < 106) {
            sgprs[sgpr] = {kind};
            sgprs[sgpr + 1] = {kind};
        }
    };
    mark_table(info.vertex_fetch.attrib_table_ud, Kind::AttribTable);
    mark_table(info.vertex_fetch.buffer_table_ud, Kind::BufferTable);

    const auto slot_value = [&](const InstOperand& operand) {
        const s32 slot = FetchSlot(operand);
        return slot < 0 ? FetchValue{} : sgprs[slot];
    };
    // The SGPRs that don't have what the shader started with anymore.
    std::bitset<FetchSlots> written;
    const auto set_dst = [&](const InstOperand& operand, u32 count, FetchValue value) {
        const s32 slot = FetchSlot(operand);
        for (u32 i = 0; slot >= 0 && i < count && slot + i < FetchSlots; i++) {
            sgprs[slot + i] = value;
            written.set(slot + i);
        }
    };
    const auto find_first = [&](const GcnInst& inst, u32 vgpr, s8& first_ud) {
        const auto sgpr = AddedSgpr(inst, vgpr);
        if (first_ud < 0 && sgpr && *sgpr < FetchSlots && !written.test(*sgpr) &&
            *sgpr >= ud_sgpr && *sgpr - ud_sgpr < runtime_info.props.num_user_data) {
            first_ud = static_cast<s8>(*sgpr - ud_sgpr);
        }
    };

    // What the shader puts away in VGPRs' lanes when it runs out of SGPRs, by VGPR and lane.
    std::map<std::pair<u32, u32>, FetchValue> lanes;

    // What's known where a branch goes on to: the code before it may be the other side of an if.
    std::map<u32, std::pair<decltype(sgprs), decltype(lanes)>> branches;
    bool is_after_jump = false;

    u32 inst_pc = 0;
    for (const auto& inst : inst_list) {
        const u32 this_pc = inst_pc;
        inst_pc += inst.length;
        if (is_after_jump) {
            if (const auto it = branches.find(this_pc); it != branches.end()) {
                std::tie(sgprs, lanes) = it->second;
            }
        }
        is_after_jump = inst.IsUnconditionalBranch();
        if (inst.opcode != Opcode::S_SETPC_B64 &&
            (inst.IsConditionalBranch() || inst.IsUnconditionalBranch())) {
            branches.try_emplace(inst.BranchTarget(this_pc), sgprs, lanes);
            continue;
        }
        if (inst.category == InstCategory::ScalarMemory && inst.control.smrd.count != 0) {
            const auto base = sgprs[inst.src[0].code * 2];
            const u32 count = inst.control.smrd.count;
            FetchValue loaded{};
            if (base.kind == Kind::AttribTable && inst.control.smrd.imm) {
                // One dword of the table per semantic.
                for (u32 i = 0; i < count; i++) {
                    const s32 slot = FetchSlot(inst.dst[0]);
                    if (slot >= 0 && slot + i < FetchSlots) {
                        sgprs[slot + i] = {Kind::AttribWord, inst.control.smrd.offset + i};
                        written.set(slot + i);
                    }
                }
                continue;
            }
            if (base.kind == Kind::BufferTable && !inst.control.smrd.imm && count == 4) {
                const auto offset = slot_value(inst.src[1]);
                if (offset.kind == Kind::AttribWord || offset.kind == Kind::Derived) {
                    loaded = {Kind::Sharp, offset.semantic};
                }
            }
            set_dst(inst.dst[0], count, loaded);
            continue;
        }
        if (inst.category == InstCategory::ScalarALU) {
            // A result is what its sources are: a V#'s, or worked out from an attribute.
            FetchValue result{};
            for (u32 i = 0; i < inst.src_count; i++) {
                for (u32 half = 0; half < OperandDwords(inst.src[i]); half++) {
                    const s32 slot = FetchSlot(inst.src[i]);
                    if (slot < 0 || slot + half >= FetchSlots) {
                        continue;
                    }
                    const auto value = sgprs[slot + half];
                    if (value.kind == Kind::Sharp) {
                        result = value;
                    } else if ((value.kind == Kind::AttribWord || value.kind == Kind::Derived) &&
                               result.kind != Kind::Sharp) {
                        result = {Kind::Derived, value.semantic};
                    }
                }
            }
            for (u32 i = 0; i < inst.dst_count; i++) {
                // A copy of a table's address is that address.
                if (inst.opcode == Opcode::S_MOV_B32 || inst.opcode == Opcode::S_MOV_B64) {
                    const s32 slot = FetchSlot(inst.src[0]);
                    const s32 dst = FetchSlot(inst.dst[i]);
                    for (u32 half = 0; half < OperandDwords(inst.dst[i]); half++) {
                        if (dst >= 0 && dst + half < FetchSlots) {
                            sgprs[dst + half] = slot >= 0 && slot + half < FetchSlots
                                                    ? sgprs[slot + half]
                                                    : FetchValue{};
                        }
                    }
                    continue;
                }
                set_dst(inst.dst[i], OperandDwords(inst.dst[i]), result);
            }
            continue;
        }
        if (IsFetchLoad(inst.opcode)) {
            const auto sharp = sgprs[inst.src[2].code * 4];
            if (sharp.kind == Kind::Sharp) {
                for (u32 attribute = 0; attribute < fetch_data.attributes.size(); attribute++) {
                    if (fetch_data.attributes[attribute].semantic == sharp.semantic) {
                        vertex_fetch_loads[this_pc] = attribute;
                        break;
                    }
                }
            }
            continue;
        }
        if (inst.opcode == Opcode::V_WRITELANE_B32) {
            if (const auto lane = ConstantLane(inst.src[1])) {
                lanes[{inst.dst[0].code, *lane}] = slot_value(inst.src[0]);
            }
            continue;
        }
        if (inst.opcode == Opcode::V_READLANE_B32) {
            const auto lane = ConstantLane(inst.src[1]);
            set_dst(inst.dst[0], 1, lane ? lanes[{inst.src[0].code, *lane}] : FetchValue{});
            continue;
        }
        // v5 has the vertex index and v8 the instance.
        find_first(inst, 5, info.first_vertex_ud);
        find_first(inst, 8, info.first_instance_ud);
        // Anything else that writes an SGPR leaves it unknown.
        for (u32 i = 0; i < inst.dst_count; i++) {
            // A vector instruction's second result is a lane mask.
            const bool is_mask32 =
                runtime_info.props.wave32 && i == 1 && inst.category == InstCategory::VectorALU;
            set_dst(inst.dst[i], is_mask32 ? 1 : OperandDwords(inst.dst[i]), {});
        }
    }
}

// A buffer load of the PS5's vertex fetch reads its attribute's vertex input, as a PS4 fetch
// shader's does in EmitFetch.
void Translator::EmitVertexFetchLoad(const GcnInst& inst, u32 attribute) {
    const auto& attrib = fetch_data.attributes[attribute];
    const IR::Attribute attr{IR::Attribute::Param0 + attribute};
    // The load's data VGPRs, as BUFFER_LOAD has them.
    IR::VectorReg dst_reg{inst.src[1].code};
    if (runtime_info.IsMesh()) {
        // Vulkan's mesh shaders have no vertex input.
        const auto value =
            LoadMeshAttribute(ir.GetVectorReg(IR::VectorReg{inst.src[0].code}), attribute);
        for (u32 i = 0; i < FetchLoadDwords(inst.opcode); i++) {
            ir.SetVectorReg(dst_reg++, IR::F32{ir.CompositeExtract(value, i)});
        }
        return;
    }
    const auto buffer = attrib.GetSharp(info);
    const auto values = ir.CompositeConstruct(ir.GetAttribute(attr, 0), ir.GetAttribute(attr, 1),
                                              ir.GetAttribute(attr, 2), ir.GetAttribute(attr, 3));
    const auto converted =
        IR::ApplyReadNumberConversionVec4(ir, values, buffer.GetNumberConversion());
    const auto swizzled = ApplySwizzle(ir, converted, buffer.DstSelect());
    for (u32 i = 0; i < FetchLoadDwords(inst.opcode); i++) {
        ir.SetVectorReg(dst_reg++, IR::F32{ir.CompositeExtract(swizzled, i)});
    }
}

void Translator::LogMissingOpcode(const GcnInst& inst) {
    LOG_ERROR(Render_Recompiler, "Unknown opcode {} ({}, category = {})",
              magic_enum::enum_name(inst.opcode), u32(inst.opcode),
              magic_enum::enum_name(inst.category));
    info.translation_failed = true;
}

void Translator::Translate(IR::Block* block, u32 start_pc, IR::Condition cond,
                           std::span<const GcnInst> inst_list) {
    if (inst_list.empty()) {
        return;
    }
    ir = IR::IREmitter{*block, block->begin()};
    pc = start_pc;
    for (const auto& inst : inst_list) {
        pc += inst.length;

        // The PS5's vertex fetch, which ScanVertexFetch found.
        if (const auto it = vertex_fetch_loads.find(pc - inst.length);
            it != vertex_fetch_loads.end()) {
            EmitVertexFetchLoad(inst, it->second);
            continue;
        }

        // Special case for emitting fetch shader.
        if (inst.opcode == Opcode::S_SWAPPC_B64) {
            if (traces_rays) {
                // TODO: Run the shaders of what rays hit. All of them end up as misses.
                const auto calls = FindRayCalls(info.pgm_hash);
                const auto call = std::ranges::find(calls, pc - inst.length, &RayCall::pc);
                if (call != calls.end() && call->distance_vgpr) {
                    ir.SetVectorReg(IR::VectorReg{*call->distance_vgpr}, ir.Imm32(-1.0f));
                }
                if (call != calls.end() && call->accepts_sgpr) {
                    const IR::ScalarReg reg{*call->accepts_sgpr};
                    ir.SetScalarReg(reg, ir.Imm32(0xFFFFFFFFu));
                }
                continue;
            }
            ASSERT(info.hw_stage == HwStage::Vertex || info.hw_stage == HwStage::Export ||
                   info.hw_stage == HwStage::Local);
            EmitFetch(inst);
            continue;
        }

        TranslateInstruction(inst);
    }
    if (cond != IR::Condition::True && cond != IR::Condition::False) {
        IR::U1 value;
        if (runtime_info.props.wave32 &&
            (cond == IR::Condition::Vccz || cond == IR::Condition::Vccnz)) {
            // VCC_HI is an SGPR like any other.
            const IR::U32 vcc{ir.GetVccLo()};
            value = ir.InverseBallot(ir.PackUint2x32(ir.CompositeConstruct(vcc, vcc)));
            if (cond == IR::Condition::Vccz) {
                value = ir.LogicalNot(value);
            }
        } else {
            value = ir.Condition(cond);
        }
        block->branch_cond = ir.ConditionRef(value);
    }
}

void Translator::TranslateInstruction(const GcnInst& inst) {
    // Emit instructions for each category.
    switch (inst.category) {
    case InstCategory::DataShare:
        EmitDataShare(inst);
        break;
    case InstCategory::VectorInterpolation:
        EmitVectorInterpolation(inst);
        break;
    case InstCategory::ScalarMemory:
        EmitScalarMemory(inst);
        break;
    case InstCategory::VectorMemory:
        EmitVectorMemory(inst);
        break;
    case InstCategory::Export:
        EmitExport(inst);
        break;
    case InstCategory::FlowControl:
        EmitFlowControl(inst);
        break;
    case InstCategory::ScalarALU:
        EmitScalarAlu(inst);
        break;
    case InstCategory::VectorALU:
        if (inst.src[0].dpp && !inst.src[0].dpp->WritesEveryLane()) {
            EmitVectorAluDpp(inst);
        } else {
            EmitVectorAlu(inst);
        }
        break;
    case InstCategory::DebugProfile:
        break;
    default:
        UNREACHABLE();
    }
}

} // namespace Shader::Gcn
