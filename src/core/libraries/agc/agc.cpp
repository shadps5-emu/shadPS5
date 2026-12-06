// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  AgcInit, AgcGetRegisterDefaults2 and AgcGetRegisterDefaults2Internal, with the
//               register defaults for versions 0 to 13. The rest of libSceAgc is
//               stubbed.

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

} // namespace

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
}

} // namespace Libraries::Agc
