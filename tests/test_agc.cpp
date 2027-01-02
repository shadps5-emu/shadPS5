// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <fmt/format.h>
#include <xxhash.h>

#include "common/path_util.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/agc/shader_dump.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/libs.h"
#include "video_core/amdgpu/shader_map.h"

#include "running_game.h"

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
    ShaderSpecialRegs specials[1]{};
    ShaderSemantic inputs[2]{};
    ShaderSemantic outputs[2]{};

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
    EXPECT_EQ(lib.exports.size(), 113u);
    for (const char* nid : {"23LRUSvYu1M", "2JtWUUiYBXs", "wRbq6ZjNop4", "f3dg2CSgRKY"}) {
        const auto entry = std::ranges::find_if(lib.exports, [nid](const Libraries::HleExport& e) {
            return std::strcmp(e.nid, nid) == 0;
        });
        ASSERT_NE(entry, lib.exports.end()) << nid;
        EXPECT_EQ(entry->type, Libraries::HleExportType::Function) << nid;
        EXPECT_NE(entry->address, 0u) << nid;
    }

    // libSceAgcDriver is a module of its own.
    Libraries::HleModuleDefinition driver{"libSceAgcDriver"};
    RegisterDriverLib(driver);
    ASSERT_EQ(driver.libraries.size(), 1u);
    EXPECT_EQ(driver.libraries.front().name, "libSceAgcDriver");
    EXPECT_EQ(driver.libraries.front().module, "libSceAgcDriver");
    const auto& exports = driver.libraries.front().exports;
    ASSERT_EQ(exports.size(), 17u);
    EXPECT_STREQ(exports[0].nid, "UglJIZjGssM");
    EXPECT_STREQ(exports[1].nid, "6UzEidRZwkg");
    EXPECT_STREQ(exports[2].nid, "AhGvpITrf4M");
    EXPECT_STREQ(exports[3].nid, "+T8Xo6LtFJI");
    EXPECT_EQ(exports[0].address, exports[2].address) << "the Agr submit is the same function";
    EXPECT_EQ(exports[1].address, exports[3].address);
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

namespace {

using WriteIndirectFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, const volatile ShaderRegister*, u32);
using PatchAddressFn = s32(PS5_SYSV_ABI*)(u32*, const volatile ShaderRegister*);
using PatchCountFn = s32(PS5_SYSV_ABI*)(u32*, u32);
using SizeFn = u64(PS5_SYSV_ABI*)();
using RangeFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, const u32*, u32);
using RangeSizeFn = u32(PS5_SYSV_ABI*)(u32);
using ResetQueueFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, u32);
using ContextStateFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32);
using ContextStateSizeFn = u64(PS5_SYSV_ABI*)(u32);
using PayloadFn = s32(PS5_SYSV_ABI*)(u32**, u32*, s32);
using PrimStateFn = s32(PS5_SYSV_ABI*)(ShaderRegister*, ShaderRegister*, const Shader*,
                                       const Shader*, u32);
using InterpolantsFn = s32(PS5_SYSV_ABI*)(ShaderRegister*, const Shader*, const Shader*);

// A command buffer over a vector, as the game sets one up.
struct TestCommandBuffer {
    std::vector<u32> memory;
    CommandBuffer buf{};

    explicit TestCommandBuffer(u32 size_dw, u32 reserved_dw = 0) : memory(size_dw, 0xDEADBEEF) {
        Point(memory, reserved_dw);
    }

    void Point(std::vector<u32>& to, u32 reserved_dw) {
        buf.bottom = to.data();
        buf.top = to.data() + to.size();
        buf.cursor_up = buf.bottom;
        buf.cursor_down = buf.top;
        buf.reserved_dw = reserved_dw;
    }

    u32 Used() const {
        return static_cast<u32>(buf.cursor_up - buf.bottom);
    }
};

// What the grow callback saw, and what it does.
struct Growth {
    u32 calls = 0;
    u32 asked_dw = 0;
    bool result = true;
    std::vector<u32>* next = nullptr;
};

PS5_SYSV_ABI bool Grow(CommandBuffer* buf, u32 num_dw, void* user_data) {
    auto* growth = static_cast<Growth*>(user_data);
    growth->calls++;
    growth->asked_dw = num_dw;
    if (growth->next != nullptr) {
        buf->bottom = growth->next->data();
        buf->top = buf->bottom + growth->next->size();
        buf->cursor_up = buf->bottom;
        buf->cursor_down = buf->top;
    }
    return growth->result;
}

const Libraries::HleModuleDefinition& AgcModule() {
    static const auto module = [] {
        auto result = std::make_unique<Libraries::HleModuleDefinition>("libSceAgc");
        RegisterLib(*result);
        return result;
    }();
    return *module;
}

// A function the library registers under the NID.
template <typename F>
F Agc(const char* nid) {
    for (const auto& library : AgcModule().libraries) {
        for (const auto& entry : library.exports) {
            if (std::string_view{entry.nid} == nid) {
                return reinterpret_cast<F>(entry.address);
            }
        }
    }
    ADD_FAILURE() << "Missing export " << nid;
    return nullptr;
}

constexpr u32 Header(u32 length, u32 opcode, u32 r = 0) {
    return 0xC0000000u | ((length - 2) << 16) | (opcode << 8) | (r << 2);
}

} // namespace

