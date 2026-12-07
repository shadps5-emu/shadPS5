// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  AgcInit, AgcGetRegisterDefaults2 and AgcGetRegisterDefaults2Internal, with the
//               register defaults for versions 0 to 13. The rest of libSceAgc is
//               stubbed.
//   2026-12-07  AgcCreateShader, without the renderer's shader registry and the dump. Bad
//               arguments and headers are errors; the header is checked before its pointers are
//               changed.

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>
#include <fmt/format.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/libs.h"

namespace Libraries::Agc {

namespace {

// The defaults as they're stored: each table's registers, and the indices of those its pointer
// table points to.
struct CompactRegisterDefaults {
    ShaderRegister* tbl0_regs;
    u32 tbl0_register_count;
    const u16* tbl0_pointer_offsets;
    u32 tbl0_pointer_count;
    ShaderRegister* tbl1_regs;
    u32 tbl1_register_count;
    const u16* tbl1_pointer_offsets;
    u32 tbl1_pointer_count;
    ShaderRegister* tbl2_regs;
    u32 tbl2_register_count;
    const u16* tbl2_pointer_offsets;
    u32 tbl2_pointer_count;
    ShaderRegister* tbl3_regs;
    u32 tbl3_register_count;
    const u16* tbl3_pointer_offsets;
    u32 tbl3_pointer_count;
    u32* types;
    u32 count;
};

#include "core/libraries/agc/agc_register_defaults.inc"

constexpr u32 MaxVersion = 13;

struct Storage {
    RegisterDefaults defaults{};
    std::vector<ShaderRegister*> tables[4];
    bool initialized = false;
};

std::mutex g_defaults_mutex;
std::array<Storage, MaxVersion + 1> g_public_defaults;
std::array<Storage, MaxVersion + 1> g_internal_defaults;

ShaderRegister** PointerTable(std::vector<ShaderRegister*>* table, ShaderRegister* regs,
                              u32 register_count, const u16* offsets, u32 pointer_count) {
    table->clear();
    if (pointer_count == 0) {
        return nullptr;
    }
    table->resize(pointer_count);
    for (u32 i = 0; i < pointer_count; i++) {
        ASSERT_MSG(offsets[i] < register_count, "Register default {} is past its table", i);
        (*table)[i] = regs + offsets[i];
    }
    return table->data();
}

RegisterDefaults* Defaults(CompactRegisterDefaults* const* by_version,
                           std::array<Storage, MaxVersion + 1>& storages, u32 version) {
    if (version > MaxVersion) {
        LOG_WARNING(Lib_Agc, "Register defaults version {} is past {}: using {}", version,
                    MaxVersion, MaxVersion);
        version = MaxVersion;
    }
    const CompactRegisterDefaults& compact = *by_version[version];
    Storage& storage = storages[version];
    std::scoped_lock lock{g_defaults_mutex};
    if (!storage.initialized) {
        auto& d = storage.defaults;
        d.tbl0 = PointerTable(&storage.tables[0], compact.tbl0_regs, compact.tbl0_register_count,
                              compact.tbl0_pointer_offsets, compact.tbl0_pointer_count);
        d.tbl1 = PointerTable(&storage.tables[1], compact.tbl1_regs, compact.tbl1_register_count,
                              compact.tbl1_pointer_offsets, compact.tbl1_pointer_count);
        d.tbl2 = PointerTable(&storage.tables[2], compact.tbl2_regs, compact.tbl2_register_count,
                              compact.tbl2_pointer_offsets, compact.tbl2_pointer_count);
        d.tbl3 = PointerTable(&storage.tables[3], compact.tbl3_regs, compact.tbl3_register_count,
                              compact.tbl3_pointer_offsets, compact.tbl3_pointer_count);
        d.tbl0_register_count = compact.tbl0_register_count;
        d.tbl1_register_count = compact.tbl1_register_count;
        d.tbl2_register_count = compact.tbl2_register_count;
        d.tbl3_register_count = compact.tbl3_register_count;
        d.types = compact.types;
        d.count = compact.count;
        storage.initialized = true;
    }
    return &storage.defaults;
}

// A header's pointers are offsets from where they're stored; null stays null.
template <typename T>
void Relocate(T*& field) {
    if (field != nullptr) {
        field = reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(field) +
                                     reinterpret_cast<uintptr_t>(&field));
    }
}

bool ProgramAddressRegister(u8 type, u32* lo_offset) {
    switch (static_cast<ShaderType>(type)) {
    case ShaderType::Cs:
        *lo_offset = COMPUTE_PGM_LO;
        return true;
    case ShaderType::Ps:
        *lo_offset = SPI_SHADER_PGM_LO_PS;
        return true;
    case ShaderType::Gs:
        *lo_offset = SPI_SHADER_PGM_LO_ES;
        return true;
    case ShaderType::Hs:
        *lo_offset = SPI_SHADER_PGM_LO_LS;
        return true;
    case ShaderType::GsBack:
        *lo_offset = SPI_SHADER_PGM_LO_GS;
        return true;
    case ShaderType::HsBack:
        *lo_offset = SPI_SHADER_PGM_LO_HS;
        return true;
    case ShaderType::GsFront:
    case ShaderType::HsFront:
    case ShaderType::Fs:
        return false;
    }
    return false;
}

// Adds the code's address to the program address in the registers: bits 8 to 39 in the low
// register, 40 to 47 in the high one's low byte.
s32 PatchProgramAddress(ShaderRegister* regs, u32 num_regs, u8 type, u64 base) {
    u32 lo_offset = 0;
    if (!ProgramAddressRegister(type, &lo_offset)) {
        return PROSPERO_OK;
    }
    if (regs == nullptr || num_regs == 0) {
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    for (u32 lo = 0; lo < num_regs; lo++) {
        if (regs[lo].offset != lo_offset) {
            continue;
        }
        const u32 hi = lo + 1;
        if (hi >= num_regs || regs[hi].offset != lo_offset + 1) {
            return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
        }
        const u64 shader_offset = (static_cast<u64>(regs[lo].value) << 8) |
                                  ((static_cast<u64>(regs[hi].value) & 0xFF) << 40);
        const u64 address = base + shader_offset;
        regs[lo].value = static_cast<u32>((address >> 8) & 0xFFFFFFFF);
        regs[hi].value = (regs[hi].value & 0xFFFFFF00) | static_cast<u32>((address >> 40) & 0xFF);
        return PROSPERO_OK;
    }
    return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
}

} // namespace

s32 PS5_SYSV_ABI sceAgcCreateShader(Shader** dst, void* header, const volatile void* code) {
    LOG_INFO(Lib_Agc, "header = {}, code = {}", fmt::ptr(header),
             fmt::ptr(const_cast<const void*>(code)));
    if (dst == nullptr || header == nullptr || code == nullptr) {
        LOG_ERROR(Lib_Agc, "A null argument: dst = {}, header = {}, code = {}", fmt::ptr(dst),
                  fmt::ptr(header), fmt::ptr(const_cast<const void*>(code)));
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    auto* h = static_cast<Shader*>(header);
    if (h->file_header != ShaderFileHeader || h->version != ShaderVersion) {
        LOG_ERROR(Lib_Agc, "Not a shader header: {:#x}, version {:#x}", h->file_header, h->version);
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    const auto base = reinterpret_cast<u64>(code);
    // The program address holds bits 8 to 47.
    if ((base & 0xFFFF0000000000FFull) != 0) {
        LOG_ERROR(Lib_Agc, "The code at {:#x} can't be a program address", base);
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }

    Relocate(h->cx_registers);
    Relocate(h->sh_registers);
    Relocate(h->user_data);
    Relocate(h->specials);
    Relocate(h->input_semantics);
    Relocate(h->output_semantics);
    if (h->user_data != nullptr) {
        Relocate(h->user_data->direct_resource_offset);
        for (auto& offset : h->user_data->sharp_resource_offset) {
            Relocate(offset);
        }
    }
    h->code = code;

    // TODO: the renderer's shader registry.
    const s32 result = PatchProgramAddress(h->sh_registers, h->num_sh_registers, h->type, base);
    if (result != PROSPERO_OK) {
        LOG_ERROR(Lib_Agc, "Shader type {} has no program address register", h->type);
        return result;
    }
    *dst = h;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcInit(void* state, u32 version) {
    LOG_INFO(Lib_Agc, "state = {}, version = {}", fmt::ptr(state), version);
    if (version > MaxVersion) {
        LOG_WARNING(Lib_Agc, "Version {} is past {}", version, MaxVersion);
    }
    return PROSPERO_OK;
}

RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2(u32 version) {
    LOG_INFO(Lib_Agc, "version = {}", version);
    return Defaults(g_agc_public_reg_defaults_by_version, g_public_defaults, version);
}

RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2Internal(u32 version) {
    LOG_INFO(Lib_Agc, "version = {}", version);
    return Defaults(g_agc_internal_reg_defaults_by_version, g_internal_defaults, version);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("23LRUSvYu1M", "libSceAgc", 1, "libSceAgc", sceAgcInit);
    LIB_FUNCTION("2JtWUUiYBXs", "libSceAgc", 1, "libSceAgc", sceAgcGetRegisterDefaults2);
    LIB_FUNCTION("wRbq6ZjNop4", "libSceAgc", 1, "libSceAgc", sceAgcGetRegisterDefaults2Internal);
    LIB_FUNCTION("f3dg2CSgRKY", "libSceAgc", 1, "libSceAgc", sceAgcCreateShader);
}

} // namespace Libraries::Agc
