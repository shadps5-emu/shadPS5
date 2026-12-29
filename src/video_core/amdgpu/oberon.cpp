// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Cut down from shadPS4's liverpool.cpp to the graphics queue and the packets
//               Dreaming Sarah submits: register sets, the index base and size, instances, the
//               base addresses, the indexed and auto draws, event writes and memory acquires.
//               Any other packet stops the emulator, as in shadPS4. A draw is logged and counted
//               for the frame graph, as there's no rasterizer yet. The PS5's register indirect
//               packets, the queue reset, the flip, which video out queues, and the maximum NOP,
//               which is one dword. A packet past the end of its buffer ends it.
//   2026-12-18  A flip is run by the AGC's RunFlip, which writes the shown buffer's label as
//               the flip walk before it did. An event write with an address is logged and skipped:
//               sceAgcDcbEventWrite writes one for ZPASS_DONE.
//   2026-12-18  The context state operations, from a tag in USERDATA_2: clear, push and pop of
//               the context registers, one pushed at a time, and a queue reset pops a pushed
//               context first.
//   2026-12-18  The draws go to the rasterizer, if one is bound.
//   2026-12-18  shadPS4's command queue, run on the GPU's thread before each packet, and its flush:
//               once the submits are done, the rasterizer sends their work to the host GPU. The
//               draw state is in the registers, as shadPS4 keeps it.
//   2026-12-18  The registers start at the PS5's context defaults, and a context reset goes back to
//               them.
//   2026-12-18  shadPS4's DMA_DATA, WAIT_REG_MEM and RELEASE_MEM, and the PS5's WAIT_REG_MEM_64. A
//               wait gives the GPU's thread back until its test passes. With no rasterizer, a DMA
//               to or from memory is done on the CPU and one with GDS is skipped. Interrupts are
//               logged, as nothing takes them yet.
//   2026-12-22  shadPS4's DRAW_INDEX_2.
//   2026-12-23  shadPS4's WRITE_DATA, to memory.
//   2026-12-23  shadPS4's DISPATCH_DIRECT.
//   2026-12-24  The PS5's branch, which goes on in another command buffer.
//   2026-12-25  A wait right after a WRITE_DATA to its address passes on the value written, as the
//               game may already have reset the label for its next use.
//   2026-12-25  The compute queues, as shadPS4 has them: a queue that waits lets the others run.
//               What was drawn goes to the host GPU when all of them wait. An end-of-pipe
//               interrupt triggers the game's events.
//   2026-12-25  shadPS4's indirect draws and dispatches.
//   2026-12-26  The PS5's jumps, and the packets that depend on a predicate.
//   2026-12-28  Zeros in place of packets are logged with what's before them, and skipped.
//   2026-12-28  A wait that takes 2 s is logged, and a GPU with nothing to do for 5 s.
//   2026-12-29  DRAW_INDIRECT_MULTI and DRAW_INDEX_INDIRECT_MULTI.
//   2026-12-29  An indirect register that isn't there is skipped in every space, and the first ones
//               are logged with their array and the packets before.
//   2026-12-29  COPY_DATA between memory and GDS, and of an immediate or the GPU's clock to memory.
//               Any other is logged and skipped, as shadPS4 does with all of them.
//   2026-12-29  shadPS4's SET_CONTEXT_REG.
//   2026-12-29  A compute queue runs all it can at its turn, and before the graphics queue
//               signals a fence or flips: a game takes its frame's buffers as free after that. A
//               buffer that was changed while it ran is logged and left, and the log has the queue.

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#ifdef __linux__
#include <unistd.h>
#endif

#include <fmt/ranges.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/libraries/agc/agc.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

namespace AmdGpu {

static std::span<const u32> NextPacket(std::span<const u32> span, size_t offset) {
    if (offset > span.size()) {
        LOG_ERROR(
            Render,
            ": packet length exceeds remaining submission size. Packet dword count={}, remaining "
            "submission dwords={}",
            offset, span.size());
        // Return empty subspan so check for next packet bails out
        return {};
    }

    return span.subspan(offset);
}

// The last packets of a buffer: where they were and their first dwords.
struct PacketTrail {
    std::array<std::pair<size_t, u32>, 16> packets{};
    size_t count = 0;

    void Add(size_t offset, u32 header) {
        packets[count++ % packets.size()] = {offset, header};
    }

    // For what can't be run. rest is what the buffer has from it on.
    void Log(std::string_view problem, u32 queue, std::span<const u32> rest, size_t size) const {
        const u32* base = rest.data() + rest.size() - size;
        LOG_ERROR(Render,
                  "{} in queue {}'s buffer of {} dwords at {}, {} from its end, after:", problem,
                  queue, size, fmt::ptr(base), rest.size());
        for (size_t i = count - std::min(count, packets.size()); i < count; ++i) {
            const auto [offset, header] = packets[i % packets.size()];
            LOG_ERROR(Render, "  dword {}: {:#010x} {}, {} dwords", offset, header,
                      Libraries::Agc::Pm4OpcodeName((header >> 8) & 0xFF),
                      Libraries::Agc::Pm4PacketSizeDw(header));
            const u32 now = std::atomic_ref<u32>{const_cast<u32&>(base[offset])}.load();
            if (now != header) {
                LOG_ERROR(Render, "    it's {:#010x} now: the game changed the buffer", now);
            }
        }
        LOG_ERROR(Render, "  the rest: {:#010x}",
                  fmt::join(rest.first(std::min<size_t>(rest.size(), 16)), " "));
    }
};

// Logs a wait in the commands that takes unusually long, and when it's over: a queue whose wait
// never passes looks like a game that hangs.
class LongWait {
public:
    // Before each retry. describe says what's waited for.
    template <typename Describe>
    void Check(u32 queue, Describe&& describe) {
        using namespace std::chrono_literals;
        if (!is_logged && std::chrono::steady_clock::now() - start >= 2s) {
            is_logged = true;
            LOG_WARNING(Render, "Queue {} has waited 2 s for {}", queue, describe());
        }
    }

