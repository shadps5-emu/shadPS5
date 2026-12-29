// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

#include <magic_enum/magic_enum.hpp>

#include "shader_recompiler/frontend/decode.h"
#include "shader_recompiler/frontend/instruction_text.h"

using namespace Shader::Gcn;

namespace {

// The first instruction in words, with room after them as the decoder may read past. What no
// table has stops the emulator unless stop_on_unknown is false, as for the shader list.
GcnInst DecodeOne(std::vector<u32> words, bool stop_on_unknown = true) {
    words.resize(words.size() + 4);
    GcnCodeSlice slice(words.data(), words.data() + words.size());
    GcnDecodeContext decoder{stop_on_unknown};
    return decoder.decodeInstruction(slice);
}

} // namespace

// Expected texts are the decoder's, checked against LLVM's disassembly (gfx1013, wave64) of the
// same words: the same instructions and operands, in shadPS4's names.

// The scalar instructions, among them the PS5's own, and a literal.
TEST(ShaderDecodeTest, ScalarAlu) {
    const std::vector<u32> words = {
        0x80000201,             // s_add_u32 s0, s1, s2
        0x98eaff6a, 0x000c0000, // s_lshl4_add_u32 vcc_lo, vcc_lo, 0xc0000
        0x8580807e,             // s_cselect_b64 s[0:1], exec, 0
        0xbefe0404,             // s_mov_b64 exec, s[4:5]
        0xbe82246a,             // s_and_saveexec_b64 s[2:3], vcc
        0xbe823768,             // s_andn1_saveexec_b64 s[2:3], s[104:105]
        0xbf068009,             // s_cmp_eq_u32 s9, 0
        0xbf120200,             // s_cmp_eq_u64 s[0:1], s[2:3]
        0xb0031234,             // s_movk_i32 s3, 0x1234
        0xb4850010,             // s_cmpk_eq_u32 s5, 0x10
        0xbc7d0003,             // s_waitcnt_vmcnt null, 0x3
        0xbf8c0071,             // s_waitcnt vmcnt(1) lgkmcnt(0)
        0xbf88000e,             // s_cbranch_execz 14
        0xbfa00003,             // s_inst_prefetch 0x3
        0xbf900009,             // s_sendmsg sendmsg(MSG_GS_ALLOC_REQ)
        0xbe8403ff, 0x022c0204, // s_mov_b32 s4, 0x22c0204
        0xbf810000,             // s_endpgm
        0x97680100,             // s_lshl1_add_u32 s104, s0, s1
        0x97e80100,             // s_lshl2_add_u32 s104, s0, s1
        0x98680100,             // s_lshl3_add_u32 s104, s0, s1
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: S_ADD_U32 s0, s1, s2\n"
              "0x0004: S_LSHL4_ADD_U32 vcc_lo, vcc_lo, 0xc0000\n"
              "0x000c: S_CSELECT_B64 s[0:1], exec, 0\n"
              "0x0010: S_MOV_B64 exec, s[4:5]\n"
              "0x0014: S_AND_SAVEEXEC_B64 s[2:3], vcc\n"
              "0x0018: S_ANDN1_SAVEEXEC_B64 s[2:3], s[104:105]\n"
              "0x001c: S_CMP_EQ_U32 s9, 0\n"
              "0x0020: S_CMP_EQ_U64 s[0:1], s[2:3]\n"
              "0x0024: S_MOVK_I32 s3, 0x1234\n"
              "0x0028: S_CMPK_EQ_U32 s5, 0x10\n"
              "0x002c: S_WAITCNT_VMCNT null, 0x3\n"
              "0x0030: S_WAITCNT 0x71\n"
              "0x0034: S_CBRANCH_EXECZ 0xe\n"
              "0x0038: S_INST_PREFETCH 0x3\n"
              "0x003c: S_SENDMSG 0x9\n"
              "0x0040: S_MOV_B32 s4, 0x22c0204\n"
              "0x0048: S_ENDPGM 0x0\n"
              "0x004c: S_LSHL1_ADD_U32 s104, s0, s1\n"
              "0x0050: S_LSHL2_ADD_U32 s104, s0, s1\n"
              "0x0054: S_LSHL3_ADD_U32 s104, s0, s1\n");
}

// MIMG's A16 and D16: which VGPRs, or halves of them, the addresses are.
TEST(ShaderDecodeTest, ShortImageAddresses) {
    const std::vector<u32> words = {
        // image_load v[2:3], v1, s[0:7] dmask:0xf 2D unorm a16 d16
        0xF0001F08,
        0xC0000201,
        // image_load_mip v0, [v4, v9], s[0:7] dmask:0x1 2D a16
        0xF004010A,
        0x40000004,
        0x00000009,
        // image_sample_b v0, [v1, v9], s[0:7], s[8:11] dmask:0x1 2D a16
        0xF094010A,
        0x40400001,
        0x00000009,
        // image_sample_d v0, [v1, v2, v3, v4, v5, v6, v17, v8], s[0:7], s[8:11] dmask:0x1 3D a16
        0xF0880114,
        0x40400001,
        0x05040302,
        0x00081106,
        // image_sample_c_b_cl_o v0, [v1, v2, v3, v14, v5], s[0:7], s[8:11] dmask:0x1 2D a16
        0xF0F8010A,
        0x40400001,
        0x050E0302,
        // image_get_resinfo v[0:1], v1, s[0:7] dmask:0x3 2D a16
        0xF0380308,
        0x40000001,
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: IMAGE_LOAD v2, [v1.l, v1.h], s[0:7], s[0:3] dmask:0xf unorm a16 d16\n"
              "0x0008: IMAGE_LOAD_MIP v0, [v4.l, v4.h, v9.l], s[0:7], s[0:3] dmask:0x1 a16\n"
              "0x0014: IMAGE_SAMPLE_B v0, [v1.l, v9.l, v9.h], s[0:7], s[8:11] dmask:0x1 a16\n"
              "0x0020: IMAGE_SAMPLE_D v0, [v1, v2, v3, v4, v5, v6, v17.l, v17.h, v8.l], s[0:7], "
              "s[8:11] dmask:0x1 a16\n"
              "0x0030: IMAGE_SAMPLE_C_B_CL_O v0, [v1, v2.l, v3, v14.l, v14.h, v5.l], s[0:7], "
              "s[8:11] dmask:0x1 a16\n"
              "0x003c: IMAGE_GET_RESINFO v0, [v1.l], s[0:7], s[0:3] dmask:0x3 a16\n");
}

