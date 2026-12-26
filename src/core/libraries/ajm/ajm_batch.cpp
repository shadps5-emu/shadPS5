// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  libSceAjm's batches: the jobs that a game puts in one's buffer, in the PS4's
//   format,
//               which shadPS4 has. The PS5's has the same sizes.

#include <cstring>

#include "common/alignment.h"
#include "common/logging/log.h"
#include "core/libraries/ajm/ajm_batch.h"

namespace Libraries::Ajm {

namespace {

enum class ChunkType : u32 {
    Job = 0,
    InputRun = 1,
    InputControl = 2,
    ControlFlags = 3,
    RunFlags = 4,
    ReturnAddress = 6,
    Inline = 7,
    OutputRun = 17,
    OutputControl = 18,
};

// The start of every chunk: 6 bits of its type and 20 of a value, and a job's size, a buffer's size
// or the low half of flags. A buffer's address follows.
struct Chunk {
    u32 header;
    u32 low;

    ChunkType Type() const {
        return static_cast<ChunkType>(header & 0x3F);
    }
    u32 Value() const {
        return header >> 6 & 0xFFFFF;
    }
};
static_assert(sizeof(Chunk) == 8);

constexpr u64 BufferChunkSize = sizeof(Chunk) + sizeof(u64);

constexpr u64 ControlFlagsMask = 0x0000'6000'0000'E7FF;
constexpr u64 StatisticsFlagsMask = 0x0000'0000'C001'8007;
constexpr u64 RunFlagsMask = 0x0000'E000'0000'1FFF;

class Writer {
public:
    Writer(u8* buffer, u32 instance) : start{buffer}, current{buffer + sizeof(Chunk)} {
        job.header = Header(ChunkType::Job, instance);
    }

    void Buffer(ChunkType type, u64 size, const void* address) {
        Put(Chunk{.header = Header(type, 0), .low = static_cast<u32>(size)});
        Put(address);
    }
    void Flags(ChunkType type, u64 flags) {
        Put(Chunk{.header = Header(type, static_cast<u32>(flags >> 32)),
                  .low = static_cast<u32>(flags)});
    }
    void ReturnAddress(const void* address) {
        if (address != nullptr) {
            Buffer(ChunkType::ReturnAddress, 0, address);
        }
    }
    u8* Finish() {
        job.low = static_cast<u32>(current - start - sizeof(Chunk));
        std::memcpy(start, &job, sizeof(job));
        return current;
    }

private:
    static u32 Header(ChunkType type, u32 value) {
        return static_cast<u32>(type) | (value & 0xFFFFF) << 6;
    }
    template <typename T>
    void Put(const T& part) {
        std::memcpy(current, &part, sizeof(T));
        current += sizeof(T);
    }