    void Finish(u32 queue) const {
        if (is_logged) {
            LOG_WARNING(Render, "Queue {}'s wait passed after {} ms", queue,
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count());
        }
    }

private:
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    bool is_logged{};
};

// The dwords at the start of commands that are 0, which is no packet. If there are any, the game
// gets some time to fill them in, in case it's late.
static size_t CountZeros(std::span<const u32> commands, bool may_wait) {
    using namespace std::chrono_literals;
    const auto first = std::atomic_ref<u32>{const_cast<u32&>(commands.front())};
    if (may_wait) {
        const auto start = std::chrono::steady_clock::now();
        while (first.load() == 0 && std::chrono::steady_clock::now() - start < 100ms) {
            std::this_thread::sleep_for(1ms);
        }
        if (first.load() != 0) {
            LOG_ERROR(Render, "The game wrote the packet {:#010x} {} us after the GPU got to it",
                      first.load(),
                      std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now() - start)
                          .count());
            return 0;
        }
    }
    return std::ranges::find_if(commands, [](u32 dword) { return dword != 0; }) - commands.begin();
}

// The last WRITE_DATA, until a packet that does something else. A game that resets its label from
// the CPU while the GPU writes it and waits for it would otherwise leave the wait with the reset
// value, which nothing writes again. The console hardly ever sees it, as the two are so close.
struct LastWrite {
    u64 address{};
    std::span<const u32> data{};

    /// What was written at an address, if it's all there.
    template <typename T>
    std::optional<T> Read(const T* at) const {
        const auto from = reinterpret_cast<u64>(at);
        if (from < address || from + sizeof(T) > address + data.size_bytes()) {
            return std::nullopt;
        }
        T value;
        std::memcpy(&value, reinterpret_cast<const u8*>(data.data()) + (from - address), sizeof(T));
        return value;
    }
};

Oberon::Oberon() {
    regs.SetDefaults();
    process_thread = std::jthread{std::bind_front(&Oberon::Process, this)};
}

Oberon::~Oberon() {
    process_thread.request_stop();
    process_thread.join();
    for (auto& queue : queues) {
        while (!queue.submits.empty()) {
            queue.submits.front().destroy();
            queue.submits.pop();
        }
    }
}

void Oberon::ProcessCommands() {
    // Process incoming commands with high priority
    while (num_commands) {
        Common::UniqueFunction<void> callback{};
        {
            std::scoped_lock lk{submit_mutex};
            callback = std::move(command_queue.front());
            command_queue.pop();
            --num_commands;
        }
        callback();
    }
}

void Oberon::Process(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS5:GpuCommandProcessor");
    gpu_id = std::this_thread::get_id();
#ifdef __linux__
    gpu_tid = static_cast<u32>(gettid());
#endif

    while (!stoken.stop_requested()) {
        {
            std::unique_lock lk{submit_mutex};
            const auto has_commands = [this] { return num_commands || num_submits; };
            if (!submit_cv.wait_for(lk, stoken, std::chrono::seconds{5}, has_commands) &&
                !stoken.stop_requested()) {
                LOG_WARNING(Render,
                            "The GPU has had nothing to do for 5 s, after {} submits and {} "
                            "interrupts. The last was id {:#x}, context {:#x}",
                            num_finished, num_interrupts, last_interrupt_id,
                            last_interrupt_context);
                submit_cv.wait(lk, stoken, has_commands);
            }
        }
        if (stoken.stop_requested()) {
            break;
        }

        // Whether there's work the host GPU hasn't been sent.
        bool has_work = false;
        const auto flush = [&] {
            if (!has_work) {
                return;
            }
            has_work = false;
            const bool is_gfx_done = [this] {
                std::scoped_lock lock{queues[0].m_access};
                return queues[0].submits.empty();
            }();
            std::scoped_lock lock{rasterizer_mutex};
            if (rasterizer) {
                if (is_gfx_done) {
                    rasterizer->OnSubmit();
                }
                rasterizer->Flush();
            }
        };
        while ((num_submits || num_commands) && !stoken.stop_requested()) {
            // The queues take turns: one that waits is often waiting for another.
            bool any_progress = false;
            for (u32 i = 0; i < queues.size() && !stoken.stop_requested(); ++i) {
                ProcessCommands();
                // The graphics queue runs one buffer. A compute one runs those it has until it
                // waits, as it wouldn't be behind on the console.
                const size_t num_buffers = i == 0 ? 1 : NumSubmits(queues[i]);
                for (size_t j = 0; j < num_buffers && !stoken.stop_requested(); ++j) {
                    has_progressed = false;
                    const u64 num_finished_before = num_finished;
                    any_progress |= RunQueue(i) && has_progressed;
                    if (num_finished == num_finished_before) {
                        break;
                    }
                }
            }
            has_work |= any_progress;
            if (!any_progress && num_submits) {
                // All of them wait, maybe for what they've drawn: it goes to the host GPU, and
                // other threads run before the waits are tested again.
                flush();
                std::this_thread::yield();
            }
        }

        // The submits are done: their work goes to the host GPU, as shadPS4 sends it at the
        // PS4's submit done.
        flush();
    }
}

size_t Oberon::NumSubmits(GpuQueue& queue) {
    std::scoped_lock lock{queue.m_access};
    return queue.submits.size();
}

bool Oberon::HasOthersToRun() const {
    return current_queue == 0 && num_compute_submits != 0;
}

bool Oberon::RunQueue(u32 index) {
    auto& queue = queues[index];
    Task::Handle task{};
    {
        std::scoped_lock lock{queue.m_access};
        if (queue.submits.empty()) {
            return false;
        }
        task = queue.submits.front();
    }
    // The register file has the graphics queue's compute registers but while another runs.
    const auto swap_registers = [&] {
        if (index != 0) {
            std::ranges::swap_ranges(ComputeRegs(), queue.compute_regs);
        }
    };
    current_queue = index;
    swap_registers();
    task.resume();
    swap_registers();
    current_queue = 0;

    if (task.done()) {
        // An empty buffer is progress too.
        has_progressed = true;
        ++num_finished;
        task.destroy();

        std::scoped_lock lock{queue.m_access};
        queue.submits.pop();

        if (index != 0) {
            --num_compute_submits;
        }
        --num_submits;
        std::scoped_lock lock2{submit_mutex};
        submit_cv.notify_all();
    }
    return true;
}

