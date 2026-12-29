// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project. The walker uses PS5_SYSV_ABI.
//   2026-12-18  The flattened buffer starts with the PS5's 32 user data.
//   2026-12-26  SharpProgram, for the sharps a shader puts together itself.

#pragma once

#include <array>
#include <span>
#include <vector>
#include <boost/container/set.hpp>
#include <boost/container/small_vector.hpp>
#include "common/types.h"
#include "shader_recompiler/ir/opcodes.h"

namespace Serialization {
struct Archive;
}

namespace Shader {

using PFN_SrtWalker = void PS5_SYSV_ABI (*)(const u32* /*user_data*/, u32* /*flat_dst*/,
                                            u64 /*unused*/, u64 /*unused*/,
                                            const u8* /*null_memory*/);
PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size);
void RunSrtWalker(PFN_SrtWalker walker, const u32* user_data, u32* flat_dst);

// What a shader does to user data and constants to make a sharp's dwords of them. It's done again
// for each draw once those are in the flattened buffer, and the results follow them there.
struct SharpProgram {
    // A value, from the ones before it. Two dwords are one value, the first in its low half.
    struct Value {
        IR::Opcode opcode{}; // Void for a constant, and GetUserData for a dword of the buffer
        std::array<u16, 4> args{};
        u64 constant{}; // or the dword's place

        bool operator==(const Value&) const = default;
    };
    struct Result {
        u16 value;
        u16 location;
    };

    std::vector<Value> values;
    std::vector<Result> results;

    static bool IsSupported(IR::Opcode opcode);
    void Run(std::span<u32> flatbuf) const;
};

struct PersistentSrtInfo {
    // Special case when fetch shader uses step rates.
    struct SrtSharpReservation {
        u32 sgpr_base;
        u32 dword_offset;
        u32 num_dwords;
    };

    PFN_SrtWalker walker_func{};
    size_t walker_func_size{};
    u32 flattened_bufsize_dw = 32; // NumUserDataRegs
    SharpProgram sharp_program;

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};

} // namespace Shader
