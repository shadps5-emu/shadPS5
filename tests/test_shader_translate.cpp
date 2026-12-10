// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <SDL3/SDL_hints.h>

#include "core/emulator_settings.h"
#include "core/libraries/agc/agc.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/resource.h"
#include "sdl_window.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/shader_map.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;

namespace {

	// The test programs, as llvm-mc assembles them for gfx1013 in wave64 mode, the PS5's: each
	// is aligned as the GPU needs a program's address to be.

	// A pixel shader exporting a constant color.
	alignas(256) constexpr std::array<u32, 8> PsConstant = {
		0x7E0002F2, // v_mov_b32 v0, 1.0
		0x7E0202F0, // v_mov_b32 v1, 0.5
		0x7E040280, // v_mov_b32 v2, 0
		0x7E0602F2, // v_mov_b32 v3, 1.0
		0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
		0xBF810000, // s_endpgm
		0xBF810000, // (padding)
	};

	// A pixel shader sampling a texture at its interpolated input, its T# in s[0:7], its S# in
	// s[8:11], and scaling the sample with a constant buffer whose V# is in s[12:15], as the
	// game's do.
	alignas(256) constexpr std::array<u32, 27> PsTexture = {
		0xBEFC0310, // s_mov_b32 m0, s16
		0xF42C0406, 0xFA000000, // s_buffer_load_dwordx8 s[16:23], s[12:15], 0x0
		0xBEEA047E, // s_mov_b64 vcc, exec
		0xBEFE0A7E, // s_wqm_b64 exec, exec
		0xC8100000, // v_interp_p1_f32 v4, v0, attr0.x
		0xC8140100, // v_interp_p1_f32 v5, v0, attr0.y
		0xC8110001, // v_interp_p2_f32 v4, v1, attr0.x
		0xC8150101, // v_interp_p2_f32 v5, v1, attr0.y
		0xF0800F08, 0x00400004, // image_sample v[0:3], v[4:5], s[0:7], s[8:11] dmask:0xf dim:2D
		0xBF8C0070, // s_waitcnt vmcnt(0) lgkmcnt(0)
		0xD5410000, 0x00520010, // v_mad_f32 v0, s16, v0, s20
		0xD5410001, 0x00542301, // v_mad_f32 v1, v1, s17, s21
		0xD5410003, 0x005C2703, // v_mad_f32 v3, v3, s19, s23
		0xD5410002, 0x00582502, // v_mad_f32 v2, v2, s18, s22
		0x5E000300, // v_cvt_pkrtz_f16_f32 v0, v0, v1
		0x5E020702, // v_cvt_pkrtz_f16_f32 v1, v2, v3
		0xBEFE046A, // s_mov_b64 exec, vcc
		0xF8001C0F, 0x00000100, // exp mrt0 v0, v0, v1, v1 done compr vm
		0xBF810000, // s_endpgm
	};

	// The PS5's instructions the PS4 doesn't have, and V_CMPX, in a pixel shader.
	alignas(256) constexpr std::array<u32, 24> PsAlu = {
		0xBFA00003, // s_inst_prefetch 0x3
		0x98940100, // s_lshl4_add_u32 s20, s0, s1
		0x9496FF02, 0x00080004, // s_bfe_u64 s[22:23], s[2:3], 0x80004
		0xBE983704, // s_andn1_saveexec_b64 s[24:25], s[4:5]
		0xD7450002, 0x00520300, // v_xad_u32 v2, v0, v1, s20
		0x4A060300, // v_add_nc_u32 v3, v0, v1
		0xD5260004, 0x00002D00, // v_sub_nc_u32 v4, v0, s22
		0xD5270005, 0x00002F00, // v_subrev_nc_u32 v5, v0, s23
		0xD5780006, 0x04120702, // v_xor3_b32 v6, v2, v3, v4
		0x7E000D06, // v_cvt_f32_u32 v0, v6
		0x7E020D05, // v_cvt_f32_u32 v1, v5
		0x7E0E0280, // v_mov_b32 v7, 0
		0x040E0300, // v_dot2c_f32_f16 v7, v0, v1
		0x7C280E80, // v_cmpx_gt_f32 0, v7
		0x7E040280, // v_mov_b32 v2, 0
		0xF800180F, 0x07020100, // exp mrt0 v0, v1, v2, v7 done vm
		0xBF810000, // s_endpgm
	};

	// An NGG vertex shader fetching its attribute itself, as the game's do: semantic 0's dword
	// of the attribute table (s[14:15], user data 6) names the buffer whose V# it loads from the
	// buffer table (s[12:13], user data 4). It adds a constant buffer (s[8:11], user data 0) to
	// the position and exports it, a parameter and a primitive.
	alignas(256) constexpr std::array<u32, 39> VsFetch = {
		0xF40001C7, 0xFA000000, // s_load_dword s7, s[14:15], 0x0
		0xBF8CC07F, // s_waitcnt lgkmcnt(0)
		0x8F6B8407, // s_lshl_b32 vcc_hi, s7, 4
		0x876AFF6B, 0x000001F0, // s_and_b32 vcc_lo, vcc_hi, 0x1f0
		0xF4080006, 0xD4000000, // s_load_dwordx4 s[0:3], s[12:13], vcc_lo
		0x9394FF07, 0x000C000E, // s_bfe_u32 s20, s7, 0xc000e
		0xF4280604, 0xFA000000, // s_buffer_load_dwordx4 s[24:27], s[8:11], 0x0
		0xBF8CC07F, // s_waitcnt lgkmcnt(0)
		0xE0082000, 0x14000A05, // buffer_load_format_xyz v[10:12], v5, s[0:3], s20 idxen
		0x93EBFF03, 0x00080008, // s_bfe_u32 vcc_hi, s3, 0x80008
		0x8F6A8C6B, // s_lshl_b32 vcc_lo, vcc_hi, 12
		0x8704FF03, 0x000000FF, // s_and_b32 s4, s3, 0xff
		0x887C6A04, // s_or_b32 m0, s4, vcc_lo
		0xBF900009, // s_sendmsg sendmsg(MSG_GS_ALLOC_REQ)
		0xBF8C3F70, // s_waitcnt vmcnt(0)
		0x06141418, // v_add_f32 v10, s24, v10
		0x06161619, // v_add_f32 v11, s25, v11
		0x7E1A02F2, // v_mov_b32 v13, 1.0
		0xF80008CF, 0x0D0C0B0A, // exp pos0 v10, v11, v12, v13 done
		0xF800020F, 0x0D0C0B0A, // exp param0 v10, v11, v12, v13
		0xF8000941, 0x00000000, // exp prim v0, off, off, off done
		0xBF810000, // s_endpgm
	};