void Oberon::ResetContext() {
    std::fill_n(regs.reg_array.begin() + Regs::ContextRegWordOffset, Regs::NumContextRegs, 0u);
    regs.SetDefaults();
}

void Oberon::ContextState(u32 op) {
    namespace ContextStateOp = Libraries::Agc::Pm4::ContextStateOp;
    const auto context = regs.reg_array.begin() + Regs::ContextRegWordOffset;
    switch (op) {
    case ContextStateOp::Clear:
        ResetContext();
        break;
    case ContextStateOp::Push:
    case ContextStateOp::PushClear:
        if (saved_context) {
            LOG_ERROR(Render, "A context is pushed already: the push is ignored");
            break;
        }
        saved_context.emplace();
        std::copy_n(context, Regs::NumContextRegs, saved_context->begin());
        if (op == ContextStateOp::PushClear) {
            ResetContext();
        }
        break;
    case ContextStateOp::Pop:
        if (!saved_context) {
            LOG_ERROR(Render, "No context is pushed: the pop is ignored");
            break;
        }
        std::copy(saved_context->begin(), saved_context->end(), context);
        saved_context.reset();
        break;
    default:
        LOG_ERROR(Render, "Unknown context state operation {}", op);
        break;
    }
}

void Oberon::ResetQueue(u32 op) {
    namespace ResetQueueOp = Libraries::Agc::Pm4::ResetQueueOp;
    const auto clear = [this](u32 offset, u32 count) {
        std::fill_n(regs.reg_array.begin() + offset, count, 0u);
    };
    // A pushed context is popped first.
    if ((op & ResetQueueOp::PopContext) != 0 && saved_context) {
        ContextState(Libraries::Agc::Pm4::ContextStateOp::Pop);
    }
    if ((op & ResetQueueOp::CxState) != 0) {
        ResetContext();
    }
    if ((op & ResetQueueOp::ShState) != 0) {
        clear(Regs::ShRegWordOffset, Regs::NumShRegs);
    }
    if ((op & ResetQueueOp::UcState) != 0) {
        clear(Regs::UconfigRegWordOffset, Regs::NumUconfigRegs);
    }
}

namespace {

// The bits 28 to 30 of an offset select a register bank, which is dropped.
constexpr u32 RegisterSelectorMask = 0x70000000u;
constexpr u32 RegisterSentinel = 0xFFFFFFFFu;

// Logs an array of registers that has some that aren't there. It's logged again if that changes
// once sync has brought what the GPU wrote to it, or 5 ms later, as the game was still writing it.
template <typename Sync>
void LogBadRegisters(const u32* pairs, u32 count, u32 num_regs, const char* space, Sync&& sync) {
    std::vector<u32> last;
    const auto log = [&](std::string_view when) {
        std::vector<u32> regs{pairs, pairs + std::min<size_t>(count, 256) * 2};
        if (regs == last) {
            LOG_ERROR(Render, "The same {}", when);
            return;
        }
        LOG_ERROR(Render, "{} {} registers at {}, bad ones among them, {}:", count, space,
                  fmt::ptr(pairs), when);
        for (size_t i = 0; i < regs.size(); i += 2) {
            const bool is_bad =
                regs[i] != RegisterSentinel && (regs[i] & ~RegisterSelectorMask) >= num_regs;
            LOG_ERROR(Render, "  {}: {:#010x} = {:#010x}{}", i / 2, regs[i], regs[i + 1],
                      is_bad ? " bad" : "");
        }
        last = std::move(regs);
    };
    log("as they were read");
    const bool is_mapped = sync();
    log(is_mapped ? "with the GPU's writes" : "in memory the GPU hasn't mapped");
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
    log("5 ms later");
}

} // namespace

bool Oberon::SetRegsIndirect(const PM4CmdSetRegIndirect* packet, u32 base, u32 num_regs,
                             const char* space) {
    ASSERT_MSG(packet->header.count == 3, "Indirect {} registers of {} dwords", space,
               packet->header.count + 2);
    const u32 count = packet->num_regs;
    if (count == 0) {
        return true;
    }
    const auto* pairs = packet->Address<const u32*>();
    ASSERT_MSG(pairs != nullptr, "Indirect {} registers at null, {} of them", space, count);
    bool are_good = true;
    for (u32 i = 0; i < count; ++i) {
        const u32 raw_offset = pairs[i * 2];
        if (raw_offset == RegisterSentinel) {
            continue;
        }
        const u32 offset = raw_offset & ~RegisterSelectorMask;
        if (offset >= num_regs) {
            // Past the registers: skipped.
            are_good = false;
            continue;
        }
        regs.reg_array[base + offset] = pairs[i * 2 + 1];
    }
    return are_good;
}

void Oberon::Draw(bool is_indexed, u32 index_offset) {
    std::scoped_lock lock{rasterizer_mutex};
    if (rasterizer) {
        rasterizer->Draw(is_indexed, index_offset);
    }
}

// The vertex shader's user data, of the geometry stage. Any other register isn't there.
static u16 UserDataLocation(u32 reg) {
    constexpr u32 UserData = 0x8C;
    constexpr u32 NumUserData = 32;
    return reg >= UserData && reg < UserData + NumUserData ? static_cast<u16>(reg) : 0;
}

void Oberon::DrawIndirect(bool is_indexed, const PM4CmdDrawIndirect* draw) {
    const u32 stride = is_indexed ? sizeof(DrawIndexedIndirectArgs) : sizeof(DrawIndirectArgs);
    regs.max_index_size = index_buffer_num_indices;
    regs.draw_initiator = draw->draw_initiator;
    LOG_DEBUG(Render, "Draw{}Indirect: arguments at {:#x}, initiator {:#x}",
              is_indexed ? "Index" : "", indirect_args_addr + draw->data_offset,
              regs.draw_initiator);
    DebugState.IncDrawCall();
    std::scoped_lock lock{rasterizer_mutex};
    if (rasterizer) {
        rasterizer->DrawIndirect(is_indexed, indirect_args_addr, draw->data_offset, stride, 1, 0,
                                 UserDataLocation(draw->base_vtx_loc),
                                 UserDataLocation(draw->start_inst_loc));
    }
}

