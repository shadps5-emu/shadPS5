// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  A dummy, for libSceAudiodec.native as LLE: nothing is decoded.
//   2026-12-25  It decodes AAC, MP3 and ATRAC9. A batch's jobs are run by a thread of the
//   context's,
//               one after the other, as shadPS4's are. The functions that shadPS4 has, for games
//               that fill the batch's buffer by themselves.
//   2026-12-26  The functions with a job each, which are control and run jobs with their flags.
//   2026-12-26  A batch's inputs are copied when it starts, as shadPS4's are.
//   2026-12-26  sceAjmInitialize takes its flags, which Wwise gives it.

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/libraries/ajm/ajm.h"
#include "core/libraries/ajm/ajm_batch.h"
#include "core/libraries/ajm/ajm_codec.h"
#include "core/libraries/ajm/ajm_error.h"
#include "core/libraries/ajm/ajm_instance.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"

namespace Libraries::Ajm {

namespace {

// An instance's number has its codec above, which sceAjmInstanceCodecType takes from it.
constexpr u32 CodecShift = 14;
constexpr u32 CodecMask = 0x1F;
constexpr u32 NumberMask = (1u << CodecShift) - 1;

constexpr u32 NumCodecs = 25;
constexpr u32 WaitInfinite = 0xFFFFFFFF;

bool IsSupported(u32 codec_type) {
    return codec_type <= static_cast<u32>(AjmCodecType::M4aacDec) ||
           codec_type == static_cast<u32>(AjmCodecType::OpusDec);
}

class Context {
public:
    s32 RegisterCodec(u32 type) {
        if (type >= NumCodecs) {
            return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
        }
        if (!IsSupported(type)) {
            LOG_ERROR(Lib_Ajm, "Unsupported codec {}", type);
            return PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED;
        }
        std::scoped_lock lock{mutex};
        return std::exchange(is_registered[type], true)
                   ? PROSPERO_AJM_ERROR_CODEC_ALREADY_REGISTERED
                   : PROSPERO_OK;
    }

    s32 UnregisterCodec(u32 type) {
        if (type >= NumCodecs) {
            return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
        }
        std::scoped_lock lock{mutex};
        return std::exchange(is_registered[type], false) ? PROSPERO_OK
                                                         : PROSPERO_AJM_ERROR_CODEC_NOT_REGISTERED;
    }

    s32 CreateInstance(u32 type, u64 flags, u32& out) {
        if (type >= NumCodecs) {
            return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
        }
        if ((flags >> 7 & 7) > static_cast<u32>(AjmFormatEncoding::Float)) {
            return PROSPERO_AJM_ERROR_FLAG_NOT_SUPPORTED;
        }
        std::scoped_lock lock{mutex};
        if (!is_registered[type]) {
            return PROSPERO_AJM_ERROR_CODEC_NOT_REGISTERED;
        }
        if (instances.size() >= NumberMask) {
            return PROSPERO_AJM_ERROR_OUT_OF_RESOURCES;
        }
        auto instance = std::make_shared<Instance>(static_cast<AjmCodecType>(type), flags);
        if (!instance->HasCodec()) {
            return PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED;
        }
        do {
            next_instance = next_instance % NumberMask + 1;
        } while (instances.contains(next_instance));
        instances.emplace(next_instance, std::move(instance));
        out = type << CodecShift | next_instance;
        return PROSPERO_OK;
    }

    s32 DestroyInstance(u32 id) {
        // A batch that is run holds its own.
        std::scoped_lock lock{mutex};
        return instances.erase(id & NumberMask) != 0 ? PROSPERO_OK
                                                     : PROSPERO_AJM_ERROR_INVALID_INSTANCE;
    }

