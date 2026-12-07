// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  libSceAgc's initialisation and register defaults.
//   2026-12-07  The shader header and sceAgcCreateShader.

#pragma once

#include <cstddef>
#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Agc {

struct ShaderRegister {
    u32 offset;
    u32 value;
};

// The GPU's default registers, as libSceAgc gives them to the game: four tables of pointers to
// registers, and entries of three words that find a register in them.
struct RegisterDefaults {
    ShaderRegister** tbl0;
    ShaderRegister** tbl1;
    ShaderRegister** tbl2;
    ShaderRegister** tbl3;
    u32 tbl0_register_count;
    u32 tbl1_register_count;
    u32 tbl2_register_count;
    u32 tbl3_register_count;
    u32* types;
    u32 count;
};
// Where the game reads the number of entries.
static_assert(offsetof(RegisterDefaults, count) == 0x38);

// What a shader binary's type is: which stage it runs in.
enum class ShaderType : u8 {
    Cs = 0,
    Ps = 1,
    Gs = 2,
    Hs = 3,
    GsFront = 4,
    HsFront = 5,
    GsBack = 6,
    HsBack = 7,
    Fs = 8,
};

// Where a shader's resources are in its user data.
struct ShaderUserData {
    u16* direct_resource_offset;
    u16* sharp_resource_offset[4];
    u16 eud_size_dw;
    u16 srt_size_dw;
    u16 direct_resource_count;
    u16 sharp_resource_count[4];
};
static_assert(offsetof(ShaderUserData, eud_size_dw) == 0x28);

// A shader's header, as the game's shader binaries hold it. Until sceAgcCreateShader, its
// pointers are offsets from where they're stored.
struct Shader {
    u32 file_header;
    u32 version;
    ShaderUserData* user_data;
    const volatile void* code;
    ShaderRegister* cx_registers;
    ShaderRegister* sh_registers;
    void* specials;
    void* input_semantics;
    void* output_semantics;
    u32 header_size;
    u32 shader_size;
    u32 embedded_constant_buffer_size_dqw;
    u32 target;
    u32 num_input_semantics;
    u16 scratch_size_dw_per_thread;
    u16 num_output_semantics;
    u16 special_sizes_bytes;
    u8 type;
    u8 num_cx_registers;
    u8 num_sh_registers;
};
// Where the game reads the input semantics.
static_assert(offsetof(Shader, input_semantics) == 0x30);
static_assert(offsetof(Shader, type) == 0x5A);
static_assert(sizeof(Shader) == 0x60);

constexpr u32 ShaderFileHeader = 0x34333231;
constexpr u32 ShaderVersion = 0x18;

// The low register of each type's program address: the high one is next to it.
constexpr u32 SPI_SHADER_PGM_LO_PS = 0x8;
constexpr u32 SPI_SHADER_PGM_LO_GS = 0x88;
constexpr u32 SPI_SHADER_PGM_LO_ES = 0xC8;
constexpr u32 SPI_SHADER_PGM_LO_HS = 0x108;
constexpr u32 SPI_SHADER_PGM_LO_LS = 0x148;
constexpr u32 COMPUTE_PGM_LO = 0x20C;

constexpr s32 PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM = static_cast<s32>(0x8A6C0005);

// A guessed name: the NID's isn't known.
s32 PS5_SYSV_ABI sceAgcInit(void* state, u32 version);
RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2(u32 version);
RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2Internal(u32 version);
s32 PS5_SYSV_ABI sceAgcCreateShader(Shader** dst, void* header, const volatile void* code);

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Agc
