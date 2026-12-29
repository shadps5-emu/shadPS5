// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Cut down from shadPS4's liverpool.h to the graphics queue: its thread, submits
//               and tasks, and the register state. No constant engine, compute queues,
//               rasterizer, video out port or commands yet. The index and draw state is kept
//               here, as the PS4's named registers that shadPS4 keeps it in moved on the PS5.
//   2026-12-18  The context state operations: one pushed context, cleared, pushed and popped by
//               a tag.
//   2026-12-18  BindRasterizer, as shadPS4's, and the draws go to the rasterizer.
//   2026-12-18  shadPS4's SendCommand, which runs a command on the GPU's thread, and the thread's
//               ID. The draw state is in the registers again, as shadPS4 keeps it, now that they
//               have the PS5's offsets. The last color and depth target extents, which stay zero.
//   2026-12-18  DmaData, shadPS4's DMA_DATA.
//   2026-12-25  The compute queues, which take turns with the graphics queue. Each keeps its own
//               compute registers.
//   2026-12-25  DrawIndirect and DispatchIndirect.
//   2026-12-29  CopyData.

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <coroutine>
#include <exception>
#include <mutex>
#include <optional>
#include <semaphore>
#include <span>
#include <stop_token>
#include <thread>
#include <queue>

#include "common/assert.h"
#include "common/types.h"
#include "common/unique_function.h"
#include "video_core/amdgpu/cb_db_extent.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/amdgpu/regs.h"

namespace Vulkan {
class Rasterizer;
}

namespace AmdGpu {

struct Oberon {
    Regs regs{};
    u32 index_buffer_num_indices{};
    // The sizes of the color and depth targets that shadPS4 takes from the PS4's NOP markers;
    // the PS5's have none.
    std::array<CbDbExtent, NUM_COLOR_BUFFERS> last_cb_extent{};
    CbDbExtent last_db_extent{};
    u64 indirect_args_addr{};
    u64 dispatch_indirect_args_addr{};

public:
    explicit Oberon();
    ~Oberon();

    void SubmitGfx(std::span<const u32> dcb);

    // The driver's numbers of the compute queues: 7 pipes with 8 queues each.
    static constexpr u32 FirstComputeQueue = 0x20;
    static constexpr u32 NumComputeQueues = 7 * 8;
    static constexpr bool IsComputeQueue(u32 queue) {
        return queue >= FirstComputeQueue && queue - FirstComputeQueue < NumComputeQueues;
    }
    /// Runs a compute command buffer after the ones queue has already.
    void SubmitCompute(u32 queue, std::span<const u32> acb);

    void WaitGpuIdle() noexcept {
        std::unique_lock lk{submit_mutex};
        submit_cv.wait(lk, [this] { return num_submits == 0; });
    }

    bool IsGpuIdle() const {
        return num_submits == 0;
    }

    std::thread::id GetGpuCommandProcessorThread() {
        return gpu_id;
    }

    u32 GetGpuCommandProcessorThreadId() {
        return gpu_tid;
    }

    /// As shadPS4's: runs func on the GPU's thread, before the next packet, and waits for it if
    /// wait_done.
    template <bool wait_done = false>
    void SendCommand(auto&& func) {
        if constexpr (wait_done) {
            std::binary_semaphore sem{0};
            {
                std::scoped_lock lk{submit_mutex};
                command_queue.emplace([&sem, &func] {
                    func();
                    sem.release();
                });
                ++num_commands;
                submit_cv.notify_one();
            }
            sem.acquire();
        } else {
            std::scoped_lock lk{submit_mutex};
            command_queue.emplace(std::move(func));
            ++num_commands;
            submit_cv.notify_one();
        }
    }

    // As shadPS4's: the rasterizer the draws go to, or null. Unbinding waits for a draw that's
    // using it, as the rasterizer may go before the GPU does.
    void BindRasterizer(Vulkan::Rasterizer* rasterizer_) {
        std::scoped_lock lock{rasterizer_mutex};
        rasterizer = rasterizer_;
    }

private:
    // The compute ones of the SH registers.
    static constexpr u32 FirstComputeReg = 0x200;
    static constexpr u32 NumComputeRegs = Regs::NumShRegs - FirstComputeReg;

