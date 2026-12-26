// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  libSceAjm's batches: the jobs that a game puts in one's buffer, in the PS4's
//   format,
//               which shadPS4 has. The PS5's has the same sizes.

#pragma once

#include <optional>
#include <span>
#include <vector>

#include "common/types.h"
#include "core/libraries/ajm/ajm.h"

namespace Libraries::Ajm {

// The instance of jobs that ask how busy the decoder is.
constexpr u32 StatisticsInstance = 0x80000;

// In a job's flags.
constexpr u64 ControlCodecParameters = 1ull << 3;
constexpr u64 RunCodecInfo = 1ull << 11;
constexpr u64 RunMultipleFrames = 1ull << 12;
constexpr u64 ControlReset = 1ull << 13;
constexpr u64 ControlInitialize = 1ull << 14;
constexpr u64 ControlResample = 1ull << 15;
constexpr u64 SidebandGapless = 1ull << 45;
constexpr u64 SidebandFormat = 1ull << 46;
constexpr u64 SidebandStream = 1ull << 47;

struct Job {
    const void* address{};
    const void* return_address{};
    u32 instance{};
    u64 flags{};
    std::span<const u8> sideband_input;
    std::span<u8> sideband_output;
    std::vector<std::span<const u8>> inputs;
    std::vector<std::span<u8>> outputs;
    std::vector<u8> copy; // what the inputs are in after CopyInputs

    // Copies the inputs, which become one.
    void CopyInputs();
};

// The bytes that a job takes in a batch.
u64 ControlJobSize(const void* return_address);
u64 RunJobSize(u64 num_buffers, const void* return_address);

// Each writes a job and returns where the next one goes.
u8* WriteControlJob(u8* buffer, u32 instance, u64 flags, AjmBuffer sideband_input,
                    AjmBuffer sideband_output, const void* return_address);
u8* WriteRunJob(u8* buffer, u32 instance, u64 flags, std::span<const AjmBuffer> inputs,
                std::span<const AjmBuffer> outputs, AjmBuffer sideband_output,
                const void* return_address);
u8* WriteInlineBuffer(u8* buffer, std::span<const u8> data, const void** out_address);

// Nothing if it's malformed.
std::optional<std::vector<Job>> ReadBatch(std::span<const u8> batch);

} // namespace Libraries::Ajm