    Chunk job{};
    u8* start;
    u8* current;
};

template <typename T>
bool Take(std::span<const u8>& data, T& out) {
    if (data.size() < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, data.data(), sizeof(T));
    data = data.subspan(sizeof(T));
    return true;
}

bool ReadJob(std::span<const u8> data, Job& job) {
    bool has_flags = false;
    while (!data.empty()) {
        Chunk chunk;
        if (!Take(data, chunk)) {
            return false;
        }
        if (chunk.Type() == ChunkType::ControlFlags || chunk.Type() == ChunkType::RunFlags) {
            job.flags = u64{chunk.Value()} << 32 | chunk.low;
            has_flags = true;
            continue;
        }
        u8* address;
        if (!Take(data, address)) {
            return false;
        }
        const std::span buffer{address, address != nullptr ? chunk.low : 0};
        switch (chunk.Type()) {
        case ChunkType::InputRun:
            job.inputs.emplace_back(buffer);
            break;
        case ChunkType::OutputRun:
            job.outputs.emplace_back(buffer);
            break;
        case ChunkType::InputControl:
            job.sideband_input = buffer;
            break;
        case ChunkType::OutputControl:
            job.sideband_output = buffer;
            break;
        case ChunkType::ReturnAddress:
            job.return_address = address;
            break;
        default:
            LOG_ERROR(Lib_Ajm, "Unknown chunk {} in a job", chunk.header & 0x3F);
            return false;
        }
    }
    return has_flags;
}

} // namespace

void Job::CopyInputs() {
    copy.assign(sideband_input.begin(), sideband_input.end());
    for (const auto& input : inputs) {
        copy.insert(copy.end(), input.begin(), input.end());
    }
    const std::span<const u8> all{copy};
    const size_t sideband_size = sideband_input.size();
    sideband_input = all.first(sideband_size);
    if (!inputs.empty()) {
        inputs.assign(1, all.subspan(sideband_size));
    }
}

u64 ControlJobSize(const void* return_address) {
    return 2 * sizeof(Chunk) + (return_address != nullptr ? 3 : 2) * BufferChunkSize;
}

u64 RunJobSize(u64 num_buffers, const void* return_address) {
    return 2 * sizeof(Chunk) +
           (num_buffers + (return_address != nullptr ? 2 : 1)) * BufferChunkSize;
}

u8* WriteControlJob(u8* buffer, u32 instance, u64 flags, AjmBuffer sideband_input,
                    AjmBuffer sideband_output, const void* return_address) {
    Writer writer{buffer, instance};
    writer.ReturnAddress(return_address);
    writer.Buffer(ChunkType::InputControl, sideband_input.size, sideband_input.address);
    writer.Flags(ChunkType::ControlFlags,
                 flags & (instance == StatisticsInstance ? StatisticsFlagsMask : ControlFlagsMask));
    writer.Buffer(ChunkType::OutputControl, sideband_output.size, sideband_output.address);
    return writer.Finish();
}

u8* WriteRunJob(u8* buffer, u32 instance, u64 flags, std::span<const AjmBuffer> inputs,
                std::span<const AjmBuffer> outputs, AjmBuffer sideband_output,
                const void* return_address) {
    Writer writer{buffer, instance};
    writer.ReturnAddress(return_address);
    for (const auto& input : inputs) {
        writer.Buffer(ChunkType::InputRun, input.size, input.address);
    }
    writer.Flags(ChunkType::RunFlags, flags & RunFlagsMask);
    for (const auto& output : outputs) {
        writer.Buffer(ChunkType::OutputRun, output.size, output.address);
    }
    writer.Buffer(ChunkType::OutputControl, sideband_output.size, sideband_output.address);
    return writer.Finish();
}

u8* WriteInlineBuffer(u8* buffer, std::span<const u8> data, const void** out_address) {
    const u32 size = static_cast<u32>(Common::AlignUp(data.size(), size_t{8}));
    const Chunk chunk{.header = static_cast<u32>(ChunkType::Inline), .low = size};
    std::memcpy(buffer, &chunk, sizeof(chunk));
    buffer += sizeof(chunk);
    *out_address = buffer;
    if (!data.empty()) {
        std::memcpy(buffer, data.data(), data.size());
    }
    return buffer + size;
}

std::optional<std::vector<Job>> ReadBatch(std::span<const u8> batch) {
    std::vector<Job> jobs;
    while (!batch.empty()) {
        const u8* const address = batch.data();
        Chunk chunk;
        if (!Take(batch, chunk) || chunk.low > batch.size()) {
            return std::nullopt;
        }
        const auto data = batch.first(chunk.low);
        batch = batch.subspan(chunk.low);
        if (chunk.Type() == ChunkType::Inline) {
            continue;
        }
        Job job{};
        job.address = address;
        job.instance = chunk.Value();
        if (chunk.Type() != ChunkType::Job || !ReadJob(data, job)) {
            return std::nullopt;
        }
        jobs.push_back(std::move(job));
    }
    return jobs;
}

} // namespace Libraries::Ajm