void Oberon::DrawIndirectMulti(bool is_indexed, const PM4CmdDrawIndirectMulti* draw) {
    const u32 args_size = is_indexed ? sizeof(DrawIndexedIndirectArgs) : sizeof(DrawIndirectArgs);
    const VAddr count_address = draw->CountAddress();
    regs.max_index_size = index_buffer_num_indices;
    regs.draw_initiator = draw->draw_initiator;
    LOG_DEBUG(Render, "Draw{}IndirectMulti: {} arguments at {:#x}, count at {:#x}, initiator {:#x}",
              is_indexed ? "Index" : "", draw->count, indirect_args_addr + draw->data_offset,
              count_address, regs.draw_initiator);
    if (draw->count == 0) {
        return;
    }
    // A lone draw's stride doesn't matter.
    const u32 stride = draw->count == 1 ? args_size : draw->stride;
    if (stride < args_size || stride % sizeof(u32) != 0) {
        LOG_ERROR(Render, "{} draws with arguments {} bytes apart are skipped", draw->count,
                  stride);
        return;
    }
    if (draw->draw_index_enable) {
        // TODO: The register that gets each draw's number.
        static std::once_flag once;
        std::call_once(once, [] { LOG_ERROR(Render, "(STUBBED) A draw's number isn't given"); });
    }
    DebugState.IncDrawCall();
    std::scoped_lock lock{rasterizer_mutex};
    if (rasterizer) {
        rasterizer->DrawIndirect(is_indexed, indirect_args_addr, draw->data_offset, stride,
                                 draw->count, count_address, UserDataLocation(draw->base_vtx_loc),
                                 UserDataLocation(draw->start_inst_loc));
    }
}

void Oberon::DispatchIndirect(VAddr args_address, u32 dispatch_initiator) {
    regs.cs_program.dispatch_initiator = dispatch_initiator;
    LOG_DEBUG(Render, "DispatchIndirect: arguments at {:#x}, initiator {:#x}", args_address,
              dispatch_initiator);
    std::scoped_lock lock{rasterizer_mutex};
    if (rasterizer && (dispatch_initiator & 1) != 0) {
        rasterizer->DispatchIndirect(args_address);
    }
}

void Oberon::DmaData(const PM4DmaData* dma_data) {
    // shadPS4's: a DMA to this register is skipped.
    if (dma_data->dst_addr_lo == 0x3022C) {
        return;
    }
    if (dma_data->command.das != 0 || dma_data->command.sas != 0) {
        LOG_ERROR(Render, "A DMA to or from a register: src_sel = {}, dst_sel = {}",
                  u32(dma_data->src_sel), u32(dma_data->dst_sel));
        return;
    }
    const bool src_memory =
        dma_data->src_sel == DmaDataSrc::Memory || dma_data->src_sel == DmaDataSrc::MemoryUsingL2;
    const bool dst_memory =
        dma_data->dst_sel == DmaDataDst::Memory || dma_data->dst_sel == DmaDataDst::MemoryUsingL2;
    std::scoped_lock lock{rasterizer_mutex};
    if (!rasterizer) {
        if (dma_data->src_sel == DmaDataSrc::Data && dst_memory) {
            u32* buffer = dma_data->DstAddress<u32*>();
            std::fill(buffer, buffer + dma_data->NumBytes() / sizeof(u32), dma_data->data);
        } else if (src_memory && dst_memory) {
            std::memmove(dma_data->DstAddress<void*>(), dma_data->SrcAddress<const void*>(),
                         dma_data->NumBytes());
        } else {
            LOG_WARNING(Render, "No GDS for a DMA: src_sel = {}, dst_sel = {}",
                        u32(dma_data->src_sel), u32(dma_data->dst_sel));
        }
        return;
    }
    if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer->FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(), dma_data->data, true);
    } else if (src_memory && dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer->CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                               dma_data->NumBytes(), true, false);
    } else if (dma_data->src_sel == DmaDataSrc::Data && dst_memory) {
        rasterizer->FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(), dma_data->data,
                               false);
    } else if (dma_data->src_sel == DmaDataSrc::Gds && dst_memory) {
        rasterizer->CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                               dma_data->NumBytes(), false, true);
    } else if (src_memory && dst_memory) {
        rasterizer->CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->SrcAddress<VAddr>(),
                               dma_data->NumBytes(), false, false);
    } else {
        UNREACHABLE_MSG("DmaData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                        u32(dma_data->dst_sel));
    }
}

// Brings what the GPU wrote to the memory. Returns false for memory it hasn't mapped.
bool Oberon::SyncMemory(VAddr address, u64 size) {
    std::scoped_lock lock{rasterizer_mutex};
    if (!rasterizer) {
        return address != 0;
    }
    return address != 0 && rasterizer->ReadMemory(address, size, true);
}