// MIMG's eighth opcode bit: 16-bit gradients, a pair for each direction, or a sample's _A variant.
TEST(ShaderDecodeTest, SampleVariants) {
    const std::vector<u32> words = {
        // image_sample_d_g16 v0, v[1:4], s[0:7], s[8:11] dmask:0x1 2D
        0xF0880109,
        0x00400001,
        // image_sample_c_d_cl_o_g16 v0, v[1:10], s[0:7], s[8:11] dmask:0x1 3D
        0xF0EC0111,
        0x00400001,
        // image_sample_b_a v[16:18], v[63:65], s[44:51], s[68:71] dmask:0x7 2D
        0xF0940709,
        0x022B103F,
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: IMAGE_SAMPLE_D v0, [v1.l, v1.h, v2.l, v2.h, v3, v4], s[0:7], s[8:11] "
              "dmask:0x1\n"
              "0x0008: IMAGE_SAMPLE_C_D_CL_O v0, [v1, v2, v3.l, v3.h, v4.l, v5.l, v5.h, v6.l, v7, "
              "v8, v9, v10], s[0:7], s[8:11] dmask:0x1\n"
              "0x0010: IMAGE_SAMPLE_B v16, [v63, v64, v65], s[44:51], s[68:71] dmask:0x7\n");
}

// SMEM: an immediate in dwords, an SGPR, or a literal for a large offset; a time without one.
TEST(ShaderDecodeTest, ScalarMemory) {
    const std::vector<u32> words = {
        0xf40001c7, 0xfa000008, // s_load_dword s7, s[14:15], 0x8
        0xf4080006, 0xd4000000, // s_load_dwordx4 s[0:3], s[12:13], vcc_lo
        0xf4300404, 0xfa000040, // s_buffer_load_dwordx16 s[16:31], s[8:11], 0x40
        0xf4200384, 0xfa001000, // s_buffer_load_dword s14, s[8:11], 0x1000
        0xf4940000, 0x00000000, // s_memrealtime s[0:1]
        0xf4200200, 0x08000008, // s_buffer_load_dword s8, s[0:3], s4 offset:0x8
        0xf4040400, 0x101ffffc, // s_load_dwordx2 s[16:17], s[0:1], s8 offset:-0x4
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: S_LOAD_DWORD s7, s[14:15] offset:0x8\n"
              "0x0008: S_LOAD_DWORDX4 s[0:3], s[12:13] soffset:vcc_lo\n"
              "0x0010: S_BUFFER_LOAD_DWORDX16 s[16:31], s[8:11] offset:0x40\n"
              "0x0018: S_BUFFER_LOAD_DWORD s14, s[8:11] offset:0x1000\n"
              "0x0020: S_MEMREALTIME s[0:1]\n"
              "0x0028: S_BUFFER_LOAD_DWORD s8, s[0:3] soffset:s4 offset:0x8\n"
              "0x0030: S_LOAD_DWORDX2 s[16:17], s[0:1] soffset:s8 offset:-0x4\n");
}

// VOP1, VOP2 and VOPC, among them the PS5's own, SDWA and literals.
TEST(ShaderDecodeTest, VectorAlu) {
    const std::vector<u32> words = {
        0x7e0402ff,
        0x3f800001, // v_mov_b32_e32 v2, 0x3f800001
        0xd5080001,
        0x00001cf0, // v_mul_f32_e64 v1, 0.5, s14
        0x3e0c0b05, // v_mac_f32_e32 v6, v5, v5
        0x40080d03,
        0xbf350481, // v_madmk_f32 v4, v3, 0xbf350481, v6
        0x56020602, // v_fmac_f32_e32 v1, s2, v3
        0x4a1a0700, // v_add_nc_u32_e32 v13, v0, v3
        0x50000080, // v_add_co_ci_u32_e32 v0, vcc, 0, v0, vcc
        0x3c020702, // v_xnor_b32_e32 v1, v2, v3
        0x02060b08, // v_cndmask_b32_e32 v3, v8, v5, vcc
        0x7c081680, // v_cmp_gt_f32_e32 vcc, 0, v11
        0x7da80404, // v_cmpx_gt_u32_e32 s4, v2
        0x7e040d02, // v_cvt_f32_u32_e32 v2, v2
        0x7e0a0507, // v_readfirstlane_b32 s5, v7
        0x100206f9,
        0x26121502, // v_mul_f32_sdwa v1, -v2, |v3| dst_sel:WORD_1 dst_unused:UNUSED_PRESERVE
                    // src0_sel:BYTE_2 src1_sel:DWORD
        0x7c080af9,
        0x16168003, // v_cmp_gt_f32_sdwa s[0:1], -v3, -v5 src0_sel:DWORD src1_sel:DWORD
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words), "0x0000: V_MOV_B32 v2, 0x3f800001\n"
                                                      "0x0008: V_MUL_F32 v1, 0.5, s14\n"
                                                      "0x0010: V_MAC_F32 v6, v5, v5\n"
                                                      "0x0014: V_MADMK_F32 v4, v3, v6, 0xbf350481\n"
                                                      "0x001c: V_FMAC_F32 v1, s2, v3\n"
                                                      "0x0020: V_ADD_NC_U32 v13, v0, v3\n"
                                                      "0x0024: V_ADDC_U32 v0, vcc, 0, v0\n"
                                                      "0x0028: V_XNOR_B32 v1, v2, v3\n"
                                                      "0x002c: V_CNDMASK_B32 v3, v8, v5\n"
                                                      "0x0030: V_CMP_GT_F32 vcc, 0, v11\n"
                                                      "0x0034: V_CMPX_GT_U32 vcc, s4, v2\n"
                                                      "0x0038: V_CVT_F32_U32 v2, v2\n"
                                                      "0x003c: V_READFIRSTLANE_B32 s5, v7\n"
                                                      "0x0040: V_MUL_F32 v1, -v2, |v3|\n"
                                                      "0x0048: V_CMP_GT_F32 s[0:1], -v3, -v5\n");
}