    s32 StartBatch(std::span<const u8> data, AjmBatchError* error, u32& out) {
        auto jobs = ReadBatch(data);
        if (!jobs) {
            LOG_ERROR(Lib_Ajm, "A batch of {:#x} bytes is malformed", data.size());
            if (error != nullptr) {
                *error = {.error_code = PROSPERO_AJM_ERROR_INVALID_OPCODE,
                          .job_addr = data.data(),
                          .cmd_offset = 0,
                          .job_ra = nullptr};
            }
            return PROSPERO_AJM_ERROR_MALFORMED_BATCH;
        }
        // FMOD starts its streams from a buffer on the stack, which it has left by the time that
        // the batch is run.
        for (auto& job : *jobs) {
            job.CopyInputs();
        }
        auto batch = std::make_shared<Batch>();
        std::scoped_lock lock{mutex};
        for (auto& job : *jobs) {
            std::shared_ptr<Instance> instance;
            if (job.instance != StatisticsInstance) {
                const auto it = instances.find(job.instance & NumberMask);
                if (it == instances.end()) {
                    LOG_ERROR(Lib_Ajm, "A job is of instance {:#x}, which isn't there",
                              job.instance);
                    if (error != nullptr) {
                        *error = {.error_code = PROSPERO_AJM_ERROR_INVALID_INSTANCE,
                                  .job_addr = job.address,
                                  .cmd_offset = 0,
                                  .job_ra = job.return_address};
                    }
                    return PROSPERO_AJM_ERROR_MALFORMED_BATCH;
                }
                instance = it->second;
            }
            batch->jobs.emplace_back(std::move(job), std::move(instance));
        }
        next_batch = next_batch == WaitInfinite - 1 ? 1 : next_batch + 1;
        out = next_batch;
        batches[out] = batch;
        queue.push_back(std::move(batch));
        if (!worker.joinable()) {
            worker = std::jthread{[this](std::stop_token stop) { Work(stop); }};
        }
        queued.notify_one();
        return PROSPERO_OK;
    }

    s32 WaitBatch(u32 id, u32 timeout) {
        std::unique_lock lock{mutex};
        const auto it = batches.find(id);
        if (it == batches.end()) {
            return PROSPERO_AJM_ERROR_INVALID_BATCH;
        }
        const auto batch = it->second;
        if (batch->has_waiter) {
            return PROSPERO_AJM_ERROR_BUSY;
        }
        batch->has_waiter = true;
        const auto is_done = [&batch] { return batch->is_done; };
        if (timeout == WaitInfinite) {
            finished.wait(lock, is_done);
        } else if (!finished.wait_for(lock, std::chrono::milliseconds{timeout}, is_done)) {
            batch->has_waiter = false;
            return PROSPERO_AJM_ERROR_IN_PROGRESS;
        }
        batches.erase(id);
        return batch->is_cancelled ? PROSPERO_AJM_ERROR_CANCELLED : PROSPERO_OK;
    }

    s32 CancelBatch(u32 id) {
        std::scoped_lock lock{mutex};
        const auto it = batches.find(id);
        if (it == batches.end()) {
            return PROSPERO_AJM_ERROR_INVALID_BATCH;
        }
        // One that is being run is finished.
        if (const auto queued_batch = std::ranges::find(queue, it->second);
            queued_batch != queue.end()) {
            it->second->is_cancelled = true;
            it->second->is_done = true;
            queue.erase(queued_batch);
            finished.notify_all();
        }
        return PROSPERO_OK;
    }

private:
    struct Batch {
        std::vector<std::pair<Job, std::shared_ptr<Instance>>> jobs;
        bool has_waiter{};
        bool is_cancelled{};
        bool is_done{};
    };

    void Work(std::stop_token stop) {
        Common::SetCurrentThreadName("Ajm");
        std::unique_lock lock{mutex};
        while (queued.wait(lock, stop, [this] { return !queue.empty(); })) {
            const auto batch = std::move(queue.front());
            queue.pop_front();
            lock.unlock();
            for (const auto& [job, instance] : batch->jobs) {
                if (instance) {
                    instance->Run(job);
                } else if (!job.sideband_output.empty()) {
                    // The decoder is never busy.
                    std::ranges::fill(job.sideband_output, u8{});
                }
            }
            batch->jobs.clear();
            lock.lock();
            batch->is_done = true;
            finished.notify_all();
        }
    }

    std::mutex mutex;
    std::condition_variable_any queued;
    std::condition_variable_any finished;
    std::array<bool, NumCodecs> is_registered{};
    std::unordered_map<u32, std::shared_ptr<Instance>> instances;
    std::unordered_map<u32, std::shared_ptr<Batch>> batches;
    std::deque<std::shared_ptr<Batch>> queue;
    u32 next_instance{};
    u32 next_batch{};
    std::jthread worker; // the last, to end first
};

std::mutex g_mutex;
std::unordered_map<u32, std::shared_ptr<Context>> g_contexts;
u32 g_next_context = 1;

std::shared_ptr<Context> FindContext(u32 id) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_contexts.find(id);
    return it != g_contexts.end() ? it->second : nullptr;
}

AjmBuffer Buffer(const void* address, u64 size) {
    return {.address = static_cast<u8*>(const_cast<void*>(address)), .size = size};
}

bool HasRoom(const AjmBatchInfo& info, u64 size) {
    return info.buffer != nullptr && info.offset <= info.size && info.size - info.offset >= size;
}

} // namespace

