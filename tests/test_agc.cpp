// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <fmt/format.h>

#include "core/libraries/agc/agc.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/libs.h"

using namespace Libraries::Agc;

namespace {

// A table is there when it has registers, and each entry is three words, the last zero.
void ExpectConsistent(const RegisterDefaults* d, const char* which, u32 version) {
    SCOPED_TRACE(fmt::format("{} version {}", which, version));
    ASSERT_NE(d, nullptr);
    ASSERT_GT(d->count, 0u);
    ASSERT_NE(d->types, nullptr);
    ShaderRegister** const tables[] = {d->tbl0, d->tbl1, d->tbl2, d->tbl3};
    const u32 counts[] = {d->tbl0_register_count, d->tbl1_register_count, d->tbl2_register_count,
                          d->tbl3_register_count};
    for (int t = 0; t < 4; t++) {
        EXPECT_EQ(tables[t] == nullptr, counts[t] == 0) << "table " << t;
    }
    for (u32 i = 0; i < d->count; i++) {
        EXPECT_EQ(d->types[i * 3 + 2], 0u) << "entry " << i;
    }
}

// A shader binary's header, its registers and user data, with the header's pointers as
// offsets from where they're stored.
struct ShaderBinary {
    Shader header{};
    ShaderRegister cx[1]{};
    ShaderRegister sh[3]{};
    ShaderUserData user_data{};
    u16 direct[2]{};
    u16 sharp[2]{};
    u32 specials[4]{};
    u32 inputs[2]{};
    u32 outputs[2]{};

    template <typename T, typename U>
    static void Point(T*& field, U* target) {
        field = reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(target) -
                                     reinterpret_cast<uintptr_t>(&field));
    }

    explicit ShaderBinary(ShaderType type, u32 program_lo) {
        header.file_header = ShaderFileHeader;
        header.version = ShaderVersion;
        header.type = static_cast<u8>(type);
        cx[0] = {0x202, 0x11};
        // The program is 0x1000 bytes into the code, and the high byte keeps its upper bits.
        sh[0] = {0x50, 7};
        sh[1] = {program_lo, 0x10};
        sh[2] = {program_lo + 1, 0xABCDEF00};
        header.num_cx_registers = 1;
        header.num_sh_registers = 3;
        Point(header.cx_registers, cx);
        Point(header.sh_registers, sh);
        Point(header.user_data, &user_data);
        Point(header.specials, specials);
        Point(header.input_semantics, inputs);
        Point(header.output_semantics, outputs);
        Point(user_data.direct_resource_offset, direct);
        Point(user_data.sharp_resource_offset[1], sharp);
    }
};

// Where the game's code would be: never read.
const volatile void* const CODE = reinterpret_cast<const volatile void*>(0x12'3456'789A'00ull);

} // namespace

TEST(AgcTest, Registered) {
    // The HLE module exports its functions from library libSceAgc, version 1, of module
    // libSceAgc.
    Libraries::HleModuleDefinition module{"libSceAgc"};
    RegisterLib(module);
    ASSERT_EQ(module.libraries.size(), 1u);
    const auto& lib = module.libraries.front();
    EXPECT_EQ(lib.name, "libSceAgc");
    EXPECT_EQ(lib.module, "libSceAgc");
    EXPECT_EQ(lib.version, 1);
    EXPECT_EQ(lib.exports.size(), 4u);
    for (const char* nid : {"23LRUSvYu1M", "2JtWUUiYBXs", "wRbq6ZjNop4", "f3dg2CSgRKY"}) {
        const auto entry = std::ranges::find_if(lib.exports, [nid](const Libraries::HleExport& e) {
            return std::strcmp(e.nid, nid) == 0;
        });
        ASSERT_NE(entry, lib.exports.end()) << nid;
        EXPECT_EQ(entry->type, Libraries::HleExportType::Function) << nid;
        EXPECT_NE(entry->address, 0u) << nid;
    }
}