// The PS5's VOP3: its modifiers, a literal, VOP3B and promoted compares.
TEST(ShaderDecodeTest, Vop3) {
    const std::vector<u32> words = {
        0xd5418205, 0x2c020701,             // v_mad_f32 v5, -v1, |v3|, v0 clamp mul:2
        0xd771000d, 0x044206ff, 0x00000400, // v_and_or_b32 v13, 0x400, v3, v16
        0xd7460004, 0x0401040d,             // v_lshl_add_u32 v4, s13, 2, v0
        0xd76d0001, 0x04120702,             // v_add3_u32 v1, v2, v3, v4
        0xd7450008, 0x04021902,             // v_xad_u32 v8, v2, v12, v0
        0xd5760200, 0x041a0b04,             // v_mad_u64_u32 v[0:1], s[2:3], v4, v5, v[6:7]
        0xd70f0400, 0x00020501,             // v_add_co_u32 v0, s[4:5], v1, v2
        0xd4c20000, 0x00010b01,             // v_cmp_eq_u32_e64 s[0:1], v1, 5
        0xd5010000, 0x00020b08,             // v_cndmask_b32_e64 v0, v8, v5, s[0:1]
        0xd7600006, 0x00010704,             // v_readlane_b32 s6, v4, 3
        0xd52f0000, 0x40020501,             // v_cvt_pkrtz_f16_f32_e64 v0, v1, -v2
        0xd5570100, 0x1c0e0501,             // v_med3_f32 v0, |v1|, v2, v3 div:2
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: V_MAD_F32 v5, -v1, |v3|, v0\n"
              "0x0008: V_AND_OR_B32 v13, 0x400, v3, v16\n"
              "0x0014: V_LSHL_ADD_U32 v4, s13, 2, v0\n"
              "0x001c: V_ADD3_U32 v1, v2, v3, v4\n"
              "0x0024: V_XAD_U32 v8, v2, v12, v0\n"
              "0x002c: V_MAD_U64_U32 v[0:1], s[2:3], v4, v5, v[6:7]\n"
              "0x0034: V_ADD_I32 v0, s[4:5], v1, v2, s0\n"
              "0x003c: V_CMP_EQ_U32 s[0:1], v1, 5\n"
              "0x0044: V_CNDMASK_B32 v0, v8, v5, s0\n"
              "0x004c: V_READLANE_B32 s6, v4, 3\n"
              "0x0054: V_CVT_PKRTZ_F16_F32 v0, v1, -v2\n"
              "0x005c: V_MED3_F32 v0, |v1|, v2, v3\n");
}

// VOP3P, buffers, with the PS5's eighth opcode bit, and data share.
TEST(ShaderDecodeTest, Vop3pBuffersAndDataShare) {
    const std::vector<u32> words = {
        0xcc104800,
        0x10020501, // v_pk_mul_f16 v0, v1, v2 op_sel:[1,0] op_sel_hi:[0,1]
        0xcc200000,
        0x1c0e0501, // v_fma_mix_f32 v0, v1, v2, v3 op_sel_hi:[1,1,0]
        0xe0082000,
        0x08000000, // buffer_load_format_xyz v[0:2], v0, s[0:3], s8 idxen
        0xe070d010,
        0x80010102, // buffer_store_dword v1, v2, s[4:7], 0 offen offset:16 glc dlc
        0xe2042000,
        0x80020102, // buffer_load_format_d16_xy v1, v2, s[8:11], 0 idxen
        0xe8b02000,
        0x80000102, // tbuffer_load_format_x v1, v2, s[0:3], 0 format:[BUF_FMT_32_FLOAT] idxen
        0xd8d80010,
        0x01000002, // ds_read_b32 v1, v2 offset:16
        0xd8380301,
        0x00030201, // ds_write2_b32 v1, v2, v3 offset0:1 offset1:3
        0xdacc0000,
        0x01000302, // ds_bpermute_b32 v1, v2, v3
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: V_PK_MUL_F16 v0, v1, v2\n"
              "0x0008: V_MAD_MIX_F32 v0, v1, v2, v3\n"
              "0x0010: BUFFER_LOAD_FORMAT_XYZ v0, v0, s[0:3], s8 offset:0x0 idxen\n"
              "0x0018: BUFFER_STORE_DWORD v1, v2, s[4:7], 0 offset:0x10 offen glc\n"
              "0x0020: BUFFER_LOAD_FORMAT_D16_XY v1, v2, s[8:11], 0 offset:0x0 idxen\n"
              "0x0028: TBUFFER_LOAD_FORMAT_X v1, v2, s[0:3], 0 offset:0x0 idxen\n"
              "0x0030: DS_READ_B32 v1, v2, v0, v0 offset0:16 offset1:0\n"
              "0x0038: DS_WRITE2_B32 v0, v1, v2, v3 offset0:1 offset1:3\n"
              "0x0040: DS_BPERMUTE_B32 v1, v2, v3, v0 offset0:0 offset1:0\n");
}