	// The same shader loading its V# from user data 0 itself, so it fetches nothing from the
	// tables: the s_load_dwordx4 of the buffer table reads s[8:11]'s V# instead.
	alignas(256) constexpr std::array<u32, 13> VsNoFetch = {
		0xF4280604, 0xFA000000, // s_buffer_load_dwordx4 s[24:27], s[8:11], 0x0
		0xBF8CC07F, // s_waitcnt lgkmcnt(0)
		0xE0082000, 0x14020A05, // buffer_load_format_xyz v[10:12], v5, s[8:11], s20 idxen
		0xBF8C3F70, // s_waitcnt vmcnt(0)
		0x7E1A02F2, // v_mov_b32 v13, 1.0
		0xF80008CF, 0x0D0C0B0A, // exp pos0 v10, v11, v12, v13 done
		0xF800020F, 0x0D0C0B0A, // exp param0 v10, v11, v12, v13
		0xBF810000, // s_endpgm
	};

	// A vertex shader drawing a triangle that covers the screen, from the vertex index in v5.
	alignas(256) constexpr std::array<u32, 14> VsTriangle = {
		0x34020A81, // v_lshlrev_b32 v1, 1, v5
		0x36020282, // v_and_b32 v1, 2, v1
		0x36040A82, // v_and_b32 v2, 2, v5
		0x7E020D01, // v_cvt_f32_u32 v1, v1
		0x7E040D02, // v_cvt_f32_u32 v2, v2
		0xD5410001, 0x03CDE901, // v_mad_f32 v1, v1, 2.0, -1.0
		0xD5410002, 0x03CDE902, // v_mad_f32 v2, v2, 2.0, -1.0
		0x7E060280, // v_mov_b32 v3, 0
		0x7E0802F2, // v_mov_b32 v4, 1.0
		0xF80008CF, 0x04030201, // exp pos0 v1, v2, v3, v4 done
		0xBF810000, // s_endpgm
	};

	// The PS5's scalar instructions on user data s0 to s3, exported.
	alignas(256) constexpr std::array<u32, 13> PsScalarAlu = {
		0x98940100, // s_lshl4_add_u32 s20, s0, s1
		0x9496FF02, 0x00280008, // s_bfe_u64 s[22:23], s[2:3], 0x280008
		0xBE840480, // s_mov_b64 s[4:5], 0
		0xBE983704, // s_andn1_saveexec_b64 s[24:25], s[4:5]
		0x851A8987, // s_cselect_b32 s26, 7, 9
		0x7E000214, // v_mov_b32 v0, s20
		0x7E020216, // v_mov_b32 v1, s22
		0x7E040217, // v_mov_b32 v2, s23
		0x7E06021A, // v_mov_b32 v3, s26
		0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
		0xBF810000, // s_endpgm
	};

	// The PS5's vector instructions on user data s0 to s2, exported.
	alignas(256) constexpr std::array<u32, 12> PsVectorAlu = {
		0x7E080200, // v_mov_b32 v4, s0
		0x7E0A0201, // v_mov_b32 v5, s1
		0xD7450000, 0x000A0B04, // v_xad_u32 v0, v4, v5, s2
		0x4A020A00, // v_add_nc_u32 v1, s0, v5
		0x4C040801, // v_sub_nc_u32 v2, s1, v4
		0x4E0C0801, // v_subrev_nc_u32 v6, s1, v4
		0xD5780003, 0x04020506, // v_xor3_b32 v3, v6, v2, v0
		0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
		0xBF810000, // s_endpgm
	};

	// V_DOT2C_F32_F16 of user data s0 and s1, and V_CMPX, which leaves VCC as it was.
	alignas(256) constexpr std::array<u32, 12> PsDot = {
		0x7E000200, // v_mov_b32 v0, s0
		0x7E020201, // v_mov_b32 v1, s1
		0x7E0402F2, // v_mov_b32 v2, 1.0
		0x04040300, // v_dot2c_f32_f16 v2, v0, v1
		0xBEEA0480, // s_mov_b64 vcc, 0
		0x7C220480, // v_cmpx_lt_f32 0, v2
		0xD5010003, 0x01A9E8F2, // v_cndmask_b32 v3, 1.0, 2.0, vcc
		0xBEFE04C1, // s_mov_b64 exec, -1
		0xF800180F, 0x00010302, // exp mrt0 v2, v3, v1, v0 done vm
		0xBF810000, // s_endpgm
	};

	// gfx10's formats the tests use: 32_32_32_FLOAT, 8_8_8_8_UNORM, 32_FLOAT.
	constexpr u32 Format32_32_32Float = 74;
	constexpr u32 Format8_8_8_8Unorm = 56;
	constexpr u32 Format32Float = 22;