TEST(AgcTest, RegisterIndirectPackets) {
    const struct {
        const char* write;
        const char* set_address;
        const char* set_count;
        const char* add;
        u32 opcode;
    } kinds[] = {
        {"ZvwO9euwYzc", "vcmNN+AAXnY", "whb1RL7K4Ss", "d-6uF9sZDIU", 0x9F},
        {"-HOOCn0JY48", "Qrj4c+61z4A", "nCUgItdN2ms", "z2duB-hHQSM", 0x63},
        {"hvUfkUIQcOE", "6lNcCp+fxi4", "fRG-JOH5+sI", "vRoArM9zaIk", 0x64},
    };
    ShaderRegister regs[4]{};
    ShaderRegister other[4]{};
    const auto address = reinterpret_cast<u64>(regs);
    const auto other_address = reinterpret_cast<u64>(other);
    for (size_t k = 0; k < std::size(kinds); ++k) {
        const auto& kind = kinds[k];
        SCOPED_TRACE(kind.write);
        TestCommandBuffer cb{16};
        u32* cmd = Agc<WriteIndirectFn>(kind.write)(&cb.buf, regs, 3);
        ASSERT_EQ(cmd, cb.memory.data());
        EXPECT_EQ(cb.Used(), 5u);
        EXPECT_EQ(cmd[0], Header(5, kind.opcode));
        EXPECT_EQ(cmd[1], static_cast<u32>(address) & 0xFFFFFFFC);
        EXPECT_EQ(cmd[2], static_cast<u32>(address >> 32));
        EXPECT_EQ(cmd[3], 0x80000000u);
        EXPECT_EQ(cmd[4], 3u);
        EXPECT_EQ(cb.memory[5], 0xDEADBEEFu) << "nothing past the packet";

        // Patching: the address keeps cmd[1]'s low bits, the count keeps cmd[4]'s upper ones.
        cmd[1] |= 1;
        cmd[4] |= 0x80000000;
        EXPECT_EQ(Agc<PatchAddressFn>(kind.set_address)(cmd, other), PROSPERO_OK);
        EXPECT_EQ(cmd[1], (static_cast<u32>(other_address) & 0xFFFFFFFC) | 1);
        EXPECT_EQ(cmd[2], static_cast<u32>(other_address >> 32));
        EXPECT_EQ(Agc<PatchCountFn>(kind.add)(cmd, 5), PROSPERO_OK);
        EXPECT_EQ(cmd[4], 0x80000000u | 8);
        EXPECT_EQ(Agc<PatchCountFn>(kind.add)(cmd, 0x3FFF), PROSPERO_OK);
        EXPECT_EQ(cmd[4], 0x80000000u | 7) << "the count wraps at 14 bits";
        EXPECT_EQ(Agc<PatchCountFn>(kind.set_count)(cmd, 0x10002), PROSPERO_OK);
        EXPECT_EQ(cmd[4], 0x80000000u | 2);

        // Another kind's packet isn't patched.
        const auto& wrong = kinds[(k + 1) % std::size(kinds)];
        const std::vector<u32> before(cmd, cmd + 5);
        EXPECT_EQ(Agc<PatchAddressFn>(wrong.set_address)(cmd, regs),
                  PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(Agc<PatchCountFn>(wrong.set_count)(cmd, 1), PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(Agc<PatchCountFn>(wrong.add)(cmd, 1), PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(std::vector<u32>(cmd, cmd + 5), before);
        EXPECT_EQ(Agc<PatchAddressFn>(kind.set_address)(nullptr, regs),
                  PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(Agc<PatchAddressFn>(kind.set_address)(cmd, nullptr),
                  PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(Agc<PatchCountFn>(kind.set_count)(nullptr, 1), PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(Agc<PatchCountFn>(kind.add)(nullptr, 1), PROSPERO_AGC_ERROR_INVALID_PACKET);
        EXPECT_EQ(Agc<WriteIndirectFn>(kind.write)(nullptr, regs, 1), nullptr);

        // The address is dword aligned, and the count 14 bits.
        const auto* odd = reinterpret_cast<const volatile ShaderRegister*>(address + 2);
        cmd = Agc<WriteIndirectFn>(kind.write)(&cb.buf, odd, 0x4003);
        ASSERT_NE(cmd, nullptr);
        EXPECT_EQ(cmd[1], static_cast<u32>(address) & 0xFFFFFFFC);
        EXPECT_EQ(cmd[4], 3u);
    }
    EXPECT_EQ(Agc<SizeFn>("GBCh3zCihoU")(), 20u);
    EXPECT_EQ(Agc<SizeFn>("nNlUtdDDvZ0")(), 20u);
}

TEST(AgcTest, CommandBufferGrows) {
    const auto write = Agc<WriteIndirectFn>("ZvwO9euwYzc");
    ShaderRegister regs[1]{};

    // Room for one packet: 8 dwords, 2 of them kept free.
    TestCommandBuffer cb{8, 2};
    ASSERT_NE(write(&cb.buf, regs, 1), nullptr);
    EXPECT_EQ(write(&cb.buf, regs, 1), nullptr) << "full, and no callback";
    EXPECT_EQ(cb.Used(), 5u);

    // The callback is asked for the packet and the space kept free.
    std::vector<u32> bigger(32, 0);
    Growth growth;
    growth.next = &bigger;
    cb.buf.callback = Grow;
    cb.buf.user_data = &growth;
    u32* cmd = write(&cb.buf, regs, 1);
    EXPECT_EQ(cmd, bigger.data());
    EXPECT_EQ(growth.calls, 1u);
    EXPECT_EQ(growth.asked_dw, 7u);
    EXPECT_EQ(bigger[0], Header(5, 0x9F));

    // A callback that fails, or gives too little.
    TestCommandBuffer full{6, 2};
    Growth fails;
    fails.result = false;
    full.buf.callback = Grow;
    full.buf.user_data = &fails;
    EXPECT_EQ(write(&full.buf, regs, 1), nullptr);
    EXPECT_EQ(fails.calls, 1u);
    std::vector<u32> small(6, 0);
    Growth too_little;
    too_little.next = &small;
    full.buf.user_data = &too_little;
    EXPECT_EQ(write(&full.buf, regs, 1), nullptr);
    EXPECT_EQ(too_little.calls, 1u);
    EXPECT_EQ(full.Used(), 0u);
}

TEST(AgcTest, ShRangeQueueResetAndPayloads) {
    TestCommandBuffer cb{64};
    const u32 values[] = {11, 22, 33};
    u32* cmd = Agc<RangeFn>("n2fD4A+pb+g")(&cb.buf, 0xABCD0042, values, 3);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(5, 0x76));
    EXPECT_EQ(cmd[1], 0x42u);
    EXPECT_EQ(cmd[2], 11u);
    EXPECT_EQ(cmd[4], 33u);
    u32* empty = Agc<RangeFn>("n2fD4A+pb+g")(&cb.buf, 0x10, nullptr, 2);
    ASSERT_EQ(empty, cmd + 5);
    EXPECT_EQ(empty[2], 0xDEADBEEFu) << "room for the values, left for the game";
    EXPECT_EQ(cb.Used(), 9u);
    EXPECT_EQ(Agc<RangeSizeFn>("bxGoVxpdSPQ")(3), 20u);
    EXPECT_EQ(Agc<RangeFn>("n2fD4A+pb+g")(nullptr, 0, values, 3), nullptr);

    // The queue reset: a marker, then the packets op asks for.
    const auto reset = Agc<ResetQueueFn>("TRO721eVt4g");
    TestCommandBuffer q{64};
    cmd = reset(&q.buf, 0, 0);
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(q.Used(), 3u);
    EXPECT_EQ(cmd[0], Header(3, 0x79, 1));
    EXPECT_EQ(cmd[1], 0x342u);
    EXPECT_EQ(cmd[2], 0xCE000000u);
    cmd = reset(&q.buf, 0x78, 0);
    ASSERT_EQ(cmd, q.memory.data() + 3);
    EXPECT_EQ(q.Used(), 3u + 29);
    EXPECT_EQ(cmd[2], 0xCE000078u);
    EXPECT_EQ(cmd[3], Header(2, 0x2F));
    EXPECT_EQ(cmd[4], 1u) << "one instance";
    EXPECT_EQ(cmd[5], Header(3, 0x7A));
    EXPECT_EQ(cmd[6], 0x20000243u);
    EXPECT_EQ(cmd[13], Header(4, 0x11) | 2);
    EXPECT_EQ(cmd[21], Header(8, 0x58));
    EXPECT_EQ(cmd[28], 0xC3E1u);
    cmd = reset(&q.buf, 0x40, 0);
    EXPECT_EQ(cmd[3], Header(8, 0x58)) << "only the cache flush";
    EXPECT_EQ(reset(&q.buf, 0x1000, 0), nullptr);
    EXPECT_EQ(reset(nullptr, 0, 0), nullptr);

    // Payloads: past the header and one dword, or past the header if the packet has a body.
    const auto payload = Agc<PayloadFn>("V++UgBtQhn0");
    u32 packet[4] = {Header(4, 0x10), 0, 0, 0};
    u32* addr = nullptr;
    EXPECT_EQ(payload(&addr, packet, 1), PROSPERO_OK);
    EXPECT_EQ(addr, packet + 2);
    EXPECT_EQ(payload(&addr, packet, 0), PROSPERO_OK);
    EXPECT_EQ(addr, packet + 1);
    packet[0] = 0xFFFF1000;
    EXPECT_EQ(payload(&addr, packet, 0), PROSPERO_OK);
    EXPECT_EQ(addr, nullptr) << "the longest packet has no payload";
    EXPECT_EQ(payload(nullptr, packet, 0), PROSPERO_AGC_ERROR_INVALID_PACKET);
    EXPECT_EQ(payload(&addr, nullptr, 0), PROSPERO_AGC_ERROR_INVALID_PACKET);
}

TEST(AgcTest, ContextStateOps) {
    const auto write = Agc<ContextStateFn>("qj7QZpgr9Uw");
    const auto size = Agc<ContextStateSizeFn>("H6vHS5cidSA");
    ASSERT_NE(write, nullptr);
    ASSERT_NE(size, nullptr);
    // The PS5's packet sizes: the operation in the first, NOPs after.
    const std::vector<std::vector<u32>> packets = {
        {5}, {5, 8, 9, 3, 2}, {3, 5, 8, 9, 2}, {5, 8, 9, 3, 2, 5}};
    for (u32 op = 0; op < 4; op++) {
        SCOPED_TRACE(op);
        TestCommandBuffer cb{64};
        u32* cmd = write(&cb.buf, op);
        ASSERT_EQ(cmd, cb.memory.data()) << "the first packet";
        u32 total = 0;
        for (const u32 dw : packets[op]) {
            total += dw;
        }
        EXPECT_EQ(cb.Used(), total);
        EXPECT_EQ(size(op), total * 4u);
        EXPECT_EQ(cmd[0], Header(3, 0x79, 1));
        EXPECT_EQ(cmd[1], 0x342u);
        EXPECT_EQ(cmd[2], 0xCA000000u | op);
        u32 at = 0;
        for (size_t i = 0; i < packets[op].size(); i++) {
            const u32 dw = packets[op][i];
            if (i == 0) {
                if (dw > 3) {
                    EXPECT_EQ(cmd[3], Header(dw - 3, 0x10));
                }
            } else {
                EXPECT_EQ(cmd[at], Header(dw, 0x10)) << "packet " << i;
            }
            for (u32 j = (i == 0 ? std::min(dw, 4u) : 1); j < dw; j++) {
                EXPECT_EQ(cmd[at + j], 0u) << "packet " << i << ", dword " << j;
            }
            at += dw;
        }
        EXPECT_EQ(cb.memory[total], 0xDEADBEEFu);
    }
    // What it doesn't know, or no buffer.
    TestCommandBuffer cb{64};
    EXPECT_EQ(write(&cb.buf, 4), nullptr);
    EXPECT_EQ(size(4), 0u);
    EXPECT_EQ(write(nullptr, 0), nullptr);
    EXPECT_EQ(cb.Used(), 0u);
    // Too little room.
    TestCommandBuffer small{26};
    EXPECT_EQ(write(&small.buf, 1), nullptr);
    // The save and restore packets go in whole or not at all.
    TestCommandBuffer tiny{20};
    EXPECT_EQ(write(&tiny.buf, 1), nullptr);
    EXPECT_EQ(tiny.Used(), 0u);
}

TEST(AgcTest, PrimState) {
    const auto create = Agc<PrimStateFn>("D9sr1xGUriE");
    ShaderSpecialRegs gs_regs{};
    gs_regs.ge_cntl = {Pm4::GE_CNTL, 0x111};
    gs_regs.vgt_shader_stages_en = {Pm4::VGT_SHADER_STAGES_EN, 0x400};
    gs_regs.vgt_gs_out_prim_type = {Pm4::VGT_GS_OUT_PRIM_TYPE, 0x9};
    gs_regs.ge_user_vgpr_en = {Pm4::GE_USER_VGPR_EN, 0x222};
    Shader gs{};
    gs.type = static_cast<u8>(ShaderType::Gs);
    gs.specials = &gs_regs;
    ShaderRegister cx[2]{};
    ShaderRegister uc[3]{};

    // Without the GS output stage bit, the output type comes from the primitive type.
    const std::pair<u32, u32> types[] = {{1, 0},  {2, 1}, {3, 1},  {10, 1}, {11, 1},
                                         {18, 1}, {7, 3}, {17, 4}, {4, 2},  {6, 2}};
    for (const auto& [prim, out] : types) {
        ASSERT_EQ(create(cx, uc, nullptr, &gs, prim), PROSPERO_OK);
        EXPECT_EQ(cx[0].offset, Pm4::VGT_SHADER_STAGES_EN);
        EXPECT_EQ(cx[0].value, 0x400u);
        EXPECT_EQ(cx[1].offset, Pm4::VGT_GS_OUT_PRIM_TYPE);
        EXPECT_EQ(cx[1].value, out) << prim;
        EXPECT_EQ(uc[0].value, 0x111u);
        EXPECT_EQ(uc[1].value, 0x222u);
        EXPECT_EQ(uc[2].offset, Pm4::VGT_PRIMITIVE_TYPE);
        EXPECT_EQ(uc[2].value, prim);
    }
    // With it, the shader's own.
    gs_regs.vgt_shader_stages_en.value = 0x420;
    ASSERT_EQ(create(cx, nullptr, nullptr, &gs, 4), PROSPERO_OK);
    EXPECT_EQ(cx[1].value, 0x9u);

    // A hull shader adds its stages, and its own output type and VGPRs.
    ShaderSpecialRegs hs_regs = gs_regs;
    hs_regs.vgt_shader_stages_en.value = 0x3;
    hs_regs.vgt_gs_out_prim_type.value = 0x5;
    hs_regs.ge_user_vgpr_en.value = 0x333;
    Shader hs{};
    hs.type = static_cast<u8>(ShaderType::Hs);
    hs.specials = &hs_regs;
    gs_regs.vgt_shader_stages_en.value = 0x400;
    ASSERT_EQ(create(cx, uc, &hs, &gs, 4), PROSPERO_OK);
    EXPECT_EQ(cx[0].value, 0x403u);
    EXPECT_EQ(cx[1].value, 0x5u);
    EXPECT_EQ(uc[1].value, 0x333u);
    gs_regs.vgt_shader_stages_en.value = 0x420;
    ASSERT_EQ(create(cx, nullptr, &hs, &gs, 4), PROSPERO_OK);
    EXPECT_EQ(cx[0].value, 0x423u);
    EXPECT_EQ(cx[1].value, 0x9u) << "the GS output stage keeps the GS's type";

    // Nothing to fill, and errors, which fill nothing.
    EXPECT_EQ(create(nullptr, nullptr, nullptr, nullptr, 4), PROSPERO_OK);
    const auto fails = [&](const Shader* h, const Shader* g, const char* why) {
        ShaderRegister c[2] = {{1, 1}, {1, 1}};
        ShaderRegister u[3] = {{1, 1}, {1, 1}, {1, 1}};
        EXPECT_EQ(create(c, u, h, g, 4), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM) << why;
        EXPECT_EQ(c[0].offset, 1u) << why;
        EXPECT_EQ(u[2].offset, 1u) << why;
    };
    fails(nullptr, nullptr, "no GS");
    fails(nullptr, &hs, "an HS as the GS");
    fails(&gs, &gs, "a GS as the HS");
    Shader bare = gs;
    bare.specials = nullptr;
    fails(nullptr, &bare, "no special registers");
    gs_regs.ge_cntl.offset = 0;
    fails(nullptr, &gs, "a wrong uc register");
    EXPECT_EQ(create(cx, nullptr, nullptr, &gs, 4), PROSPERO_OK) << "uc registers aren't needed";
    gs_regs.ge_cntl.offset = Pm4::GE_CNTL;
    hs_regs.vgt_gs_out_prim_type.offset = 0;
    fails(&hs, &gs, "a wrong HS cx register");
    EXPECT_EQ(create(nullptr, uc, &hs, &gs, 4), PROSPERO_OK) << "cx registers aren't needed";
}

// A geometry shader made of two halves, with the registers a game's have.
TEST(AgcTest, FuseShaderHalves) {
    ShaderSpecialRegs specials[2]{};
    ShaderRegister front_regs[] = {
        {0x8A, 0x60000003}, {0x8B, 0x00030010}, {0xCA, 0x03000003}, {0x80, 0x11}, {0x80, 0x12}};
    const ShaderRegister back_regs_before[] = {
        {0xC8, 0},          {0xC9, 0xAB00},     {0x80, 0}, {0x80, 0},    {0x8A, 0x422C0047},
        {0x8B, 0x108B0002}, {0x88, 0x17C01675}, {0x89, 0}, {0x80, 0x36}, {0x80, 0x37}};
    ShaderRegister back_regs[10];
    std::ranges::copy(back_regs_before, back_regs);
    Shader front{};
    front.type = static_cast<u8>(ShaderType::GsFront);
    front.code = reinterpret_cast<const void*>(0x12'3456'7800ull);
    front.specials = &specials[0];
    front.sh_registers = front_regs;
    front.num_sh_registers = 5;
    Shader back{};
    back.type = static_cast<u8>(ShaderType::GsBack);
    back.code = reinterpret_cast<const void*>(0x17C0167500ull);
    back.specials = &specials[1];
    back.sh_registers = back_regs;
    back.num_sh_registers = 10;
    back.num_output_semantics = 3;

    SizeAlign size{};
    ASSERT_EQ(sceAgcGetFusedShaderSize(&size, &front, &back), PROSPERO_OK);
    EXPECT_EQ(size.size, sizeof(back_regs));
    EXPECT_EQ(size.align, 4u);
    ShaderRegister memory[10]{};
    Shader fused{};
    ASSERT_EQ(sceAgcFuseShaderHalves(&fused, &front, &back, memory), PROSPERO_OK);
    EXPECT_EQ(fused.type, static_cast<u8>(ShaderType::Gs));
    EXPECT_EQ(fused.num_output_semantics, 3);
    EXPECT_EQ(fused.specials, back.specials);
    ASSERT_EQ(fused.sh_registers, memory);
    ASSERT_EQ(fused.num_sh_registers, 10);
    EXPECT_EQ(memory[0].value, 0x12345678u) << "the front half's code";
    EXPECT_EQ(memory[1].value, 0xAB00u);
    EXPECT_EQ(memory[2].value, 0x11u);
    EXPECT_EQ(memory[3].value, 0x12u);
    EXPECT_EQ(memory[4].value, 0x622C0047u) << "the larger fields";
    EXPECT_EQ(memory[5].value, 0x008B0010u) << "the front half's user data";
    EXPECT_EQ(memory[6].value, 0x17C01675u) << "the back half's code";
    EXPECT_EQ(memory[8].value, 0x36u);
    for (u32 i = 0; i < 10; i++) {
        EXPECT_EQ(back_regs[i].value, back_regs_before[i].value) << "the back half is as it was";
    }

    // Other shaders, halves of different ones, and different waves.
    EXPECT_EQ(sceAgcGetFusedShaderSize(&size, &back, &front),
              PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES);
    EXPECT_EQ(sceAgcFuseShaderHalves(&fused, &front, nullptr, memory),
              PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES);
    back.type = static_cast<u8>(ShaderType::HsBack);
    EXPECT_EQ(sceAgcFuseShaderHalves(&fused, &front, &back, memory),
              PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES);
    back.type = static_cast<u8>(ShaderType::GsBack);
    specials[1].vgt_shader_stages_en.value = 1u << 22;
    EXPECT_EQ(sceAgcFuseShaderHalves(&fused, &front, &back, memory),
              PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES);
}

TEST(AgcTest, InterpolantMapping) {
    const auto create = Agc<InterpolantsFn>("HV4j+E0MBHE");
    ShaderRegister regs[32]{};

    // No pixel shader inputs: each slot reads its own.
    ASSERT_EQ(create(regs, nullptr, nullptr), PROSPERO_OK);
    for (u32 i = 0; i < 32; ++i) {
        EXPECT_EQ(regs[i].offset, Pm4::SPI_PS_INPUT_CNTL_0 + i);
        EXPECT_EQ(regs[i].value, i);
    }

    // The GS puts semantic 5 in slot 7, and semantic 6 in slot 3.
    ShaderSemantic outputs[] = {{0x00000705}, {0x00100306}};
    Shader gs{};
    gs.output_semantics = outputs;
    gs.num_output_semantics = 2;
    ShaderSemantic inputs[] = {
        {0x20400005}, // semantic 5, flat, default value 2
        {0x01000009}, // semantic 9, custom, not put out
        {0x00100009}, // semantic 9, 16-bit, not put out
        {0x00100006}, // semantic 6, 16-bit
        {0x01000005}, // semantic 5, custom
    };
    Shader ps{};
    ps.input_semantics = inputs;
    ps.num_input_semantics = 5;
    for (auto& reg : regs) {
        reg = {0xFFFF, 0xFFFF};
    }
    ASSERT_EQ(create(regs, &gs, &ps), PROSPERO_OK);
    EXPECT_EQ(regs[0].value, 0x00000607u) << "slot 7, flat, default 2";
    EXPECT_EQ(regs[1].value, 0x00000020u);
    EXPECT_EQ(regs[2].value, 0x01180020u);
    EXPECT_EQ(regs[3].value, 0x01180003u);
    EXPECT_EQ(regs[3].offset, Pm4::SPI_PS_INPUT_CNTL_0 + 3);
    EXPECT_EQ(regs[4].value, 0x00000427u) << "slot 7, custom inputs are flat";
    EXPECT_EQ(regs[5].value, 5u) << "the rest read their own slots";
    EXPECT_EQ(regs[5].offset, Pm4::SPI_PS_INPUT_CNTL_0 + 5);
    EXPECT_EQ(regs[31].value, 31u);

    EXPECT_EQ(create(nullptr, &gs, &ps), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    EXPECT_EQ(create(regs, nullptr, &ps), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    ps.num_input_semantics = 33;
    EXPECT_EQ(create(regs, &gs, &ps), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM) << "only 32 slots";
    ps.num_input_semantics = 5;
    ps.input_semantics = nullptr;
    EXPECT_EQ(create(regs, &gs, &ps), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    ps.input_semantics = inputs;
    gs.output_semantics = nullptr;
    EXPECT_EQ(create(regs, &gs, &ps), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    gs.num_output_semantics = 0;
    EXPECT_EQ(create(regs, &gs, &ps), PROSPERO_OK) << "a GS without outputs";
    EXPECT_EQ(regs[0].value, 0x00000220u) << "unmapped, default 2";

    // The second version: the same, but for a 16-bit input in a slot's high half alone.
    const auto create2 = Agc<InterpolantsFn>("dbOlWdppb4o");
    ShaderSemantic halves[] = {{0x00300705}, {0x00100306}};
    gs.output_semantics = halves;
    gs.num_output_semantics = 2;
    ShaderSemantic high_inputs[] = {
        {0x01000005}, // semantic 5, custom
        {0x00300005}, // semantic 5, both halves
        {0x80200005}, // semantic 5, the high half, default value 2
        {0x40200006}, // semantic 6, the high half, which isn't put out, default value 1
        {0xC0200009}, // semantic 9, the high half, not put out, default value 3
    };
    ps.input_semantics = high_inputs;
    ShaderRegister first[32]{};
    ASSERT_EQ(create(first, &gs, &ps), PROSPERO_OK);
    ASSERT_EQ(create2(regs, &gs, &ps), PROSPERO_OK);
    EXPECT_EQ(regs[0].value, first[0].value);
    EXPECT_EQ(regs[1].value, first[1].value);
    EXPECT_EQ(regs[2].value, 0x02480207u);
    EXPECT_EQ(regs[3].value, 0x02280123u);
    EXPECT_EQ(regs[4].value, 0x02680320u);
    EXPECT_EQ(regs[4].offset, Pm4::SPI_PS_INPUT_CNTL_0 + 4);
    EXPECT_EQ(regs[31].value, 31u);
    EXPECT_EQ(create2(nullptr, &gs, &ps), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
}

namespace {

using IndexSizeFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u8);
using IndexBufferFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u64);
using NumInstancesFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32);
using DrawAutoFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, u64);
using DrawOffsetFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, u32, u64);
using EventWriteFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, const volatile void*);
using EventSizeFn = u64(PS5_SYSV_ABI*)(u8);
using AcquireMemFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u32, u32, const volatile void*, u64,
                                         u32);
using SizeFn = u64(PS5_SYSV_ABI*)();
using SuspendFn = s32(PS5_SYSV_ABI*)();

const void* AsAddress(u64 address) {
    return reinterpret_cast<const void*>(address);
}

} // namespace

TEST(AgcTest, DrawPackets) {
    TestCommandBuffer cb{64};

    u32* cmd = Agc<IndexSizeFn>("GIIW2J37e70")(&cb.buf, 0xFE, 0xFF);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(3, 0x7A));
    EXPECT_EQ(cmd[1], 0x20000243u);
    EXPECT_EQ(cmd[2], 0x400u | 2 | (3 << 6)) << "two bits of each";
    cmd = Agc<IndexSizeFn>("GIIW2J37e70")(&cb.buf, 1, 0);
    EXPECT_EQ(cmd[2], 0x401u);

    cmd = Agc<IndexBufferFn>("l4fM9K-Lyks")(&cb.buf, 0x123456789ABCull);
    ASSERT_EQ(cmd, cb.memory.data() + 6);
    EXPECT_EQ(cmd[0], Header(3, 0x26));
    EXPECT_EQ(cmd[1], 0x56789ABCu);
    EXPECT_EQ(cmd[2], 0x1234u);

    cmd = Agc<NumInstancesFn>("tSBxhAPyytQ")(&cb.buf, 0xABCDEF);
    ASSERT_EQ(cmd, cb.memory.data() + 9);
    EXPECT_EQ(cmd[0], Header(2, 0x2F));
    EXPECT_EQ(cmd[1], 0xABCDEFu);
    EXPECT_EQ(Agc<SizeFn>("6DFuRKT4C9w")(), 8u);

    // The initiator takes bit 8 of the modifier as bit 5, unless bit 32 is set.
    cmd = Agc<DrawAutoFn>("Yw0jKSqop+E")(&cb.buf, 36, 0x1FF);
    ASSERT_EQ(cmd, cb.memory.data() + 11);
    EXPECT_EQ(cmd[0], Header(3, 0x2D));
    EXPECT_EQ(cmd[1], 36u);
    EXPECT_EQ(cmd[2], 0x22u);
    cmd = Agc<DrawAutoFn>("Yw0jKSqop+E")(&cb.buf, 6, 0x1000001FFull);
    EXPECT_EQ(cmd[2], 0x2u);
    cmd = Agc<DrawAutoFn>("Yw0jKSqop+E")(&cb.buf, 6, 0xFF);
    EXPECT_EQ(cmd[2], 0x2u);
    EXPECT_EQ(Agc<SizeFn>("WrdP9Zxx3lQ")(), 12u);

    cmd = Agc<DrawOffsetFn>("B+aG9DUnTKA")(&cb.buf, 100, 300, 0x100);
    ASSERT_EQ(cmd, cb.memory.data() + 20);
    EXPECT_EQ(cmd[0], Header(5, 0x35));
    EXPECT_EQ(cmd[1], 300u);
    EXPECT_EQ(cmd[2], 100u);
    EXPECT_EQ(cmd[3], 300u);
    EXPECT_EQ(cmd[4], 0x20u);
    cmd = Agc<DrawOffsetFn>("B+aG9DUnTKA")(&cb.buf, 7, 0, 0x1'0000'0100ull);
    EXPECT_EQ(cmd[1], 1u) << "the maximum size is at least 1";
    EXPECT_EQ(cmd[2], 7u);
    EXPECT_EQ(cmd[3], 0u);
    EXPECT_EQ(cmd[4], 0u);
    EXPECT_EQ(Agc<SizeFn>("qMlfB1ZhMDc")(), 20u);
    EXPECT_EQ(cb.Used(), 30u);
    EXPECT_EQ(cb.memory[30], 0xDEADBEEFu);

    EXPECT_EQ(Agc<SuspendFn>("h9z6+0hEydk")(), PROSPERO_OK);

    // Instances aren't written to no buffer, or to a full one.
    EXPECT_EQ(Agc<NumInstancesFn>("tSBxhAPyytQ")(nullptr, 1), nullptr);
    TestCommandBuffer full{1};
    EXPECT_EQ(Agc<NumInstancesFn>("tSBxhAPyytQ")(&full.buf, 1), nullptr);
    EXPECT_EQ(full.Used(), 0u);
}

TEST(AgcTest, DrawIndexPacket) {
    using DrawIndexFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, u64, u64);
    const auto draw = Agc<DrawIndexFn>("q88lQ+GP5Yk");
    TestCommandBuffer cb{16};
    u32* cmd = draw(&cb.buf, 300, 0x123456789ABCull, 0x40000100);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(6, 0x27));
    EXPECT_EQ(cmd[1], 300u);
    EXPECT_EQ(cmd[2], 0x56789ABCu);
    EXPECT_EQ(cmd[3], 0x1234u);
    EXPECT_EQ(cmd[4], 300u);
    EXPECT_EQ(cmd[5], 0x20u);
    cmd = draw(&cb.buf, 0, 0x1000, 0x40000000);
    ASSERT_EQ(cmd, cb.memory.data() + 6);
    EXPECT_EQ(cmd[1], 1u) << "the maximum size is at least 1";
    EXPECT_EQ(cmd[4], 0u);
    EXPECT_EQ(cmd[5], 0u);
    EXPECT_EQ(cb.Used(), 12u);
    EXPECT_EQ(Agc<SizeFn>("6ee9Hd3EWXQ")(), 24u);
}