// Images, in a row and NSA, exports, interpolation and FLAT.
TEST(ShaderDecodeTest, ImagesExportsInterpolationAndFlat) {
    const std::vector<u32> words = {
        0xf080080a, 0x00400d08,
        0x00000005, // image_sample v13, [v8, v5], s[0:7], s[8:11] dmask:0x8 dim:SQ_RSRC_IMG_2D
        0xf0800f08,
        0x00400006, // image_sample v[0:3], v[6:7], s[0:7], s[8:11] dmask:0xf dim:SQ_RSRC_IMG_2D
        0xf0001f28,
        0x00020004, // image_load v[0:3], v[4:6], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY unorm
        0xf0900f0a, 0x00400001,
        0x00000902, // image_sample_l v[0:3], [v1, v2, v9], s[0:7], s[8:11] dmask:0xf
                    // dim:SQ_RSRC_IMG_2D
        0xf0241f08,
        0x00000004, // image_store_mip v[0:3], v[4:6], s[0:7] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
        0xf8000941,
        0x00000000, // exp prim v0, off, off, off done
        0xf80008cf,
        0x0c020e05, // exp pos0 v5, v14, v2, v12 done
        0xf8001c0f,
        0x00000001, // exp mrt0 v1, v1, v0, v0 done compr vm
        0xc8280100, // v_interp_p1_f32_e32 v10, v0, attr0.y
        0xdc308000,
        0x017d0002, // global_load_dword v1, v[2:3], off
        0xdc708ff8,
        0x00040102, // global_store_dword v2, v1, s[4:5] offset:-8
    };
    EXPECT_EQ(Shader::Gcn::DisassembleProgram(words),
              "0x0000: IMAGE_SAMPLE v13, [v8, v5], s[0:7], s[8:11] dmask:0x8\n"
              "0x000c: IMAGE_SAMPLE v0, [v6, v7], s[0:7], s[8:11] dmask:0xf\n"
              "0x0014: IMAGE_LOAD v0, [v4, v5, v6], s[8:15], s[0:3] dmask:0xf da unorm\n"
              "0x001c: IMAGE_SAMPLE_L v0, [v1, v2, v9], s[0:7], s[8:11] dmask:0xf\n"
              "0x0028: IMAGE_STORE_MIP v0, [v4, v5, v6], s[0:7], s[0:3] dmask:0xf unorm\n"
              "0x0030: EXP v0, v0, v0, v0 target:20 en:0x1 done\n"
              "0x0038: EXP v5, v14, v2, v12 target:12 en:0xf done\n"
              "0x0040: EXP v1, v0, v0, v0 target:0 en:0xf compr done\n"
              "0x0048: V_INTERP_P1_F32 v10, v0 attr0.y\n"
              "0x004c: FLAT_LOAD_DWORD v1, v2, v0, null offset:0x0\n"
              "0x0054: FLAT_STORE_DWORD v0, v2, v1, s4 offset:0xff8\n");
}

