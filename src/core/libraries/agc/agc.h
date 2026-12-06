// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  libSceAgc's initialisation and register defaults.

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

// A guessed name: the NID's isn't known.
s32 PS5_SYSV_ABI sceAgcInit(void* state, u32 version);
RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2(u32 version);
RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2Internal(u32 version);

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Agc
