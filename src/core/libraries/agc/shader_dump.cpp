// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  The shaders the game creates, dumped (see shader_dump.h). A shader of no size, or
//               one that isn't whole dwords, is reported and skipped.
//   2026-12-18  With shader_collect on, a created shader goes to the devtools' shader list.
//   2026-12-18  A created shader goes to the shader map, with the tables a vertex shader fetches
//               its attributes from, and the program's code size apart from its literals, which the
//               shader map gives the recompiler, as it would decode the literals as instructions.

#include <cstring>
#include <filesystem>
#include <iterator>
#include <optional>
#include <system_error>
#include <fmt/format.h>
#include <xxhash.h>

#include "common/alignment.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/agc/shader_dump.h"
#include "video_core/amdgpu/shader_map.h"

namespace Libraries::Agc {

namespace {

// Writes a dump, as shadPS4's PipelineCache::DumpShader does, to the game's dump folder.
void DumpShader(std::span<const u8> code, const std::string& name, std::string_view ext) {
    using namespace Common::FS;
    const auto& info = Common::ElfInfo::Instance();
    const auto dump_dir = ShaderDumpDir(info.IsInitialized() ? info.GameSerial() : "");
    std::error_code ec;
    if (!std::filesystem::exists(dump_dir, ec)) {
        std::filesystem::create_directories(dump_dir, ec);
    }
    const auto filename = fmt::format("{}.{}", name, ext);
    const auto file = IOFile{dump_dir / filename, FileAccessMode::Create};
    if (!file.IsOpen()) {
        LOG_ERROR(Lib_Agc, "Can't write the shader dump {}", filename);
        return;
    }
    file.WriteSpan(code);
}

void AppendRegisters(std::string& out, const char* label, const ShaderRegister* regs, u32 count) {
    fmt::format_to(std::back_inserter(out), "{} registers: {}\n", label, count);
    for (u32 i = 0; regs != nullptr && i < count; i++) {
        fmt::format_to(std::back_inserter(out), "  [{}] offset = {:#06x}, value = {:#010x}\n", i,
                       regs[i].offset, regs[i].value);
    }
}

void AppendSemantics(std::string& out, const char* label, const ShaderSemantic* semantics,
                     u32 count) {
    fmt::format_to(std::back_inserter(out), "{} semantics: {}\n", label, count);
    for (u32 i = 0; semantics != nullptr && i < count; i++) {
        fmt::format_to(std::back_inserter(out), "  [{}] {:#010x}: semantic {}, slot {}\n", i,
                       semantics[i].word, semantics[i].Semantic(), (semantics[i].word >> 8) & 0xFF);
    }
}

} // namespace

namespace {

struct ProgramSizes {
    u32 code;
    u32 program;
};

// The code's and the program's sizes, as the "barefoot" block that ends the binary gives them, or
// nothing when it isn't there or doesn't fit.
std::optional<ProgramSizes> ReadFooter(std::span<const u8> binary) {
    constexpr u32 FooterSize = 0x30;
    const auto size = static_cast<u32>(binary.size());
    if (size < FooterSize) {
        return std::nullopt;
    }
    // "barefoot", a hash, the version (1), the code size and the literals' size.
    u32 footer[FooterSize / 4];
    std::memcpy(footer, binary.data() + size - FooterSize, FooterSize);
    const u64 end = Common::AlignUp(u64{footer[5]}, 16) + footer[6];
    if (std::memcmp(footer, "barefoot", 8) != 0 || footer[4] != 1 || footer[5] == 0 ||
        end % 4 != 0 || end > size - FooterSize) {
        return std::nullopt;
    }
    return ProgramSizes{footer[5], static_cast<u32>(end)};
}

} // namespace

u32 ShaderProgramSize(std::span<const u8> binary) {
    const auto sizes = ReadFooter(binary);
    return sizes ? sizes->program : static_cast<u32>(binary.size());
}

u32 ShaderCodeSize(std::span<const u8> binary) {
    const auto sizes = ReadFooter(binary);
    return sizes ? Common::AlignDown(sizes->code, 4) : static_cast<u32>(binary.size());
}

u64 ShaderProgramHash(std::span<const u8> binary) {
    return XXH3_64bits(binary.data(), ShaderProgramSize(binary));
}

std::string ShaderTypeName(u8 type) {
    switch (static_cast<ShaderType>(type)) {
    case ShaderType::Cs:
        return "cs";
    case ShaderType::Ps:
        return "ps";
    case ShaderType::Gs:
        return "gs";
    case ShaderType::Hs:
        return "hs";
    case ShaderType::GsFront:
        return "gs_front";
    case ShaderType::HsFront:
        return "hs_front";
    case ShaderType::GsBack:
        return "gs_back";
    case ShaderType::HsBack:
        return "hs_back";
    case ShaderType::Fs:
        return "fs";
    }
    return fmt::format("type{}", type);
}

std::filesystem::path ShaderDumpDir(std::string_view title_id) {
    const auto dumps = Common::FS::GetUserPath(Common::FS::PathType::ShaderDir) / "dumps";
    return title_id.empty() ? dumps : dumps / title_id;
}

std::string ShaderName(u8 type, u64 hash) {
    return fmt::format("{}_{:#018x}", ShaderTypeName(type), hash);
}

std::string DescribeShader(const Shader& h) {
    std::string out;
    auto it = std::back_inserter(out);
    fmt::format_to(it, "type: {} ({})\n", ShaderTypeName(h.type), h.type);
    fmt::format_to(it, "code: {:#x}\n", reinterpret_cast<u64>(h.code));
    fmt::format_to(it, "header size: {:#x}\nshader size: {:#x}\n", h.header_size, h.shader_size);
    fmt::format_to(it, "embedded constant buffer: {} dqwords\n",
                   h.embedded_constant_buffer_size_dqw);
    fmt::format_to(it, "target: {:#x}\nscratch: {} dwords per thread\n", h.target,
                   h.scratch_size_dw_per_thread);
    AppendRegisters(out, "cx", h.cx_registers, h.num_cx_registers);
    AppendRegisters(out, "sh", h.sh_registers, h.num_sh_registers);
    if (const auto* s = h.specials; s != nullptr) {
        fmt::format_to(it, "specials:\n");
        fmt::format_to(it, "  ge_cntl:              offset = {:#06x}, value = {:#010x}\n",
                       s->ge_cntl.offset, s->ge_cntl.value);
        fmt::format_to(it, "  vgt_shader_stages_en: offset = {:#06x}, value = {:#010x}\n",
                       s->vgt_shader_stages_en.offset, s->vgt_shader_stages_en.value);
        fmt::format_to(it, "  vgt_gs_out_prim_type: offset = {:#06x}, value = {:#010x}\n",
                       s->vgt_gs_out_prim_type.offset, s->vgt_gs_out_prim_type.value);
        fmt::format_to(it, "  ge_user_vgpr_en:      offset = {:#06x}, value = {:#010x}\n",
                       s->ge_user_vgpr_en.offset, s->ge_user_vgpr_en.value);
        fmt::format_to(it, "  dispatch_modifier: {:#010x}\n", s->dispatch_modifier);
        fmt::format_to(it, "  user data: {} to {}\n", s->user_data_start, s->user_data_end);
        fmt::format_to(it, "  draw_modifier: {:#010x} {:#010x}\n", s->draw_modifier[0],
                       s->draw_modifier[1]);
    } else {
        fmt::format_to(it, "specials: none\n");
    }
    if (const auto* u = h.user_data; u != nullptr) {
        fmt::format_to(it, "user data: eud {} dwords, srt {} dwords\n", u->eud_size_dw,
                       u->srt_size_dw);
        fmt::format_to(it, "  direct resources: {}\n", u->direct_resource_count);
        for (u32 i = 0; u->direct_resource_offset != nullptr && i < u->direct_resource_count; i++) {
            fmt::format_to(it, "    [{}] {:#06x}\n", i, u->direct_resource_offset[i]);
        }
        for (u32 table = 0; table < 4; table++) {
            const auto count = u->sharp_resource_count[table];
            fmt::format_to(it, "  sharp resources [{}]: {}\n", table, count);
            for (u32 i = 0; u->sharp_resource_offset[table] != nullptr && i < count; i++) {
                fmt::format_to(it, "    [{}] {:#06x}\n", i, u->sharp_resource_offset[table][i]);
            }
        }
    } else {
        fmt::format_to(it, "user data: none\n");
    }
    AppendSemantics(out, "input", h.input_semantics, h.num_input_semantics);
    AppendSemantics(out, "output", h.output_semantics, h.num_output_semantics);
    return out;
}

// The user data a direct resource is in, from the shader's header: 0xFFFF when it has none.
static s8 DirectResourceUserData(const Shader& shader, u32 type) {
    const auto* user_data = shader.user_data;
    if (user_data == nullptr || type >= user_data->direct_resource_count ||
        user_data->direct_resource_offset == nullptr) {
        return -1;
    }
    const u16 offset = user_data->direct_resource_offset[type];
    return offset < 32 ? static_cast<s8>(offset) : s8{-1};
}

// The program goes to the shader map, as the PS5 keeps it, with the tables a
// vertex shader fetches its attributes from: the direct resources 8 and 10.
static void AddToShaderMap(const Shader& shader) {
    const auto address = reinterpret_cast<u64>(shader.code);
    const std::span binary{reinterpret_cast<const u8*>(address), shader.shader_size};
    constexpr u32 PtrVertexBufferTable = 8;
    constexpr u32 PtrVertexAttribDescTable = 10;
    AmdGpu::ShaderMapEntry entry{
        .code_size_bytes = ShaderCodeSize(binary),
        .hash = ShaderProgramHash(binary),
        .attrib_table_ud = DirectResourceUserData(shader, PtrVertexAttribDescTable),
        .buffer_table_ud = DirectResourceUserData(shader, PtrVertexBufferTable),
    };
    if (shader.input_semantics != nullptr) {
        entry.input_semantics = {reinterpret_cast<const u32*>(shader.input_semantics),
                                 shader.num_input_semantics};
    }
    AmdGpu::ShaderMapAdd(address, entry);
}

void OnShaderCreated(const Shader& shader) {
    if (shader.code != nullptr && shader.shader_size != 0 && shader.shader_size % 4 == 0) {
        AddToShaderMap(shader);
    }
    const bool dump = EmulatorSettings.IsDumpShaders();
    const bool collect = EmulatorSettings.IsShaderCollect();
    if (!dump && !collect) {
        return;
    }
    const auto address = reinterpret_cast<u64>(shader.code);
    if (shader.shader_size == 0 || shader.shader_size % 4 != 0) {
        LOG_WARNING(Lib_Agc, "The shader at {:#x} has a size of {:#x}: not dumped", address,
                    shader.shader_size);
        return;
    }
    const std::span binary{reinterpret_cast<const u8*>(address), shader.shader_size};
    const auto name = ShaderName(shader.type, ShaderProgramHash(binary));
    const auto header = DescribeShader(shader);
    if (dump) {
        LOG_INFO(Lib_Agc, "Dumping shader {}", name);
        DumpShader(binary, name, "bin");
        DumpShader(std::span{reinterpret_cast<const u8*>(header.data()), header.size()}, name,
                   "txt");
    }
    if (collect) {
        std::vector<u32> isa(ShaderProgramSize(binary) / sizeof(u32));
        std::memcpy(isa.data(), binary.data(), isa.size() * sizeof(u32));
        DebugState.CollectShader({
            .name = name,
            .address = address,
            .size = shader.shader_size,
            .header = header,
            .isa = std::move(isa),
        });
    }
}

} // namespace Libraries::Agc