TEST(ShaderDecodeTest, Fields) {
    // SMEM's offsets, as the PS4's SMRD has them: dwords, an SGPR, or a literal.
    GcnInst inst = DecodeOne({0xf40001c7, 0xfa000008});
    EXPECT_EQ(inst.encoding, InstEncoding::SMRD);
    EXPECT_EQ(inst.length, 8u);
    EXPECT_EQ(inst.src[0].code, 7u) << "SGPR pairs";
    EXPECT_EQ(inst.control.smrd.imm, 1u);
    EXPECT_EQ(inst.control.smrd.offset, 2u);
    EXPECT_EQ(inst.control.smrd.count, 1u);
    inst = DecodeOne({0xf4080006, 0xd4000000});
    EXPECT_EQ(inst.control.smrd.imm, 0u);
    EXPECT_EQ(inst.control.smrd.offset, 106u);
    EXPECT_EQ(inst.src[1].field, OperandField::VccLo);
    EXPECT_EQ(inst.control.smrd.count, 4u);
    inst = DecodeOne({0xf4200384, 0xfa001000});
    EXPECT_EQ(inst.control.smrd.imm, 0u);
    EXPECT_EQ(inst.control.smrd.offset, 0xFFu);
    EXPECT_EQ(inst.src[1].field, OperandField::LiteralConst);
    EXPECT_EQ(inst.src[1].code, 0x400u);
    inst = DecodeOne({0xf4000000, 0xfa0003fc}); // the largest in dwords: 0xff
    EXPECT_EQ(inst.control.smrd.imm, 1u);
    EXPECT_EQ(inst.control.smrd.offset, 0xFFu);
    inst = DecodeOne({0xf4000000, 0xfa1ffffc}); // s_load_dword s0, s[0:1], -4
    EXPECT_EQ(inst.control.smrd.offset, 0xFFu);
    EXPECT_EQ(inst.src[1].code, 0xFFFFFFFFu) << "-1 dword";

    // VOP3's modifiers, in the PS5's places.
    inst = DecodeOne({0xd5418205, 0x2c020701}); // v_mad_f32 v5, -v1, |v3|, v0 clamp mul:2
    EXPECT_EQ(inst.opcode, Opcode::V_MAD_F32);
    EXPECT_TRUE(inst.src[0].input_modifier.neg);
    EXPECT_FALSE(inst.src[0].input_modifier.abs);
    EXPECT_TRUE(inst.src[1].input_modifier.abs);
    EXPECT_FALSE(inst.src[1].input_modifier.neg);
    EXPECT_FALSE(inst.src[2].input_modifier.abs);
    EXPECT_TRUE(inst.dst[0].output_modifier.clamp);
    EXPECT_EQ(inst.dst[0].output_modifier.multiplier, 2.0f);
    inst = DecodeOne({0xd5570100, 0x1c0e0501}); // v_med3_f32 v0, |v1|, v2, v3 div:2
    EXPECT_FALSE(inst.dst[0].output_modifier.clamp);
    EXPECT_EQ(inst.dst[0].output_modifier.multiplier, 0.5f);
    // A literal, after the 64 bits.
    inst = DecodeOne({0xd5030000, 0x0001fe01, 0x41000000}); // v_add_f32_e64 v0, s1, 0x41000000
    EXPECT_EQ(inst.length, 12u);
    EXPECT_EQ(inst.src[1].field, OperandField::LiteralConst);
    EXPECT_EQ(inst.src[1].code, 0x41000000u);
    // VOP3B's carry, a compare's mask, and a read lane's SGPR.
    inst = DecodeOne({0xd70f0400, 0x00020501}); // v_add_co_u32 v0, s[4:5], v1, v2
    EXPECT_EQ(inst.opcode, Opcode::V_ADD_I32);
    EXPECT_EQ(inst.dst_count, 2u);
    EXPECT_EQ(inst.dst[1].field, OperandField::ScalarGPR);
    EXPECT_EQ(inst.dst[1].code, 4u);
    inst = DecodeOne({0xd4c20000, 0x00010b01}); // v_cmp_eq_u32_e64 s[0:1], v1, 5
    EXPECT_EQ(inst.opcode, Opcode::V_CMP_EQ_U32);
    EXPECT_EQ(inst.dst[1].field, OperandField::ScalarGPR);
    EXPECT_EQ(inst.dst[1].type, ScalarType::Uint64);
    inst = DecodeOne({0xd7600006, 0x00010704}); // v_readlane_b32 s6, v4, 3
    EXPECT_EQ(inst.dst[0].field, OperandField::ScalarGPR);
    EXPECT_EQ(inst.dst[0].code, 6u);
    inst = DecodeOne({0x50000080}); // v_add_co_ci_u32_e32 v0, vcc, 0, v0, vcc
    EXPECT_EQ(inst.dst[1].field, OperandField::VccLo) << "VOP2's carry";
    inst = DecodeOne({0x4a1a0700}); // v_add_nc_u32_e32 v13, v0, v3
    EXPECT_EQ(inst.dst[1].field, OperandField::Undefined) << "no carry";
    // VOP3P's operand selects.
    inst = DecodeOne({0xcc104800, 0x10020501}); // op_sel:[1,0] op_sel_hi:[0,1]
    EXPECT_TRUE(inst.src[0].op_sel.op_sel);
    EXPECT_FALSE(inst.src[1].op_sel.op_sel);
    EXPECT_FALSE(inst.src[0].op_sel.op_sel_hi);
    EXPECT_TRUE(inst.src[1].op_sel.op_sel_hi);
    // SDWA's selects.
    inst = DecodeOne({0x100206f9, 0x26121502});
    EXPECT_EQ(inst.src[0].sdwa_sel, SdwaSelector::Byte2);
    EXPECT_EQ(inst.dst[0].sdwa_sel, SdwaSelector::Word1);
    EXPECT_EQ(inst.dst[0].sdwa_dst, SdwaDstUnused::Preserve);

    // Buffers: the PS5's DLC isn't the PS4's ADDR64, and D16 formats are two bytes a component.
    inst = DecodeOne({0xe070d010, 0x80010102}); // buffer_store_dword ... offen offset:16 glc dlc
    EXPECT_EQ(inst.control.mubuf.addr64, 0u);
    EXPECT_EQ(inst.control.mubuf.glc, 1u);
    EXPECT_EQ(inst.control.mubuf.offen, 1u);
    EXPECT_EQ(inst.control.mubuf.offset, 16u);
    EXPECT_EQ(inst.control.mubuf.count, 1u);
    EXPECT_EQ(inst.control.mubuf.size, 4u);
    inst = DecodeOne({0xe2042000, 0x80020102}); // buffer_load_format_d16_xy
    EXPECT_EQ(inst.opcode, Opcode::BUFFER_LOAD_FORMAT_D16_XY);
    EXPECT_EQ(inst.control.mubuf.count, 2u);
    EXPECT_EQ(inst.control.mubuf.size, 4u);
    inst = DecodeOne({0xe0082000, 0x08000000}); // buffer_load_format_xyz
    EXPECT_EQ(inst.control.mubuf.count, 3u);
    EXPECT_EQ(inst.control.mubuf.size, 12u);
    EXPECT_EQ(inst.control.mubuf.idxen, 1u);

    // Images: NSA addresses, a layer from the dimension, and an LOD address.
    inst = DecodeOne({0xf080080a, 0x00400d08, 0x00000005});
    EXPECT_TRUE(inst.mimg_nsa);
    EXPECT_EQ(inst.length, 12u);
    ASSERT_EQ(inst.mimg_num_vaddr, 2u);
    EXPECT_EQ(inst.mimg_vaddr[0], 8u);
    EXPECT_EQ(inst.mimg_vaddr[1], 5u);
    EXPECT_EQ(inst.control.mimg.dmask, 0x8u);
    EXPECT_EQ(inst.control.mimg.da, 0u);
    inst = DecodeOne({0xf0800f08, 0x00400006});
    EXPECT_FALSE(inst.mimg_nsa);
    EXPECT_EQ(inst.length, 8u);
    ASSERT_EQ(inst.mimg_num_vaddr, 2u);
    EXPECT_EQ(inst.mimg_vaddr[1], 7u);
    inst = DecodeOne({0xf0001f28, 0x00020004}); // image_load 2D array
    EXPECT_EQ(inst.control.mimg.da, 1u);
    EXPECT_EQ(inst.control.mimg.unrm, 1u);
    EXPECT_EQ(inst.mimg_num_vaddr, 3u);
    inst = DecodeOne({0xf0900f0a, 0x00400001, 0x00000902}); // image_sample_l
    ASSERT_EQ(inst.mimg_num_vaddr, 3u);
    EXPECT_EQ(inst.mimg_vaddr[2], 9u);
    inst = DecodeOne({0xf0241f08, 0x00000004}); // image_store_mip
    EXPECT_EQ(inst.mimg_num_vaddr, 3u);

    // More addresses: an offset, a reference and a bias; gradients, fine or coarse; a cube's layer.
    inst = DecodeOne({0xf0f40f0a, 0x00400001, 0x05040302}); // image_sample_c_b_o
    EXPECT_EQ(inst.opcode, Opcode::IMAGE_SAMPLE_C_B_O);
    ASSERT_EQ(inst.mimg_num_vaddr, 5u);
    EXPECT_EQ(inst.mimg_vaddr[4], 5u);
    EXPECT_EQ(inst.length, 12u);
    inst = DecodeOne({0xf0880f08, 0x00400001}); // image_sample_d
    EXPECT_EQ(inst.mimg_num_vaddr, 6u);
    inst = DecodeOne({0xf0880f0c, 0x00400001, 0x05040302, 0x00000006}); // and NSA, two dwords
    EXPECT_TRUE(inst.mimg_nsa);
    EXPECT_EQ(inst.length, 16u);
    ASSERT_EQ(inst.mimg_num_vaddr, 6u);
    EXPECT_EQ(inst.mimg_vaddr[4], 5u);
    EXPECT_EQ(inst.mimg_vaddr[5], 6u);
    inst = DecodeOne({0xf1a00f08, 0x00400001}); // image_sample_cd
    EXPECT_EQ(inst.opcode, Opcode::IMAGE_SAMPLE_CD);
    EXPECT_EQ(inst.mimg_num_vaddr, 6u);
    inst = DecodeOne({0xf0800f18, 0x00400001}); // image_sample, cube
    EXPECT_EQ(inst.mimg_num_vaddr, 3u);
    EXPECT_EQ(inst.control.mimg.da, 1u);
    // The eighth opcode bit: a sample's, and one that no PS4 image instruction has.
    inst = DecodeOne({0xf0800f09, 0x00400001}); // image_sample_a
    EXPECT_EQ(inst.opcode, Opcode::IMAGE_SAMPLE);
    inst = DecodeOne({0xf0000f01, 0x00000001}, false);
    EXPECT_EQ(inst.opcode, Opcode::UNKNOWN);

    // Literals after VOP2's FMA, a carry in and out, and a PS5 instruction promoted to VOP3 with
    // the operands of the PS4 one like it there.
    inst = DecodeOne({0x58020702, 0x40000000}); // v_fmamk_f32 v1, v2, 0x40000000, v3
    EXPECT_EQ(inst.opcode, Opcode::V_FMAMK_F32);
    EXPECT_EQ(inst.length, 8u);
    EXPECT_EQ(inst.src[inst.src_count - 1].code, 0x40000000u);
    inst = DecodeOne({0x52020702}); // v_sub_co_ci_u32_e32 v1, vcc, v2, v3, vcc
    EXPECT_EQ(inst.opcode, Opcode::V_SUB_CO_CI_U32);
    EXPECT_EQ(inst.dst[1].field, OperandField::VccLo);
    inst = DecodeOne({0xd5250001, 0x00020702}); // v_add_nc_u32_e64 v1, v2, v3
    EXPECT_EQ(inst.opcode, Opcode::V_ADD_NC_U32);
    EXPECT_EQ(inst.encoding, InstEncoding::VOP3);
    EXPECT_EQ(inst.src_count, DecodeOne({0xd70f0400, 0x00020501}).src_count)
        << "V_ADD_I32's in VOP3";
    // VOP1's, at 0x180 in VOP3.
    EXPECT_EQ(DecodeOne({0xd5810001, 0x00000103}).opcode, Opcode::V_MOV_B32);
    EXPECT_EQ(inst.dst_count, 1u);

    // DPP: the controls there are, and the gaps between them.
    const auto dpp = [](u32 ctrl) {
        return DecodeOne({0x020002fa, 0xff000000u | (ctrl << 8) | 1u}, false); // v_cndmask_b32_dpp
    };
    EXPECT_EQ(dpp(0x1b).opcode, Opcode::V_CNDMASK_B32);
    EXPECT_EQ(dpp(0x1b).src[0].dpp->op, DppCtrl::DppQuadPerm);
    EXPECT_EQ(dpp(0x101).src[0].dpp->op, DppCtrl::DppRowShl);
    EXPECT_EQ(dpp(0x10f).src[0].dpp->op, DppCtrl::DppRowShl);
    EXPECT_EQ(dpp(0x111).src[0].dpp->op, DppCtrl::DppRowShr);
    EXPECT_EQ(dpp(0x12f).src[0].dpp->op, DppCtrl::DppRowRor);
    EXPECT_EQ(dpp(0x140).src[0].dpp->op, DppCtrl::DppRowMirror);
    EXPECT_EQ(dpp(0x141).src[0].dpp->op, DppCtrl::DppRowHalfMirror);
    EXPECT_EQ(dpp(0x153).src[0].dpp->op, DppCtrl::DppRowShare);
    EXPECT_EQ(dpp(0x153).src[0].dpp->value, 3);
    EXPECT_EQ(dpp(0x168).src[0].dpp->op, DppCtrl::DppRowXmask);
    for (const u32 ctrl : {0x100u, 0x110u, 0x120u, 0x130u, 0x13fu, 0x142u, 0x170u, 0x1ffu}) {
        EXPECT_EQ(dpp(ctrl).opcode, Opcode::UNKNOWN) << std::hex << ctrl;
        EXPECT_EQ(dpp(ctrl).length, 8u);
    }
    // A scalar instruction's 0xFA is no DPP, and takes no more words.
    EXPECT_EQ(DecodeOne({0x800000fa, 0xbf810000}).length, 4u);

    // An interpolation's fourth opcode isn't one.
    inst = DecodeOne({0xc82b0100}, false);
    EXPECT_EQ(inst.opcode, Opcode::UNKNOWN);
    EXPECT_EQ(inst.category, InstCategory::VectorInterpolation);

    // FLAT, with no SGPR address.
    inst = DecodeOne({0xdc308000, 0x017d0002});
    EXPECT_EQ(inst.encoding, InstEncoding::FLAT);
    EXPECT_EQ(inst.opcode, Opcode::FLAT_LOAD_DWORD);
    EXPECT_EQ(inst.src[2].field, OperandField::Null);
    EXPECT_EQ(inst.length, 8u);
}