TEST(AgcTest, RegisterDefaults) {
    u32 state[4]{};
    EXPECT_EQ(sceAgcInit(state, 8), PROSPERO_OK);
    const auto get_public = sceAgcGetRegisterDefaults2;
    const auto get_internal = sceAgcGetRegisterDefaults2Internal;

    // Dreaming Sarah's version: tables with 127 and 22 entries.
    const RegisterDefaults* p8 = get_public(8);
    ASSERT_NE(p8, nullptr);
    EXPECT_EQ(p8->count, 127u);
    EXPECT_EQ(p8->tbl0_register_count, 489u);
    EXPECT_EQ(p8->tbl1_register_count, 159u);
    EXPECT_EQ(p8->tbl2_register_count, 55u);
    EXPECT_EQ(p8->tbl3, nullptr);
    // A pointer table's entries index the registers.
    EXPECT_EQ(p8->tbl0[0]->offset, 0x0202u);
    EXPECT_EQ(p8->tbl0[0]->value, 0x00cc0010u);
    EXPECT_EQ(p8->tbl0[77]->offset, 0x0081u) << "register 0x1e7";
    EXPECT_EQ(p8->tbl0[77]->value, 0x80000000u);
    EXPECT_EQ(p8->tbl1[0]->offset, 0x0212u);
    EXPECT_EQ(p8->tbl1[28]->offset, 0x000cu) << "register 0x7f";
    EXPECT_EQ(p8->tbl2[0]->offset, 0x041fu);
    EXPECT_EQ(p8->tbl2[19]->offset, 0x025cu) << "register 0x34";
    EXPECT_EQ(get_public(8), p8) << "the same each time";
    const RegisterDefaults* i8 = get_internal(8);
    ASSERT_NE(i8, nullptr);
    EXPECT_NE(i8, p8);
    EXPECT_EQ(i8->count, 22u);

    // Version 0's internal defaults, register by register.
    const RegisterDefaults* i0 = get_internal(0);
    ASSERT_NE(i0, nullptr);
    EXPECT_EQ(i0->count, 15u);
    ASSERT_NE(i0->tbl0, nullptr);
    EXPECT_EQ(i0->tbl0[0]->offset, 0x01b5u);
    EXPECT_EQ(i0->tbl0[0]->value, 1u);
    ASSERT_NE(i0->tbl1, nullptr);
    EXPECT_EQ(i0->tbl1[0]->offset, 0x0216u);
    EXPECT_EQ(i0->tbl1[0]->value, 0xffffffffu);
    EXPECT_EQ(i0->tbl1[11]->offset, 0x0006u);
    EXPECT_EQ(i0->tbl2, nullptr);
    ASSERT_NE(i0->tbl3, nullptr);
    EXPECT_EQ(i0->tbl3[1]->offset, 0x026eu) << "the pointers, not the registers, are indexed";
    EXPECT_EQ(i0->tbl3_register_count, 4u);
    EXPECT_EQ(i0->types[0], 0xf58fea31u);
    EXPECT_EQ(i0->types[1], 0x00040400u);

    // Every version, and past the last: the last.
    for (u32 version = 0; version <= 13; version++) {
        ExpectConsistent(get_public(version), "public", version);
        ExpectConsistent(get_internal(version), "internal", version);
    }
    EXPECT_EQ(get_public(14)->count, get_public(13)->count);
    EXPECT_EQ(get_public(1000)->types, get_public(13)->types);
    EXPECT_EQ(get_internal(14)->types, get_internal(13)->types);
    EXPECT_NE(get_internal(13)->types, get_internal(12)->types) << "13 has its own";
}