s32 PS5_SYSV_ABI sceAjmInitialize(s64 flags, u32* out_context) {
    // More memory for the instances, in even MiB, and whether the hardware reads the inputs and
    // writes the outputs in place. The instances here take the memory they need and write the
    // outputs in place, and a copied input decodes the same.
    constexpr s64 INSTANCE_MEMORY_MASK = 0x7f;
    constexpr s64 MAX_INSTANCE_MEMORY = 32;
    constexpr s64 INPUT_IN_PLACE = 1ll << 32;
    constexpr s64 OUTPUT_IN_PLACE = 1ll << 33;
    const s64 instance_memory = flags & INSTANCE_MEMORY_MASK;
    if (out_context == nullptr || instance_memory > MAX_INSTANCE_MEMORY ||
        instance_memory % 2 != 0 ||
        (flags & ~(INSTANCE_MEMORY_MASK | INPUT_IN_PLACE | OUTPUT_IN_PLACE)) != 0) {
        LOG_ERROR(Lib_Ajm, "Invalid flags {:#x} or context {}", flags,
                  static_cast<const void*>(out_context));
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    std::scoped_lock lock{g_mutex};
    *out_context = g_next_context++;
    g_contexts.emplace(*out_context, std::make_shared<Context>());
    LOG_INFO(Lib_Ajm, "flags = {:#x}, context = {}", flags, *out_context);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmFinalize(u32 context_id) {
    LOG_INFO(Lib_Ajm, "context = {}", context_id);
    std::shared_ptr<Context> context; // ends outside the lock, with its thread
    std::scoped_lock lock{g_mutex};
    const auto it = g_contexts.find(context_id);
    if (it == g_contexts.end()) {
        return PROSPERO_AJM_ERROR_INVALID_CONTEXT;
    }
    context = std::move(it->second);
    g_contexts.erase(it);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmModuleRegister(u32 context_id, u32 codec_type, s64 reserved) {
    LOG_INFO(Lib_Ajm, "context = {}, codec = {}", context_id, codec_type);
    if (reserved != 0) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const auto context = FindContext(context_id);
    return context ? context->RegisterCodec(codec_type) : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceAjmModuleUnregister(u32 context_id, u32 codec_type) {
    LOG_INFO(Lib_Ajm, "context = {}, codec = {}", context_id, codec_type);
    const auto context = FindContext(context_id);
    return context ? context->UnregisterCodec(codec_type) : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

// The decoder here reads any memory.
s32 PS5_SYSV_ABI sceAjmMemoryRegister(u32 context_id, void* address, u64 num_pages) {
    LOG_DEBUG(Lib_Ajm, "context = {}, address = {}, num_pages = {}", context_id, address,
              num_pages);
    return FindContext(context_id) ? PROSPERO_OK : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceAjmMemoryUnregister(u32 context_id, void* address) {
    LOG_DEBUG(Lib_Ajm, "context = {}, address = {}", context_id, address);
    return FindContext(context_id) ? PROSPERO_OK : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceAjmInstanceCreate(u32 context_id, u32 codec_type, u64 flags,
                                      u32* out_instance) {
    LOG_INFO(Lib_Ajm, "context = {}, codec = {}, flags = {:#x}", context_id, codec_type, flags);
    if (out_instance == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const auto context = FindContext(context_id);
    return context ? context->CreateInstance(codec_type, flags, *out_instance)
                   : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceAjmInstanceDestroy(u32 context_id, u32 instance) {
    LOG_INFO(Lib_Ajm, "context = {}, instance = {:#x}", context_id, instance);
    const auto context = FindContext(context_id);
    return context ? context->DestroyInstance(instance) : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

u32 PS5_SYSV_ABI sceAjmInstanceCodecType(u32 instance) {
    return instance >> CodecShift & CodecMask;
}

s32 PS5_SYSV_ABI sceAjmBatchInitialize(void* buffer, u64 size, AjmBatchInfo* info) {
    if (info == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    *info = {.buffer = buffer, .offset = 0, .size = size};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchJobControl(AjmBatchInfo* info, u32 instance, u64 flags,
                                       const void* sideband_input, u64 sideband_input_size,
                                       void* sideband_output, u64 sideband_output_size) {
    LOG_TRACE(Lib_Ajm, "instance = {:#x}, flags = {:#x}", instance, flags);
    if (info == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const u64 size = ControlJobSize(nullptr);
    if (!HasRoom(*info, size)) {
        return PROSPERO_AJM_ERROR_JOB_CREATION;
    }
    WriteControlJob(static_cast<u8*>(info->buffer) + info->offset, instance, flags,
                    Buffer(sideband_input, sideband_input_size),
                    Buffer(sideband_output, sideband_output_size), nullptr);
    info->offset += size;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchJobRun(AjmBatchInfo* info, u32 instance, u64 flags, const void* input,
                                   u64 input_size, void* output, u64 output_size,
                                   void* sideband_output, u64 sideband_output_size) {
    LOG_TRACE(Lib_Ajm, "instance = {:#x}, flags = {:#x}, input_size = {:#x}", instance, flags,
              input_size);
    if (info == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const u64 size = RunJobSize(2, nullptr);
    if (!HasRoom(*info, size)) {
        return PROSPERO_AJM_ERROR_JOB_CREATION;
    }
    const std::array inputs{Buffer(input, input_size)};
    const std::array outputs{Buffer(output, output_size)};
    WriteRunJob(static_cast<u8*>(info->buffer) + info->offset, instance, flags, inputs, outputs,
                Buffer(sideband_output, sideband_output_size), nullptr);
    info->offset += size;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchJobRunSplit(AjmBatchInfo* info, u32 instance, u64 flags,
                                        const AjmBuffer* inputs, u64 num_inputs,
                                        const AjmBuffer* outputs, u64 num_outputs,
                                        void* sideband_output, u64 sideband_output_size) {
    LOG_TRACE(Lib_Ajm, "instance = {:#x}, flags = {:#x}, num_inputs = {}, num_outputs = {}",
              instance, flags, num_inputs, num_outputs);
    if (info == nullptr || (inputs == nullptr && num_inputs != 0) ||
        (outputs == nullptr && num_outputs != 0)) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    // A buffer each needs at least a byte of the batch, so that the size can't overflow.
    if (num_inputs > info->size || num_outputs > info->size) {
        return PROSPERO_AJM_ERROR_JOB_CREATION;
    }
    const u64 size = RunJobSize(num_inputs + num_outputs, nullptr);
    if (!HasRoom(*info, size)) {
        return PROSPERO_AJM_ERROR_JOB_CREATION;
    }
    WriteRunJob(static_cast<u8*>(info->buffer) + info->offset, instance, flags,
                {inputs, num_inputs}, {outputs, num_outputs},
                Buffer(sideband_output, sideband_output_size), nullptr);
    info->offset += size;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchJobInitialize(AjmBatchInfo* info, u32 instance, const void* parameters,
                                          u64 parameters_size, AjmSidebandResult* result) {
    return sceAjmBatchJobControl(info, instance, ControlInitialize, parameters, parameters_size,
                                 result, sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobClearContext(AjmBatchInfo* info, u32 instance,
                                            AjmSidebandResult* result) {
    return sceAjmBatchJobControl(info, instance, ControlReset, nullptr, 0, result, sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobSetGaplessDecode(AjmBatchInfo* info, u32 instance,
                                                const AjmSidebandGaplessDecode* gapless, s32 reset,
                                                AjmSidebandResult* result) {
    return sceAjmBatchJobControl(info, instance, SidebandGapless | (reset != 0 ? ControlReset : 0),
                                 gapless, sizeof(*gapless), result, sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobDecode(AjmBatchInfo* info, u32 instance, const void* input,
                                      u64 input_size, void* output, u64 output_size,
                                      AjmDecodeResult* result) {
    return sceAjmBatchJobRun(info, instance, RunMultipleFrames | SidebandStream, input, input_size,
                             output, output_size, result, sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobDecodeSingle(AjmBatchInfo* info, u32 instance, const void* input,
                                            u64 input_size, void* output, u64 output_size,
                                            AjmDecodeSingleResult* result) {
    return sceAjmBatchJobRun(info, instance, SidebandStream, input, input_size, output, output_size,
                             result, sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobDecodeSplit(AjmBatchInfo* info, u32 instance,
                                           const AjmBuffer* inputs, u64 num_inputs,
                                           const AjmBuffer* outputs, u64 num_outputs,
                                           AjmDecodeResult* result) {
    return sceAjmBatchJobRunSplit(info, instance, RunMultipleFrames | SidebandStream, inputs,
                                  num_inputs, outputs, num_outputs, result, sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobGetInfo(AjmBatchInfo* info, u32 instance, AjmGetInfoResult* result) {
    return sceAjmBatchJobRun(info, instance, SidebandFormat, nullptr, 0, nullptr, 0, result,
                             sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchJobGetCodecInfo(AjmBatchInfo* info, u32 instance, void* result,
                                            u64 result_size) {
    return sceAjmBatchJobRun(info, instance, RunCodecInfo, nullptr, 0, nullptr, 0, result,
                             result_size);
}

s32 PS5_SYSV_ABI sceAjmBatchJobGetGaplessDecode(AjmBatchInfo* info, u32 instance,
                                                AjmGetGaplessDecodeResult* result) {
    return sceAjmBatchJobRun(info, instance, SidebandGapless, nullptr, 0, nullptr, 0, result,
                             sizeof(*result));
}

s32 PS5_SYSV_ABI sceAjmBatchErrorDump([[maybe_unused]] const AjmBatchInfo* info,
                                      const AjmBatchError* error) {
    if (error != nullptr) {
        LOG_ERROR(Lib_Ajm, "The game reports a batch's error {:#x} ({}), in the job at {}",
                  static_cast<u32>(error->error_code), sceAjmStrError(error->error_code),
                  error->job_addr);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAjmBatchStart(u32 context_id, AjmBatchInfo* info, [[maybe_unused]] s32 priority,
                                  AjmBatchError* error, u32* out_batch) {
    LOG_TRACE(Lib_Ajm, "context = {}, priority = {}", context_id, priority);
    if (info == nullptr || out_batch == nullptr || info->offset > info->size) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const auto context = FindContext(context_id);
    return context ? context->StartBatch({static_cast<const u8*>(info->buffer), info->offset},
                                         error, *out_batch)
                   : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

void* PS5_SYSV_ABI sceAjmBatchJobControlBufferRa(void* buffer, u32 instance, u64 flags,
                                                 const void* sideband_input,
                                                 u64 sideband_input_size, void* sideband_output,
                                                 u64 sideband_output_size,
                                                 const void* return_address) {
    return WriteControlJob(static_cast<u8*>(buffer), instance, flags,
                           Buffer(sideband_input, sideband_input_size),
                           Buffer(sideband_output, sideband_output_size), return_address);
}

void* PS5_SYSV_ABI sceAjmBatchJobInlineBuffer(void* buffer, const void* data, u64 size,
                                              const void** out_address) {
    return WriteInlineBuffer(static_cast<u8*>(buffer), {static_cast<const u8*>(data), size},
                             out_address);
}

void* PS5_SYSV_ABI sceAjmBatchJobRunBufferRa(void* buffer, u32 instance, u64 flags,
                                             const void* input, u64 input_size, void* output,
                                             u64 output_size, void* sideband_output,
                                             u64 sideband_output_size, const void* return_address) {
    const std::array inputs{Buffer(input, input_size)};
    const std::array outputs{Buffer(output, output_size)};
    return WriteRunJob(static_cast<u8*>(buffer), instance, flags, inputs, outputs,
                       Buffer(sideband_output, sideband_output_size), return_address);
}

void* PS5_SYSV_ABI sceAjmBatchJobRunSplitBufferRa(void* buffer, u32 instance, u64 flags,
                                                  const AjmBuffer* inputs, u64 num_inputs,
                                                  const AjmBuffer* outputs, u64 num_outputs,
                                                  void* sideband_output, u64 sideband_output_size,
                                                  const void* return_address) {
    return WriteRunJob(static_cast<u8*>(buffer), instance, flags, {inputs, num_inputs},
                       {outputs, num_outputs}, Buffer(sideband_output, sideband_output_size),
                       return_address);
}

s32 PS5_SYSV_ABI sceAjmBatchStartBuffer(u32 context_id, u8* batch, u32 batch_size,
                                        [[maybe_unused]] s32 priority, AjmBatchError* error,
                                        u32* out_batch) {
    LOG_TRACE(Lib_Ajm, "context = {}, batch_size = {:#x}, priority = {}", context_id, batch_size,
              priority);
    if (out_batch == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    *out_batch = 0xFFFFFFFF;
    if (batch == nullptr || batch_size == 0) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const auto context = FindContext(context_id);
    if (!context) {
        return PROSPERO_AJM_ERROR_INVALID_CONTEXT;
    }
    return batch_size % 8 == 0 ? context->StartBatch({batch, batch_size}, error, *out_batch)
                               : PROSPERO_AJM_ERROR_MALFORMED_BATCH;
}

s32 PS5_SYSV_ABI sceAjmBatchWait(u32 context_id, u32 batch, u32 timeout,
                                 [[maybe_unused]] AjmBatchError* error) {
    LOG_TRACE(Lib_Ajm, "context = {}, batch = {}, timeout = {}", context_id, batch, timeout);
    const auto context = FindContext(context_id);
    return context ? context->WaitBatch(batch, timeout) : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceAjmBatchCancel(u32 context_id, u32 batch) {
    LOG_DEBUG(Lib_Ajm, "context = {}, batch = {}", context_id, batch);
    const auto context = FindContext(context_id);
    return context ? context->CancelBatch(batch) : PROSPERO_AJM_ERROR_INVALID_CONTEXT;
}

s32 PS5_SYSV_ABI sceAjmDecAt9ParseConfigData(const void* config_data, AjmDecAt9ConfigData* out) {
    if (config_data == nullptr || out == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    // Superframes of 1 or 4 frames, up to 48000 Hz.
    const std::span<const u8, 4> data{static_cast<const u8*>(config_data), 4};
    if ((data[1] & 0x80) != 0 || (data[3] & 0x0F) != 0) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    return ParseAt9Config(data, *out);
}

s32 PS5_SYSV_ABI sceAjmDecMp3ParseFrame(const u8* stream, u32 stream_size, s32 parse_ofl,
                                        AjmDecMp3ParseFrame* out) {
    if (stream == nullptr || out == nullptr) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    return ParseMp3Frame({stream, stream_size}, parse_ofl != 0, *out);
}

const char* PS5_SYSV_ABI sceAjmStrError(s32 error) {
    switch (error) {
    case PROSPERO_OK:
        return "ok";
    case PROSPERO_AJM_ERROR_INVALID_CONTEXT:
        return "context does not exist";
    case PROSPERO_AJM_ERROR_INVALID_INSTANCE:
        return "instance does not exist";
    case PROSPERO_AJM_ERROR_INVALID_BATCH:
        return "batch does not exist";
    case PROSPERO_AJM_ERROR_INVALID_PARAMETER:
        return "invalid parameter";
    case PROSPERO_AJM_ERROR_OUT_OF_MEMORY:
        return "not enough memory";
    case PROSPERO_AJM_ERROR_OUT_OF_RESOURCES:
        return "not enough resources";
    case PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED:
        return "codec is not supported";
    case PROSPERO_AJM_ERROR_CODEC_ALREADY_REGISTERED:
        return "codec is already registered in the context";
    case PROSPERO_AJM_ERROR_CODEC_NOT_REGISTERED:
        return "codec is not registered in the context";
    case PROSPERO_AJM_ERROR_WRONG_REVISION_FLAG:
        return "wrong revision in the flags";
    case PROSPERO_AJM_ERROR_FLAG_NOT_SUPPORTED:
        return "flag is not supported";
    case PROSPERO_AJM_ERROR_BUSY:
        return "busy";
    case PROSPERO_AJM_ERROR_BAD_PRIORITY:
        return "priority is invalid";
    case PROSPERO_AJM_ERROR_IN_PROGRESS:
        return "in progress";
    case PROSPERO_AJM_ERROR_RETRY:
        return "operation cannot be performed at the moment";
    case PROSPERO_AJM_ERROR_MALFORMED_BATCH:
        return "malformed batch";
    case PROSPERO_AJM_ERROR_JOB_CREATION:
        return "error at job creation";
    case PROSPERO_AJM_ERROR_INVALID_OPCODE:
        return "invalid opcode";
    case PROSPERO_AJM_ERROR_PRIORITY_VIOLATION:
        return "priority violation";
    case PROSPERO_AJM_ERROR_BUFFER_TOO_BIG:
        return "buffer is too big";
    case PROSPERO_AJM_ERROR_INVALID_ADDRESS:
        return "invalid address";
    case PROSPERO_AJM_ERROR_CANCELLED:
        return "batch was cancelled";
    default:
        return "(unknown)";
    }
}

// libSceAjmi, for the codecs that games don't have. Its functions' names aren't known.
static s32 PS5_SYSV_ABI AjmiModuleRegister(u32 context_id, u32 codec_type,
                                           [[maybe_unused]] s64 reserved) {
    LOG_ERROR(Lib_Ajm, "context = {}, unsupported codec = {}", context_id, codec_type);
    return PROSPERO_AJM_ERROR_CODEC_NOT_SUPPORTED;
}

// Called with every instance that is decoded with. What it returns isn't used.
static s32 PS5_SYSV_ABI AjmiInstance([[maybe_unused]] u32 instance) {
    return PROSPERO_OK;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAjm", 1, "libSceAjm");
    lib.Export<&sceAjmInitialize>("dl+4eHSzUu4");
    lib.Export<&sceAjmFinalize>("MHur6qCsUus");
    lib.Export<&sceAjmModuleRegister>("Q3dyFuwGn64");
    lib.Export<&sceAjmModuleUnregister>("Wi7DtlLV+KI");
    lib.Export<&sceAjmMemoryRegister>("bkRHEYG6lEM");
    lib.Export<&sceAjmMemoryUnregister>("pIpGiaYkHkM");
    lib.Export<&sceAjmInstanceCreate>("AxoDrINp4J8");
    lib.Export<&sceAjmInstanceDestroy>("RbLbuKv8zho");
    lib.Export<&sceAjmInstanceCodecType>("diXjQNiMu-s");
    lib.Export<&sceAjmBatchInitialize>("MmpF1XsQiHw");
    lib.Export<&sceAjmBatchJobControl>("7FZsbyVRM4U");
    lib.Export<&sceAjmBatchJobRun>("jVCWcthifr8");
    lib.Export<&sceAjmBatchStart>("5tOfnaClcqM");
    lib.Export<&sceAjmBatchJobRunSplit>("Z9NVCesiP0Q");
    lib.Export<&sceAjmBatchJobInitialize>("ezM2OhNxzck");
    lib.Export<&sceAjmBatchJobClearContext>("uJ3m8INuikg");
    lib.Export<&sceAjmBatchJobSetGaplessDecode>("SkEwpiu3tZg");
    lib.Export<&sceAjmBatchJobDecode>("39WxhR-ePew");
    lib.Export<&sceAjmBatchJobDecodeSingle>("5LLWbpP5xi8");
    lib.Export<&sceAjmBatchJobDecodeSplit>("SJ3i0DXP8vg");
    lib.Export<&sceAjmBatchJobGetInfo>("TBWW4aPfWcA");
    lib.Export<&sceAjmBatchJobGetCodecInfo>("uSrXaxT+oPQ");
    lib.Export<&sceAjmBatchJobGetGaplessDecode>("Esr9db8S1S0");
    lib.Export<&sceAjmBatchErrorDump>("WfAiBW8Wcek");
    lib.Export<&sceAjmBatchJobControlBufferRa>("dmDybN--Fn8");
    lib.Export<&sceAjmBatchJobInlineBuffer>("stlghnic3Jc");
    lib.Export<&sceAjmBatchJobRunBufferRa>("ElslOCpOIns");
    lib.Export<&sceAjmBatchJobRunSplitBufferRa>("7jdAXK+2fMo");
    lib.Export<&sceAjmBatchStartBuffer>("fFFkk0xfGWs");
    lib.Export<&sceAjmBatchWait>("-qLsfDAywIY");
    lib.Export<&sceAjmBatchCancel>("NVDXiUesSbA");
    lib.Export<&sceAjmDecAt9ParseConfigData>("1t3ixYNXyuc");
    lib.Export<&sceAjmDecMp3ParseFrame>("eDFeTyi+G3Y");
    lib.Export<&sceAjmStrError>("AxhcqVv5AYU");
}

void RegisterInternalLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAjmi", 1, "libSceAjmi");
    lib.Export<&sceAjmInitialize>("QhA7rTjJbro");
    lib.Export<&sceAjmFinalize>("BD002VBfhuE");
    lib.Export<&AjmiModuleRegister>("dmwcwCeItmE");
    lib.Export<&sceAjmModuleUnregister>("6fY-ci3au2U");
    lib.Export<&AjmiInstance>("Uqtj4RSP-JQ");
}

} // namespace Libraries::Ajm