TEST(ShaderDecodeTest, UnknownAndIllegal) {
    // No table has it, or it's illegal: the emulator stops, as shadPS4's decoder does.
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(DecodeOne({0xbe807f02}), "");
    EXPECT_DEATH(DecodeOne({0xd7ff0000, 0x00000000}), "");
    EXPECT_DEATH(DecodeOne({0xd0000000, 0x00000000}), "");
    EXPECT_DEATH(DecodeOne({0x020002fa, 0xff017001}), ""); // no such DPP control
    EXPECT_DEATH(DecodeOne({0xc82b0100}), "");             // VINTRP's fourth
    EXPECT_EQ(DecodeOne({0xbf810000}).opcode, Opcode::S_ENDPGM) << "a known one doesn't";
    EXPECT_EQ(DecodeOne({0xbf9f0000}).opcode, Opcode::S_CODE_END) << "gfx10's padding";

    // For the shader list it's UNKNOWN, in the category of its encoding.
    GcnInst inst = DecodeOne({0xbe807f02}, false); // SOP1 0x7f
    EXPECT_EQ(inst.opcode, Opcode::UNKNOWN);
    EXPECT_EQ(inst.category, InstCategory::ScalarALU);
    EXPECT_EQ(inst.length, 4u);
    inst = DecodeOne({0xd7ff0000, 0x00000000}, false); // VOP3 0x3ff
    EXPECT_EQ(inst.opcode, Opcode::UNKNOWN);
    EXPECT_EQ(inst.category, InstCategory::VectorALU);
    EXPECT_EQ(inst.length, 8u);
    inst = DecodeOne({0xe1fc0000, 0x00000000}, false); // MUBUF 0x7f
    EXPECT_EQ(inst.opcode, Opcode::UNKNOWN);
    EXPECT_EQ(inst.category, InstCategory::VectorMemory);
    // The PS4's VOP3 prefix isn't an encoding on the PS5.
    inst = DecodeOne({0xd0000000, 0x00000000}, false);
    EXPECT_EQ(inst.opcode, Opcode::UNKNOWN);
    EXPECT_EQ(inst.encoding, InstEncoding::ILLEGAL);
    EXPECT_EQ(inst.length, 4u);
    EXPECT_EQ(DisassembleProgram(std::vector<u32>{0xd0000000, 0xbf810000}),
              "0x0000: UNKNOWN\n"
              "0x0004: S_ENDPGM 0x0\n");
    // A program cut inside its last instruction ends there.
    EXPECT_EQ(DisassembleProgram(std::vector<u32>{0xbf810000, 0xd5030000}),
              "0x0000: S_ENDPGM 0x0\n"
              "0x0004: V_ADD_F32 v0, s0, s0\n");
    EXPECT_EQ(DisassembleProgram(std::vector<u32>{}), "");
}

