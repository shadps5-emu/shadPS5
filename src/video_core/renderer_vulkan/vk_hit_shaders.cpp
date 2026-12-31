// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-31  The tables a ray tracing shader calls the shaders of what its rays hit from.

#include <algorithm>
#include <bit>
#include <cstring>
#include <string>

#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>
#include <xxhash.h>

#include "common/hash.h"
#include "common/logging/log.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/shader_map.h"
#include "video_core/renderer_vulkan/vk_hit_shaders.h"

namespace Vulkan {

namespace {

using Shader::Gcn::HitDescriptor;
using Tables = std::array<AmdGpu::Buffer, HitTables::Count>;

// More than a table has.
constexpr u32 MaxRecords = 1 << 16;

template <typename T>
T Read(VAddr address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return value;
}

u32 NumRecords(const AmdGpu::Buffer& table) {
    const u64 size = u64{table.num_records} * (table.stride != 0 ? table.stride : 1);
    return static_cast<u32>(std::min<u64>(size / sizeof(HitRecord), MaxRecords));
}

void ReadParams(HitTables& tables, const Shader::Gcn::HitShaderInfo& info, VAddr params) {
    for (const auto& descriptor : info.descriptors) {
        const VAddr address = params + descriptor.offset;
        switch (descriptor.kind) {
        case HitDescriptor::Kind::Image: {
            tables.num_images++;
            const auto words = Read<std::array<u32, 8>>(address);
            if (Read<AmdGpu::Image>(address)) {
                tables.images[words]++;
            } else {
                tables.num_null_images++;
            }
            break;
        }
        case HitDescriptor::Kind::Sampler:
            tables.samplers[Read<std::array<u32, 4>>(address)]++;
            break;
        case HitDescriptor::Kind::Buffer:
            if (descriptor.is_formatted) {
                const auto buffer = Read<AmdGpu::Buffer>(address);
                const u32 swizzle = buffer.dst_sel_x | (buffer.dst_sel_y << 3) |
                                    (buffer.dst_sel_z << 6) | (buffer.dst_sel_w << 9);
                tables.buffer_formats[{buffer.format, swizzle, static_cast<u32>(buffer.stride)}]++;
            }
            break;
        case HitDescriptor::Kind::ConstantBuffer:
            break;
        }
    }
}

} // namespace

HitTables ReadHitTables(VAddr address, const IsReadable& is_readable) {
    HitTables tables;
    if (!is_readable(address, sizeof(Tables))) {
        tables.num_unreadable++;
        return tables;
    }
    const auto sharps = Read<Tables>(address);
    for (u32 table = 0; table < HitTables::Count; table++) {
        const u32 num_records = NumRecords(sharps[table]);
        const VAddr base = sharps[table].base_address;
        if (num_records == 0) {
            continue;
        }
        if (!is_readable(base, num_records * sizeof(HitRecord))) {
            tables.num_unreadable++;
            continue;
        }
        tables.num_records[table] = num_records;
        for (u32 i = 0; i < num_records; i++) {
            const auto record = Read<HitRecord>(base + i * sizeof(HitRecord));
            if (record.code == 0) {
                tables.num_empty++;
                continue;
            }
            const auto entry = AmdGpu::ShaderMapFind(record.code);
            if (!entry) {
                tables.unknown_programs[record.code]++;
                continue;
            }
            const auto [it, is_new] = tables.programs.try_emplace(entry->hash);
            auto& program = it->second;
            if (is_new) {
                program.info =
                    Shader::Gcn::ScanHitShader({reinterpret_cast<const u32*>(record.code),
                                                entry->code_size_bytes / sizeof(u32)});
            }
            program.num_records[table]++;
            if (program.info.num_params_bytes == 0) {
                continue;
            }
            if (is_readable(record.params, program.info.num_params_bytes)) {
                ReadParams(tables, program.info, record.params);
            } else {
                tables.num_unreadable++;
            }
        }
    }
    return tables;
}

void HitTableLog::Update(u64 pgm_hash, std::span<const u32> user_data,
                         const IsReadable& is_readable) {
    constexpr u32 MaxLogs = 16;
    constexpr u32 Interval = 64;
    if (num_logs == MaxLogs || user_data.size() < 2 || num_dispatches++ % Interval != 0) {
        return;
    }
    const VAddr address = (user_data[0] | (u64{user_data[1]} << 32)) & 0xFFFFFFFFFFFFULL;
    u64 hash = pgm_hash;
    if (is_readable(address, sizeof(Tables))) {
        for (const auto& table : Read<Tables>(address)) {
            const u64 size = NumRecords(table) * sizeof(HitRecord);
            if (size != 0 && is_readable(table.base_address, size)) {
                hash = HashCombine(
                    hash,
                    XXH3_64bits(reinterpret_cast<const void*>(u64{table.base_address}), size));
            }
        }
    }
    if (hash == last_hash) {
        return;
    }
    last_hash = hash;

    const auto tables = ReadHitTables(address, is_readable);
    // The parameters are often somewhere else in the next frame, with the same shaders.
    u64 contents = pgm_hash;
    for (const u32 num_records : tables.num_records) {
        contents = HashCombine(contents, u64{num_records});
    }
    for (const auto& [program_hash, program] : tables.programs) {
        contents = HashCombine(contents, program_hash);
    }
    if (contents == last_contents) {
        return;
    }
    last_contents = contents;
    num_logs++;

    u64 num_instructions = 0;
    for (const auto& [program_hash, program] : tables.programs) {
        num_instructions += program.info.num_instructions;
    }
    LOG_INFO(Render_Vulkan,
             "Ray shader {:#x}'s tables, after {} dispatches: {} materials, {} hit groups and {} "
             "misses, {} of them empty, call {} shaders of {} instructions; {} unknown shaders, {} "
             "tables or parameters that can't be read",
             pgm_hash, num_dispatches, tables.num_records[HitTables::Materials],
             tables.num_records[HitTables::HitGroups], tables.num_records[HitTables::Misses],
             tables.num_empty, tables.programs.size(), num_instructions,
             tables.unknown_programs.size(), tables.num_unreadable);
    std::map<std::string, u32> image_formats;
    for (const auto& [words, count] : tables.images) {
        const auto image = std::bit_cast<AmdGpu::Image>(words);
        image_formats[fmt::format("{} {} {}", magic_enum::enum_name(image.GetViewType(true)),
                                  magic_enum::enum_name(image.GetDataFmt()),
                                  magic_enum::enum_name(image.GetNumberFmt()))]++;
    }
    LOG_INFO(Render_Vulkan,
             "Their parameters have {} textures, {} of them null: {} different ones "
             "and {} samplers",
             tables.num_images, tables.num_null_images, tables.images.size(),
             tables.samplers.size());
    for (const auto& [format, count] : image_formats) {
        LOG_INFO(Render_Vulkan, "  {} textures: {}", count, format);
    }
    for (const auto& [format, count] : tables.buffer_formats) {
        const auto gfx10 = AmdGpu::Gfx10Format(format[0]);
        LOG_INFO(Render_Vulkan, "  {} buffers: {} {}, swizzle {:#o}, stride {}", count,
                 magic_enum::enum_name(gfx10.data_format), magic_enum::enum_name(gfx10.num_format),
                 format[1], format[2]);
    }
    for (const auto& [code, count] : tables.unknown_programs) {
        LOG_WARNING(Render_Vulkan, "  {} records call {:#x}, which is no shader the game made",
                    count, code);
    }
    for (const auto& [program_hash, program] : tables.programs) {
        if (!seen_programs.try_emplace(program_hash).second) {
            continue;
        }
        using Kind = HitDescriptor::Kind;
        const auto& info = program.info;
        LOG_INFO(Render_Vulkan,
                 "  Hit shader {:#x}: {} material, {} hit group and {} miss records, {} "
                 "instructions, {} textures, {} samplers, {} unknown descriptors",
                 program_hash, program.num_records[HitTables::Materials],
                 program.num_records[HitTables::HitGroups], program.num_records[HitTables::Misses],
                 info.num_instructions, info.Count(Kind::Image), info.Count(Kind::Sampler),
                 info.num_unknown);
    }
}

} // namespace Vulkan