    struct Task {
        struct promise_type {
            auto get_return_object() {
                Task task{};
                task.handle = std::coroutine_handle<promise_type>::from_promise(*this);
                return task;
            }
            static constexpr std::suspend_always initial_suspend() noexcept {
                // We want the task to be suspended at start
                return {};
            }
            static constexpr std::suspend_always final_suspend() noexcept {
                return {};
            }
            void unhandled_exception() {
                try {
                    std::rethrow_exception(std::current_exception());
                } catch (const std::exception& e) {
                    UNREACHABLE_MSG("Unhandled exception: {}", e.what());
                }
            }
            void return_void() {}
            struct empty {};
            std::suspend_always yield_value(empty&&) {
                return {};
            }
        };

        using Handle = std::coroutine_handle<promise_type>;
        Handle handle;
    };

    bool SyncMemory(VAddr address, u64 size);
    bool CanRun(std::span<const u32> commands);
    bool SkipsPredicated(const PM4CmdSetPredication& packet);

    // A buffer of either kind of queue: they have the same packets.
    Task ProcessPackets(std::span<const u32> dcb);

    void Process(std::stop_token stoken);
    void ProcessCommands();

    // A draw, which the rasterizer draws if there's one.
    void Draw(bool is_indexed, u32 index_offset = 0);
    void DrawIndirect(bool is_indexed, const PM4CmdDrawIndirect* draw);
    void DrawIndirectMulti(bool is_indexed, const PM4CmdDrawIndirectMulti* draw);
    void DispatchIndirect(VAddr args_address, u32 dispatch_initiator);

    // The PS5's: a SET_UCONFIG_REG of USERDATA_2 that resets the queue clears the state it names.
    void ResetQueue(u32 op);
    // The context registers are cleared.
    void ResetContext();
    // The PS5's: a tag in USERDATA_2 clears, pushes or pops the context registers.
    void ContextState(u32 op);
    // shadPS4's DMA_DATA: to the rasterizer's buffers, or memory on the CPU if there's none.
    void DmaData(const PM4DmaData* dma_data);
    // COPY_DATA: 32 or 64 bits of memory, GDS, the packet or the GPU's clock.
    void CopyData(const PM4CmdCopyData* copy_data);
    // The PS5's register indirect packets.
    /// Whether all of the registers are there. Those that aren't are skipped.
    bool SetRegsIndirect(const PM4CmdSetRegIndirect* packet, u32 base, u32 num_regs,
                         const char* space);

    struct GpuQueue {
        std::mutex m_access{};
        std::queue<Task::Handle> submits{};
        // A compute queue's own compute registers, while it isn't running.
        std::array<u32, NumComputeRegs> compute_regs{};
    };
    void Submit(GpuQueue& queue, std::span<const u32> commands);
    static size_t NumSubmits(GpuQueue& queue);
    // Whether the graphics queue runs and compute queues have buffers, which go first before what
    // tells the game that its frame is over.
    bool HasOthersToRun() const;
    // Runs a queue's next buffer until it ends or waits. False if it has none.
    bool RunQueue(u32 index);
    // The compute registers of the running queue, in the register file.
    std::span<u32, NumComputeRegs> ComputeRegs() {
        return std::span{regs.reg_array}
            .subspan<Regs::ShRegWordOffset + FirstComputeReg, NumComputeRegs>();
    }

    // The graphics queue, then the compute ones.
    std::array<GpuQueue, 1 + NumComputeQueues> queues{};
    // The one that's running.
    u32 current_queue{};
    // Whether it ran a packet since it was resumed, and didn't only test a wait again.
    bool has_progressed{};

    std::jthread process_thread{};
    std::atomic<u32> num_submits{};
    // Those of the compute queues.
    std::atomic<u32> num_compute_submits{};
    // For the log, if the game stops: what the GPU's thread has done.
    u64 num_finished{};
    u64 num_interrupts{};
    u32 last_interrupt_id{};
    u32 last_interrupt_context{};
    std::atomic<u32> num_commands{};
    std::queue<Common::UniqueFunction<void>> command_queue{};
    std::mutex submit_mutex;
    std::condition_variable_any submit_cv;
    std::thread::id gpu_id;
    // The context registers a push saved, for the pop.
    std::optional<std::array<u32, Regs::NumContextRegs>> saved_context;
    u32 gpu_tid{};
    std::mutex rasterizer_mutex;
    Vulkan::Rasterizer* rasterizer{};
};

} // namespace AmdGpu