TEST(AgcTest, EventWritesAndAcquireMem) {
    TestCommandBuffer cb{64};
    const auto write = Agc<EventWriteFn>("aJf+j5yntiU");
    const auto size = Agc<EventSizeFn>("C4l9fB17t8w");

    // The cache flushes have event index 4.
    for (const u8 type : {7, 15, 16}) {
        u32* cmd = write(&cb.buf, type, AsAddress(0x1000));
        ASSERT_NE(cmd, nullptr);
        EXPECT_EQ(cmd[0], Header(2, 0x46)) << +type;
        EXPECT_EQ(cmd[1], 0x400u | type);
        EXPECT_EQ(size(type), 8u);
    }
    // ZPASS_DONE and PIXEL_PIPE_STAT_DUMP have an address, 8-byte aligned.
    for (const u8 type : {0x38, 0x39}) {
        u32* cmd = write(&cb.buf, type, AsAddress(0x1234'5678'9ABFull));
        ASSERT_NE(cmd, nullptr);
        EXPECT_EQ(cmd[0], Header(4, 0x46)) << +type;
        EXPECT_EQ(cmd[1], 0x100u | type);
        EXPECT_EQ(cmd[2], 0x56789AB8u);
        EXPECT_EQ(cmd[3], 0x1234u);
        EXPECT_EQ(size(type), 16u);
    }
    for (const u8 type : {0x00, 0x14, 0x3A, 0x3F}) {
        u32* cmd = write(&cb.buf, type, nullptr);
        ASSERT_NE(cmd, nullptr);
        EXPECT_EQ(cmd[0], Header(2, 0x46)) << +type;
        EXPECT_EQ(cmd[1], type);
        EXPECT_EQ(size(type), 8u);
    }
    EXPECT_EQ(cb.Used(), 3u * 2 + 2u * 4 + 4u * 2);

    // The range in 256-byte units, from the start of the first.
    const auto acquire = Agc<AcquireMemFn>("57labkp+rSQ");
    TestCommandBuffer mem{32};
    u32* cmd =
        acquire(&mem.buf, 1, 0xFFFFFFFF, 0xFFFFFFFF, AsAddress(0x1234'5678'9A10ull), 0x1000, 0x100);
    ASSERT_EQ(cmd, mem.memory.data());
    EXPECT_EQ(cmd[0], Header(8, 0x58));
    EXPECT_EQ(cmd[1], 0x86007FC0u);
    EXPECT_EQ(cmd[2], 0x11u);
    EXPECT_EQ(cmd[3], 0u);
    EXPECT_EQ(cmd[4], 0x3456789Au);
    EXPECT_EQ(cmd[5], 0x12u);
    EXPECT_EQ(cmd[6], 0x10u);
    EXPECT_EQ(cmd[7], 0x7FFFFu);
    // Within the address space, a size past 32 bits, and the longest poll.
    cmd = acquire(&mem.buf, 0, 0x40, 0x5, AsAddress(0xFFFF'FFFF'F000ull), 0x10000, 0x200000);
    EXPECT_EQ(cmd[1], 0x40u);
    EXPECT_EQ(cmd[2], 0xFu) << "up to the last whole unit";
    EXPECT_EQ(cmd[6], 0xFFFFu);
    EXPECT_EQ(cmd[7], 0x5u);
    cmd = acquire(&mem.buf, 0, 0, 0, nullptr, 0x1200'0000'0000ull, 0);
    EXPECT_EQ(cmd[2], 0u);
    EXPECT_EQ(cmd[3], 0x12u);
    EXPECT_EQ(cmd[4], 0u);
    EXPECT_EQ(Agc<SizeFn>("-vnlTPPXPrw")(), 32u);
    EXPECT_EQ(mem.Used(), 24u);
    TestCommandBuffer full{7};
    EXPECT_EQ(acquire(&full.buf, 0, 0, 0, nullptr, 0x100, 0), nullptr) << "no room";
}

using NopFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32);
using NopSizeFn = u64(PS5_SYSV_ABI*)(u32);
using ReleaseMemFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u16, u8, u8, const volatile u64*, u8,
                                         u64, u16, u16, u8, u32);
using DmaDataFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u8, u8, u64, u8, u8, u64, u32, u8, u8,
                                      u8);
using WaitRegMemFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u8, u8, u8, const volatile void*, u64,
                                         u64, u32);
using PushMarkerFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, const char*, u32);
using PopMarkerFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*);
using PatchDmaFn = s32(PS5_SYSV_ABI*)(u32*, u64);
using PatchWaitFn = s32(PS5_SYSV_ABI*)(u32*, const volatile void*);
using PatchReleaseFn = s32(PS5_SYSV_ABI*)(u32*, const volatile u64*);

const volatile u64* AsLabel(u64 address) {
    return reinterpret_cast<const volatile u64*>(address);
}

using BranchFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u8, const volatile u64*, u64, u64, u8,
                                     const volatile u32*, u32, u8, const volatile u32*, u32);
using IndexCountFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32);

TEST(AgcTest, Branch) {
    const auto branch = Agc<BranchFn>("w1KFAHVqpaU");
    const auto at = [](u64 address) { return reinterpret_cast<const volatile u32*>(address); };
    TestCommandBuffer cb{30};
    u32* cmd =
        branch(&cb.buf, 2, 3, AsLabel(0x1'2345'6780), 0x1111'1111'2222'2222, 0x3333'3333'4444'4444,
               1, at(0x2'0000'1000), 0x123, 3, at(0x4'0000'2000), 0xFFFFF);
    ASSERT_EQ(cmd, cb.memory.data());
    const std::vector<u32> expected = {Header(14, 0x3F),
                                       0x302,
                                       0x23456780,
                                       1,
                                       0x22222222,
                                       0x11111111,
                                       0x44444444,
                                       0x33333333,
                                       0x00001000,
                                       2,
                                       (1u << 28) | 0x123,
                                       0x00002000,
                                       4,
                                       (3u << 28) | 0xFFFFF};
    EXPECT_EQ(std::vector<u32>(cmd, cmd + 14), expected);
    EXPECT_EQ(cb.Used(), 14u);
    EXPECT_EQ(Agc<SizeFn>("uZW-mqsxkrM")(), 56u);
    EXPECT_NE(branch(&cb.buf, 1, 0, nullptr, 0, 0, 0, at(0x1000), 1, 0, nullptr, 0), nullptr);
    EXPECT_EQ(branch(&cb.buf, 1, 0, nullptr, 0, 0, 0, at(0x1000), 1, 0, nullptr, 0), nullptr)
        << "no room";
    EXPECT_DEATH(branch(nullptr, 1, 0, nullptr, 0, 0, 0, at(0x1000), 1, 0, nullptr, 0), "");
}

// A game sizes its command buffers with these, so none can be missing.
TEST(AgcTest, SizesOfPackets) {
    using SizeFn = u64 PS5_SYSV_ABI (*)();
    using EventSizeFn = u64 PS5_SYSV_ABI (*)(u8);
    for (const auto& [nid, size] : {
             std::pair{"oz6zQq1JwCE", 36u}, // AtomicMem
             {"da1Sm8-QDoU", 36u},
             {"ou16V5hh5sg", 20u}, // CondExec
             {"ozKzBP4aki4", 20u},
             {"QIXCsbipds0", 8u}, // Rewind
             {"0ZOG0jc9nRg", 8u},
             {"+u6dKSLWM2o", 8u},  // StallCommandBufferParser
             {"hL7C0IRpWZI", 32u}, // QueueEndOfPipeAction
             {"ewobAQeMo5k", 32u}, // AcquireMem
             {"b-oySn+G2tE", 16u}, // Jump
         }) {
        SCOPED_TRACE(nid);
        EXPECT_EQ(Agc<SizeFn>(nid)(), size);
    }
    EXPECT_EQ(Agc<EventSizeFn>("Y-5vneiBtzk")(7), 8u);
    EXPECT_EQ(Agc<EventSizeFn>("Y-5vneiBtzk")(0x38), 16u);
}

TEST(AgcTest, JumpsAndPredicates) {
    TestCommandBuffer cb{12};
    const auto* target = reinterpret_cast<const volatile u32*>(0x2'0000'1000);
    u32* cmd = sceAgcDcbJump(&cb.buf, 1, 3, target, 0x123);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(std::vector<u32>(cmd, cmd + 4),
              (std::vector<u32>{Header(4, 0x3F), 0x1000, 2, 0x3F300123}));
    EXPECT_EQ(sceAgcDcbJumpGetSize(), 16u);
    EXPECT_EQ(sceAgcSetPacketPredication(cmd, 1), 0);
    EXPECT_EQ(cmd[0], Header(4, 0x3F) | 1);
    EXPECT_EQ(sceAgcSetPacketPredication(cmd, 0), 0);
    EXPECT_EQ(cmd[0], Header(4, 0x3F));
    EXPECT_LT(sceAgcSetPacketPredication(nullptr, 1), 0);

    cmd = sceAgcDcbSetPredication(&cb.buf, 1, 3, 1, AsLabel(0x1'2345'6780), 0);
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(std::vector<u32>(cmd, cmd + 4),
              (std::vector<u32>{Header(4, 0x20), 0x31100, 0x23456780, 1}));
    cmd = sceAgcDcbStallCommandBufferParser(&cb.buf);
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(cmd[0], Header(2, 0x42));
    EXPECT_EQ(cb.Used(), 10u);
    EXPECT_EQ(sceAgcDcbJump(&cb.buf, 0, 0, target, 1), nullptr) << "no room";
}

// Games end a command buffer with a jump to null, and patch in the next one once it's filled.
TEST(AgcTest, PatchesAJumpsTarget) {
    using PatchFn = s32(PS5_SYSV_ABI*)(u32*, u8, const volatile u32*, u32);
    const auto set_target = Agc<PatchFn>("Ikfdt-rIqCE");
    const auto* target = reinterpret_cast<const volatile u32*>(0x2'0000'1000);
    for (const u8 mode : {0, 1}) {
        TestCommandBuffer cb{8};
        u32* patched = sceAgcDcbJump(&cb.buf, mode, 0, nullptr, 0);
        u32* direct = sceAgcDcbJump(&cb.buf, mode, 3, target, 0x123);
        ASSERT_TRUE(patched && direct);
        EXPECT_EQ(set_target(patched, 3, target, 0x123), 0);
        EXPECT_EQ(std::vector<u32>(patched, patched + 4), std::vector<u32>(direct, direct + 4));
    }
    std::array<u32, 14> other{Header(14, 0x3F)}; // a branch
    EXPECT_LT(set_target(other.data(), 0, target, 1), 0);
    EXPECT_EQ(other[1], 0u);
    EXPECT_LT(set_target(nullptr, 0, target, 1), 0);
}