	AmdGpu::Buffer MakeBuffer(const void* data, u32 stride, u32 num_records, u32 format) {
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
	u32 GuestBuffers(const Shader::Info& info) {
		return static_cast<u32>(std::ranges::count_if(info.buffers, [](const auto& buffer) { return !buffer.IsSpecial(); }));
	}

	bool LoadsFormatted(const Shader::Info& info) {
		return std::ranges::any_of(info.buffers, [](const auto& buffer) { return buffer.is_formatted; });
	}

	template <typename T>
	void Put(std::span<u32> user_data, u32 offset, const T& value) {
		std::memcpy(user_data.data() + offset, &value, sizeof(T));
	}

	// The descriptors' layouts, as the PS5's are.
	TEST(Ps5Descriptors, Gfx10Formats) {
		EXPECT_EQ(AmdGpu::Gfx10Format(0).data_format, DataFormat::FormatInvalid);
		EXPECT_EQ(AmdGpu::Gfx10Format(1).data_format, DataFormat::Format8);
		EXPECT_EQ(AmdGpu::Gfx10Format(1).num_format, NumberFormat::Unorm);
		EXPECT_EQ(AmdGpu::Gfx10Format(13).data_format, DataFormat::Format16);
		EXPECT_EQ(AmdGpu::Gfx10Format(13).num_format, NumberFormat::Float);
		EXPECT_EQ(AmdGpu::Gfx10Format(Format32Float).data_format, DataFormat::Format32);
		EXPECT_EQ(AmdGpu::Gfx10Format(Format32Float).num_format, NumberFormat::Float);
		EXPECT_EQ(AmdGpu::Gfx10Format(30).data_format, DataFormat::Format10_11_11);
		EXPECT_EQ(AmdGpu::Gfx10Format(43).data_format, DataFormat::Format11_11_10);
		EXPECT_EQ(AmdGpu::Gfx10Format(43).num_format, NumberFormat::Float);
		EXPECT_EQ(AmdGpu::Gfx10Format(44).data_format, DataFormat::Format10_10_10_2);
		EXPECT_EQ(AmdGpu::Gfx10Format(50).data_format, DataFormat::Format2_10_10_10);
		EXPECT_EQ(AmdGpu::Gfx10Format(Format8_8_8_8Unorm).data_format, DataFormat::Format8_8_8_8);
		EXPECT_EQ(AmdGpu::Gfx10Format(Format8_8_8_8Unorm).num_format, NumberFormat::Unorm);
		EXPECT_EQ(AmdGpu::Gfx10Format(61).num_format, NumberFormat::Sint);
		EXPECT_EQ(AmdGpu::Gfx10Format(64).data_format, DataFormat::Format32_32);
		EXPECT_EQ(AmdGpu::Gfx10Format(71).data_format, DataFormat::Format16_16_16_16);
		EXPECT_EQ(AmdGpu::Gfx10Format(71).num_format, NumberFormat::Float);
		EXPECT_EQ(AmdGpu::Gfx10Format(Format32_32_32Float).data_format, DataFormat::Format32_32_32);
		EXPECT_EQ(AmdGpu::Gfx10Format(77).data_format, DataFormat::Format32_32_32_32);
		EXPECT_EQ(AmdGpu::Gfx10Format(77).num_format, NumberFormat::Float);
		EXPECT_EQ(AmdGpu::Gfx10Format(78).data_format, DataFormat::FormatInvalid);
		EXPECT_EQ(AmdGpu::Gfx10Format(130).data_format, DataFormat::Format8_8_8_8);
		EXPECT_EQ(AmdGpu::Gfx10Format(130).num_format, NumberFormat::Srgb);
		EXPECT_EQ(AmdGpu::Gfx10Format(133).data_format, DataFormat::Format5_6_5);
		EXPECT_EQ(AmdGpu::Gfx10Format(169).data_format, DataFormat::FormatBc1);
		EXPECT_EQ(AmdGpu::Gfx10Format(170).num_format, NumberFormat::Srgb);
		EXPECT_EQ(AmdGpu::Gfx10Format(176).data_format, DataFormat::FormatBc4);
		EXPECT_EQ(AmdGpu::Gfx10Format(176).num_format, NumberFormat::Snorm);
		EXPECT_EQ(AmdGpu::Gfx10Format(182).data_format, DataFormat::FormatBc7);
		EXPECT_EQ(AmdGpu::Gfx10Format(182).num_format, NumberFormat::Srgb);
		EXPECT_EQ(AmdGpu::Gfx10Format(183).data_format, DataFormat::FormatInvalid);
	}

	TEST(Ps5Descriptors, BufferLayout) {
		// A V# as a game writes it: a 48-bit address, a stride of 12, 7 records, XYZ1, the
		// format 32_32_32_FLOAT and the index stride 3.
		const std::array<u32, 4> words = {0x89ABCDEF, 0x000C4567, 7, 0x3AC | (Format32_32_32Float << 12) | (3u << 21)};
		AmdGpu::Buffer buffer;
		std::memcpy(&buffer, words.data(), sizeof(buffer));
		EXPECT_EQ(buffer.base_address, 0x456789ABCDEFULL);
		EXPECT_EQ(buffer.GetStride(), 12u);
		EXPECT_EQ(buffer.num_records, 7u);
		EXPECT_EQ(buffer.GetSize(), 84u);
		EXPECT_EQ(buffer.format, Format32_32_32Float);
		EXPECT_EQ(buffer.GetDataFmt(), DataFormat::Format32_32_32);
		EXPECT_EQ(buffer.GetNumberFmt(), NumberFormat::Float);
		EXPECT_EQ(buffer.index_stride, 3u);
		EXPECT_EQ(buffer.GetIndexStride(), 64u);
		EXPECT_EQ(buffer.GetElementSize(), 4u);
		const auto dst = buffer.DstSelect();
		EXPECT_EQ(dst.r, AmdGpu::CompSwizzle::Red);
		EXPECT_EQ(dst.g, AmdGpu::CompSwizzle::Green);
		EXPECT_EQ(dst.b, AmdGpu::CompSwizzle::Blue);
		EXPECT_EQ(dst.a, AmdGpu::CompSwizzle::One);
		EXPECT_TRUE(buffer.Valid());
		EXPECT_FALSE(buffer.swizzle_enable);
	}

	TEST(Ps5Descriptors, ImageLayout) {
		// A T# of a 1280x720 2D image with 11 levels, 8_8_8_8_UNORM and the RGBA swizzle,
		// tiled, at 0x12'3456'7800.
		std::array<u32, 8> words{};
		words[0] = 0x34567800 >> 8 | (0x12u << 24);
		words[1] = (Format8_8_8_8Unorm << 20) | (1279u & 3) << 30;
		words[2] = (1279u >> 2) | (719u << 14) | (1u << 31);
		words[3] = 0xFAC | (10u << 16) | (9u << 20) | (9u << 28);
		AmdGpu::Image image;
		std::memcpy(&image, words.data(), sizeof(image));
		EXPECT_EQ(image.Address(), 0x1234567800ULL);
		EXPECT_EQ(image.Width(), 1279u);
		EXPECT_EQ(image.Pitch(), 1280u);
		EXPECT_EQ(image.height, 719u);
		EXPECT_EQ(image.GetType(), AmdGpu::ImageType::Color2D);
		EXPECT_EQ(image.GetDataFmt(), DataFormat::Format8_8_8_8);
		EXPECT_EQ(image.GetNumberFmt(), NumberFormat::Unorm);
		EXPECT_EQ(image.NumLevels(), 11u);
		EXPECT_EQ(image.NumLayers(), 1u);
		EXPECT_TRUE(image.IsTiled());
		EXPECT_TRUE(image.Valid());
		const auto dst = image.DstSelect();
		EXPECT_EQ(dst.r, AmdGpu::CompSwizzle::Red);
		EXPECT_EQ(dst.a, AmdGpu::CompSwizzle::Alpha);

		// A 2D array's last layer is its depth field, and its first is base_array.
		words[3] = 0xFAC | (13u << 28);
		words[4] = 5u | (2u << 16);
		std::memcpy(&image, words.data(), sizeof(image));
		EXPECT_EQ(image.GetType(), AmdGpu::ImageType::Color2DArray);
		EXPECT_EQ(image.NumLayers(), 6u);
		EXPECT_EQ(image.base_array, 2u);
		EXPECT_EQ(image.NumViewLayers(true), 4u);
		EXPECT_FALSE(image.IsTiled());

		// A null T# is a linear 2D image.
		const auto null_color = AmdGpu::Image::Null(false);
		EXPECT_EQ(null_color.GetDataFmt(), DataFormat::Format8_8_8_8);
		EXPECT_FALSE(null_color.IsTiled());
		EXPECT_EQ(AmdGpu::Image::Null(true).GetDataFmt(), DataFormat::Format32);
		EXPECT_EQ(AmdGpu::Image::Null(true).GetNumberFmt(), NumberFormat::Float);
	}

	TEST(Ps5Descriptors, ShaderProgramUserData) {
		// The PS5's 32 user data: the count's top bit is RSRC2's bit 27.
		AmdGpu::ShaderProgram program{};
		program.settings.num_user_regs = 8;
		EXPECT_EQ(program.NumUserRegs(), 8u);
		std::array<u32, 4> words{};
		std::memcpy(words.data(), &program, sizeof(words));
		EXPECT_EQ(words[3], 8u << 1);
		words[3] |= 1u << 27;
		std::memcpy(&program, words.data(), sizeof(words));
		EXPECT_EQ(program.NumUserRegs(), 40u);
		words[2] = 1u << 29;
		std::memcpy(&program, words.data(), sizeof(words));
		EXPECT_EQ(program.settings.gs_vgpr_comp_cnt, 1u);
	}

	TEST(ShaderMap, AddFindReset) {
		AmdGpu::ShaderMapReset();
		EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
		AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 64, .hash = 0x1234, .attrib_table_ud = 6});
		AmdGpu::ShaderMapAdd(0x2000, {.code_size_bytes = 32, .hash = 0x5678});
		const auto found = AmdGpu::ShaderMapFind(0x1000);
		ASSERT_TRUE(found.has_value());
		EXPECT_EQ(found->code_size_bytes, 64u);
		EXPECT_EQ(found->hash, 0x1234u);
		EXPECT_EQ(found->attrib_table_ud, 6);
		EXPECT_EQ(found->buffer_table_ud, -1);
		EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1004).has_value());
		AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 16, .hash = 0x9999});
		EXPECT_EQ(AmdGpu::ShaderMapFind(0x1000)->hash, 0x9999u);
		AmdGpu::ShaderMapReset();
		EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
		EXPECT_FALSE(AmdGpu::ShaderMapFind(0x2000).has_value());
	}

	// The pipeline cache compiling a draw's shaders on a Vulkan device with the validation layer,
	// as the game's draws do: lavapipe, say. The tests are skipped without one.
	class ShaderCompileTest : public ::testing::Test {
	protected:
		void SetUp() override {
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
			// SDL names the instance's extensions once its video is up, which a window does.
			window = Frontend::WindowSDL::Create(64, 64, "shadPS5 shader test");
			ASSERT_NE(window, nullptr);
			instance = Vulkan::Instance::Create(-1, true);
			if (instance == nullptr) {
				GTEST_SKIP() << "no Vulkan device";
			}
			gpu = std::make_unique<AmdGpu::Oberon>();
			cache = std::make_unique<Vulkan::PipelineCache>(*instance, gpu.get());
			AmdGpu::ShaderMapReset();
			errors = Vulkan::ValidationErrorCount();
		}

		void TearDown() override {
			pipeline.reset();
			pipeline_layout.reset();
			set_layout.reset();
			cache.reset();
			gpu.reset();
			instance.reset();
			window.reset();
			AmdGpu::ShaderMapReset();
			SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
		}

		AmdGpu::Regs& Regs() {
			return gpu->regs;
		}

		// A pixel shader writing color buffer 0, of 8_8_8_8 unorm, with one interpolated input.
		void SetPixelShader(std::span<const u32> code, u32 num_user_regs, u32 export_format) {
			const auto address = reinterpret_cast<VAddr>(code.data());
			AmdGpu::ShaderMapAdd(address, {.code_size_bytes = static_cast<u32>(code.size_bytes()),
										   .hash = 0x5000 + address % 0x1000});
			auto& regs = Regs();
			regs.ps_program.address = address >> 8;
			regs.ps_program.settings.num_vgprs = 1;
			regs.ps_program.settings.num_user_regs = num_user_regs;
			regs.ps_input_ena.persp_center_ena = 1;
			regs.ps_input_addr.persp_center_ena = 1;
			regs.num_interp = 1;
			regs.color_control.mode = AmdGpu::ColorControl::OperationMode::Normal;
			regs.color_target_mask.raw = 0xF;
			regs.color_shader_mask.raw = 0xF;
			regs.color_export_format.raw = export_format;
			regs.color_buffers[0].base_address = 0x100;
			regs.color_buffers[0].info.format = u32(DataFormat::Format8_8_8_8);
		}

		// An NGG vertex shader, its tables in user data 4 and 6 when it fetches.
		void SetVertexShader(std::span<const u32> code, bool fetches) {
			const auto address = reinterpret_cast<VAddr>(code.data());
			AmdGpu::ShaderMapEntry entry{.code_size_bytes = static_cast<u32>(code.size_bytes()),
										 .hash = 0x6000 + address % 0x1000};
			if (fetches) {
				entry.attrib_table_ud = 6;
				entry.buffer_table_ud = 4;
				entry.input_semantics = semantics;
			}
			AmdGpu::ShaderMapAdd(address, entry);
			auto& regs = Regs();
			regs.stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x02002000);
			regs.es_program_address = address >> 8;
			regs.gs_program.settings.num_vgprs = 3;
			regs.gs_program.settings.num_user_regs = 8;
			std::span<u32> ud{regs.gs_program.user_data};
			Put(ud, 0, MakeBuffer(constants.data(), 0, sizeof(constants), Format32Float));
			Put(ud, 4, buffer_table.data());
			Put(ud, 6, attrib_table.data());
		}

		// The texture, sampler and constant buffer the textured pixel shader reads.
		void SetTextureUserData() {
			std::span<u32> ud{Regs().ps_program.user_data};
			std::array<u32, 8> tsharp{};
			tsharp[0] = static_cast<u32>(reinterpret_cast<VAddr>(texels.data()) >> 8);
			tsharp[1] = static_cast<u32>(reinterpret_cast<VAddr>(texels.data()) >> 40) |
						(Format8_8_8_8Unorm << 20) | (3u << 30);
			tsharp[2] = 1u | (7u << 14) | (1u << 31);
			tsharp[3] = 0xFAC | (9u << 28);
			Put(ud, 0, tsharp);
			Put(ud, 12, MakeBuffer(constants.data(), 0, sizeof(constants), Format32Float));
		}

		// The vertex attribute semantic 0 reads: 3 floats from buffer 0, at offset 0.
		void SetVertexTables() {
			constexpr u32 AttribFormat = (Format32_32_32Float << 2) | 2;
			attrib_table[0] = 0 | (AttribFormat << 5);
			const auto buffer = MakeBuffer(vertices.data(), 12, 3, Format32Float);
			std::memcpy(buffer_table.data(), &buffer, sizeof(buffer));
		}

		bool Compile() {
			return cache->RefreshGraphicsKey();
		}

		const Shader::Info* StageInfo(Shader::SwStage stage) {
			return cache->GetStageInfos()[static_cast<u32>(stage)];
		}

		vk::ShaderModule StageModule(Shader::SwStage stage) {
			return cache->GetStageModules()[static_cast<u32>(stage)];
		}

		bool NoValidationErrors() const {
			return Vulkan::ValidationErrorCount() == errors;
		}

		// A graphics pipeline of the stages, as shadPS4's GraphicsPipeline lays out their
		// descriptors, for lavapipe to compile: the vertex input reads vertices.
		vk::Result BuildPipeline() {
			return CreatePipeline(vk::Format::eR8G8B8A8Unorm, true);
		}

		vk::Result CreatePipeline(vk::Format color_format, bool vertex_input) {
			const auto device = instance->GetDevice();
			std::vector<vk::DescriptorSetLayoutBinding> bindings;
			std::vector<vk::PipelineShaderStageCreateInfo> stages;
			u32 binding = 0;
			for (const auto stage : {Shader::SwStage::Fragment, Shader::SwStage::Vertex}) {
				const auto* info = StageInfo(stage);
				if (info == nullptr) {
					continue;
				}
				const auto bit = stage == Shader::SwStage::Fragment ? vk::ShaderStageFlagBits::eFragment
																	 : vk::ShaderStageFlagBits::eVertex;
				for (size_t i = 0; i < info->buffers.size(); i++) {
					bindings.push_back({binding++, vk::DescriptorType::eStorageBuffer, 1, bit});
				}
				for (const auto& image : info->images) {
					bindings.push_back({binding++,
										image.is_written ? vk::DescriptorType::eStorageImage
														 : vk::DescriptorType::eSampledImage,
										1, bit});
				}
				for (size_t i = 0; i < info->samplers.size(); i++) {
					bindings.push_back({binding++, vk::DescriptorType::eSampler, 1, bit});
				}
				stages.push_back({.stage = bit, .module = StageModule(stage), .pName = "main"});
			}
			set_bindings = bindings;
			auto [set_result, set] = device.createDescriptorSetLayoutUnique(
				{.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
				 .bindingCount = static_cast<u32>(bindings.size()),
				 .pBindings = bindings.data()});
			if (set_result != vk::Result::eSuccess) {
				return set_result;
			}
			set_layout = std::move(set);
			const vk::PushConstantRange push_constants = {
				.stageFlags = vk::ShaderStageFlagBits::eAllGraphics,
				.offset = 0,
				.size = sizeof(Shader::PushData),
			};
			const vk::DescriptorSetLayout set_layouts[] = {*set_layout};
			auto [layout_result, layout] = device.createPipelineLayoutUnique(
				{.setLayoutCount = 1,
				 .pSetLayouts = set_layouts,
				 .pushConstantRangeCount = 1,
				 .pPushConstantRanges = &push_constants});
			if (layout_result != vk::Result::eSuccess) {
				return layout_result;
			}
			pipeline_layout = std::move(layout);
			const vk::VertexInputBindingDescription vertex_binding = {0, 12, vk::VertexInputRate::eVertex};
			const vk::VertexInputAttributeDescription vertex_attribute = {0, 0, vk::Format::eR32G32B32Sfloat, 0};
			const vk::PipelineVertexInputStateCreateInfo vertex_input_state = {
				.vertexBindingDescriptionCount = vertex_input ? 1u : 0u,
				.pVertexBindingDescriptions = &vertex_binding,
				.vertexAttributeDescriptionCount = vertex_input ? 1u : 0u,
				.pVertexAttributeDescriptions = &vertex_attribute,
			};
			const vk::PipelineInputAssemblyStateCreateInfo input_assembly = {
				.topology = vk::PrimitiveTopology::eTriangleList};
			const vk::PipelineViewportStateCreateInfo viewport = {.viewportCount = 1, .scissorCount = 1};
			const vk::PipelineRasterizationStateCreateInfo rasterization = {.lineWidth = 1.0f};
			const vk::PipelineMultisampleStateCreateInfo multisample = {
				.rasterizationSamples = vk::SampleCountFlagBits::e1};
			const vk::PipelineColorBlendAttachmentState blend_attachment = {
				.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
								  vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA};
			const vk::PipelineColorBlendStateCreateInfo blend = {
				.attachmentCount = 1, .pAttachments = &blend_attachment};
			const vk::DynamicState dynamic_states[] = {vk::DynamicState::eViewport,
													   vk::DynamicState::eScissor};
			const vk::PipelineDynamicStateCreateInfo dynamic = {.dynamicStateCount = 2,
																.pDynamicStates = dynamic_states};
			const vk::PipelineRenderingCreateInfo rendering = {.colorAttachmentCount = 1,
															   .pColorAttachmentFormats = &color_format};
			const vk::GraphicsPipelineCreateInfo pipeline_ci = {
				.pNext = &rendering,
				.stageCount = static_cast<u32>(stages.size()),
				.pStages = stages.data(),
				.pVertexInputState = &vertex_input_state,
				.pInputAssemblyState = &input_assembly,
				.pViewportState = &viewport,
				.pRasterizationState = &rasterization,
				.pMultisampleState = &multisample,
				.pColorBlendState = &blend,
				.pDynamicState = &dynamic,
				.layout = *pipeline_layout,
			};
			auto [result, created] = device.createGraphicsPipelineUnique({}, pipeline_ci);
			pipeline = std::move(created);
			return result;
		}

		// Memory of the type the requirements allow with the properties.
		vk::UniqueDeviceMemory Allocate(vk::MemoryRequirements requirements, vk::MemoryPropertyFlags flags) {
			const auto properties = instance->GetPhysicalDevice().getMemoryProperties();
			for (u32 type = 0; type < properties.memoryTypeCount; type++) {
				if ((requirements.memoryTypeBits & (1u << type)) != 0 &&
					(properties.memoryTypes[type].propertyFlags & flags) == flags) {
					auto [result, memory] = instance->GetDevice().allocateMemoryUnique(
						{.allocationSize = requirements.size, .memoryTypeIndex = type});
					return result == vk::Result::eSuccess ? std::move(memory) : vk::UniqueDeviceMemory{};
				}
			}
			return {};
		}

		// Draws the stages' triangle on a pixel of 32-bit uints, with every storage buffer the
		// pixel shader's flattened user data, and reads the pixel back.
		std::optional<std::array<u32, 4>> Render() {
			if (CreatePipeline(vk::Format::eR32G32B32A32Uint, false) != vk::Result::eSuccess) {
				return std::nullopt;
			}
			const auto device = instance->GetDevice();
			constexpr auto HostFlags = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;

			// The pixel, and a buffer to read it back into.
			auto [image_result, image] = device.createImageUnique({
				.imageType = vk::ImageType::e2D,
				.format = vk::Format::eR32G32B32A32Uint,
				.extent = {1, 1, 1},
				.mipLevels = 1,
				.arrayLayers = 1,
				.samples = vk::SampleCountFlagBits::e1,
				.tiling = vk::ImageTiling::eOptimal,
				.usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
			});
			if (image_result != vk::Result::eSuccess) {
				return std::nullopt;
			}
			auto image_memory = Allocate(device.getImageMemoryRequirements(*image), {});
			if (!image_memory || device.bindImageMemory(*image, *image_memory, 0) != vk::Result::eSuccess) {
				return std::nullopt;
			}
			const vk::ImageSubresourceRange range = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			auto [view_result, view] = device.createImageViewUnique(
				{.image = *image, .viewType = vk::ImageViewType::e2D, .format = vk::Format::eR32G32B32A32Uint, .subresourceRange = range});
			if (view_result != vk::Result::eSuccess) {
				return std::nullopt;
			}
			const auto make_buffer = [&](vk::DeviceSize size, vk::BufferUsageFlags usage) {
				auto [result, buffer] = device.createBufferUnique({.size = size, .usage = usage});
				EXPECT_EQ(result, vk::Result::eSuccess);
				auto memory = Allocate(device.getBufferMemoryRequirements(*buffer), HostFlags);
				EXPECT_EQ(device.bindBufferMemory(*buffer, *memory, 0), vk::Result::eSuccess);
				return std::pair{std::move(buffer), std::move(memory)};
			};
			auto [readback, readback_memory] = make_buffer(16, vk::BufferUsageFlagBits::eTransferDst);
			auto [flat, flat_memory] = make_buffer(4096, vk::BufferUsageFlagBits::eStorageBuffer);
			{
				const auto* ps = StageInfo(Shader::SwStage::Fragment);
				auto [map_result, data] = device.mapMemory(*flat_memory, 0, 4096);
				EXPECT_EQ(map_result, vk::Result::eSuccess);
				std::memset(data, 0, 4096);
				std::memcpy(data, ps->flattened_ud_buf.data(), ps->flattened_ud_buf.size() * sizeof(u32));
				device.unmapMemory(*flat_memory);
			}

			// One draw, as the presenter records its frames.
			auto [pool_result, pool] = device.createCommandPoolUnique({.queueFamilyIndex = instance->GetGraphicsQueueFamilyIndex()});
			auto [cmdbufs_result, cmdbufs] = device.allocateCommandBuffersUnique(
				{.commandPool = *pool, .level = vk::CommandBufferLevel::ePrimary, .commandBufferCount = 1});
			if (pool_result != vk::Result::eSuccess || cmdbufs_result != vk::Result::eSuccess) {
				return std::nullopt;
			}
			const auto cmdbuf = *cmdbufs[0];
			EXPECT_EQ(cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}), vk::Result::eSuccess);
			const vk::ImageMemoryBarrier2 to_attachment = {
				.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
				.dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
				.dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
				.oldLayout = vk::ImageLayout::eUndefined,
				.newLayout = vk::ImageLayout::eColorAttachmentOptimal,
				.image = *image,
				.subresourceRange = range,
			};
			cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_attachment});
			const vk::RenderingAttachmentInfo attachment = {
				.imageView = *view,
				.imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
				.loadOp = vk::AttachmentLoadOp::eClear,
				.storeOp = vk::AttachmentStoreOp::eStore,
				.clearValue = vk::ClearValue{vk::ClearColorValue{}.setUint32({0xDEAD, 0xDEAD, 0xDEAD, 0xDEAD})},
			};
			cmdbuf.beginRendering({.renderArea = {{0, 0}, {1, 1}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &attachment});
			cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
			const vk::DescriptorBufferInfo flat_info = {*flat, 0, vk::WholeSize};
			std::vector<vk::WriteDescriptorSet> writes;
			for (const auto& binding : set_bindings) {
				writes.push_back({.dstBinding = binding.binding, .descriptorCount = 1,
								  .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &flat_info});
			}
			cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, *pipeline_layout, 0, writes);
			Shader::PushData push_data{.xoffset = 0.0f, .yoffset = 0.0f, .xscale = 1.0f, .yscale = 1.0f};
			cmdbuf.pushConstants(*pipeline_layout, vk::ShaderStageFlagBits::eAllGraphics, 0, sizeof(push_data), &push_data);
			cmdbuf.setViewport(0, vk::Viewport{0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f});
			cmdbuf.setScissor(0, vk::Rect2D{{0, 0}, {1, 1}});
			cmdbuf.draw(3, 1, 0, 0);
			cmdbuf.endRendering();
			const vk::ImageMemoryBarrier2 to_transfer = {
				.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
				.srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
				.dstStageMask = vk::PipelineStageFlagBits2::eCopy,
				.dstAccessMask = vk::AccessFlagBits2::eTransferRead,
				.oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
				.newLayout = vk::ImageLayout::eTransferSrcOptimal,
				.image = *image,
				.subresourceRange = range,
			};
			cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_transfer});
			cmdbuf.copyImageToBuffer(*image, vk::ImageLayout::eTransferSrcOptimal, *readback,
									 vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1}, .imageExtent = {1, 1, 1}});
			EXPECT_EQ(cmdbuf.end(), vk::Result::eSuccess);
			auto [fence_result, fence] = device.createFenceUnique({});
			const vk::SubmitInfo submit = {.commandBufferCount = 1, .pCommandBuffers = &cmdbuf};
			if (fence_result != vk::Result::eSuccess ||
				instance->GetGraphicsQueue().submit(submit, *fence) != vk::Result::eSuccess ||
				device.waitForFences(*fence, true, 10'000'000'000ULL) != vk::Result::eSuccess) {
				return std::nullopt;
			}
			std::array<u32, 4> pixel{};
			auto [map_result, data] = device.mapMemory(*readback_memory, 0, 16);
			EXPECT_EQ(map_result, vk::Result::eSuccess);
			std::memcpy(pixel.data(), data, sizeof(pixel));
			device.unmapMemory(*readback_memory);
			return pixel;
		}

		// A pixel shader exporting four uints to a 32_32_32_32 uint color buffer, with the user
		// data, and the triangle's vertex shader.
		void SetRenderShaders(std::span<const u32> ps, std::span<const u32> user_data) {
			SetPixelShader(ps, static_cast<u32>(user_data.size()), u32(AmdGpu::ShaderExportFormat::ABGR_32));
			auto& regs = Regs();
			regs.num_interp = 0;
			regs.color_buffers[0].info.format = u32(DataFormat::Format32_32_32_32);
			regs.color_buffers[0].info.number_type = u32(NumberFormat::Uint);
			std::ranges::copy(user_data, regs.ps_program.user_data.begin());
			SetVertexShader(VsTriangle, false);
			regs.gs_program.settings.num_user_regs = 0;
		}

		std::unique_ptr<Frontend::WindowSDL> window;
		std::unique_ptr<Vulkan::Instance> instance;
		std::unique_ptr<AmdGpu::Oberon> gpu;
		std::unique_ptr<Vulkan::PipelineCache> cache;
		u64 errors{};
		std::vector<vk::DescriptorSetLayoutBinding> set_bindings;
		vk::UniqueDescriptorSetLayout set_layout;
		vk::UniquePipelineLayout pipeline_layout;
		vk::UniquePipeline pipeline;

		// Semantic 0, in hardware slot 9, 3 components.
		std::array<u32, 1> semantics = {0 | (9u << 8) | (3u << 16)};
		std::array<u32, 4> attrib_table{};
		alignas(16) std::array<u32, 16> buffer_table{};
		alignas(16) std::array<float, 16> constants{};
		alignas(16) std::array<float, 9> vertices{};
		alignas(256) std::array<u32, 64> texels{};
	};

	TEST_F(ShaderCompileTest, ConstantPixelShader) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		const auto* ps = StageInfo(Shader::SwStage::Fragment);
		ASSERT_NE(ps, nullptr);
		EXPECT_EQ(ps->mrt_mask, 1u);
		EXPECT_TRUE(ps->images.empty());
		EXPECT_NE(StageModule(Shader::SwStage::Fragment), vk::ShaderModule{});
		EXPECT_EQ(cache->NumModules(), 2u);
		EXPECT_TRUE(NoValidationErrors());
		EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, TexturedPixelShader) {
		SetPixelShader(PsTexture, 16, u32(AmdGpu::ShaderExportFormat::ABGR_FP16));
		SetTextureUserData();
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		const auto* ps = StageInfo(Shader::SwStage::Fragment);
		ASSERT_NE(ps, nullptr);
		ASSERT_EQ(ps->images.size(), 1u);
		EXPECT_EQ(ps->images[0].GetSharp(*ps).GetDataFmt(), DataFormat::Format8_8_8_8);
		EXPECT_EQ(ps->samplers.size(), 1u);
		EXPECT_EQ(ps->buffers.size(), 1u);
		EXPECT_TRUE(ps->loads.Get(Shader::IR::Attribute::Param0));
		EXPECT_TRUE(NoValidationErrors());
		EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, Ps5AluInstructions) {
		SetPixelShader(PsAlu, 6, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		EXPECT_NE(StageModule(Shader::SwStage::Fragment), vk::ShaderModule{});
		EXPECT_TRUE(NoValidationErrors());
		EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, VertexShaderFetchesFromItsTables) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		const auto* vs = StageInfo(Shader::SwStage::Vertex);
		ASSERT_NE(vs, nullptr);
		EXPECT_TRUE(vs->vertex_fetch.Valid());
		// The attribute is a vertex input: the fetch's buffer isn't a buffer of the shader's, only
		// the constant buffer is, and the shader reads nothing from the tables itself.
		EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
		EXPECT_FALSE(LoadsFormatted(*vs));
		ASSERT_EQ(GuestBuffers(*vs), 1u);
		EXPECT_EQ(vs->buffers[0].GetSharp(*vs).base_address,
				  reinterpret_cast<VAddr>(constants.data()));
		EXPECT_FALSE(vs->has_flatbuf);
		// The position and the parameter are exported, and the primitive isn't.
		EXPECT_TRUE(vs->stores.GetAny(Shader::IR::Attribute::Position0));
		EXPECT_TRUE(vs->stores.GetAny(Shader::IR::Attribute::Param0));

		Shader::Gcn::FetchShaderData fetch;
		ASSERT_TRUE(Shader::Gcn::ParseFetchShader(*vs, fetch));
		ASSERT_EQ(fetch.attributes.size(), 1u);
		const auto& attrib = fetch.attributes[0];
		EXPECT_EQ(attrib.num_elements, 3u);
		EXPECT_EQ(attrib.GetStepRate(), Shader::Gcn::VertexAttribute::InstanceIdType::None);
		const auto sharp = attrib.GetSharp(*vs);
		EXPECT_EQ(sharp.base_address, reinterpret_cast<VAddr>(vertices.data()));
		EXPECT_EQ(sharp.GetStride(), 12u);
		// The attribute's format, and not the V#'s.
		EXPECT_EQ(sharp.GetDataFmt(), DataFormat::Format32_32_32);
		EXPECT_EQ(sharp.GetNumberFmt(), NumberFormat::Float);
		EXPECT_EQ(sharp.DstSelect().a, AmdGpu::CompSwizzle::One);
		EXPECT_TRUE(NoValidationErrors());
		EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, AttributeOffsetAndInstanceRate) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		// Buffer 1, 16 bytes in, per instance, with the V#'s own format.
		attrib_table[0] = 1 | (16u << 14) | (1u << 26);
		const auto buffer = MakeBuffer(vertices.data(), 12, 3, Format32_32_32Float);
		std::memcpy(buffer_table.data() + 4, &buffer, sizeof(buffer));
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		const auto* vs = StageInfo(Shader::SwStage::Vertex);
		ASSERT_NE(vs, nullptr);
		Shader::Gcn::FetchShaderData fetch;
		ASSERT_TRUE(Shader::Gcn::ParseFetchShader(*vs, fetch));
		ASSERT_EQ(fetch.attributes.size(), 1u);
		const auto& attrib = fetch.attributes[0];
		EXPECT_EQ(attrib.GetStepRate(), Shader::Gcn::VertexAttribute::InstanceIdType::Plain);
		const auto sharp = attrib.GetSharp(*vs);
		EXPECT_EQ(sharp.base_address, reinterpret_cast<VAddr>(vertices.data()) + 16);
		EXPECT_EQ(sharp.DstSelect().a, AmdGpu::CompSwizzle::Alpha);
		EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, VertexFetchOfAnotherSemantic) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		// The shader loads semantic 2's dword of the attribute table, its only input.
		alignas(256) static std::array<u32, VsFetch.size()> vs = VsFetch;
		vs[1] = 0xFA000008; // s_load_dword s7, s[14:15], 0x8
		semantics[0] = 2 | (9u << 8) | (3u << 16);
		SetVertexTables();
		attrib_table[2] = attrib_table[0];
		attrib_table[0] = 0;
		SetVertexShader(vs, true);
		ASSERT_TRUE(Compile());
		const auto* vs_info = StageInfo(Shader::SwStage::Vertex);
		ASSERT_NE(vs_info, nullptr);
		EXPECT_TRUE(vs_info->loads.Get(Shader::IR::Attribute::Param0));
		EXPECT_FALSE(LoadsFormatted(*vs_info));
		Shader::Gcn::FetchShaderData fetch;
		ASSERT_TRUE(Shader::Gcn::ParseFetchShader(*vs_info, fetch));
		ASSERT_EQ(fetch.attributes.size(), 1u);
		EXPECT_EQ(fetch.attributes[0].semantic, 2u);
		EXPECT_EQ(fetch.attributes[0].GetSharp(*vs_info).GetDataFmt(), DataFormat::Format32_32_32);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, VertexShaderWithoutTablesLoadsItsBuffer) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexShader(VsNoFetch, false);
		// The vertices' V#, with a stride, which the load indexes.
		Put(std::span<u32>{Regs().gs_program.user_data}, 0, MakeBuffer(vertices.data(), 12, 3, Format32_32_32Float));
		ASSERT_TRUE(Compile());
		const auto* vs = StageInfo(Shader::SwStage::Vertex);
		ASSERT_NE(vs, nullptr);
		EXPECT_FALSE(vs->vertex_fetch.Valid());
		EXPECT_FALSE(vs->loads.Get(Shader::IR::Attribute::Param0));
		EXPECT_TRUE(LoadsFormatted(*vs));
		EXPECT_FALSE(vs->has_flatbuf);
		// The load's index, v5, is the vertex's.
		EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::VertexId));
		EXPECT_FALSE(vs->loads.Get(Shader::IR::Attribute::InstanceId));
		EXPECT_TRUE(NoValidationErrors());
	}

	// The shaders run on the device: the PS5's instructions compute what the hardware would.
	TEST_F(ShaderCompileTest, RunsScalarInstructions) {
		const std::array<u32, 4> user_data = {0x01234567, 0x00000100, 0x89ABCDEF, 0x00FEDCBA};
		SetRenderShaders(PsScalarAlu, user_data);
		ASSERT_TRUE(Compile());
		const auto pixel = Render();
		ASSERT_TRUE(pixel.has_value());
		// (s0 << 4) + s1.
		EXPECT_EQ((*pixel)[0], (user_data[0] << 4) + user_data[1]);
		// 40 bits of s[2:3] from bit 8.
		const u64 s23 = user_data[2] | (u64{user_data[3]} << 32);
		const u64 field = (s23 >> 8) & ((u64{1} << 40) - 1);
		EXPECT_EQ((*pixel)[1], static_cast<u32>(field));
		EXPECT_EQ((*pixel)[2], static_cast<u32>(field >> 32));
		// ~0 & EXEC leaves the lanes on: SCC is set.
		EXPECT_EQ((*pixel)[3], 7u);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, RunsVectorInstructions) {
		const std::array<u32, 3> user_data = {0x01234567, 0x00000100, 0x89ABCDEF};
		SetRenderShaders(PsVectorAlu, user_data);
		ASSERT_TRUE(Compile());
		const auto pixel = Render();
		ASSERT_TRUE(pixel.has_value());
		const u32 xad = (user_data[0] ^ user_data[1]) + user_data[2];
		const u32 sub = user_data[1] - user_data[0];
		const u32 subrev = user_data[0] - user_data[1];
		EXPECT_EQ((*pixel)[0], xad);
		EXPECT_EQ((*pixel)[1], user_data[0] + user_data[1]);
		EXPECT_EQ((*pixel)[2], sub);
		EXPECT_EQ((*pixel)[3], subrev ^ sub ^ xad);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, RunsDot2AndCompareToExec) {
		// Pairs of 16-bit floats: (2, 3) and (4, 0.5).
		const std::array<u32, 2> user_data = {0x42004000, 0x38004400};
		SetRenderShaders(PsDot, user_data);
		ASSERT_TRUE(Compile());
		const auto pixel = Render();
		ASSERT_TRUE(pixel.has_value());
		// 1 + 2 * 4 + 3 * 0.5.
		EXPECT_EQ(std::bit_cast<float>((*pixel)[0]), 10.5f);
		// V_CMPX left VCC 0: V_CNDMASK picks 1.0.
		EXPECT_EQ(std::bit_cast<float>((*pixel)[1]), 1.0f);
		EXPECT_EQ((*pixel)[2], user_data[1]);
		EXPECT_EQ((*pixel)[3], user_data[0]);
		EXPECT_TRUE(NoValidationErrors());
	}

	// The GPU's draws compile their shaders on the rasterizer bound to it, as the game's do.
	TEST_F(ShaderCompileTest, GpuDrawsCompileShaders) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		const bool null_gpu = EmulatorSettings.IsNullGPU();
		EmulatorSettings.SetNullGPU(false);
		{
			Vulkan::Rasterizer rasterizer{*instance, gpu.get()};
			// DRAW_INDEX_AUTO of 3 vertices, twice: the second draw finds the modules.
			const std::array<u32, 6> dcb = {Libraries::Agc::Pm4Header(3, 0x2D, 0), 3, 2,
											Libraries::Agc::Pm4Header(3, 0x2D, 0), 3, 2};
			gpu->SubmitGfx(dcb);
			gpu->WaitGpuIdle();
			EXPECT_EQ(rasterizer.GetPipelineCache().NumModules(), 2u);
		}
		// Gone, the rasterizer draws no more.
		const std::array<u32, 3> draw = {Libraries::Agc::Pm4Header(3, 0x2D, 0), 3, 2};
		gpu->SubmitGfx(draw);
		gpu->WaitGpuIdle();
		EmulatorSettings.SetNullGPU(null_gpu);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, NullGpuCompilesNothing) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		const bool null_gpu = EmulatorSettings.IsNullGPU();
		EmulatorSettings.SetNullGPU(true);
		Vulkan::Rasterizer rasterizer{*instance, gpu.get()};
		const std::array<u32, 3> draw = {Libraries::Agc::Pm4Header(3, 0x2D, 0), 3, 2};
		gpu->SubmitGfx(draw);
		gpu->WaitGpuIdle();
		EXPECT_EQ(rasterizer.GetPipelineCache().NumModules(), 0u);
		EmulatorSettings.SetNullGPU(null_gpu);
	}

	TEST_F(ShaderCompileTest, ProgramsAndPermutationsAreCached) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		EXPECT_EQ(cache->NumModules(), 2u);
		const auto ps_module = StageModule(Shader::SwStage::Fragment);
		ASSERT_TRUE(Compile());
		EXPECT_EQ(cache->NumModules(), 2u);
		EXPECT_EQ(StageModule(Shader::SwStage::Fragment), ps_module);
		// Another export format is another permutation of the pixel shader.
		Regs().color_export_format.raw = u32(AmdGpu::ShaderExportFormat::AR_32);
		ASSERT_TRUE(Compile());
		EXPECT_EQ(cache->NumModules(), 3u);
		EXPECT_NE(StageModule(Shader::SwStage::Fragment), ps_module);
		EXPECT_TRUE(NoValidationErrors());
	}

	TEST_F(ShaderCompileTest, UnknownProgramIsNotCompiled) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		// A vertex shader the game didn't make.
		Regs().es_program_address = reinterpret_cast<VAddr>(VsNoFetch.data()) >> 8;
		EXPECT_FALSE(Compile());
		EXPECT_EQ(StageInfo(Shader::SwStage::Vertex), nullptr);
		EXPECT_NE(StageInfo(Shader::SwStage::Fragment), nullptr);
		EXPECT_EQ(cache->NumModules(), 1u);
	}

	TEST_F(ShaderCompileTest, OnlyNggVertexStages) {
		SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		// The hull stage too: tessellation, which isn't done yet.
		Regs().stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x02002004);
		EXPECT_FALSE(Compile());
		EXPECT_EQ(StageInfo(Shader::SwStage::Vertex), nullptr);
		// No primitive generation: the PS4's vertex stage.
		Regs().stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0);
		EXPECT_FALSE(Compile());
	}

	TEST_F(ShaderCompileTest, NoPixelShader) {
		SetVertexTables();
		SetVertexShader(VsFetch, true);
		ASSERT_TRUE(Compile());
		EXPECT_EQ(StageInfo(Shader::SwStage::Fragment), nullptr);
		EXPECT_NE(StageInfo(Shader::SwStage::Vertex), nullptr);
		EXPECT_EQ(cache->NumModules(), 1u);
	}

} // namespace