namespace {

// A word of each encoding with opcode op, and ordinary operands.
std::vector<u32> Encode(InstEncoding encoding, u32 op) {
    switch (encoding) {
    case InstEncoding::SOP2:
        return {(2u << 30) | (op << 23) | (1u << 8) | 2u};
    case InstEncoding::SOP1:
        return {(0x17Du << 23) | (op << 8) | 2u};
    case InstEncoding::SOPC:
        return {(0x17Eu << 23) | (op << 16) | (1u << 8) | 2u};
    case InstEncoding::SOPK:
        return {(0xBu << 28) | (op << 23) | 4u};
    case InstEncoding::SOPP:
        return {(0x17Fu << 23) | (op << 16)};
    case InstEncoding::SMRD:
        return {(0x3Du << 26) | (op << 18) | (4u << 6) | 2u, 125u << 25};
    case InstEncoding::VOP2:
        return {(op << 25) | (1u << 17) | (2u << 9) | 259u};
    case InstEncoding::VOP1:
        return {(0x3Fu << 25) | (1u << 17) | (op << 9) | 259u};
    case InstEncoding::VOPC:
        return {(0x3Eu << 25) | (op << 17) | (2u << 9) | 259u};
    case InstEncoding::VOP3:
        return {(0x35u << 26) | (op << 16) | 1u, (261u << 18) | (260u << 9) | 259u};
    case InstEncoding::VOP3P:
        return {(0x33u << 26) | (op << 16) | 1u, (261u << 18) | (260u << 9) | 259u};
    case InstEncoding::MUBUF:
        return {(0x38u << 26) | ((op & 0x7F) << 18) | ((op >> 7) << 25),
                (1u << 16) | (2u << 8) | 1u};
    case InstEncoding::MTBUF:
        return {(0x3Au << 26) | ((op & 7) << 16), ((op >> 3) << 21) | (1u << 16) | (2u << 8) | 1u};
    case InstEncoding::DS:
        return {(0x36u << 26) | (op << 18), (3u << 24) | (2u << 8) | 1u};
    case InstEncoding::FLAT:
        return {(0x37u << 26) | (op << 18), (125u << 16) | (2u << 8) | 1u};
    default:
        return {};
    }
}

} // namespace