TEST(AgcTest, SetIndexCount) {
    const auto set_count = Agc<IndexCountFn>("8N2tmT3jmC8");
    TestCommandBuffer cb{3};
    u32* cmd = set_count(&cb.buf, 378);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(2, 0x13));
    EXPECT_EQ(cmd[1], 378u);
    EXPECT_EQ(cb.Used(), 2u);
    EXPECT_EQ(Agc<SizeFn>("mljzuGDZRQ4")(), 8u);
    EXPECT_DEATH(set_count(&cb.buf, 1), "") << "no room";
    EXPECT_DEATH(set_count(nullptr, 1), "");
}

TEST(AgcTest, SetIndexSize0600) {
    using IndexSize0600Fn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, u32, u32);
    const auto set_size = Agc<IndexSize0600Fn>("-KRzWekV120");
    ASSERT_NE(set_size, nullptr);
    TestCommandBuffer cb{8};
    u32* cmd = set_size(&cb.buf, 1, 0, 0);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(3, 0x7A));
    EXPECT_EQ(cmd[1], 0x20000243u);
    EXPECT_EQ(cmd[2], 0x401u) << "32 bits, as sceAgcDcbSetIndexSize writes them";
    cmd = set_size(&cb.buf, 0xFE, 0xFF, 0xFF);
    EXPECT_EQ(cmd[2], 0x4000u | 0x400u | 2 | (3 << 6)) << "the bits of each";
    EXPECT_EQ(cb.Used(), 6u);
    EXPECT_EQ(set_size(&cb.buf, 0, 0, 0), nullptr) << "no room";
    EXPECT_EQ(set_size(nullptr, 0, 0, 0), nullptr);
}

TEST(AgcTest, NoResourceRegistration) {
    Libraries::HleModuleDefinition driver{"libSceAgcDriver"};
    Libraries::Agc::RegisterDriverLib(driver);
    u32 found = 0;
    for (const auto& entry : driver.libraries.front().exports) {
        const std::string_view nid = entry.nid;
        if (nid == "AOLcoIkQDgM") {
            u64 size = 1;
            EXPECT_EQ(reinterpret_cast<s32(PS5_SYSV_ABI*)(u64*)>(entry.address)(&size),
                      static_cast<s32>(0x8A6C9018));
            EXPECT_EQ(size, 0u);
            ++found;
        } else if (nid == "uJziRsODk1c" || nid == "F0ZXt5q0ZTA" || nid == "W5z4eZrjEas") {
            EXPECT_EQ(reinterpret_cast<s32(PS5_SYSV_ABI*)()>(entry.address)(),
                      static_cast<s32>(0x8A6C9018));
            ++found;
        }
    }
    EXPECT_EQ(found, 4u);
}

TEST(AgcTest, NopsAndMarkers) {
    TestCommandBuffer cb{32};
    const auto nop = Agc<NopFn>("LtTouSCZjHM");
    u32* cmd = nop(&cb.buf, 4);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(4, 0x10));
    EXPECT_EQ(cmd[1], 0xDEADBEEFu) << "the payload is the game's";
    EXPECT_EQ(nop(&cb.buf, 1)[0], 0xFFFF1000u) << "one dword: the largest count";
    EXPECT_EQ(Pm4PacketSizeDw(cb.memory[4]), 1u);
    EXPECT_EQ(nop(&cb.buf, 0), nullptr);
    EXPECT_EQ(nop(nullptr, 2), nullptr);
    EXPECT_EQ(Agc<NopSizeFn>("t7PlZ9nt5Lc")(5), 20u);
    EXPECT_EQ(cb.Used(), 5u);
    // Its payload is after the header.
    u32* payload = nullptr;
    EXPECT_EQ(Agc<PayloadFn>("V++UgBtQhn0")(&payload, cmd, 0), PROSPERO_OK);
    EXPECT_EQ(payload, cmd + 1);

    // The string and its terminator, padded with zeros to whole dwords.
    const auto push = Agc<PushMarkerFn>("+kSrjIVxKFE");
    cmd = push(&cb.buf, "Frame", 0xFF00FF);
    ASSERT_EQ(cmd, cb.memory.data() + 5);
    EXPECT_EQ(cmd[0], Header(3, 0x10, 0x0B));
    EXPECT_EQ(std::memcmp(cmd + 1, "Frame\0\0", 8), 0);
    cmd = push(&cb.buf, "abc", 0);
    EXPECT_EQ(cmd[0], Header(2, 0x10, 0x0B));
    EXPECT_EQ(std::memcmp(cmd + 1, "abc", 4), 0);
    cmd = push(&cb.buf, nullptr, 0);
    EXPECT_EQ(cmd[0], Header(2, 0x10, 0x0B));
    EXPECT_EQ(cmd[1], 0u);
    cmd = Agc<PushMarkerFn>("QhCbS4X9Rl8")(&cb.buf, "set", 0);
    EXPECT_EQ(cmd[0], Header(2, 0x10, 0x0B));
    EXPECT_EQ(std::memcmp(cmd + 1, "set", 4), 0);
    const auto pop = Agc<PopMarkerFn>("H7uZqCoNuWk");
    cmd = pop(&cb.buf);
    EXPECT_EQ(cmd[0], Header(2, 0x10, 0x0C));
    EXPECT_EQ(cmd[1], 0u);
    EXPECT_EQ(cb.Used(), 5u + 3 + 2 + 2 + 2 + 2);
    EXPECT_EQ(push(nullptr, "x", 0), nullptr);
    EXPECT_EQ(pop(nullptr), nullptr);
    TestCommandBuffer full{2};
    EXPECT_EQ(push(&full.buf, "four", 0), nullptr) << "no room";
    EXPECT_EQ(nop(&full.buf, 3), nullptr);
    EXPECT_NE(pop(&full.buf), nullptr);
    EXPECT_EQ(pop(&full.buf), nullptr);
}

TEST(AgcTest, ReleaseMemAndDmaData) {
    TestCommandBuffer cb{80};
    const auto release = Agc<ReleaseMemFn>("wr23dPKyWc0");
    // The game's end-of-pipe write of 1, 32 bits.
    u32* cmd = release(&cb.buf, 0x14, 0, 1, 3, AsLabel(0x1234'5678'9ABFull), 1, 0x1'0000'0001ull, 0,
                       1, 0, 0);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(8, 0x49));
    EXPECT_EQ(cmd[1], 0x14u | (5u << 8) | (3u << 25));
    EXPECT_EQ(cmd[2], (1u << 16) | (1u << 29));
    EXPECT_EQ(cmd[3], 0x56789ABCu) << "4-byte aligned";
    EXPECT_EQ(cmd[4], 0x1234u);
    EXPECT_EQ(cmd[5], 1u);
    EXPECT_EQ(cmd[6], 1u);
    EXPECT_EQ(cmd[7], 0u);
    // From event 0x2F, event index 6; GL2 writeback alone also invalidates.
    cmd = release(&cb.buf, 0x2F, 0x1123, 0, 0, AsLabel(0x1000), 2, 7, 0, 0, 2, 0xFFFFFFFF);
    EXPECT_EQ(cmd[1], 0x2Fu | (6u << 8) | (0x323u << 12));
    EXPECT_EQ(cmd[2], (2u << 24) | (2u << 29));
    EXPECT_EQ(cmd[7], 0x07FFFFFFu);
    // An interrupt with the context only has no address or data; GDS data is its range.
    cmd = release(&cb.buf, 0x28, 0x200, 0, 0, AsLabel(0x1000), 1, 7, 0, 0, 4, 5);
    EXPECT_EQ(cmd[1] >> 12 & 0xFFF, 0x200u);
    EXPECT_EQ(cmd[3], 0u);
    EXPECT_EQ(cmd[5], 0u);
    EXPECT_EQ(cmd[7], 5u);
    cmd = release(&cb.buf, 0x28, 0, 0, 0, AsLabel(0x1000), 5, 7, 0x40, 3, 0, 0);
    EXPECT_EQ(cmd[5], 0x30040u);
    EXPECT_EQ(cmd[6], 0u);
    EXPECT_EQ(cb.Used(), 32u);

    // The game's fill of a 32-bit zero, its address patched later.
    const auto dma = Agc<DmaDataFn>("WmAc2MEj6Io");
    cmd = dma(&cb.buf, 0, 0, 0, 0, 2, 0, 0, 4, 0, 0, 1);
    ASSERT_EQ(cmd, cb.memory.data() + 32);
    EXPECT_EQ(cmd[0], Header(7, 0x50));
    EXPECT_EQ(cmd[1], (2u << 29) | (1u << 31));
    EXPECT_EQ(cmd[2], 0u);
    EXPECT_EQ(cmd[4], 0u);
    EXPECT_EQ(cmd[6], 4u);
    const auto patch = Agc<PatchDmaFn>("IxYiarKlXxM");
    EXPECT_EQ(patch(cmd, 0x12'3456'7890ull), PROSPERO_OK);
    EXPECT_EQ(cmd[4], 0x34567890u);
    EXPECT_EQ(cmd[5], 0x12u);
    // Every field, and a source that's one of the engine's registers.
    cmd = dma(&cb.buf, 1, 0xF, 2, 0xAB'CDEF'0123ull, 0x14, 3, 0x55, 0x7FFFFFF, 1, 1, 0);
    EXPECT_EQ(cmd[1], 1u | (3u << 13) | (3u << 20) | (2u << 25));
    EXPECT_EQ(cmd[2], 0x30148u);
    EXPECT_EQ(cmd[3], 0u);
    EXPECT_EQ(cmd[4], 0xCDEF0123u);
    EXPECT_EQ(cmd[5], 0xABu);
    EXPECT_EQ(cmd[6], 0x03FFFFFFu | (1u << 26) | (1u << 27) | (1u << 29) | (1u << 30) | (1u << 31));
    EXPECT_EQ(dma(&cb.buf, 0, 0, 0, 0, 0x24, 0, 1, 4, 0, 0, 0)[2], 0x3017Cu);
    EXPECT_EQ(dma(&cb.buf, 1, 0, 0, 0, 0x64, 0, 1, 4, 0, 0, 0)[2], 0x30158u);
    EXPECT_EQ(dma(&cb.buf, 0, 0, 0, 0, 0, 0, 0x9'0000'0008ull, 4, 0, 0, 0)[3], 9u);
    EXPECT_EQ(cb.Used(), 32u + 5 * 7);
    EXPECT_EQ(dma(nullptr, 0, 0, 0, 0, 2, 0, 0, 4, 0, 0, 0), nullptr);

    // The end of pipe's address, which keeps the low bits.
    const auto patch_release = Agc<PatchReleaseFn>("0fWWK5uG9rQ");
    u32* eop = cb.memory.data();
    eop[3] |= 1;
    EXPECT_EQ(patch_release(eop, AsLabel(0xFE'DCBA'9878ull)), PROSPERO_OK);
    EXPECT_EQ(eop[3], 0xDCBA9879u);
    EXPECT_EQ(eop[4], 0xFEu);
    u32* ctx_only = cb.memory.data() + 16;
    EXPECT_EQ(patch_release(ctx_only, AsLabel(0x1000)), PROSPERO_OK);
    EXPECT_EQ(ctx_only[3], 0u) << "no address";
    // Another packet isn't patched.
    const u32 before = cmd[4];
    EXPECT_EQ(patch_release(cmd, AsLabel(0x1000)), PROSPERO_AGC_ERROR_INVALID_PACKET);
    EXPECT_EQ(patch(eop, 0x1000), PROSPERO_AGC_ERROR_INVALID_PACKET);
    EXPECT_EQ(eop[4], 0xFEu);
    EXPECT_EQ(cmd[4], before);
    EXPECT_EQ(patch(nullptr, 0), PROSPERO_AGC_ERROR_INVALID_PACKET);

    // The source, as the game patches it to a NOP's payload after building the copy.
    const auto patch_src = Agc<PatchDmaFn>("cdDRpqcFGbU");
    u32* copy = cb.memory.data() + 32;
    EXPECT_EQ(patch_src(copy, 0xAB'1234'5678ull), PROSPERO_OK);
    EXPECT_EQ(copy[2], 0x12345678u);
    EXPECT_EQ(copy[3], 0xABu);
    EXPECT_EQ(copy[4], 0x34567890u) << "the destination kept";
    EXPECT_EQ(patch_src(eop, 0x1000), PROSPERO_AGC_ERROR_INVALID_PACKET);
    EXPECT_EQ(eop[2], (1u << 16) | (1u << 29));
    EXPECT_EQ(patch_src(nullptr, 0), PROSPERO_AGC_ERROR_INVALID_PACKET);
    EXPECT_EQ(patch_release(nullptr, nullptr), PROSPERO_AGC_ERROR_INVALID_PACKET);
}

using SetShRegistersFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, const volatile ShaderRegister*, u32);
using DispatchFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u32, u32, u32, u32);

// Resident Evil adds the uconfig register and the SH one to its arrays, whatever they are.
TEST(AgcTest, GsOversubscription) {
    const auto get =
        Agc<void(PS5_SYSV_ABI*)(ShaderRegister*, const Shader*, u32, float)>("NKIzURsgV7I");
    ShaderRegister regs[3] = {{~0u, ~0u}, {~0u, ~0u}, {5, 6}};
    const Shader gs{};
    get(regs, &gs, 0, 1.0f);
    EXPECT_EQ(regs[0].offset, 0x260u);
    EXPECT_EQ(regs[0].value, 0u);
    EXPECT_EQ(regs[1].offset, 0x81u);
    EXPECT_EQ(regs[1].value, 0u);
    EXPECT_EQ(regs[2].offset, 5u);
    get(nullptr, &gs, 0, 1.0f);
}

// What Hades calls: one register, in the call itself, and the size of a wait before it's written.
TEST(AgcTest, SetRegisterDirectAndWaitSizes) {
    TestCommandBuffer cb{40};
    const auto set_sh = Agc<u32*(PS5_SYSV_ABI*)(CommandBuffer*, ShaderRegister)>("pFLArOT53+w");
    u32* cmd = set_sh(&cb.buf, {0x1'0123, 0xABCD});
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(3, 0x76));
    EXPECT_EQ(cmd[1], 0x123u);
    EXPECT_EQ(cmd[2], 0xABCDu);
    EXPECT_EQ(cb.Used(), 3u);
    EXPECT_EQ(set_sh(nullptr, {1, 2}), nullptr);
    TestCommandBuffer context{3};
    cmd = Agc<u32*(PS5_SYSV_ABI*)(CommandBuffer*, ShaderRegister)>("LHFXRrlTPD8")(&context.buf,
                                                                                  {0x203, 0x1234});
    ASSERT_EQ(cmd, context.memory.data());
    EXPECT_EQ(cmd[0], Header(3, 0x69));
    EXPECT_EQ(cmd[1], 0x203u);
    EXPECT_EQ(cmd[2], 0x1234u);

    // A packet for each run of neighbours.
    const auto set_uc = Agc<WriteIndirectFn>("03RZmELWWzw");
    const ShaderRegister regs[] = {{0x242, 4}, {0x243, 5}, {0x250, 6}};
    cmd = set_uc(&cb.buf, regs, 3);
    ASSERT_EQ(cmd, cb.memory.data() + 3);
    EXPECT_EQ(cmd[0], Header(4, 0x79));
    EXPECT_EQ(cmd[1], 0x242u);
    EXPECT_EQ(cmd[2], 4u);
    EXPECT_EQ(cmd[3], 5u);
    EXPECT_EQ(cmd[4], Header(3, 0x79));
    EXPECT_EQ(cmd[5], 0x250u);
    EXPECT_EQ(cmd[6], 6u);

    const auto wait = Agc<WaitRegMemFn>("VmW0Tdpy420");
    for (const char* nid : {"43WJ08sSugE", "idlaArvdXEs"}) {
        const auto size = Agc<u64(PS5_SYSV_ABI*)(u8)>(nid);
        for (u8 bits = 0; bits < 2; bits++) {
            TestCommandBuffer waits{40};
            ASSERT_NE(wait(&waits.buf, bits, 3, 0, 0, nullptr, 0, 0, 0), nullptr);
            EXPECT_EQ(size(bits), waits.Used() * 4u) << nid;
        }
        EXPECT_EQ(size(2), 0u);
    }
}

TEST(AgcTest, SetShRegistersDirectAndDispatch) {
    TestCommandBuffer cb{16};
    const auto set = Agc<SetShRegistersFn>("UZbQjYAwwXM");
    // A packet for each run of neighbours.
    const std::array<ShaderRegister, 4> regs{{{0x20C, 1}, {0x20D, 2}, {0x212, 3}, {0x207, 4}}};
    EXPECT_EQ(set(&cb.buf, regs.data(), 4), cb.memory.data());
    const std::array<u32, 10> expected = {Header(4, 0x76), 0x20C, 1, 2, Header(3, 0x76), 0x212, 3,
                                          Header(3, 0x76), 0x207, 4};
    EXPECT_TRUE(std::ranges::equal(expected, std::span{cb.memory}.first(10)));
    EXPECT_EQ(cb.Used(), 10u);
    EXPECT_EQ(set(&cb.buf, nullptr, 0), cb.memory.data() + 10) << "nothing to write";
    EXPECT_EQ(set(&cb.buf, nullptr, 1), nullptr);
    EXPECT_EQ(set(nullptr, regs.data(), 1), nullptr);

    const auto dispatch = Agc<DispatchFn>("k3GhuSNmBLU");
    // Sized in threads, and a bit that isn't kept.
    u32* cmd = dispatch(&cb.buf, 100, 2, 3, 0x100021);
    ASSERT_EQ(cmd, cb.memory.data() + 10);
    EXPECT_EQ(cmd[0], Header(5, 0x15));
    EXPECT_EQ(cmd[1], 100u);
    EXPECT_EQ(cmd[2], 2u);
    EXPECT_EQ(cmd[3], 3u);
    EXPECT_EQ(cmd[4], 0x61u);
    EXPECT_EQ(dispatch(nullptr, 1, 1, 1, 0), nullptr);
    EXPECT_EQ(dispatch(&cb.buf, 1, 1, 1, 0), nullptr) << "no room";
}

using WriteDataFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u8, u64, const void*, u32, u8, u8);

TEST(AgcTest, WriteData) {
    TestCommandBuffer cb{16};
    const auto write = Agc<WriteDataFn>("i1jyy49AjXU");
    // The game's 64-bit label.
    const u64 value = 0x1'0000'0002ull;
    u32* cmd = write(&cb.buf, 4, 2, 0x12'3456'7898ull, &value, 2, 0, 1);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(6, 0x37));
    EXPECT_EQ(cmd[1], (5u << 8) | (1u << 20) | (2u << 25));
    EXPECT_EQ(cmd[2], 0x34567898u);
    EXPECT_EQ(cmd[3], 0x12u);
    EXPECT_EQ(cmd[4], 2u);
    EXPECT_EQ(cmd[5], 1u);
    EXPECT_EQ(cb.Used(), 6u);

    EXPECT_EQ(write(nullptr, 4, 0, 0x1000, &value, 2, 0, 1), nullptr);
    EXPECT_EQ(write(&cb.buf, 4, 0, 0x1000, nullptr, 2, 0, 1), nullptr);
    EXPECT_EQ(write(&cb.buf, 4, 0, 0x1000, &value, 0, 0, 1), nullptr);
    EXPECT_EQ(write(&cb.buf, 0, 0, 0x1000, &value, 2, 0, 1), nullptr) << "not to memory";
    EXPECT_EQ(cb.Used(), 6u);
}

using CopyDataFn = u32*(PS5_SYSV_ABI*)(CommandBuffer*, u8, u8, u64, u8, u8, u64, u8, u8);

TEST(AgcTest, CopyData) {
    TestCommandBuffer cb{16};
    const auto copy = Agc<CopyDataFn>("1rZSWUv1IRc");
    // The GPU's clock through L2, 64 bits.
    u32* cmd = copy(&cb.buf, 4, 1, 0x12'3456'7898ull, 18, 2, 0, 1, 1);
    ASSERT_EQ(cmd, cb.memory.data());
    EXPECT_EQ(cmd[0], Header(6, 0x40));
    EXPECT_EQ(cmd[1], 9u | (2u << 8) | (2u << 13) | (1u << 16) | (1u << 20) | (1u << 25));
    EXPECT_EQ(cmd[2], 0u);
    EXPECT_EQ(cmd[3], 0u);
    EXPECT_EQ(cmd[4], 0x34567898u);
    EXPECT_EQ(cmd[5], 0x12u);
    EXPECT_EQ(cb.Used(), 6u);
    EXPECT_EQ(Agc<SizeFn>("b5u0Jzm8TF8")(), 6 * sizeof(u32));

    // An immediate by the PFP, 32 bits.
    cmd = copy(&cb.buf, 2, 0, 0x1000, 11, 0, 0x5'0000'0006ull, 0, 0);
    ASSERT_NE(cmd, nullptr);
    EXPECT_EQ(cmd[1], 5u | (1u << 8) | (1u << 30));
    EXPECT_EQ(cmd[2], 6u);
    EXPECT_EQ(cmd[3], 5u);
    EXPECT_EQ(copy(nullptr, 4, 0, 0x1000, 18, 0, 0, 1, 1), nullptr);
}