TEST(AgcTest, CreateShader) {
    const auto create = sceAgcCreateShader;
    const u64 program = 0x12'3456'789A'00ull + 0x1000;

    // A pixel shader: the pointers are made real, and the program address points into the code.
    ShaderBinary ps{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    Shader* shader = nullptr;
    ASSERT_EQ(create(&shader, &ps.header, CODE), PROSPERO_OK);
    EXPECT_EQ(shader, &ps.header);
    EXPECT_EQ(ps.header.code, CODE);
    EXPECT_EQ(ps.header.cx_registers, ps.cx);
    EXPECT_EQ(ps.header.sh_registers, ps.sh);
    EXPECT_EQ(ps.header.user_data, &ps.user_data);
    EXPECT_EQ(ps.header.specials, ps.specials);
    EXPECT_EQ(ps.header.input_semantics, ps.inputs);
    EXPECT_EQ(ps.header.output_semantics, ps.outputs);
    EXPECT_EQ(ps.user_data.direct_resource_offset, ps.direct);
    EXPECT_EQ(ps.user_data.sharp_resource_offset[0], nullptr) << "null stays null";
    EXPECT_EQ(ps.user_data.sharp_resource_offset[1], ps.sharp);
    EXPECT_EQ(ps.sh[1].value, static_cast<u32>(program >> 8));
    EXPECT_EQ(ps.sh[2].value, 0xABCDEF00u | static_cast<u32>(program >> 40));
    EXPECT_EQ(ps.sh[0].value, 7u) << "other registers are left alone";
    EXPECT_EQ(ps.cx[0].value, 0x11u);

    // Each type has its own program register.
    const std::pair<ShaderType, u32> types[] = {
        {ShaderType::Cs, COMPUTE_PGM_LO},           {ShaderType::Gs, SPI_SHADER_PGM_LO_ES},
        {ShaderType::Hs, SPI_SHADER_PGM_LO_LS},     {ShaderType::GsBack, SPI_SHADER_PGM_LO_GS},
        {ShaderType::HsBack, SPI_SHADER_PGM_LO_HS},
    };
    for (const auto& [type, lo] : types) {
        ShaderBinary binary{type, lo};
        ASSERT_EQ(create(&shader, &binary.header, CODE), PROSPERO_OK) << static_cast<int>(type);
        EXPECT_EQ(binary.sh[1].value, static_cast<u32>(program >> 8)) << static_cast<int>(type);
        ShaderBinary wrong{type, SPI_SHADER_PGM_LO_PS + (lo == SPI_SHADER_PGM_LO_PS ? 2 : 0)};
        EXPECT_EQ(create(&shader, &wrong.header, CODE), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM)
            << "a register for another type: " << static_cast<int>(type);
    }

    // Front halves and FS shaders have no program register.
    for (const auto type : {ShaderType::GsFront, ShaderType::HsFront, ShaderType::Fs}) {
        ShaderBinary binary{type, SPI_SHADER_PGM_LO_PS};
        binary.header.sh_registers = nullptr;
        binary.header.num_sh_registers = 0;
        shader = nullptr;
        ASSERT_EQ(create(&shader, &binary.header, CODE), PROSPERO_OK) << static_cast<int>(type);
        EXPECT_EQ(shader, &binary.header);
        EXPECT_EQ(binary.sh[1].value, 0x10u);
    }

    // Errors, which leave dst and the header alone.
    const auto fails = [&](ShaderBinary& binary, const volatile void* code, const char* why) {
        Shader* out = reinterpret_cast<Shader*>(1);
        const auto before = binary.header.cx_registers;
        EXPECT_EQ(create(&out, &binary.header, code), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM)
            << why;
        EXPECT_EQ(out, reinterpret_cast<Shader*>(1)) << why;
        return before;
    };
    ShaderBinary magic{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    magic.header.file_header = 0x34333230;
    EXPECT_EQ(fails(magic, CODE, "magic"), magic.header.cx_registers) << "not relocated";
    ShaderBinary version{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    version.header.version = 0x17;
    EXPECT_EQ(fails(version, CODE, "version"), version.header.cx_registers);
    ShaderBinary unaligned{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    EXPECT_EQ(fails(unaligned, reinterpret_cast<const volatile void*>(0x12'3456'789A'01ull),
                    "code not 256-byte aligned"),
              unaligned.header.cx_registers);
    EXPECT_EQ(fails(unaligned, reinterpret_cast<const volatile void*>(0x1'0000'0000'0000ull),
                    "code past 48 bits"),
              unaligned.header.cx_registers);
    ShaderBinary no_hi{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    no_hi.header.num_sh_registers = 2;
    fails(no_hi, CODE, "no high register");
    ShaderBinary no_regs{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    no_regs.header.sh_registers = nullptr;
    fails(no_regs, CODE, "no registers");
    ShaderBinary args{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    EXPECT_EQ(create(nullptr, &args.header, CODE), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    EXPECT_EQ(create(&shader, nullptr, CODE), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    EXPECT_EQ(create(&shader, &args.header, nullptr), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
}
