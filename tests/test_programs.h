// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The shader programs and descriptors the shader and rasterizer tests give the GPU.

#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <span>

#include "common/types.h"
#include "shader_recompiler/info.h"
#include "video_core/amdgpu/resource.h"

namespace TestPrograms {

// The test programs, as llvm-mc assembles them for gfx1013 in wave64 mode, the PS5's: each
// is aligned as the GPU needs a program's address to be.

// A pixel shader exporting a constant color.
alignas(256) constexpr std::array<u32, 8> PsConstant = {
    0x7E0002F2,             // v_mov_b32 v0, 1.0
    0x7E0202F0,             // v_mov_b32 v1, 0.5
    0x7E040280,             // v_mov_b32 v2, 0
    0x7E0602F2,             // v_mov_b32 v3, 1.0
    0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000,             // s_endpgm
    0xBF810000,             // (padding)
};

// A pixel shader sampling a texture at its interpolated input, its T# in s[0:7], its S# in
// s[8:11], and scaling the sample with a constant buffer whose V# is in s[12:15], as the
// game's do.
alignas(256) constexpr std::array<u32, 26> PsTexture = {
    0xBEFC0310,             // s_mov_b32 m0, s16
    0xF42C0406, 0xFA000000, // s_buffer_load_dwordx8 s[16:23], s[12:15], 0x0
    0xBEEA047E,             // s_mov_b64 vcc, exec
    0xBEFE0A7E,             // s_wqm_b64 exec, exec
    0xC8100000,             // v_interp_p1_f32 v4, v0, attr0.x
    0xC8140100,             // v_interp_p1_f32 v5, v0, attr0.y
    0xC8110001,             // v_interp_p2_f32 v4, v1, attr0.x
    0xC8150101,             // v_interp_p2_f32 v5, v1, attr0.y
    0xF0800F08, 0x00400004, // image_sample v[0:3], v[4:5], s[0:7], s[8:11] dmask:0xf dim:2D
    0xBF8C0070,             // s_waitcnt vmcnt(0) lgkmcnt(0)
    0xD5410000, 0x00520010, // v_mad_f32 v0, s16, v0, s20
    0xD5410001, 0x00542301, // v_mad_f32 v1, v1, s17, s21
    0xD5410003, 0x005C2703, // v_mad_f32 v3, v3, s19, s23
    0xD5410002, 0x00582502, // v_mad_f32 v2, v2, s18, s22
    0x5E000300,             // v_cvt_pkrtz_f16_f32 v0, v0, v1
    0x5E020702,             // v_cvt_pkrtz_f16_f32 v1, v2, v3
    0xBEFE046A,             // s_mov_b64 exec, vcc
    0xF8001C0F, 0x00000100, // exp mrt0 v0, v0, v1, v1 done compr vm
    0xBF810000,             // s_endpgm
};

// PsTexture with the sample's y in v9, an NSA address of its own, as the PS5's compiler puts
// them: v5, where the y would be in a row, is zero.
alignas(256) constexpr std::array<u32, 28> PsTextureNsa = {
    0xBEFC0310,                         // s_mov_b32 m0, s16
    0xF42C0406, 0xFA000000,             // s_buffer_load_dwordx8 s[16:23], s[12:15], 0x0
    0xBEEA047E,                         // s_mov_b64 vcc, exec
    0xBEFE0A7E,                         // s_wqm_b64 exec, exec
    0xC8100000,                         // v_interp_p1_f32 v4, v0, attr0.x
    0xC8240100,                         // v_interp_p1_f32 v9, v0, attr0.y
    0xC8110001,                         // v_interp_p2_f32 v4, v1, attr0.x
    0xC8250101,                         // v_interp_p2_f32 v9, v1, attr0.y
    0x7E0A0280,                         // v_mov_b32 v5, 0
    0xF0800F0A, 0x00400004, 0x00000009, // image_sample v[0:3], [v4, v9], s[0:7], s[8:11] 2D
    0xBF8C0070,                         // s_waitcnt vmcnt(0) lgkmcnt(0)
    0xD5410000, 0x00520010,             // v_mad_f32 v0, s16, v0, s20
    0xD5410001, 0x00542301,             // v_mad_f32 v1, v1, s17, s21
    0xD5410003, 0x005C2703,             // v_mad_f32 v3, v3, s19, s23
    0xD5410002, 0x00582502,             // v_mad_f32 v2, v2, s18, s22
    0x5E000300,                         // v_cvt_pkrtz_f16_f32 v0, v0, v1
    0x5E020702,                         // v_cvt_pkrtz_f16_f32 v1, v2, v3
    0xBEFE046A,                         // s_mov_b64 exec, vcc
    0xF8001C0F, 0x00000100,             // exp mrt0 v0, v0, v1, v1 done compr vm
    0xBF810000,                         // s_endpgm
};

// A texel load at (0, 3) in every pixel, the 3 in v9, an NSA address of its own: v5, where
// the y would be in a row, is zero.
alignas(256) constexpr std::array<u32, 14> PsLoadNsa = {
    0xBEEA047E,                         // s_mov_b64 vcc, exec
    0x7E080280,                         // v_mov_b32 v4, 0
    0x7E0A0280,                         // v_mov_b32 v5, 0
    0x7E120283,                         // v_mov_b32 v9, 3
    0xF0001F0A, 0x00000004, 0x00000009, // image_load v[0:3], [v4, v9], s[0:7] 2D unorm
    0xBF8C0070,                         // s_waitcnt vmcnt(0) lgkmcnt(0)
    0x5E000300,                         // v_cvt_pkrtz_f16_f32 v0, v0, v1
    0x5E020702,                         // v_cvt_pkrtz_f16_f32 v1, v2, v3
    0xBEFE046A,                         // s_mov_b64 exec, vcc
    0xF8001C0F, 0x00000100,             // exp mrt0 v0, v0, v1, v1 done compr vm
    0xBF810000,                         // s_endpgm
};

// The PS5's instructions the PS4 doesn't have, and V_CMPX, in a pixel shader.
alignas(256) constexpr std::array<u32, 23> PsAlu = {
    0xBFA00003,             // s_inst_prefetch 0x3
    0x98940100,             // s_lshl4_add_u32 s20, s0, s1
    0x9496FF02, 0x00080004, // s_bfe_u64 s[22:23], s[2:3], 0x80004
    0xBE983704,             // s_andn1_saveexec_b64 s[24:25], s[4:5]
    0xD7450002, 0x00520300, // v_xad_u32 v2, v0, v1, s20
    0x4A060300,             // v_add_nc_u32 v3, v0, v1
    0xD5260004, 0x00002D00, // v_sub_nc_u32 v4, v0, s22
    0xD5270005, 0x00002F00, // v_subrev_nc_u32 v5, v0, s23
    0xD5780006, 0x04120702, // v_xor3_b32 v6, v2, v3, v4
    0x7E000D06,             // v_cvt_f32_u32 v0, v6
    0x7E020D05,             // v_cvt_f32_u32 v1, v5
    0x7E0E0280,             // v_mov_b32 v7, 0
    0x040E0300,             // v_dot2c_f32_f16 v7, v0, v1
    0x7C280E80,             // v_cmpx_gt_f32 0, v7
    0x7E040280,             // v_mov_b32 v2, 0
    0xF800180F, 0x07020100, // exp mrt0 v0, v1, v2, v7 done vm
    0xBF810000,             // s_endpgm
};

// An NGG vertex shader fetching its attribute itself, as the game's do: semantic 0's dword
// of the attribute table (s[14:15], user data 6) names the buffer whose V# it loads from the
// buffer table (s[12:13], user data 4). It adds a constant buffer (s[8:11], user data 0) to
// the position and exports it, a parameter and a primitive.
alignas(256) constexpr std::array<u32, 33> VsFetch = {
    0xF40001C7, 0xFA000000, // s_load_dword s7, s[14:15], 0x0
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0x8F6B8407,             // s_lshl_b32 vcc_hi, s7, 4
    0x876AFF6B, 0x000001F0, // s_and_b32 vcc_lo, vcc_hi, 0x1f0
    0xF4080006, 0xD4000000, // s_load_dwordx4 s[0:3], s[12:13], vcc_lo
    0x9394FF07, 0x000C000E, // s_bfe_u32 s20, s7, 0xc000e
    0xF4280604, 0xFA000000, // s_buffer_load_dwordx4 s[24:27], s[8:11], 0x0
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xE0082000, 0x14000A05, // buffer_load_format_xyz v[10:12], v5, s[0:3], s20 idxen
    0x93EBFF03, 0x00080008, // s_bfe_u32 vcc_hi, s3, 0x80008
    0x8F6A8C6B,             // s_lshl_b32 vcc_lo, vcc_hi, 12
    0x8704FF03, 0x000000FF, // s_and_b32 s4, s3, 0xff
    0x887C6A04,             // s_or_b32 m0, s4, vcc_lo
    0xBF900009,             // s_sendmsg sendmsg(MSG_GS_ALLOC_REQ)
    0xBF8C3F70,             // s_waitcnt vmcnt(0)
    0x06141418,             // v_add_f32 v10, s24, v10
    0x06161619,             // v_add_f32 v11, s25, v11
    0x7E1A02F2,             // v_mov_b32 v13, 1.0
    0xF80008CF, 0x0D0C0B0A, // exp pos0 v10, v11, v12, v13 done
    0xF800020F, 0x0D0C0B0A, // exp param0 v10, v11, v12, v13
    0xF8000941, 0x00000000, // exp prim v0, off, off, off done
    0xBF810000,             // s_endpgm
};

// The same shader loading its V# from user data 0 itself, so it fetches nothing from the
// tables: the s_load_dwordx4 of the buffer table reads s[8:11]'s V# instead.
alignas(256) constexpr std::array<u32, 12> VsNoFetch = {
    0xF4280604, 0xFA000000, // s_buffer_load_dwordx4 s[24:27], s[8:11], 0x0
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xE0082000, 0x14020A05, // buffer_load_format_xyz v[10:12], v5, s[8:11], s20 idxen
    0xBF8C3F70,             // s_waitcnt vmcnt(0)
    0x7E1A02F2,             // v_mov_b32 v13, 1.0
    0xF80008CF, 0x0D0C0B0A, // exp pos0 v10, v11, v12, v13 done
    0xF800020F, 0x0D0C0B0A, // exp param0 v10, v11, v12, v13
    0xBF810000,             // s_endpgm
};

// A vertex shader drawing a triangle that covers the screen, from the vertex index in v5.
alignas(256) constexpr std::array<u32, 14> VsTriangle = {
    0x34020A81,             // v_lshlrev_b32 v1, 1, v5
    0x36020282,             // v_and_b32 v1, 2, v1
    0x36040A82,             // v_and_b32 v2, 2, v5
    0x7E020D01,             // v_cvt_f32_u32 v1, v1
    0x7E040D02,             // v_cvt_f32_u32 v2, v2
    0xD5410001, 0x03CDE901, // v_mad_f32 v1, v1, 2.0, -1.0
    0xD5410002, 0x03CDE902, // v_mad_f32 v2, v2, 2.0, -1.0
    0x7E060280,             // v_mov_b32 v3, 0
    0x7E0802F2,             // v_mov_b32 v4, 1.0
    0xF80008CF, 0x04030201, // exp pos0 v1, v2, v3, v4 done
    0xBF810000,             // s_endpgm
};

// VsTriangle, culling its primitives as the game's vertex shaders do: the lanes share their
// positions, count the primitives that can be seen by them, and put the vertices left together if
// some can't. Without the other vertices' positions there's nothing to see.
alignas(256) constexpr std::array<u32, 56> VsCulls = {
    0x8727FF03, 0x000000FF, // s_and_b32 s39, s3, 0xff
    0x9384FF03, 0x00080008, // s_bfe_u32 s4, s3, 0x80008
    0xD7650014, 0x000100C1, // v_mbcnt_lo_u32_b32 v20, -1, 0
    0xD7660014, 0x000228C1, // v_mbcnt_hi_u32_b32 v20, -1, v20
    0x7DA82827,             // v_cmpx_gt_u32_e32 s39, v20
    0x34020A81,             // v_lshlrev_b32_e32 v1, 1, v5
    0x36020282,             // v_and_b32_e32 v1, 2, v1
    0x36040A82,             // v_and_b32_e32 v2, 2, v5
    0x7E020D01,             // v_cvt_f32_u32_e32 v1, v1
    0x7E040D02,             // v_cvt_f32_u32_e32 v2, v2
    0xD5410001, 0x03CDE901, // v_mad_f32 v1, v1, 2.0, -1.0
    0xD5410002, 0x03CDE902, // v_mad_f32 v2, v2, 2.0, -1.0
    0x7E060280,             // v_mov_b32_e32 v3, 0
    0x7E0802F2,             // v_mov_b32_e32 v4, 1.0
    0x342A2884,             // v_lshlrev_b32_e32 v21, 4, v20
    0xDB7C0000, 0x00000115, // ds_write_b128 v21, v[1:4]
    0xBEFE04C1,             // s_mov_b64 exec, -1
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xDBFC0000, 0x08000015, // ds_read_b128 v[8:11], v21
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xD4010000, 0x00021680, // v_cmp_lt_f32_e64 s[0:1], 0, v11
    0xBE881000,             // s_bcnt1_i32_b64 s8, s[0:1]
    0xBF060408,             // s_cmp_eq_u32 s8, s4
    0xBF85000C,             // s_cbranch_scc1 keep
    0xD5010000, 0x00010280, // v_cndmask_b32_e64 v0, 0, 1, s[0:1]
    0xD7780006, 0x03058300, // v_permlanex16_b32 v6, v0, -1, -1
    0x38000D00,             // v_or_b32_e32 v0, v0, v6
    0xD760006A, 0x00013F00, // v_readlane_b32 vcc_lo, v0, 31
    0xD760006B, 0x00017F00, // v_readlane_b32 vcc_hi, v0, 63
    0x886A6B6A,             // s_or_b32 vcc_lo, vcc_lo, vcc_hi
    0xBEA7036A,             // s_mov_b32 s39, vcc_lo
    0x7E080280,             // v_mov_b32_e32 v4, 0
    0x8F6A8C08,             // s_lshl_b32 vcc_lo, s8, 12
    0x887C6A27,             // s_or_b32 m0, s39, vcc_lo
    0xBF900009,             // s_sendmsg sendmsg(MSG_GS_ALLOC_REQ)
    0xF8000941, 0x00000000, // exp prim v0, off, off, off done
    0xBF070880,             // s_cmp_lg_u32 0, s8
    0xBF840003,             // s_cbranch_scc0 end
    0x7DA82827,             // v_cmpx_gt_u32_e32 s39, v20
    0xF80008CF, 0x04030201, // exp pos0 v1, v2, v3, v4 done
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads: each stores its index plus s4 in the buffer at s0 to s3, with
// its thread group's in s5.
alignas(256) constexpr std::array<u32, 6> CsFill = {
    0xD7460001, 0x04010C05, // v_lshl_add_u32 v1, s5, 6, v0
    0x4A000204,             // v_add_nc_u32 v0, s4, v1
    0xE0702000, 0x80000001, // buffer_store_dword v0, v1, s[0:3], 0 idxen
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads that fills the buffer at s0 to s3 with the first dword of the
// constant buffer at s4 to s7. Its thread group's in s8.
alignas(256) constexpr std::array<u32, 9> CsClear = {
    0xD7460001, 0x04010C08, // v_lshl_add_u32 v1, s8, 6, v0
    0xF4201A82, 0xFA000000, // s_buffer_load_dword vcc_lo, s[4:7], 0
    0xBF8CC07F,             // s_waitcnt lmcnt(0)
    0x7E04026A,             // v_mov_b32 v2, vcc_lo
    0xE0702000, 0x80000201, // buffer_store_dword v2, v1, s[0:3], 0 idxen
    0xBF810000,             // s_endpgm
};

// The same with two stores in each thread, and the dword in memory that s4 and s5 point to.
alignas(256) constexpr std::array<u32, 12> CsClearTwice = {
    0xD7460001, 0x04010E08, // v_lshl_add_u32 v1, s8, 7, v0
    0xF4001A82, 0xFA000000, // s_load_dword vcc_lo, s[4:5], 0x0
    0xBF8C0000, // s_waitcnt 0
    0x7E04026A, // v_mov_b32 v2, vcc_lo
    0x4A0602C0, // v_add_nc_u32 v3, 64, v1
    0xE0702000, 0x80000201, // buffer_store_dword v2, v1, s[0:3], 0 idxen
    0xE0702000, 0x80000203, // buffer_store_dword v2, v3, s[0:3], 0 idxen
    0xBF810000, // s_endpgm
};

// The PS5's scalar instructions on user data s0 to s3, exported.
alignas(256) constexpr std::array<u32, 13> PsScalarAlu = {
    0x98940100,             // s_lshl4_add_u32 s20, s0, s1
    0x9496FF02, 0x00280008, // s_bfe_u64 s[22:23], s[2:3], 0x280008
    0xBE840480,             // s_mov_b64 s[4:5], 0
    0xBE983704,             // s_andn1_saveexec_b64 s[24:25], s[4:5]
    0x851A8987,             // s_cselect_b32 s26, 7, 9
    0x7E000214,             // v_mov_b32 v0, s20
    0x7E020216,             // v_mov_b32 v1, s22
    0x7E040217,             // v_mov_b32 v2, s23
    0x7E06021A,             // v_mov_b32 v3, s26
    0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000,             // s_endpgm
};

// gfx10's scheduling hints, which do nothing, and the branches taken only with a debugger,
// which never are: every v_mov from s1 after a branch runs.
alignas(256) constexpr std::array<u32, 17> PsHints = {
    0xBFA10002,             // s_clause 0x2
    0xBFA3FFE3,             // s_waitcnt_depctr 0xffe3
    0x7E000200,             // v_mov_b32 v0, s0
    0x7E020200,             // v_mov_b32 v1, s0
    0x7E040200,             // v_mov_b32 v2, s0
    0x7E060200,             // v_mov_b32 v3, s0
    0xBF970001,             // s_cbranch_cdbgsys 1
    0x7E000201,             // v_mov_b32 v0, s1
    0xBF980001,             // s_cbranch_cdbguser 1
    0x7E020201,             // v_mov_b32 v1, s1
    0xBF990001,             // s_cbranch_cdbgsys_or_user 1
    0x7E040201,             // v_mov_b32 v2, s1
    0xBF9A0001,             // s_cbranch_cdbgsys_and_user 1
    0x7E060201,             // v_mov_b32 v3, s1
    0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000,             // s_endpgm
};

// The PS5's vector instructions on user data s0 to s2, exported.
alignas(256) constexpr std::array<u32, 12> PsVectorAlu = {
    0x7E080200,             // v_mov_b32 v4, s0
    0x7E0A0201,             // v_mov_b32 v5, s1
    0xD7450000, 0x000A0B04, // v_xad_u32 v0, v4, v5, s2
    0x4A020A00,             // v_add_nc_u32 v1, s0, v5
    0x4C040801,             // v_sub_nc_u32 v2, s1, v4
    0x4E0C0801,             // v_subrev_nc_u32 v6, s1, v4
    0xD5780003, 0x04020506, // v_xor3_b32 v3, v6, v2, v0
    0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000,             // s_endpgm
};

// V_DOT2C_F32_F16 of user data s0 and s1, and V_CMPX, which leaves VCC as it was.
alignas(256) constexpr std::array<u32, 12> PsDot = {
    0x7E000200,             // v_mov_b32 v0, s0
    0x7E020201,             // v_mov_b32 v1, s1
    0x7E0402F2,             // v_mov_b32 v2, 1.0
    0x04040300,             // v_dot2c_f32_f16 v2, v0, v1
    0xBEEA0480,             // s_mov_b64 vcc, 0
    0x7C220480,             // v_cmpx_lt_f32 0, v2
    0xD5010003, 0x01A9E8F2, // v_cndmask_b32 v3, 1.0, 2.0, vcc
    0xBEFE04C1,             // s_mov_b64 exec, -1
    0xF800180F, 0x00010302, // exp mrt0 v2, v3, v1, v0 done vm
    0xBF810000,             // s_endpgm
};

// Counts in s2 until it's user data s0.
alignas(256) constexpr std::array<u32, 8> PsLoop = {
    0xBE820380,             // s_mov_b32 s2, 0
    0x80028102,             // s_add_u32 s2, s2, 1
    0xBF070200,             // s_cmp_lg_u32 s0, s2
    0xBF85FFFD,             // s_cbranch_scc1 back to s_add_u32
    0x7E000202,             // v_mov_b32 v0, s2
    0xF800180F, 0x00000000, // exp mrt0 v0, v0, v0, v0 done vm
    0xBF810000,             // s_endpgm
};

// gfx10's formats the tests use: 32_32_32_FLOAT, 8_8_8_8_UNORM, 32_FLOAT.
constexpr u32 Format32_32_32Float = 74;
constexpr u32 Format8_8_8_8Unorm = 56;
constexpr u32 Format32Float = 22;

inline AmdGpu::Buffer MakeBuffer(const void* data, u32 stride, u32 num_records, u32 format) {
    AmdGpu::Buffer buffer{};
    buffer.base_address = reinterpret_cast<VAddr>(data);
    buffer.stride = stride;
    buffer.num_records = num_records;
    buffer.dst_sel_x = u32(AmdGpu::CompSwizzle::Red);
    buffer.dst_sel_y = u32(AmdGpu::CompSwizzle::Green);
    buffer.dst_sel_z = u32(AmdGpu::CompSwizzle::Blue);
    buffer.dst_sel_w = u32(AmdGpu::CompSwizzle::Alpha);
    buffer.format = format;
    return buffer;
}

// The game's buffers a shader reads, and whether it loads formatted data from one.
inline u32 GuestBuffers(const Shader::Info& info) {
    return static_cast<u32>(std::ranges::count_if(
        info.buffers, [](const auto& buffer) { return !buffer.IsSpecial(); }));
}

inline bool LoadsFormatted(const Shader::Info& info) {
    return std::ranges::any_of(info.buffers,
                               [](const auto& buffer) { return buffer.is_formatted; });
}

template <typename T>
void Put(std::span<u32> user_data, u32 offset, const T& value) {
    std::memcpy(user_data.data() + offset, &value, sizeof(T));
}

// A pixel shader exporting whether bit s2 of s[0:1] is set, and whether it's clear, twice.
alignas(256) constexpr std::array<u32, 9> PsBitcmp64 = {
    0xBF0F0200,             // s_bitcmp1_b64 s[0:1], s2
    0x85048081,             // s_cselect_b32 s4, 1, 0
    0xBF0E0200,             // s_bitcmp0_b64 s[0:1], s2
    0x85058081,             // s_cselect_b32 s5, 1, 0
    0x7E000204,             // v_mov_b32_e32 v0, s4
    0x7E020205,             // v_mov_b32_e32 v1, s5
    0xF800180F, 0x01000100, // exp mrt0 v0, v1, v0, v1 done vm
    0xBF810000,             // s_endpgm
};

// The programs below are for waves of 32 lanes, whose lane masks are one SGPR.

// A pixel shader comparing s0 to 5 into s4 and VCC_LO, in front of s5 and VCC_HI, which hold s1 and
// s2, and using the masks for selects, scopes, a branch and a carry. Then what v0 gathered, s5,
// VCC_HI and the low halves of s1 and s2.
alignas(256) constexpr std::array<u32, 39> PsWave32 = {
    0x7E080200,             // v_mov_b32 v4, s0
    0xBE850301,             // s_mov_b32 s5, s1
    0xBEEB0302,             // s_mov_b32 vcc_hi, s2
    0xBE87037E,             // s_mov_b32 s7, exec_lo
    0xD4C20004, 0x00020885, // v_cmp_eq_u32_e64 s4, 5, v4
    0x7D8A0885,             // v_cmp_ne_u32_e32 vcc_lo, 5, v4
    0xD5010000, 0x00110481, // v_cndmask_b32_e64 v0, 1, 2, s4
    0x02020904,             // v_cndmask_b32_e32 v1, v4, v4, vcc_lo
    0xD5010001, 0x01A94090, // v_cndmask_b32_e64 v1, 16, 32, vcc_lo
    0x38000300,             // v_or_b32_e32 v0, v0, v1
    0xBE863C6A,             // s_and_saveexec_b32 s6, vcc_lo
    0xBF880002,             // s_cbranch_execz skip
    0x380000FF, 0x00000100, // v_or_b32_e32 v0, 0x100, v0
    0xBEFE0306,             // s_mov_b32 exec_lo, s6
    0xBE863C04,             // s_and_saveexec_b32 s6, s4
    0x380000FF, 0x00000200, // v_or_b32_e32 v0, 0x200, v0
    0xBEFE0306,             // s_mov_b32 exec_lo, s6
    0xBF860002,             // s_cbranch_vccz taken
    0x380000FF, 0x00000400, // v_or_b32_e32 v0, 0x400, v0
    0xD70F0805, 0x000208C1, // v_add_co_u32 v5, s8, -1, v4
    0xD5280906, 0x00210080, // v_add_co_ci_u32_e64 v6, s9, 0, 0, s8
    0x340C0C8C,             // v_lshlrev_b32_e32 v6, 12, v6
    0x38000D00,             // v_or_b32_e32 v0, v0, v6
    0x7E020205,             // v_mov_b32_e32 v1, s5
    0x7E04026B,             // v_mov_b32_e32 v2, vcc_hi
    0x990A0201,             // s_pack_ll_b32_b16 s10, s1, s2
    0x7E06020A,             // v_mov_b32_e32 v3, s10
    0xBEFE0307,             // s_mov_b32 exec_lo, s7
    0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000,             // s_endpgm
};

// A pixel shader comparing s0 to 5 into s4, and making masks of it with logic, a select and the
// high half of EXEC: a bit of the result is set for each that's on. Then a scope that's off, and
// past it.
alignas(256) constexpr std::array<u32, 36> PsMaskLogic = {
    0x7E080200,             // v_mov_b32_e32 v4, s0
    0xBE8A047E,             // s_mov_b64 s[10:11], exec
    0xD4C20004, 0x00020885, // v_cmp_eq_u32_e64 s4, 5, v4
    0xBE850704,             // s_not_b32 s5, s4
    0x87060504,             // s_and_b32 s6, s4, s5
    0x88070504,             // s_or_b32 s7, s4, s5
    0x89080704,             // s_xor_b32 s8, s4, s7
    0xBF068500,             // s_cmp_eq_u32 s0, 5
    0x85090406,             // s_cselect_b32 s9, s6, s4
    0xD5010000, 0x00150280, // v_cndmask_b32_e64 v0, 0, 1, s5
    0xD5010001, 0x00190480, // v_cndmask_b32_e64 v1, 0, 2, s6
    0x38000300,             // v_or_b32_e32 v0, v0, v1
    0xD5010001, 0x001D0880, // v_cndmask_b32_e64 v1, 0, 4, s7
    0x38000300,             // v_or_b32_e32 v0, v0, v1
    0xD5010001, 0x00211080, // v_cndmask_b32_e64 v1, 0, 8, s8
    0x38000300,             // v_or_b32_e32 v0, v0, v1
    0xD5010001, 0x00252080, // v_cndmask_b32_e64 v1, 0, 16, s9
    0x38000300,             // v_or_b32_e32 v0, v0, v1
    0xD5010001, 0x002D4080, // v_cndmask_b32_e64 v1, 0, 32, s11
    0x38000300,             // v_or_b32_e32 v0, v0, v1
    0xBE8C3C06,             // s_and_saveexec_b32 s12, s6
    0x380000FF, 0x00000100, // v_or_b32_e32 v0, 0x100, v0
    0xBEFE030C,             // s_mov_b32 exec_lo, s12
    0x380000FF, 0x00000200, // v_or_b32_e32 v0, 0x200, v0
    0xF800180F, 0x00000000, // exp mrt0 v0, v0, v0, v0 done vm
    0xBF810000,             // s_endpgm
};

// A pixel shader exporting its lane, and 100 more than the lane before it and the second one after
// it, or 0 where its row of 16 has none, as 8-bit unorms.
alignas(256) constexpr std::array<u32, 21> PsRowShifts = {
    0xD7650000, 0x000100C1, // v_mbcnt_lo_u32_b32 v0, -1, 0
    0x4A0200FF, 0x00000064, // v_add_nc_u32_e32 v1, 100, v0
    0x7E0402FA, 0xFF091101, // v_mov_b32_dpp v2, v1 row_shr:1 bound_ctrl:1
    0x7E0602FA, 0xFF090201, // v_mov_b32_dpp v3, v1 row_shl:2 bound_ctrl:1
    0x7E002300,             // v_cvt_f32_ubyte0_e32 v0, v0
    0x7E042302,             // v_cvt_f32_ubyte0_e32 v2, v2
    0x7E062303,             // v_cvt_f32_ubyte0_e32 v3, v3
    0x100000FF, 0x3B808081, // v_mul_f32_e32 v0, 0x3b808081, v0
    0x100204FF, 0x3B808081, // v_mul_f32_e32 v1, 0x3b808081, v2
    0x100406FF, 0x3B808081, // v_mul_f32_e32 v2, 0x3b808081, v3
    0x7E0602F2,             // v_mov_b32_e32 v3, 1.0
    0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000,             // s_endpgm
};

// A geometry shader, as it uses the memory its lanes share: four dwords, and three, copied to the
// 16 bytes before them, and after. Then one more, a constant that three leave as it was.
alignas(256) constexpr std::array<u32, 16> GsSharedMemory = {
    0x7E080280,             // v_mov_b32_e32 v4, 0
    0x7E100287,             // v_mov_b32_e32 v8, 7
    0xDBFC0020, 0x00000004, // ds_read_b128 v[0:3], v4 offset:32
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xDB7C0010, 0x00000004, // ds_write_b128 v4, v[0:3] offset:16
    0xDBF80040, 0x05000004, // ds_read_b96 v[5:7], v4 offset:64
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xDB780050, 0x00000504, // ds_write_b96 v4, v[5:7] offset:80
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xD8340060, 0x00000804, // ds_write_b32 v4, v8 offset:96
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads: each stores its lane, and 256 times its thread group's count of
// waves, from s6, in the buffer at s0 to s3.
alignas(256) constexpr std::array<u32, 8> CsWaves = {
    0xD7650002, 0x000100C1, // v_mbcnt_lo_u32_b32 v2, -1, 0
    0x8706BF06,             // s_and_b32 s6, s6, 63
    0xD76F0002, 0x04091006, // v_lshl_or_b32 v2, s6, 8, v2
    0xE0702000, 0x80000200, // buffer_store_dword v2, v0, s[0:3], 0 idxen
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads: each stores the dword s4 + 8 bytes into the buffer at s0 to s3,
// 64 dwords and its index into it.
alignas(256) constexpr std::array<u32, 8> CsLoadAtOffsets = {
    0xF4200200, 0x08000008, // s_buffer_load_dword s8, s[0:3], s4 offset:0x8
    0xBF8C0000,             // s_waitcnt 0
    0x4A0000C0,             // v_add_nc_u32 v0, 64, v0
    0x7E040208,             // v_mov_b32 v2, s8
    0xE0702000, 0x80000200, // buffer_store_dword v2, v0, s[0:3], 0 idxen
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads: each loads x, y and z of the element with its index of the
// buffer at s0 to s3, stores them 64 elements on, and their bits 128, 192 and 256 dwords on.
alignas(256) constexpr std::array<u32, 13> CsCopyFormatted = {
    0xE0082000, 0x80000200, // buffer_load_format_xyz v[2:4], v0, s[0:3], 0 idxen
    0xBF8C0000,             // s_waitcnt 0
    0x4A0200C0,             // v_add_nc_u32 v1, 64, v0
    0xE0182000, 0x80000201, // buffer_store_format_xyz v[2:4], v1, s[0:3], 0 idxen
    0xE0702200, 0x80000200, // buffer_store_dword v2, v0, s[0:3], 0 offset:512 idxen
    0xE0702300, 0x80000300, // buffer_store_dword v3, v0, s[0:3], 0 offset:768 idxen
    0xE0702400, 0x80000400, // buffer_store_dword v4, v0, s[0:3], 0 offset:1024 idxen
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads: each loads the element with its index of the buffer at s0 to s3
// as a float and as four, by the instruction's format, not the buffer's, and stores the four 64
// elements on and the one 128 on.
alignas(256) constexpr std::array<u32, 13> CsCopyTyped = {
    0xE8B02000, 0x80000200, // tbuffer_load_format_x v2, v0, s[0:3], 0 format:32_FLOAT idxen
    0xEA6B2000, 0x80000300, // tbuffer_load_format_xyzw v[3:6], ... format:32_32_32_32_FLOAT idxen
    0xBF8C0000,             // s_waitcnt 0
    0x4A0200C0,             // v_add_nc_u32 v1, 64, v0
    0xEA6F2000, 0x80000301, // tbuffer_store_format_xyzw v[3:6], v1, ... 32_32_32_32_FLOAT idxen
    0x4A0200FF, 0x00000080, // v_add_nc_u32 v1, 128, v0
    0xE8B42000, 0x80000201, // tbuffer_store_format_x v2, v1, s[0:3], 0 format:32_FLOAT idxen
    0xBF810000,             // s_endpgm
};

// A compute shader of 64 threads: each has its index less 20, as a float, and stores the least of
// them, and, 64 dwords on, the greatest, which they find in the memory their group shares.
alignas(256) constexpr std::array<u32, 28> CsSharedFloats = {
    0x4E020094,             // v_subrev_nc_u32 v1, 20, v0
    0x7E020B01,             // v_cvt_f32_i32 v1, v1
    0x7E080280,             // v_mov_b32 v4, 0
    0x7E0A02FF, 0x42C80000, // v_mov_b32 v5, 100.0
    0x7E0C02FF, 0xC2C80000, // v_mov_b32 v6, -100.0
    0xD8340004, 0x00000504, // ds_write_b32 v4, v5 offset:4
    0xD8340008, 0x00000604, // ds_write_b32 v4, v6 offset:8
    0xBF8A0000,             // s_barrier
    0xD8480004, 0x00000104, // ds_min_f32 v4, v1 offset:4
    0xD84C0008, 0x00000104, // ds_max_f32 v4, v1 offset:8
    0xBF8A0000,             // s_barrier
    0xD8D80004, 0x02000004, // ds_read_b32 v2, v4 offset:4
    0xD8D80008, 0x03000004, // ds_read_b32 v3, v4 offset:8
    0xBF8C0000,             // s_waitcnt 0
    0xE0702000, 0x80000200, // buffer_store_dword v2, v0, s[0:3], 0 idxen
    0x4A0000C0,             // v_add_nc_u32 v0, 64, v0
    0xE0702000, 0x80000300, // buffer_store_dword v3, v0, s[0:3], 0 idxen
    0xBF810000,             // s_endpgm
};

// A pixel shader exporting its interpolated input.
alignas(256) constexpr std::array<u32, 11> PsParameter = {
    0xC8080000,             // v_interp_p1_f32_e32 v2, v0, attr0.x
    0xC8090001,             // v_interp_p2_f32_e32 v2, v1, attr0.x
    0xC80C0100,             // v_interp_p1_f32_e32 v3, v0, attr0.y
    0xC80D0101,             // v_interp_p2_f32_e32 v3, v1, attr0.y
    0xC8100200,             // v_interp_p1_f32_e32 v4, v0, attr0.z
    0xC8110201,             // v_interp_p2_f32_e32 v4, v1, attr0.z
    0xC8140300,             // v_interp_p1_f32_e32 v5, v0, attr0.w
    0xC8150301,             // v_interp_p2_f32_e32 v5, v1, attr0.w
    0xF800180F, 0x05040302, // exp mrt0 v2, v3, v4, v5 done vm
    0xBF810000,             // s_endpgm
};

// A geometry shader making a square out of each point, 4 vertices and 2 triangles, without lane
// operations, so it runs with any lanes to a wave. Its first threads fetch the points, a position
// and half the square's side, and the instance's color, from the tables VsFetch has, into the
// memory the group shares; the instance's number is added to y. A square with a negative side has
// null triangles. A thread's count is a byte of s3, and a corner's x is counted in a branch.
alignas(256) constexpr std::array<u32, 117> GsSquares = {
    0x2C280082,             // v_lshrrev_b32_e32 v20, 2, v0
    0x362A289F,             // v_and_b32_e32 v21, 31, v20
    0x9385FF03, 0x00040018, // s_bfe_u32 s5, s3, 0x40018
    0xD7460014, 0x04550A05, // v_lshl_add_u32 v20, s5, 5, v21
    0x7E3002F9, 0x00800603, // v_mov_b32_sdwa v24, s3 src0_sel:BYTE_0
    0x9385FF03, 0x00080008, // s_bfe_u32 s5, s3, 0x80008
    0x26303005,             // v_min_u32_e32 v24, s5, v24
    0x9385FF03, 0x00040018, // s_bfe_u32 s5, s3, 0x40018
    0x9386FF02, 0x0009000C, // s_bfe_u32 s6, s2, 0x9000c
    0x7DA82B18,             // v_cmpx_gt_u32_e32 v24, v21
    0xBF88001A,             // s_cbranch_execz L1
    0xF4040507, 0xFA000000, // s_load_dwordx2 s[20:21], s[14:15], 0x0
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0x8F6B8414,             // s_lshl_b32 vcc_hi, s20, 4
    0x876AFF6B, 0x000001F0, // s_and_b32 vcc_lo, vcc_hi, 0x1f0
    0xF4080606, 0xD4000000, // s_load_dwordx4 s[24:27], s[12:13], vcc_lo
    0x8F6B8415,             // s_lshl_b32 vcc_hi, s21, 4
    0x876AFF6B, 0x000001F0, // s_and_b32 vcc_lo, vcc_hi, 0x1f0
    0xF4080706, 0xD4000000, // s_load_dwordx4 s[28:31], s[12:13], vcc_lo
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xE0082000, 0x80060A05, // buffer_load_format_xyz v[10:12], v5, s[24:27], 0 idxen
    0xE00C2000, 0x80070E08, // buffer_load_format_xyzw v[14:17], v8, s[28:31], 0 idxen
    0xBF8C3F70,             // s_waitcnt vmcnt(0)
    0x7E1A0D08,             // v_cvt_f32_u32_e32 v13, v8
    0x06161B0B,             // v_add_f32_e32 v11, v11, v13
    0x342C2885,             // v_lshlrev_b32_e32 v22, 5, v20
    0xDB780000, 0x00000A16, // ds_write_b96 v22, v[10:12]
    0xDB7C0010, 0x00000E16, // ds_write_b128 v22, v[14:17] offset:16
    0xBEFE03C1,             // s_mov_b32 exec_lo, -1
    0xBF8A0000,             // s_barrier
    0xBF068005,             // s_cmp_eq_u32 s5, 0
    0xBF840004,             // s_cbranch_scc0 L2
    0x8F078206,             // s_lshl_b32 s7, s6, 2
    0x8F108D06,             // s_lshl_b32 s16, s6, 13
    0x887C1007,             // s_or_b32 m0, s7, s16
    0xBF900009,             // s_sendmsg sendmsg(MSG_GS_ALLOC_REQ)
    0x8F078106,             // s_lshl_b32 s7, s6, 1
    0x90109C03,             // s_lshr_b32 s16, s3, 28
    0x8F108510,             // s_lshl_b32 s16, s16, 5
    0x83871007,             // s_min_u32 s7, s7, s16
    0x7DA82807,             // v_cmpx_gt_u32_e32 s7, v20
    0xBF880017,             // s_cbranch_execz L3
    0x2C022881,             // v_lshrrev_b32_e32 v1, 1, v20
    0x34040285,             // v_lshlrev_b32_e32 v2, 5, v1
    0xD8D80008, 0x03000002, // ds_read_b32 v3, v2 offset:8
    0x360C2881,             // v_and_b32_e32 v6, 1, v20
    0x34080282,             // v_lshlrev_b32_e32 v4, 2, v1
    0xD7460007, 0x04110306, // v_lshl_add_u32 v7, v6, 1, v4
    0x4A120906,             // v_add_nc_u32_e32 v9, v6, v4
    0x3408088A,             // v_lshlrev_b32_e32 v4, 10, v4
    0x34121294,             // v_lshlrev_b32_e32 v9, 20, v9
    0xD7720009, 0x04260907, // v_or3_b32 v9, v7, v4, v9
    0x4A1212FF, 0x00200400, // v_add_nc_u32_e32 v9, 0x200400, v9
    0x7C0C0680,             // v_cmp_ge_f32_e32 vcc_lo, 0, v3
    0xD5010003, 0x01A98280, // v_cndmask_b32_e64 v3, 0, -1, vcc_lo
    0x360606FF, 0x80000000, // v_and_b32_e32 v3, 0x80000000, v3
    0x38120709,             // v_or_b32_e32 v9, v9, v3
    0xF8000941, 0x00000009, // exp prim v9, off, off, off done
    0xBEFE03C1,             // s_mov_b32 exec_lo, -1
    0x8F078206,             // s_lshl_b32 s7, s6, 2
    0x7DA82807,             // v_cmpx_gt_u32_e32 s7, v20
    0xBF880020,             // s_cbranch_execz L4
    0x2C022882,             // v_lshrrev_b32_e32 v1, 2, v20
    0x34040285,             // v_lshlrev_b32_e32 v2, 5, v1
    0xDBF80000, 0x0A000002, // ds_read_b96 v[10:12], v2
    0xDBFC0010, 0x0E000002, // ds_read_b128 v[14:17], v2 offset:16
    0x36062881,             // v_and_b32_e32 v3, 1, v20
    0x7E2E0280,             // v_mov_b32_e32 v23, 0
    0x7D840681,             // v_cmp_eq_u32_e32 vcc_lo, 1, v3
    0xBE903C6A,             // s_and_saveexec_b32 s16, vcc_lo
    0xBF880001,             // s_cbranch_execz L5
    0x4A2E2E81,             // v_add_nc_u32_e32 v23, 1, v23
    0xBEFE0310,             // s_mov_b32 exec_lo, s16
    0x7E060317,             // v_mov_b32_e32 v3, v23
    0xD5480004, 0x02050314, // v_bfe_u32 v4, v20, 1, 1
    0x7E060D03,             // v_cvt_f32_u32_e32 v3, v3
    0x7E080D04,             // v_cvt_f32_u32_e32 v4, v4
    0xD5410003, 0x03CE06F4, // v_mad_f32 v3, 2.0, v3, -1.0
    0xD5410004, 0x03CE08F4, // v_mad_f32 v4, 2.0, v4, -1.0
    0xD541000A, 0x042A1903, // v_mad_f32 v10, v3, v12, v10
    0xD541000B, 0x042E1904, // v_mad_f32 v11, v4, v12, v11
    0x7E240280,             // v_mov_b32_e32 v18, 0
    0x7E2602F2,             // v_mov_b32_e32 v19, 1.0
    0xF80008CF, 0x13120B0A, // exp pos0 v10, v11, v18, v19 done
    0xF800020F, 0x11100F0E, // exp param0 v14, v15, v16, v17
    0xBF810000,             // s_endpgm
};

// A geometry shader in two halves, in waves of 64 lanes. The front one gives the back one its
// vertices in the memory they share: VsTriangle's position and the instance's number.
alignas(256) constexpr std::array<u32, 23> GsFrontHalf = {
    0x8F6A9003,             // s_lshl_b32 vcc_lo, s3, 16
    0x94FE6AC1,             // s_bfe_u64 exec, -1, vcc_lo
    0xBF880012,             // s_cbranch_execz done
    0xD7650009, 0x000100C1, // v_mbcnt_lo_u32_b32 v9, -1, 0
    0xD7660009, 0x000212C1, // v_mbcnt_hi_u32_b32 v9, -1, v9
    0x34140A81,             // v_lshlrev_b32_e32 v10, 1, v5
    0x36141482,             // v_and_b32_e32 v10, 2, v10
    0x36160A82,             // v_and_b32_e32 v11, 2, v5
    0x7E140D0A,             // v_cvt_f32_u32_e32 v10, v10
    0x7E160D0B,             // v_cvt_f32_u32_e32 v11, v11
    0xD541000A, 0x03CDE90A, // v_mad_f32 v10, v10, 2.0, -1.0
    0xD541000B, 0x03CDE90B, // v_mad_f32 v11, v11, 2.0, -1.0
    0x34121284,             // v_lshlrev_b32_e32 v9, 4, v9
    0xD9340000, 0x00000A09, // ds_write_b64 v9, v[10:11]
    0xD8340008, 0x00000809, // ds_write_b32 v9, v8 offset:8
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xBE802006,             // s_setpc_b64 s[6:7]
};

// The back half makes the same triangles, on the layer with the instance's number. The lanes tell
// each other how many there are, and lane 37 its row's lane two before it: that's the parameter's x
// of 255ths, and the layer its y.
alignas(256) constexpr std::array<u32, 85> GsBackHalf = {
    0xBEFE04C1,             // s_mov_b64 exec, -1
    0xBF8A0000,             // s_barrier
    0xD7650014, 0x000100C1, // v_mbcnt_lo_u32_b32 v20, -1, 0
    0xD7660014, 0x000228C1, // v_mbcnt_hi_u32_b32 v20, -1, v20
    0x9384FF03, 0x00080008, // s_bfe_u32 s4, s3, 0x80008
    0xD4C40008, 0x00022804, // v_cmp_gt_u32_e64 s[8:9], s4, v20
    0xBEFE0408,             // s_mov_b64 exec, s[8:9]
    0x162A28B0,             // v_mul_u32_u24_e32 v21, 48, v20
    0xD5480016, 0x02390500, // v_bfe_u32 v22, v0, 2, 14
    0x2C2E0092,             // v_lshrrev_b32_e32 v23, 18, v0
    0xD5480018, 0x02390501, // v_bfe_u32 v24, v1, 2, 14
    0x342C2C84,             // v_lshlrev_b32_e32 v22, 4, v22
    0x342E2E84,             // v_lshlrev_b32_e32 v23, 4, v23
    0x34303084,             // v_lshlrev_b32_e32 v24, 4, v24
    0xDBF80000, 0x19000016, // ds_read_b96 v[25:27], v22
    0xDBF80000, 0x1C000017, // ds_read_b96 v[28:30], v23
    0xDBF80000, 0x1F000018, // ds_read_b96 v[31:33], v24
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xDB780400, 0x00001915, // ds_write_b96 v21, v[25:27] offset:1024
    0xDB780410, 0x00001C15, // ds_write_b96 v21, v[28:30] offset:1040
    0xDB780420, 0x00001F15, // ds_write_b96 v21, v[31:33] offset:1056
    0xBEFE04C1,             // s_mov_b64 exec, -1
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xBF8A0000,             // s_barrier
    0xBE8A1008,             // s_bcnt1_i32_b64 s10, s[8:9]
    0x8F0F900A,             // s_lshl_b32 s15, s10, 16
    0xB70FFFFF,             // s_cmpk_le_u32 s15, 0xffff
    0x850A0A80,             // s_cselect_b32 s10, 0, s10
    0xD7650006, 0x00010008, // v_mbcnt_lo_u32_b32 v6, s8, 0
    0xD7660006, 0x00020C09, // v_mbcnt_hi_u32_b32 v6, s9, v6
    0xD760000B, 0x00017F06, // v_readlane_b32 s11, v6, 63
    0x7E0E02FA, 0xFF011214, // v_mov_b32_dpp v7, v20 row_shr:2 row_mask:0xf bank_mask:0xf
    0xD760000C, 0x00014B07, // v_readlane_b32 s12, v7, 37
    0x930D830B,             // s_mul_i32 s13, s11, 3
    0x8F0E8C0A,             // s_lshl_b32 s14, s10, 12
    0x887C0E0D,             // s_or_b32 m0, s13, s14
    0xBF900009,             // s_sendmsg sendmsg(MSG_GS_ALLOC_REQ)
    0x7DA8280A,             // v_cmpx_gt_u32_e32 s10, v20
    0x16042883,             // v_mul_u32_u24_e32 v2, 3, v20
    0x4A060481,             // v_add_nc_u32_e32 v3, 1, v2
    0x4A080482,             // v_add_nc_u32_e32 v4, 2, v2
    0x3406068A,             // v_lshlrev_b32_e32 v3, 10, v3
    0x34080894,             // v_lshlrev_b32_e32 v4, 20, v4
    0xD7720002, 0x04120702, // v_or3_b32 v2, v2, v3, v4
    0xF8000941, 0x00000002, // exp prim v2, off, off, off done
    0xBEFE04C1,             // s_mov_b64 exec, -1
    0x7DA8280D,             // v_cmpx_gt_u32_e32 s13, v20
    0x34042884,             // v_lshlrev_b32_e32 v2, 4, v20
    0xDBF80400, 0x0A000002, // ds_read_b96 v[10:12], v2 offset:1024
    0x7E1A0280,             // v_mov_b32_e32 v13, 0
    0x7E1C02F2,             // v_mov_b32_e32 v14, 1.0
    0xBF8CC07F,             // s_waitcnt lgkmcnt(0)
    0xF80000CF, 0x0E0D0B0A, // exp pos0 v10, v11, v13, v14
    0xF80008D4, 0x000C0000, // exp pos1 off, off, v12, off done
    0x7E1E0C0C,             // v_cvt_f32_u32_e32 v15, s12
    0x101E1EFF, 0x3B808081, // v_mul_f32_e32 v15, 0x3b808081, v15
    0x7E200D0C,             // v_cvt_f32_u32_e32 v16, v12
    0x102020FF, 0x3B808081, // v_mul_f32_e32 v16, 0x3b808081, v16
    0xF800020F, 0x0E0D100F, // exp param0 v15, v16, v13, v14
    0xBF810000,             // s_endpgm
};

} // namespace TestPrograms