TEST(AgcTest, WaitRegMem) {
    TestCommandBuffer cb{64};
    const auto wait = Agc<WaitRegMemFn>("VmW0Tdpy420");
    // The game's: 32 bits, equal to 1, its address patched later.
    u32* cmd = wait(&cb.buf, 0, 3, 0, 3, nullptr, 1, 0xFFFFFFFF, 0x190);
    ASSERT_EQ(cmd, cb.memory.data());
    const u32 expected32[14] = {Header(4, 0x79, 1),
                                0x342,
                                0xC8010000u,
                                0,
                                Header(7, 0x3C),
                                0x10u | 3u | (3u << 25),
                                0,
                                0,
                                1,
                                0xFFFFFFFFu,
                                0x19,
                                Header(3, 0x79, 1),
                                0x342,
                                0xC8000000u};
    for (u32 i = 0; i < 14; i++) {
        EXPECT_EQ(cmd[i], expected32[i]) << i;
    }
    const auto patch = Agc<PatchWaitFn>("3KDcnM3lrcU");
    EXPECT_EQ(patch(cmd, AsAddress(0xFF'FFFF'1234'5678ull)), PROSPERO_OK);
    EXPECT_EQ(cmd[2], 0xC801FFFFu) << "the address's high 16 bits";
    EXPECT_EQ(cmd[3], 0x12345678u);
    EXPECT_EQ(cmd[6], 0x12345678u);
    EXPECT_EQ(cmd[7], 0x3FFFFu) << "18 bits";

    // 64 bits: the reference and mask in two dwords each, 8-byte aligned.
    cmd = wait(&cb.buf, 1, 4, 7, 1, AsAddress(0x12'3456'789Full), 0x1'0000'0002ull,
               0x3'0000'0004ull, 0x2000000);
    ASSERT_EQ(cmd, cb.memory.data() + 14);
    EXPECT_EQ(cmd[2], 0xC8020012u);
    EXPECT_EQ(cmd[3], 0x3456789Fu);
    EXPECT_EQ(cmd[4], Header(9, 0x93));
    EXPECT_EQ(cmd[5], 0x10u | 4u | (1u << 8) | (6u << 5) | (1u << 25));
    EXPECT_EQ(cmd[6], 0x34567898u);
    EXPECT_EQ(cmd[7], 0x12u);
    EXPECT_EQ(cmd[8], 2u);
    EXPECT_EQ(cmd[9], 1u);
    EXPECT_EQ(cmd[10], 4u);
    EXPECT_EQ(cmd[11], 3u);
    EXPECT_EQ(cmd[12], 0xFFFFu) << "the longest poll";
    EXPECT_EQ(cmd[13], Header(3, 0x79, 1));
    EXPECT_EQ(cmd[15], 0xC8000000u);
    cmd[6] |= 0x5;
    EXPECT_EQ(patch(cmd, AsAddress(0x8'0000'1000ull)), PROSPERO_OK);
    EXPECT_EQ(cmd[6], 0x1005u) << "the low bits kept";
    EXPECT_EQ(cmd[7], 8u);
    EXPECT_EQ(cb.Used(), 14u + 16);
    // The 32-bit op's high bits, and the address's 18 high bits.
    cmd = wait(&cb.buf, 0, 2, 0xD, 0, AsAddress(0xFF'FFFF'0000'0004ull), 0, 0, 16);
    EXPECT_EQ(cmd[2], 0xC801FFFFu);
    EXPECT_EQ(cmd[5], 0x10u | 2u | (1u << 8) | (0xCu << 4));
    EXPECT_EQ(cmd[6], 4u);
    EXPECT_EQ(cmd[7], 0x3FFFFu);
    EXPECT_EQ(cmd[10], 1u);

    // Not a wait, or a broken one, isn't patched.
    EXPECT_EQ(patch(nullptr, nullptr), PROSPERO_AGC_ERROR_INVALID_PACKET);
    u32* waited = cb.memory.data();
    for (const u32 i : {0u, 1u, 2u, 4u}) {
        const u32 saved = waited[i];
        waited[i] ^= i == 2 ? 0x30000u : 0x100u;
        EXPECT_EQ(patch(waited, AsAddress(0x1000)), PROSPERO_AGC_ERROR_INVALID_PACKET) << i;
        waited[i] = saved;
    }
    waited[4] |= 1 << 2;
    EXPECT_EQ(patch(waited, AsAddress(0x1000)), PROSPERO_AGC_ERROR_INVALID_PACKET) << "R bits";
    waited[4] = Header(9, 0x3C);
    EXPECT_EQ(patch(waited, AsAddress(0x1000)), PROSPERO_AGC_ERROR_INVALID_PACKET) << "length";
    waited[4] = Header(7, 0x3C);
    EXPECT_EQ(waited[6], 0x12345678u);
    EXPECT_EQ(patch(waited, AsAddress(0x1000)), PROSPERO_OK);

    EXPECT_EQ(wait(&cb.buf, 2, 3, 0, 0, nullptr, 0, 0, 0), nullptr) << "no such size";
    TestCommandBuffer full{15};
    EXPECT_EQ(wait(&full.buf, 1, 3, 0, 0, nullptr, 0, 0, 0), nullptr) << "no room";
    EXPECT_NE(wait(&full.buf, 0, 3, 0, 0, nullptr, 0, 0, 0), nullptr);
}

TEST(AgcTest, BadDrawPacketsStop) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    TestCommandBuffer cb{16};
    TestCommandBuffer full{2};
    const auto index_size = Agc<IndexSizeFn>("GIIW2J37e70");
    const auto index_buffer = Agc<IndexBufferFn>("l4fM9K-Lyks");
    const auto draw_auto = Agc<DrawAutoFn>("Yw0jKSqop+E");
    const auto draw_offset = Agc<DrawOffsetFn>("B+aG9DUnTKA");
    const auto event_write = Agc<EventWriteFn>("aJf+j5yntiU");
    const auto acquire = Agc<AcquireMemFn>("57labkp+rSQ");
    EXPECT_DEATH(index_size(nullptr, 1, 0), "");
    EXPECT_DEATH(index_size(&full.buf, 1, 0), "");
    EXPECT_DEATH(index_buffer(nullptr, 0x1000), "");
    EXPECT_DEATH(index_buffer(&cb.buf, 0x1001), "");
    EXPECT_DEATH(index_buffer(&full.buf, 0x1000), "");
    EXPECT_DEATH(draw_auto(nullptr, 3, 0), "");
    EXPECT_DEATH(draw_auto(&full.buf, 3, 0), "");
    EXPECT_DEATH(draw_offset(nullptr, 0, 3, 0), "");
    EXPECT_DEATH(draw_offset(&full.buf, 0, 3, 0), "");
    EXPECT_DEATH(event_write(nullptr, 7, nullptr), "");
    EXPECT_DEATH(event_write(&cb.buf, 0x40, nullptr), "");
    EXPECT_DEATH(event_write(&full.buf, 0x38, nullptr), "");
    EXPECT_DEATH(acquire(nullptr, 0, 0, 0, nullptr, 0, 0), "");
    const auto release = Agc<ReleaseMemFn>("wr23dPKyWc0");
    EXPECT_DEATH(release(nullptr, 0x14, 0, 1, 0, nullptr, 1, 0, 0, 0, 0, 0), "");
    EXPECT_DEATH(release(&cb.buf, 0x14, 0, 2, 0, nullptr, 1, 0, 0, 0, 0, 0), "");
    EXPECT_DEATH(release(&cb.buf, 0x14, 0, 1, 0, nullptr, 4, 0, 0, 0, 0, 0), "");
    EXPECT_DEATH(release(&cb.buf, 0x14, 0, 1, 0, nullptr, 6, 0, 0, 0, 0, 0), "");
    EXPECT_DEATH(release(&cb.buf, 0x14, 0, 1, 0, nullptr, 1, 0, 0, 0, 5, 0), "");
    EXPECT_DEATH(Agc<WaitRegMemFn>("VmW0Tdpy420")(nullptr, 0, 3, 0, 0, nullptr, 0, 0, 0), "");
    EXPECT_EQ(cb.Used(), 0u) << "nothing written here";
    ASSERT_NE(event_write(&cb.buf, 0x3F, nullptr), nullptr);
    ASSERT_NE(release(&cb.buf, 0x14, 0, 1, 0, nullptr, 5, 0, 0, 0, 4, 0), nullptr);
    ASSERT_NE(index_buffer(&cb.buf, 0x1002), nullptr);
}

TEST(AgcTest, Pm4PacketSizesAndNames) {
    EXPECT_EQ(Pm4PacketSizeDw(0xC0001000u), 2u);
    EXPECT_EQ(Pm4PacketSizeDw(0xC0067900u), 8u);
    EXPECT_EQ(Pm4PacketSizeDw(0xC3FE1000u), 0x400u);
    EXPECT_EQ(Pm4PacketSizeDw(0xFFFF7900u), 0x4001u) << "only a NOP is one dword";
    EXPECT_EQ(Pm4PacketSizeDw(0xFFFF1000u), 1u) << "a NOP of the largest count";
    EXPECT_EQ(Pm4PacketSizeDw(0xFFFF1006u), 1u) << "whatever its low bits";
    EXPECT_EQ(Pm4PacketSizeDw(0xBFFF1000u), 1u);
    EXPECT_EQ(Pm4PacketSizeDw(0xFFFE1000u), 0x4000u);
    EXPECT_STREQ(Pm4OpcodeName(0x10), "NOP");
    EXPECT_STREQ(Pm4OpcodeName(0x2D), "DRAW_INDEX_AUTO");
    EXPECT_STREQ(Pm4OpcodeName(0x35), "DRAW_INDEX_OFFSET_2");
    EXPECT_STREQ(Pm4OpcodeName(0x46), "EVENT_WRITE");
    EXPECT_STREQ(Pm4OpcodeName(0x58), "ACQUIRE_MEM");
    EXPECT_STREQ(Pm4OpcodeName(0x7A), "SET_UCONFIG_REG_INDEX");
    EXPECT_STREQ(Pm4OpcodeName(0x9F), "SET_CONTEXT_REG_INDIRECT");
    EXPECT_STREQ(Pm4OpcodeName(0x14), "");
    EXPECT_STREQ(Pm4OpcodeName(0xFF), "");
}

// --- Shader dumps --------------------------------------------------------

namespace {

namespace fs = std::filesystem;

// A shader binary: code, literals after it at a 16-byte boundary, padding, and the
// "barefoot" block that ends it. 256-byte aligned, as program addresses are.
struct ShaderCode {
    static constexpr u32 CodeSize = 0x44;
    static constexpr u32 LiteralSize = 0x10;
    static constexpr u32 ProgramSize = 0x50 + LiteralSize; // the code, aligned to 16
    static constexpr u32 Size = ProgramSize + 0x10 + 0x30;
    u8* bytes = static_cast<u8*>(::operator new(Size, std::align_val_t{256}));

    ShaderCode() {
        for (u32 i = 0; i < Size; i++) {
            bytes[i] = static_cast<u8>(i * 13 + 1);
        }
        u32 footer[12]{};
        std::memcpy(footer, "barefoot", 8);
        footer[2] = 0x12345678;
        footer[4] = 1;
        footer[5] = CodeSize;
        footer[6] = LiteralSize;
        std::memcpy(bytes + Size - 0x30, footer, sizeof(footer));
    }
    ~ShaderCode() {
        ::operator delete(bytes, std::align_val_t{256});
    }
    ShaderCode(const ShaderCode&) = delete;
    ShaderCode& operator=(const ShaderCode&) = delete;

    std::span<const u8> Span() const {
        return {bytes, Size};
    }
};

// Shader dumps and the shader list, in a folder of the test's own.
class ShaderDumpTest : public ::testing::Test {
protected:
    void SetUp() override {
        saved_shader_dir = Common::FS::GetUserPath(Common::FS::PathType::ShaderDir);
        shader_dir = fs::temp_directory_path() / "shadps5_shader_dump_test" /
                     ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(shader_dir);
        fs::create_directories(shader_dir);
        Common::FS::SetUserPath(Common::FS::PathType::ShaderDir, shader_dir);
        std::scoped_lock lock{DebugState.shader_dump_list_mutex};
        DebugState.shader_dump_list.clear();
    }

    void TearDown() override {
        EmulatorSettings.SetDumpShaders(false);
        EmulatorSettings.SetShaderCollect(false);
        {
            std::scoped_lock lock{DebugState.shader_dump_list_mutex};
            DebugState.shader_dump_list.clear();
        }
        Common::FS::SetUserPath(Common::FS::PathType::ShaderDir, saved_shader_dir);
        std::error_code ec;
        fs::remove_all(shader_dir, ec);
    }

    std::vector<fs::path> Dumps() const {
        std::vector<fs::path> out;
        if (fs::exists(shader_dir / "dumps")) {
            for (const auto& entry : fs::directory_iterator(shader_dir / "dumps")) {
                out.push_back(entry.path().filename());
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    static std::string Read(const fs::path& path) {
        std::ifstream file{path, std::ios::binary};
        return {std::istreambuf_iterator<char>(file), {}};
    }

    static constexpr auto create = sceAgcCreateShader;
    fs::path saved_shader_dir;
    fs::path shader_dir;
};

} // namespace

TEST(ShaderDumpNames, ProgramSizeAndNames) {
    ShaderCode code;
    EXPECT_EQ(ShaderProgramSize(code.Span()), ShaderCode::ProgramSize) << "code and literals";
    EXPECT_EQ(ShaderCodeSize(code.Span()), ShaderCode::CodeSize) << "the code alone";
    EXPECT_EQ(ShaderProgramHash(code.Span()), XXH3_64bits(code.bytes, ShaderCode::ProgramSize));

    // The whole binary when the block isn't one, or doesn't fit.
    const auto whole = [&](const char* why) {
        EXPECT_EQ(ShaderProgramSize(code.Span()), ShaderCode::Size) << why;
        EXPECT_EQ(ShaderCodeSize(code.Span()), ShaderCode::Size) << why;
    };
    const auto footer = reinterpret_cast<u32*>(code.bytes + ShaderCode::Size - 0x30);
    footer[4] = 2;
    whole("another version");
    footer[4] = 1;
    footer[5] = 0;
    whole("no code");
    footer[5] = ShaderCode::Size;
    whole("more than the binary");
    footer[5] = ShaderCode::CodeSize;
    footer[6] = 0x13;
    whole("literals that aren't words");
    footer[6] = ShaderCode::LiteralSize;
    code.bytes[ShaderCode::Size - 0x30] = 'B';
    whole("not barefoot");
    EXPECT_EQ(ShaderProgramSize(code.Span().first(0x2F)), 0x2Fu) << "too small for the block";

    EXPECT_EQ(ShaderTypeName(static_cast<u8>(ShaderType::Ps)), "ps");
    EXPECT_EQ(ShaderTypeName(static_cast<u8>(ShaderType::GsFront)), "gs_front");
    EXPECT_EQ(ShaderTypeName(static_cast<u8>(ShaderType::HsBack)), "hs_back");
    EXPECT_EQ(ShaderTypeName(static_cast<u8>(ShaderType::Fs)), "fs");
    EXPECT_EQ(ShaderTypeName(9), "type9");
    EXPECT_EQ(ShaderName(static_cast<u8>(ShaderType::Cs), 0xABC), "cs_0x0000000000000abc");
}

// A game's dumps go in a folder named for its title ID.
TEST_F(ShaderDumpTest, DumpsToTheGamesFolder) {
    ShaderCode code;
    const auto name = ShaderName(static_cast<u8>(ShaderType::Ps), ShaderProgramHash(code.Span()));
    const RunningGame game{"PPSA01234"};
    EmulatorSettings.SetDumpShaders(true);
    ShaderBinary ps{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    ps.header.shader_size = ShaderCode::Size;
    Shader* shader = nullptr;
    ASSERT_EQ(create(&shader, &ps.header, code.bytes), PROSPERO_OK);
    EXPECT_EQ(Dumps(), std::vector<fs::path>{"PPSA01234"});
    EXPECT_TRUE(fs::exists(shader_dir / "dumps" / "PPSA01234" / (name + ".bin")));
    EXPECT_TRUE(fs::exists(shader_dir / "dumps" / "PPSA01234" / (name + ".txt")));
}

TEST_F(ShaderDumpTest, DumpsCreatedShaders) {
    ShaderCode code;
    const auto name = ShaderName(static_cast<u8>(ShaderType::Ps), ShaderProgramHash(code.Span()));

    // Nothing while it's off.
    ShaderBinary off{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    off.header.shader_size = ShaderCode::Size;
    Shader* shader = nullptr;
    ASSERT_EQ(create(&shader, &off.header, code.bytes), PROSPERO_OK);
    EXPECT_TRUE(Dumps().empty());

    EmulatorSettings.SetDumpShaders(true);
    ShaderBinary ps{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    ps.header.shader_size = ShaderCode::Size;
    ps.header.header_size = 0x130;
    ps.user_data.direct_resource_count = 2;
    ps.direct[0] = 0x12;
    ps.direct[1] = 0x34;
    ps.header.num_input_semantics = 2;
    ps.inputs[1].word = 0x0305;
    ASSERT_EQ(create(&shader, &ps.header, code.bytes), PROSPERO_OK);
    ASSERT_EQ(Dumps(), (std::vector<fs::path>{name + ".bin", name + ".txt"}));
    const auto bin = Read(shader_dir / "dumps" / (name + ".bin"));
    EXPECT_EQ(bin, std::string(reinterpret_cast<const char*>(code.bytes), ShaderCode::Size))
        << "the whole binary";
    const auto txt = Read(shader_dir / "dumps" / (name + ".txt"));
    EXPECT_EQ(txt, DescribeShader(ps.header));
    EXPECT_NE(txt.find("type: ps (1)\n"), std::string::npos) << txt;
    EXPECT_NE(txt.find("header size: 0x130\nshader size: 0xa0\n"), std::string::npos) << txt;
    EXPECT_NE(txt.find("cx registers: 1\n  [0] offset = 0x0202, value = 0x00000011\n"),
              std::string::npos)
        << txt;
    EXPECT_NE(txt.find("sh registers: 3\n"), std::string::npos) << txt;
    EXPECT_NE(txt.find("  direct resources: 2\n    [0] 0x0012\n    [1] 0x0034\n"),
              std::string::npos)
        << txt;
    EXPECT_NE(txt.find("input semantics: 2\n"), std::string::npos) << txt;
    EXPECT_NE(txt.find("  [1] 0x00000305: semantic 5, slot 3\n"), std::string::npos) << txt;
    EXPECT_NE(txt.find("specials:\n"), std::string::npos) << txt;
    EXPECT_NE(txt.find("output semantics: 0\n"), std::string::npos) << txt;

    // Made again: the same files. Another type: its own.
    ShaderBinary again{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    again.header.shader_size = ShaderCode::Size;
    ASSERT_EQ(create(&shader, &again.header, code.bytes), PROSPERO_OK);
    EXPECT_EQ(Dumps().size(), 2u);
    ShaderBinary cs{ShaderType::Cs, COMPUTE_PGM_LO};
    cs.header.shader_size = ShaderCode::Size;
    ASSERT_EQ(create(&shader, &cs.header, code.bytes), PROSPERO_OK);
    EXPECT_EQ(Dumps().size(), 4u);
    EXPECT_TRUE(fs::exists(
        shader_dir / "dumps" /
        (ShaderName(static_cast<u8>(ShaderType::Cs), ShaderProgramHash(code.Span())) + ".bin")));

    // Nothing for a shader with no size, or one that isn't created.
    ShaderBinary empty{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    ASSERT_EQ(create(&shader, &empty.header, CODE), PROSPERO_OK) << "its code isn't read";
    ShaderBinary odd{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    odd.header.shader_size = ShaderCode::Size - 2;
    ASSERT_EQ(create(&shader, &odd.header, code.bytes), PROSPERO_OK);
    ShaderBinary bad{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    bad.header.shader_size = ShaderCode::Size;
    bad.header.version = 0x17;
    code.bytes[0] ^= 0xFF; // another hash, were it dumped
    EXPECT_EQ(create(&shader, &bad.header, code.bytes), PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM);
    EXPECT_EQ(Dumps().size(), 4u);
}

TEST_F(ShaderDumpTest, CreatedShadersGoToTheShaderMap) {
    AmdGpu::ShaderMapReset();
    ShaderCode code;
    // A vertex shader with its attribute and buffer tables in user data 6 and 4, the direct
    // resources 10 and 8, while dumps and the shader list are off: draws need the map anyway.
    ShaderBinary vs{ShaderType::Gs, SPI_SHADER_PGM_LO_ES};
    vs.header.shader_size = ShaderCode::Size;
    u16 direct[11];
    std::fill(std::begin(direct), std::end(direct), u16{0xFFFF});
    direct[8] = 4;
    direct[10] = 6;
    vs.user_data.direct_resource_count = 11;
    ShaderBinary::Point(vs.user_data.direct_resource_offset, direct);
    vs.header.num_input_semantics = 2;
    vs.inputs[0].word = 0x00030900;
    vs.inputs[1].word = 0x00020C01;
    Shader* shader = nullptr;
    ASSERT_EQ(create(&shader, &vs.header, code.bytes), PROSPERO_OK);
    const auto entry = AmdGpu::ShaderMapFind(reinterpret_cast<VAddr>(code.bytes));
    ASSERT_TRUE(entry.has_value());
    EXPECT_EQ(entry->code_size_bytes, ShaderCode::CodeSize);
    EXPECT_EQ(entry->hash, ShaderProgramHash(code.Span()));
    EXPECT_EQ(entry->buffer_table_ud, 4);
    EXPECT_EQ(entry->attrib_table_ud, 6);
    ASSERT_EQ(entry->input_semantics.size(), 2u);
    EXPECT_EQ(entry->input_semantics[1], 0x00020C01u);
    EXPECT_TRUE(Dumps().empty());

    // A pixel shader without them: its direct resources stop at 2, and 8 isn't one.
    ShaderCode ps_code;
    ShaderBinary ps{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    ps.header.shader_size = ShaderCode::Size;
    ps.user_data.direct_resource_count = 2;
    ASSERT_EQ(create(&shader, &ps.header, ps_code.bytes), PROSPERO_OK);
    const auto ps_entry = AmdGpu::ShaderMapFind(reinterpret_cast<VAddr>(ps_code.bytes));
    ASSERT_TRUE(ps_entry.has_value());
    EXPECT_EQ(ps_entry->buffer_table_ud, -1);
    EXPECT_EQ(ps_entry->attrib_table_ud, -1);
    EXPECT_TRUE(ps_entry->input_semantics.empty());
    // One out of the 32 user data isn't a table.
    ShaderBinary other{ShaderType::Gs, SPI_SHADER_PGM_LO_ES};
    other.header.shader_size = ShaderCode::Size;
    direct[8] = 0xFFFF;
    direct[10] = 40;
    other.user_data.direct_resource_count = 11;
    ShaderBinary::Point(other.user_data.direct_resource_offset, direct);
    ASSERT_EQ(create(&shader, &other.header, code.bytes), PROSPERO_OK);
    EXPECT_EQ(AmdGpu::ShaderMapFind(reinterpret_cast<VAddr>(code.bytes))->attrib_table_ud, -1);
    EXPECT_EQ(AmdGpu::ShaderMapFind(reinterpret_cast<VAddr>(code.bytes))->buffer_table_ud, -1);
    AmdGpu::ShaderMapReset();
}

TEST_F(ShaderDumpTest, CollectsCreatedShaders) {
    ShaderCode code;
    const auto name = ShaderName(static_cast<u8>(ShaderType::Ps), ShaderProgramHash(code.Span()));
    ShaderBinary off{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    off.header.shader_size = ShaderCode::Size;
    Shader* shader = nullptr;
    ASSERT_EQ(create(&shader, &off.header, code.bytes), PROSPERO_OK);
    {
        std::scoped_lock lock{DebugState.shader_dump_list_mutex};
        EXPECT_TRUE(DebugState.shader_dump_list.empty()) << "off";
    }

    EmulatorSettings.SetShaderCollect(true);
    ShaderBinary ps{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    ps.header.shader_size = ShaderCode::Size;
    ASSERT_EQ(create(&shader, &ps.header, code.bytes), PROSPERO_OK);
    ShaderBinary again{ShaderType::Ps, SPI_SHADER_PGM_LO_PS};
    again.header.shader_size = ShaderCode::Size;
    ASSERT_EQ(create(&shader, &again.header, code.bytes), PROSPERO_OK);
    EXPECT_TRUE(Dumps().empty()) << "collected, not dumped";
    std::scoped_lock lock{DebugState.shader_dump_list_mutex};
    ASSERT_EQ(DebugState.shader_dump_list.size(), 1u) << "once";
    const auto& dump = DebugState.shader_dump_list[0];
    EXPECT_EQ(dump.name, name);
    EXPECT_EQ(dump.address, reinterpret_cast<u64>(code.bytes));
    EXPECT_EQ(dump.size, ShaderCode::Size);
    EXPECT_EQ(dump.header, DescribeShader(ps.header));
    // The program, but not the data after it.
    ASSERT_EQ(dump.isa.size(), ShaderCode::ProgramSize / 4);
    EXPECT_EQ(std::memcmp(dump.isa.data(), code.bytes, ShaderCode::ProgramSize), 0);
}