void Oberon::CopyData(const PM4CmdCopyData* copy_data) {
    const CopyDataSrc src_sel = copy_data->src_sel;
    const CopyDataDst dst_sel = copy_data->dst_sel;
    const u32 num_bytes = copy_data->NumBytes();
    const u64 src = copy_data->Src();
    const u64 dst = copy_data->Dst();
    const bool is_pfp = copy_data->engine_sel == 1;
    const bool src_memory =
        (src_sel == CopyDataSrc::Memory && !is_pfp) || src_sel == CopyDataSrc::TCL2;
    const bool dst_memory = dst_sel == CopyDataDst::MemorySync || dst_sel == CopyDataDst::TCL2 ||
                            dst_sel == CopyDataDst::MemoryAsync;
    const bool is_clock =
        src_sel == CopyDataSrc::GpuClock || (src_sel == CopyDataSrc::PfpClock && is_pfp);
    const auto skip = [&] {
        LOG_ERROR(Render, "Skipping a COPY_DATA: control = {:#x}, src = {:#x}, dst = {:#x}",
                  copy_data->control, src, dst);
    };
    if ((dst_memory && dst == 0) || (src_memory && src == 0)) {
        skip();
        return;
    }
    std::scoped_lock lock{rasterizer_mutex};
    if (dst_memory && (is_clock || src_sel == CopyDataSrc::Immediate)) {
        if (rasterizer) {
            rasterizer->OnFence();
        }
        const u64 value = is_clock ? GetGpuClock64() : src;
        std::memcpy(std::bit_cast<void*>(dst), &value, num_bytes);
        return;
    }
    const bool src_gds = src_sel == CopyDataSrc::Gds;
    const bool dst_gds = dst_sel == CopyDataDst::Gds;
    if ((src_memory && dst_memory) ||
        (rasterizer && ((src_memory && dst_gds) || (src_gds && dst_memory)))) {
        if (rasterizer) {
            rasterizer->CopyBuffer(dst, src, num_bytes, dst_gds, src_gds);
        } else {
            std::memmove(std::bit_cast<void*>(dst), std::bit_cast<const void*>(src), num_bytes);
        }
        return;
    }
    skip();
}

// Whether a jump's target has packets from its start to its end. The jump is left out if not.
bool Oberon::CanRun(std::span<const u32> commands) {
    using namespace Libraries::Agc;
    const auto address = std::bit_cast<VAddr>(commands.data());
    if (commands.empty() || !SyncMemory(address, commands.size_bytes())) {
        LOG_ERROR(Render, "A jump to {} dwords at {:#x}, which isn't the GPU's memory, is left out",
                  commands.size(), address);
        return false;
    }
    for (size_t i = 0; i < commands.size();) {
        const auto* header = reinterpret_cast<const PM4Header*>(&commands[i]);
        const u32 size = header->type == 2 ? 1 : Pm4PacketSizeDw(header->raw);
        if ((header->type != 2 && header->type != 3) || size > commands.size() - i) {
            LOG_ERROR(Render,
                      "A jump to {} dwords at {:#x} is left out: dword {}, {:#010x}, is no packet. "
                      "It starts with {:08x}",
                      commands.size(), address, i, header->raw,
                      fmt::join(commands.first(std::min<size_t>(commands.size(), 16)), " "));
            return false;
        }
        i += size;
    }
    return true;
}

// Whether the packets that depend on the predicate are left out.
bool Oberon::SkipsPredicated(const PM4CmdSetPredication& packet) {
    using Operation = PM4CmdSetPredication::Operation;
    switch (packet.operation.Value()) {
    case Operation::Clear:
        return false;
    case Operation::Bool64: {
        const VAddr address = packet.Address();
        if (!SyncMemory(address, sizeof(u64))) {
            LOG_ERROR(Render,
                      "A predicate at {:#x}, which isn't the GPU's: what depends on it runs",
                      address);
            return false;
        }
        const u64 value = std::atomic_ref<u64>{*std::bit_cast<u64*>(address)}.load();
        return (value != 0) != (packet.runs_if_set == 1);
    }
    default: {
        // TODO: how many pixels passed the depth test, which isn't counted yet: all are drawn.
        static bool is_logged = false;
        if (!std::exchange(is_logged, true)) {
            LOG_WARNING(Render, "Predicate {} isn't implemented: what depends on it runs",
                        static_cast<u32>(packet.operation.Value()));
        }
        return false;
    }
    }
}