// Every opcode of the PS5's tables decodes, with a format.
TEST(ShaderDecodeTest, EveryTableOpcode) {
    const std::pair<InstEncoding, u32> encodings[] = {
        {InstEncoding::SOP2, 0x80},  {InstEncoding::SOP1, 0x100}, {InstEncoding::SOPC, 0x80},
        {InstEncoding::SOPK, 0x20},  {InstEncoding::SOPP, 0x80},  {InstEncoding::SMRD, 0x100},
        {InstEncoding::VOP2, 0x40},  {InstEncoding::VOP1, 0x100}, {InstEncoding::VOPC, 0x100},
        {InstEncoding::VOP3, 0x400}, {InstEncoding::VOP3P, 0x80}, {InstEncoding::MUBUF, 0x100},
        {InstEncoding::MTBUF, 0x10}, {InstEncoding::DS, 0x100},   {InstEncoding::FLAT, 0x80},
    };
    u32 total = 0;
    for (const auto& [encoding, count] : encodings) {
        for (u32 op = 0; op < count; ++op) {
            const Opcode opcode = Ps5Opcode(encoding, op);
            if (opcode == Opcode::UNKNOWN) {
                continue;
            }
            ++total;
            const GcnInst inst = DecodeOne(Encode(encoding, op));
            EXPECT_EQ(inst.opcode, opcode)
                << magic_enum::enum_name(opcode) << " " << std::hex << op;
            EXPECT_EQ(inst.encoding, encoding) << static_cast<u32>(encoding) << " " << op;
            EXPECT_NE(inst.category, InstCategory::Undefined) << magic_enum::enum_name(opcode);
        }
    }
    EXPECT_GE(total, 700u);
    // And past the tables, nothing.
    EXPECT_EQ(Ps5Opcode(InstEncoding::SOPK, 0x20), Opcode::UNKNOWN);
    EXPECT_EQ(Ps5Opcode(InstEncoding::VOP3, 0x400), Opcode::UNKNOWN);
    EXPECT_EQ(Ps5Opcode(InstEncoding::EXP, 0), Opcode::UNKNOWN);
    // A PS5 instruction has the operand type of its own, not of the PS4 one like it.
    const GcnInst cmp = DecodeOne(Encode(InstEncoding::SOPC, 0x12)); // s_cmp_eq_u64
    EXPECT_EQ(cmp.opcode, Opcode::S_CMP_EQ_U64);
    EXPECT_EQ(cmp.src[0].type, ScalarType::Uint64);
    const GcnInst f16 = DecodeOne(Encode(InstEncoding::VOP1, 0x56)); // v_rsq_f16
    EXPECT_EQ(f16.opcode, Opcode::V_RSQ_F16);
    EXPECT_EQ(f16.src[0].type, ScalarType::Float16);
}

// Any words decode, as a game's data after its program may be read as code.
TEST(ShaderDecodeTest, AnyWords) {
    u64 state = 0x9E3779B97F4A7C15ull;
    const auto next = [&state] {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<u32>(state >> 16);
    };
    u32 unknown = 0;
    for (u32 program = 0; program < 20000; ++program) {
        std::vector<u32> words(8);
        for (auto& word : words) {
            word = next();
        }
        const std::string text = DisassembleProgram(words);
        EXPECT_FALSE(text.empty());
        unknown += text.contains("UNKNOWN") ? 1 : 0;
    }
    EXPECT_GT(unknown, 0u);
}