Oberon::Task Oberon::ProcessPackets(std::span<const u32> dcb) {
    using namespace Libraries::Agc;
    const auto* base = dcb.data();
    size_t size = dcb.size();
    PacketTrail trail;
    LastWrite last_write;
    // Where the buffers that others jump to for a while go back to, and whether the packets that
    // depend on the predicate are left out.
    std::vector<std::span<const u32>> returns;
    bool skips_predicated = false;
    // Whether zeros were found in place of packets, which is logged and waited for once.
    bool has_zeros = false;

    while (!dcb.empty() || !returns.empty()) {
        if (dcb.empty()) {
            dcb = returns.back();
            returns.pop_back();
            base = dcb.data();
            size = dcb.size();
            trail = {};
            continue;
        }
        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data());
        const u32 type = header->type;
        trail.Add(dcb.data() - base, header->raw);
        has_progressed = true;

        switch (type) {
        default:
            UNREACHABLE_MSG("Wrong PM4 type {}", type);
            break;
        case 0:
            if (header->raw == 0) {
                // Not the game's: something that it left for us to write is missing. The rest of
                // the buffer runs without it.
                const bool is_first = !std::exchange(has_zeros, true);
                const size_t zeros = CountZeros(dcb, is_first);
                if (is_first && zeros != 0) {
                    trail.Log(fmt::format("{} dwords of zeros", zeros), current_queue, dcb, size);
                    LOG_ERROR(Render, "  after the zeros: {:#010x}",
                              fmt::join(dcb.subspan(zeros).first(
                                            std::min<size_t>(dcb.size() - zeros, 16)),
                                        " "));
                }
                dcb = dcb.subspan(zeros);
                continue;
            }
            // The PS5 has none: the game wrote other packets here while the buffer ran, and where
            // the next one starts isn't known.
            trail.Log("The rest is left out: a type 0 packet", current_queue, dcb, size);
            dcb = {};
            continue;
        case 2:
            // Type-2 packet are used for padding purposes
            dcb = NextPacket(dcb, 1);
            continue;
        case 3:
            // The PS5's length, where the longest NOP is one dword: count is the body's.
            const u32 count = Pm4PacketSizeDw(header->raw) - 1;
            const PM4ItOpcode opcode = header->type3.opcode;
            LOG_TRACE(Render, "dcb[{}]: {} ({:#04x}), {} dwords", dcb.data() - base,
                      Pm4OpcodeName(static_cast<u32>(opcode)), static_cast<u32>(opcode), count + 1);
            if (count + 1 > dcb.size()) {
                // NextPacket's error, before the packet is read.
                trail.Log("A packet past the end", current_queue, dcb, size);
                dcb = NextPacket(dcb, count + 1);
                continue;
            }
            if (skips_predicated && (header->raw & 1) != 0) {
                dcb = NextPacket(dcb, count + 1);
                continue;
            }
            const auto set_regs_indirect = [&](u32 reg_base, u32 num_regs, const char* space) {
                const auto* packet = reinterpret_cast<const PM4CmdSetRegIndirect*>(header);
                static std::atomic<u32> num_logged{};
                if (!SetRegsIndirect(packet, reg_base, num_regs, space) && num_logged < 8 &&
                    num_logged++ < 8) {
                    LogBadRegisters(
                        packet->Address<const u32*>(), packet->num_regs, num_regs, space,
                        [&] { return SyncMemory(packet->Address<VAddr>(), packet->num_regs * 8); });
                    trail.Log("Bad registers", current_queue, dcb, size);
                }
            };
            // The tags around a wait are SET_UCONFIG_REG.
            if (opcode != PM4ItOpcode::Nop && opcode != PM4ItOpcode::SetUconfigReg &&
                opcode != PM4ItOpcode::WaitRegMem && opcode != PM4ItOpcode::WaitRegMem64) {
                last_write = {};
            }
            switch (opcode) {
            case PM4ItOpcode::Nop: {
                if (current_queue != 0 && ((header->raw >> 2) & 0x3F) == Pm4::R_RESET_COMPUTE) {
                    std::ranges::fill(ComputeRegs(), 0u);
                }
                break;
            }
            case PM4ItOpcode::SetContextReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                // Bounded by the context registers.
                ASSERT_MSG(set_data->reg_offset + count - 1 <= Regs::NumContextRegs,
                           "Context registers {:#x} and on, {} of them",
                           set_data->reg_offset.Value(), count - 1);
                const u32 reg_addr = Regs::ContextRegWordOffset + set_data->reg_offset;
                std::memcpy(&regs.reg_array[reg_addr], header + 2, (count - 1) * sizeof(u32));
                break;
            }
            case PM4ItOpcode::SetShReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                // Bounded by the SH registers.
                ASSERT_MSG(set_data->reg_offset + count - 1 <= Regs::NumShRegs,
                           "SH registers {:#x} and on, {} of them", set_data->reg_offset.Value(),
                           count - 1);
                const u32 reg_addr = Regs::ShRegWordOffset + set_data->reg_offset;
                std::memcpy(&regs.reg_array[reg_addr], header + 2, (count - 1) * sizeof(u32));
                break;
            }
            case PM4ItOpcode::SetUconfigReg:
            case PM4ItOpcode::SetUconfigRegIndex: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto* payload = reinterpret_cast<const u32*>(header + 2);
                // The PS5's: a tag written to USERDATA_2 names an operation.
                if (opcode == PM4ItOpcode::SetUconfigReg && ((header->raw >> 2) & 0x3F) == 1 &&
                    set_data->raw == Pm4::SQ_THREAD_TRACE_USERDATA_2) {
                    const u32 tag = payload[0];
                    if ((tag & 0xFF000000u) == Pm4::USERDATA_TAG_FLIP) {
                        if (HasOthersToRun()) {
                            co_yield {};
                        }
                        if (!RunFlip(dcb.data(), dcb.size())) {
                            LOG_ERROR(Render, "Bad flip packet at dword {} of {}",
                                      dcb.data() - base, dcb.data() - base + dcb.size());
                            dcb = {};
                            continue;
                        }
                        dcb = NextPacket(dcb, Pm4::FLIP_PACKET_DW);
                        continue;
                    }
                    if ((tag & 0xFF000000u) == Pm4::USERDATA_TAG_RESET_QUEUE) {
                        ResetQueue(tag & 0xFFFu);
                    }
                    if ((tag & 0xFF000000u) == Pm4::USERDATA_TAG_CONTEXT_STATE) {
                        ContextState(tag & 0xFFu);
                    }
                }
                ASSERT_MSG(set_data->reg_offset + count - 1 <= Regs::NumUconfigRegs,
                           "Uconfig registers {:#x} and on, {} of them",
                           set_data->reg_offset.Value(), count - 1);
                const u32 reg_addr = Regs::UconfigRegWordOffset + set_data->reg_offset;
                std::memcpy(&regs.reg_array[reg_addr], payload, (count - 1) * sizeof(u32));
                break;
            }
            case PM4ItOpcode::SetContextRegIndirect: {
                set_regs_indirect(Regs::ContextRegWordOffset, Regs::NumContextRegs, "context");
                break;
            }
            case PM4ItOpcode::SetShRegIndirect: {
                set_regs_indirect(Regs::ShRegWordOffset, Regs::NumShRegs, "SH");
                break;
            }
            case PM4ItOpcode::SetUconfigRegIndirect: {
                set_regs_indirect(Regs::UconfigRegWordOffset, Regs::NumUconfigRegs, "uconfig");
                break;
            }
            case PM4ItOpcode::DrawIndex2: {
                const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndex2*>(header);
                regs.max_index_size = draw_index->max_size;
                regs.index_base_address.base_addr_lo = draw_index->index_base_lo;
                regs.index_base_address.base_addr_hi = draw_index->index_base_hi;
                regs.num_indices = draw_index->index_count;
                regs.draw_initiator = draw_index->draw_initiator;
                LOG_DEBUG(Render, "DrawIndex2: {} indices at {:#x}, {} instances, initiator {:#x}",
                          regs.num_indices, regs.index_base_address.Address(),
                          regs.num_instances.NumInstances(), regs.draw_initiator);
                DebugState.IncDrawCall();
                Draw(true);
                break;
            }
            case PM4ItOpcode::DrawIndexOffset2: {
                const auto* draw_index_off =
                    reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
                regs.max_index_size = draw_index_off->max_size;
                regs.num_indices = draw_index_off->index_count;
                regs.draw_initiator = draw_index_off->draw_initiator;
                LOG_DEBUG(Render,
                          "DrawIndexOffset2: {} indices from {} at {:#x}, {} instances, "
                          "initiator {:#x}",
                          regs.num_indices, draw_index_off->index_offset,
                          regs.index_base_address.Address(), regs.num_instances.NumInstances(),
                          regs.draw_initiator);
                DebugState.IncDrawCall();
                Draw(true, draw_index_off->index_offset);
                break;
            }
            case PM4ItOpcode::DrawIndexAuto: {
                const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
                regs.num_indices = draw_index->index_count;
                regs.draw_initiator = draw_index->draw_initiator;
                LOG_DEBUG(Render, "DrawIndexAuto: {} indices, {} instances, initiator {:#x}",
                          regs.num_indices, regs.num_instances.NumInstances(), regs.draw_initiator);
                DebugState.IncDrawCall();
                Draw(false);
                break;
            }
            case PM4ItOpcode::DispatchDirect: {
                const auto* dispatch = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
                auto& cs_program = regs.cs_program;
                cs_program.dim_x = dispatch->dim_x;
                cs_program.dim_y = dispatch->dim_y;
                cs_program.dim_z = dispatch->dim_z;
                cs_program.dispatch_initiator = dispatch->dispatch_initiator;
                LOG_DEBUG(Render, "DispatchDirect: {}x{}x{}, initiator {:#x}", cs_program.dim_x,
                          cs_program.dim_y, cs_program.dim_z, cs_program.dispatch_initiator);
                std::scoped_lock lock{rasterizer_mutex};
                if (rasterizer && (cs_program.dispatch_initiator & 1) != 0) {
                    rasterizer->DispatchDirect();
                }
                break;
            }
            case PM4ItOpcode::DrawIndirect: {
                DrawIndirect(false, reinterpret_cast<const PM4CmdDrawIndirect*>(header));
                break;
            }
            case PM4ItOpcode::DrawIndexIndirect: {
                DrawIndirect(true, reinterpret_cast<const PM4CmdDrawIndirect*>(header));
                break;
            }
            case PM4ItOpcode::DrawIndirectMulti: {
                DrawIndirectMulti(false, reinterpret_cast<const PM4CmdDrawIndirectMulti*>(header));
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectMulti: {
                DrawIndirectMulti(true, reinterpret_cast<const PM4CmdDrawIndirectMulti*>(header));
                break;
            }
            case PM4ItOpcode::DispatchIndirect: {
                if (count + 1 == sizeof(PM4CmdDispatchIndirectMec) / sizeof(u32)) {
                    const auto* dispatch =
                        reinterpret_cast<const PM4CmdDispatchIndirectMec*>(header);
                    DispatchIndirect(dispatch->Address(), dispatch->dispatch_initiator);
                } else {
                    const auto* dispatch = reinterpret_cast<const PM4CmdDispatchIndirect*>(header);
                    DispatchIndirect(dispatch_indirect_args_addr + dispatch->data_offset,
                                     dispatch->dispatch_initiator);
                }
                break;
            }
            case PM4ItOpcode::NumInstances: {
                const auto* num_instances_packet =
                    reinterpret_cast<const PM4CmdDrawNumInstances*>(header);
                regs.num_instances.num_instances = num_instances_packet->num_instances;
                break;
            }
            case PM4ItOpcode::IndexBase: {
                const auto* index_base = reinterpret_cast<const PM4CmdDrawIndexBase*>(header);
                regs.index_base_address.base_addr_lo = index_base->addr_lo;
                regs.index_base_address.base_addr_hi = index_base->addr_hi;
                break;
            }
            case PM4ItOpcode::IndexBufferSize: {
                const auto* index_size = reinterpret_cast<const PM4CmdDrawIndexBufferSize*>(header);
                index_buffer_num_indices = index_size->num_indices;
                break;
            }
            case PM4ItOpcode::SetBase: {
                const auto* set_base = reinterpret_cast<const PM4CmdSetBase*>(header);
                ASSERT(set_base->base_index == PM4CmdSetBase::BaseIndex::DrawIndexIndirPatchTable);
                // A compute one is the dispatches'.
                if (header->type3.shader_type == PM4ShaderType::ShaderCompute) {
                    dispatch_indirect_args_addr = set_base->Address<u64>();
                } else {
                    indirect_args_addr = set_base->Address<u64>();
                }
                break;
            }
            case PM4ItOpcode::EventWrite: {
                const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
                // One with an address (ZPASS_DONE, PIXEL_PIPE_STAT_DUMP) writes counts there,
                // which there's no rasterizer to make: it's logged and skipped too.
                LOG_DEBUG(Render, "Encountered EventWrite: event_type = {}, event_index = {}{}",
                          static_cast<u32>(event->event_type.Value()),
                          static_cast<u32>(event->event_index.Value()),
                          count == 1 ? "" : ", with an address");
                break;
            }
            case PM4ItOpcode::AcquireMem: {
                // const auto* acquire_mem = reinterpret_cast<PM4CmdAcquireMem*>(header);
                break;
            }
            case PM4ItOpcode::DmaData: {
                const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
                DmaData(dma_data);
                break;
            }
            case PM4ItOpcode::CopyData: {
                ASSERT_MSG(count == 5, "CopyData of {} dwords", count + 1);
                CopyData(reinterpret_cast<const PM4CmdCopyData*>(header));
                break;
            }
            case PM4ItOpcode::WriteData: {
                const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
                const u32 dst_sel = write_data->dst_sel;
                ASSERT_MSG(count > 3 && (dst_sel == 2 || dst_sel == 5) && !write_data->wr_one_addr,
                           "WriteData of {} dwords, control {:#x}", count + 1, write_data->raw);
                std::scoped_lock lock{rasterizer_mutex};
                if (rasterizer) {
                    rasterizer->OnFence();
                }
                std::memcpy(write_data->Address<void*>(), write_data->data,
                            (count - 3) * sizeof(u32));
                last_write = {write_data->Address<u64>(), {write_data->data, count - 3}};
                break;
            }
            case PM4ItOpcode::WaitRegMem: {
                const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
                const auto written =
                    wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory
                        ? last_write.Read<u32>(wait_reg_mem->Address())
                        : std::nullopt;
                if (written && wait_reg_mem->Test(*written)) {
                    break;
                }
                LongWait wait;
                while (!wait_reg_mem->Test(regs.reg_array)) {
                    wait.Check(current_queue, [&] {
                        const bool is_memory =
                            wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory;
                        const u32 value = is_memory ? *wait_reg_mem->Address()
                                                    : regs.reg_array[wait_reg_mem->Reg()];
                        return fmt::format(
                            "{} {:#x}: value {:#x}, mask {:#x}, reference {:#x}, function {}",
                            is_memory ? "memory" : "register",
                            is_memory ? wait_reg_mem->Address<VAddr>() : wait_reg_mem->Reg(), value,
                            wait_reg_mem->mask, wait_reg_mem->ref,
                            static_cast<u32>(wait_reg_mem->function.Value()));
                    });
                    co_yield {};
                }
                wait.Finish(current_queue);
                break;
            }
            case PM4ItOpcode::WaitRegMem64: {
                const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem64*>(header);
                ASSERT_MSG(wait_reg_mem->mem_space == 1, "A 64-bit wait on a register");
                const auto written = last_write.Read<u64>(wait_reg_mem->Address());
                if (written && wait_reg_mem->Test(*written)) {
                    break;
                }
                LongWait wait;
                while (!wait_reg_mem->Test()) {
                    wait.Check(current_queue, [&] {
                        return fmt::format(
                            "64 bits of memory {}: value {:#x}, mask {:#x}, reference {:#x}, "
                            "function {}",
                            fmt::ptr(wait_reg_mem->Address()), *wait_reg_mem->Address(),
                            wait_reg_mem->mask_lo | u64(wait_reg_mem->mask_hi) << 32,
                            wait_reg_mem->ref_lo | u64(wait_reg_mem->ref_hi) << 32,
                            static_cast<u32>(wait_reg_mem->function.Value()));
                    });
                    co_yield {};
                }
                wait.Finish(current_queue);
                break;
            }
            case PM4ItOpcode::IndirectBuffer: {
                if (count + 1 == Pm4::JUMP_PACKET_DW) {
                    const auto* jump = reinterpret_cast<const PM4CmdJump*>(header);
                    const auto target = jump->Commands();
                    if (!CanRun(target)) {
                        break;
                    }
                    // The first few show what a game jumps to.
                    static std::atomic<u32> num_logged{};
                    if (num_logged < 8 && num_logged++ < 8) {
                        LOG_INFO(Render, "Jump to {} dwords at {}, chain = {}: {:08x}",
                                 target.size(), fmt::ptr(target.data()), jump->is_chain.Value(),
                                 fmt::join(target.first(std::min<size_t>(target.size(), 16)), " "));
                    }
                    if (jump->is_chain == 0) {
                        returns.push_back(NextPacket(dcb, count + 1));
                    }
                    dcb = target;
                    base = dcb.data();
                    size = dcb.size();
                    trail = {};
                    continue;
                }
                ASSERT_MSG(count + 1 == Pm4::BRANCH_PACKET_DW, "IndirectBuffer of {} dwords",
                           count + 1);
                const auto next = reinterpret_cast<const PM4CmdBranch*>(header)->Next();
                if (next.empty()) {
                    break;
                }
                ASSERT_MSG(next.data() != nullptr, "A branch to {} dwords at null", next.size());
                LOG_DEBUG(Render, "Branch: on in {} dwords at {}", next.size(),
                          fmt::ptr(next.data()));
                dcb = next;
                base = dcb.data();
                size = dcb.size();
                trail = {};
                continue;
            }
            case PM4ItOpcode::SetPredication: {
                skips_predicated =
                    SkipsPredicated(*reinterpret_cast<const PM4CmdSetPredication*>(header));
                break;
            }
            case PM4ItOpcode::PfpSyncMe:
                // The packets are run one after another as it is.
                break;
            case PM4ItOpcode::ReleaseMem: {
                const auto* release_mem = reinterpret_cast<const PM4CmdReleaseMem*>(header);
                const bool is_seen = release_mem->data_sel != DataSelect::None ||
                                     release_mem->int_sel != InterruptSelect::None;
                if (is_seen && HasOthersToRun()) {
                    co_yield {};
                }
                std::scoped_lock lock{rasterizer_mutex};
                if (rasterizer) {
                    rasterizer->OnFence();
                    // The CPU reads what was copied for it once the fence is signalled.
                    if (is_seen) {
                        rasterizer->DownloadCopies();
                    }
                }
                release_mem->SignalFence(
                    [this, header] {
                        // The PS5's: the context id is the packet's last dword.
                        last_interrupt_id =
                            current_queue == 0 ? 0 : FirstComputeQueue + current_queue - 1;
                        last_interrupt_context = reinterpret_cast<const u32*>(header)[7];
                        ++num_interrupts;
                        Libraries::Agc::SignalInterrupt(last_interrupt_id, last_interrupt_context);
                    },
                    [this](VAddr dst, u16 gds_index, u16 num_dwords) {
                        if (rasterizer) {
                            rasterizer->CopyBuffer(dst, gds_index, num_dwords * sizeof(u32), false,
                                                   true);
                        } else {
                            LOG_WARNING(Render, "No GDS to copy {} dwords from", num_dwords);
                        }
                    });
                break;
            }
            default:
                UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                                static_cast<u32>(opcode), count);
            }
            dcb = NextPacket(dcb, count + 1);
            break;
        }
    }

    co_return;
}

void Oberon::Submit(GpuQueue& queue, std::span<const u32> commands) {
    auto task = ProcessPackets(commands);
    {
        std::scoped_lock lock{submit_mutex, queue.m_access};
        queue.submits.emplace(task.handle);
        if (&queue != &queues[0]) {
            ++num_compute_submits;
        }
        ++num_submits;
        submit_cv.notify_one();
    }
}

void Oberon::SubmitGfx(std::span<const u32> dcb) {
    Submit(queues[0], dcb);
}

void Oberon::SubmitCompute(u32 queue, std::span<const u32> acb) {
    ASSERT_MSG(IsComputeQueue(queue), "Not a compute queue: {:#x}", queue);
    Submit(queues[1 + queue - FirstComputeQueue], acb);
}

} // namespace AmdGpu
