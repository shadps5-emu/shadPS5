// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <thread>
#include <vector>

#include "core/debug_state.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/equeue.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/shader_map.h"

using AmdGpu::Oberon;
using AmdGpu::Regs;
using Libraries::Agc::Pm4Header;

namespace {

// Packets, one after another.
struct Dcb {
    std::vector<u32> dwords;

    Dcb& Put(std::initializer_list<u32> packet) {
        dwords.insert(dwords.end(), packet);
        return *this;
    }

    // A tag in USERDATA_2, which names an operation.
    Dcb& Tag(u32 tag) {
        return Put({Pm4Header(3, 0x79, 1), 0x342, tag});
    }

    // A register indirect packet over pairs of offsets and values.
    Dcb& Indirect(u32 opcode, const std::vector<u32>& pairs, u32 num_regs) {
        const auto address = reinterpret_cast<u64>(pairs.data());
        return Put({Pm4Header(5, opcode, 0), static_cast<u32>(address),
                    static_cast<u32>(address >> 32), 0x80000000u, num_regs});
    }
};

// Runs a command buffer on a new GPU: its state after.
void RunOn(Oberon& gpu, const Dcb& dcb) {
    gpu.SubmitGfx(dcb.dwords);
    gpu.WaitGpuIdle();
}

constexpr u32 Sh(u32 offset) {
    return Regs::ShRegWordOffset + offset;
}
constexpr u32 Cx(u32 offset) {
    return Regs::ContextRegWordOffset + offset;
}
constexpr u32 Uc(u32 offset) {
    return Regs::UconfigRegWordOffset + offset;
}

// A 64-bit address's dwords.
u32 Lo(const volatile void* address) {
    return static_cast<u32>(reinterpret_cast<u64>(address));
}
u32 Hi(const volatile void* address) {
    return static_cast<u32>(reinterpret_cast<u64>(address) >> 32);
}

// Whether the GPU is still busy after a while.
bool StillBusy(const Oberon& gpu) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return !gpu.IsGpuIdle();
}

} // namespace

TEST(OberonTest, RegisterSets) {
    Oberon gpu;
    EXPECT_TRUE(gpu.IsGpuIdle());
    // The PS5's indirect pairs: bank bits dropped, the sentinel skipped, a context one past the
    // context registers skipped.
    const std::vector<u32> cx = {0x10,  0x111, 0x70000011, 0x222, 0xFFFFFFFF,
                                 0x333, 0x400, 0x444,      0x3FF, 0x555};
    // So is any other past its registers.
    const std::vector<u32> sh = {0x4C, 0x666, 0x4F57607, 0, 0x300, 1, 0x2FF, 0x777};
    const std::vector<u32> uc = {0x243, 0x888, 0x1000, 1, 0x10000FFF, 0x999};
    Dcb dcb;
    dcb.Put({Pm4Header(4, 0x76, 0), 0x0C, 0xA, 0xB})
        .Put({Pm4Header(4, 0x69, 0), 0x3FD, 0xC, 0xD})
        .Put({Pm4Header(3, 0x7A, 0), 0x20000243, 0x481})
        .Put({Pm4Header(3, 0x79, 0), 0x342, 0x12345678})
        .Indirect(0x9F, cx, 5)
        .Indirect(0x63, sh, 4)
        .Indirect(0x64, uc, 3)
        .Indirect(0x9F, cx, 0);
    RunOn(gpu, dcb);
    const auto& regs = gpu.regs.reg_array;
    EXPECT_EQ(regs[Sh(0x0C)], 0xAu);
    EXPECT_EQ(regs[Sh(0x0D)], 0xBu);
    EXPECT_EQ(regs[Sh(0x0E)], 0u);
    EXPECT_EQ(regs[Uc(0x243)], 0x888u) << "the indirect one came after";
    EXPECT_EQ(regs[Uc(0x342)], 0x12345678u) << "not a tag: the register's written";
    EXPECT_EQ(regs[Cx(0x3FD)], 0xCu);
    EXPECT_EQ(regs[Cx(0x3FE)], 0xDu);
    EXPECT_EQ(regs[Cx(0x10)], 0x111u);
    EXPECT_EQ(regs[Cx(0x11)], 0x222u);
    EXPECT_EQ(regs[Cx(0x3FF)], 0x555u);
    EXPECT_EQ(regs[Cx(0x400)], 0u);
    EXPECT_EQ(regs[Sh(0x4C)], 0x666u);
    EXPECT_EQ(regs[Sh(0x2FF)], 0x777u);
    EXPECT_EQ(regs[Uc(0xFFF)], 0x999u);

    // SET_UCONFIG_REG_INDEX's register, before the indirect one.
    Oberon other;
    RunOn(other, Dcb{}.Put({Pm4Header(3, 0x7A, 0), 0x20000243, 0x481}));
    EXPECT_EQ(other.regs.reg_array[Uc(0x243)], 0x481u);
}

TEST(OberonTest, QueueReset) {
    const auto filled = [] {
        return Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x10, 1}).Put({Pm4Header(3, 0x79, 0), 0x243, 2});
    };
    static const std::vector<u32> cx = {0x20, 3};
    for (const u32 op : {0x1u, 0x2u, 0x4u, 0x3FFu, 0x0u}) {
        SCOPED_TRACE(op);
        Oberon gpu;
        RunOn(gpu,
              filled().Indirect(0x9F, cx, 1).Put({Pm4Header(3, 0x79, 1), 0x342, 0xCE000000u | op}));
        const auto& regs = gpu.regs.reg_array;
        EXPECT_EQ(regs[Cx(0x20)], (op & 1) != 0 ? 0u : 3u);
        EXPECT_EQ(regs[Cx(0x202)], 0x00CC0010u) << "the context's defaults are kept";
        EXPECT_EQ(regs[Sh(0x10)], (op & 2) != 0 ? 0u : 1u);
        EXPECT_EQ(regs[Uc(0x243)], (op & 4) != 0 ? 0u : 2u);
        EXPECT_EQ(regs[Uc(0x342)], 0xCE000000u | op) << "the tag is written after";
    }
    // The tag only with R set.
    Oberon gpu;
    RunOn(gpu, filled().Put({Pm4Header(3, 0x79, 0), 0x342, 0xCE0003FFu}));
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 1u);
}

TEST(OberonTest, ContextStateOperations) {
    static const std::vector<u32> three = {0x20, 3};
    static const std::vector<u32> five = {0x20, 5};
    static const std::vector<u32> seven = {0x20, 7};
    const auto value = [](const Oberon& gpu) { return gpu.regs.reg_array[Cx(0x20)]; };

    // On the heap: four of them are more than the 1 MB stack that Windows gives the main thread.
    // A push saves the context, a pop puts it back.
    const auto gpu_owner = std::make_unique<Oberon>();
    Oberon& gpu = *gpu_owner;
    RunOn(gpu, Dcb{}.Indirect(0x9F, three, 1).Tag(0xCA000001u).Indirect(0x9F, five, 1));
    EXPECT_EQ(value(gpu), 5u);
    RunOn(gpu, Dcb{}.Tag(0xCA000002u));
    EXPECT_EQ(value(gpu), 3u);
    // Popped once only.
    RunOn(gpu, Dcb{}.Indirect(0x9F, five, 1).Tag(0xCA000002u));
    EXPECT_EQ(value(gpu), 5u) << "nothing pushed";

    // One context is pushed: a second push is ignored.
    const auto once_owner = std::make_unique<Oberon>();
    Oberon& once = *once_owner;
    RunOn(once, Dcb{}
                    .Indirect(0x9F, three, 1)
                    .Tag(0xCA000001u)
                    .Indirect(0x9F, five, 1)
                    .Tag(0xCA000001u)
                    .Indirect(0x9F, seven, 1)
                    .Tag(0xCA000002u));
    EXPECT_EQ(value(once), 3u);

    // A clear zeros the context; a push and clear saves first.
    const auto cleared_owner = std::make_unique<Oberon>();
    Oberon& cleared = *cleared_owner;
    RunOn(cleared, Dcb{}.Indirect(0x9F, three, 1).Tag(0xCA000003u));
    EXPECT_EQ(value(cleared), 0u);
    RunOn(cleared, Dcb{}.Tag(0xCA000002u));
    EXPECT_EQ(value(cleared), 3u);
    RunOn(cleared, Dcb{}.Tag(0xCA000000u));
    EXPECT_EQ(value(cleared), 0u);
    RunOn(cleared, Dcb{}.Indirect(0x9F, five, 1).Tag(0xCA000004u));
    EXPECT_EQ(value(cleared), 5u) << "an operation it doesn't know";

    // A queue reset pops a pushed context first, then clears what it names.
    const auto popped_owner = std::make_unique<Oberon>();
    Oberon& popped = *popped_owner;
    RunOn(popped, Dcb{}
                      .Indirect(0x9F, three, 1)
                      .Tag(0xCA000001u)
                      .Indirect(0x9F, five, 1)
                      .Tag(0xCE000000u | 0x400));
    EXPECT_EQ(value(popped), 3u);
    RunOn(popped, Dcb{}.Tag(0xCA000001u).Indirect(0x9F, five, 1).Tag(0xCE000000u | 0x401));
    EXPECT_EQ(value(popped), 0u);
    RunOn(popped, Dcb{}.Indirect(0x9F, seven, 1).Tag(0xCA000002u));
    EXPECT_EQ(value(popped), 7u) << "the reset popped it";
}

// sceAgcDcbContextStateOp's packets, as the GPU runs them.
TEST(OberonTest, AgcContextStatePackets) {
    using Libraries::Agc::CommandBuffer;
    std::vector<u32> memory(256, 0xDEADBEEF);
    CommandBuffer buf{};
    buf.bottom = memory.data();
    buf.top = memory.data() + memory.size();
    buf.cursor_up = buf.bottom;
    buf.cursor_down = buf.top;
    const auto write = [&](u32 operation) {
        u32* const cmd = Libraries::Agc::sceAgcDcbContextStateOp_0100(&buf, operation);
        Dcb dcb;
        dcb.dwords.assign(cmd, buf.cursor_up);
        return dcb;
    };
    static const std::vector<u32> three = {0x20, 3};
    static const std::vector<u32> five = {0x20, 5};
    Oberon gpu;
    RunOn(gpu, Dcb{}.Indirect(0x9F, three, 1));
    RunOn(gpu, write(3));
    EXPECT_EQ(gpu.regs.reg_array[Cx(0x20)], 0u) << "pushed and cleared";
    RunOn(gpu, Dcb{}.Indirect(0x9F, five, 1));
    RunOn(gpu, write(2));
    EXPECT_EQ(gpu.regs.reg_array[Cx(0x20)], 3u) << "popped";
    RunOn(gpu, write(1));
    RunOn(gpu, write(0));
    EXPECT_EQ(gpu.regs.reg_array[Cx(0x20)], 0u) << "cleared";
    RunOn(gpu, write(2));
    EXPECT_EQ(gpu.regs.reg_array[Cx(0x20)], 3u) << "popped";
    EXPECT_EQ(buf.cursor_up - buf.bottom, 32 + 27 + 27 + 5 + 27);
}

TEST(OberonTest, ContextDefaults) {
    // The PS5's: games rely on them, as they never write some, like CB_COLOR_CONTROL.
    Oberon gpu;
    const auto& regs = gpu.regs;
    EXPECT_EQ(regs.reg_array[Cx(0x202)], 0x00CC0010u);
    EXPECT_EQ(regs.color_control.mode, AmdGpu::ColorControl::OperationMode::Normal);
    EXPECT_EQ(regs.reg_array[Cx(0x1E0)], 0x20010001u) << "the first target's blend";
    EXPECT_EQ(regs.reg_array[Cx(0x0D)], 0x40004000u) << "the window scissor's bottom right";
    EXPECT_EQ(regs.reg_array[Cx(0x206)], 0x43Fu);
    EXPECT_EQ(regs.reg_array[Cx(0x0E)], 0u) << "others are zero";
    // A context reset puts them back.
    static const std::vector<u32> cleared = {0x202, 0};
    RunOn(gpu, Dcb{}.Indirect(0x9F, cleared, 1));
    EXPECT_EQ(regs.reg_array[Cx(0x202)], 0u);
    RunOn(gpu, Dcb{}.Put({Pm4Header(3, 0x79, 1), 0x342, 0xCE000001u}));
    EXPECT_EQ(regs.reg_array[Cx(0x202)], 0x00CC0010u);
}

TEST(OberonTest, DrawsAndTheirState) {
    DebugState.IncFlipFrameNum();
    const float before = DebugState.GetDrawCallsAvg();
    Oberon gpu;
    Dcb dcb;
    dcb.Put({0x80000000u})                              // filler
        .Put({Pm4Header(2, 0x10, 0), 0})                // NOP
        .Put({0xFFFF1000u})                             // the longest NOP: one dword
        .Put({Pm4Header(3, 0x26, 0), 0x89ABCDEE, 0x12}) // 2-byte aligned
        .Put({Pm4Header(2, 0x13, 0), 300})
        .Put({Pm4Header(2, 0x2F, 0), 4})
        .Put({Pm4Header(4, 0x11, 0) | 2, 1, 0x1000, 0x10005})
        .Put({Pm4Header(4, 0x11, 0), 1, 0x2000, 0x20006})
        .Put({Pm4Header(2, 0x46, 0), 0x410})
        .Put({Pm4Header(8, 0x58, 0), 0x86007FC0, 0xFFFFFFFE, 0xFF, 1, 0, 0x19, 0xC3E1})
        .Put({Pm4Header(5, 0x35, 0), 36, 12, 36, 0x20});
    RunOn(gpu, dcb);
    EXPECT_EQ(gpu.regs.index_base_address.Address(), 0x12'89ABCDEEull);
    EXPECT_EQ(gpu.index_buffer_num_indices, 300u);
    EXPECT_EQ(gpu.regs.num_instances.NumInstances(), 4u);
    EXPECT_EQ(gpu.dispatch_indirect_args_addr, 0x5'0000'1000ull) << "16 bits of the high word";
    EXPECT_EQ(gpu.indirect_args_addr, 0x6'0000'2000ull);
    EXPECT_EQ(gpu.regs.max_index_size, 36u);
    EXPECT_EQ(gpu.regs.num_indices, 36u);
    EXPECT_EQ(gpu.regs.draw_initiator, 0x20u);
    RunOn(gpu, Dcb{}.Put({Pm4Header(3, 0x2D, 0), 6, 0x2}));
    EXPECT_EQ(gpu.regs.num_indices, 6u);
    EXPECT_EQ(gpu.regs.draw_initiator, 0x2u);
    EXPECT_EQ(gpu.regs.max_index_size, 36u) << "an auto draw has none";

    // One with its own index buffer.
    RunOn(gpu, Dcb{}.Put({Pm4Header(6, 0x27, 0), 42, 0x89ABCDEE, 0x13, 40, 0x20}));
    EXPECT_EQ(gpu.regs.index_base_address.Address(), 0x13'89ABCDEEull);
    EXPECT_EQ(gpu.regs.max_index_size, 42u);
    EXPECT_EQ(gpu.regs.num_indices, 40u);
    EXPECT_EQ(gpu.regs.draw_initiator, 0x20u);

    // Three draws in this frame.
    DebugState.IncFlipFrameNum();
    EXPECT_FLOAT_EQ(DebugState.GetDrawCallsAvg(), before + (3.0f - before) * 0.05f);
}

TEST(OberonTest, RunsOnItsThreadInOrder) {
    Oberon gpu;
    std::vector<Dcb> dcbs(50);
    for (u32 i = 0; i < dcbs.size(); ++i) {
        dcbs[i].Put({Pm4Header(3, 0x76, 0), 0x10, i});
        gpu.SubmitGfx(dcbs[i].dwords);
    }
    gpu.WaitGpuIdle();
    EXPECT_TRUE(gpu.IsGpuIdle());
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 49u);
    EXPECT_NE(gpu.GetGpuCommandProcessorThread(), std::this_thread::get_id());
    EXPECT_NE(gpu.GetGpuCommandProcessorThread(), std::thread::id{});
}

TEST(OberonTest, PacketPastTheEndEndsTheBuffer) {
    Oberon gpu;
    Dcb dcb;
    dcb.Put({Pm4Header(3, 0x76, 0), 0x10, 1}).Put({Pm4Header(4, 0x76, 0), 0x11, 2});
    RunOn(gpu, dcb);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 1u);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x11)], 0u) << "cut short: not read";
    // A packet that only a NOP could be one dword of: past the end.
    Oberon other;
    RunOn(other, Dcb{}.Put({0xFFFF7600u, 0x10, 3}).Put({Pm4Header(3, 0x76, 0), 0x12, 4}));
    EXPECT_EQ(other.regs.reg_array[Sh(0x10)], 0u);
    EXPECT_EQ(other.regs.reg_array[Sh(0x12)], 0u);
}

// Something that's missing doesn't take the rest of the buffer with it.
TEST(OberonTest, ZerosInPlaceOfPacketsAreSkipped) {
    Oberon gpu;
    Dcb dcb;
    dcb.Put({Pm4Header(3, 0x76, 0), 0x10, 1})
        .Put({0, 0, 0})
        .Put({Pm4Header(3, 0x76, 0), 0x11, 2})
        .Put({0});
    RunOn(gpu, dcb);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 1u);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x11)], 2u);
}

// A game that's late with a packet: its body is there first.
TEST(OberonTest, WaitsForAPacketThatIsLate) {
    Oberon gpu;
    alignas(4) static std::array<u32, 6> commands;
    commands = {0, 0x10, 5, Pm4Header(3, 0x76, 0), 0x11, 6};
    gpu.SubmitGfx(commands);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::atomic_ref<u32>{commands[0]}.store(Pm4Header(3, 0x76, 0));
    while (!gpu.IsGpuIdle()) {
        std::this_thread::yield();
    }
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 5u);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x11)], 6u);
}

TEST(OberonTest, DmaDataWithoutARasterizer) {
    Oberon gpu;
    std::vector<u32> dst(8, 0xDEADBEEF);
    const std::vector<u32> src = {1, 2, 3, 4};
    Dcb dcb;
    // A fill of two dwords, and a copy of three, from memory or through L2.
    dcb.Put({Pm4Header(7, 0x50, 0), (2u << 29) | (1u << 31), 0x5A5A5A5A, 0, Lo(&dst[1]),
             Hi(&dst[1]), 8})
        .Put({Pm4Header(7, 0x50, 0), 0, Lo(src.data()), Hi(src.data()), Lo(&dst[4]), Hi(&dst[4]),
              12})
        .Put({Pm4Header(7, 0x50, 0), (3u << 29) | (3u << 20), Lo(&src[3]), Hi(&src[3]), Lo(&dst[0]),
              Hi(&dst[0]), 4})
        // GDS, a register and shadPS4's skipped address: nothing.
        .Put({Pm4Header(7, 0x50, 0), (2u << 29) | (1u << 20), 7, 0, 0, 0, 4})
        .Put({Pm4Header(7, 0x50, 0), (1u << 29), 0, 0, Lo(&dst[7]), Hi(&dst[7]), 4})
        .Put({Pm4Header(7, 0x50, 0), (2u << 29), 9, 0, Lo(&dst[7]), Hi(&dst[7]), 4 | (1u << 27)})
        .Put({Pm4Header(7, 0x50, 0), 0, Lo(&dst[7]), Hi(&dst[7]), Lo(&dst[6]), Hi(&dst[6]),
              4 | (1u << 26)})
        .Put({Pm4Header(7, 0x50, 0), (2u << 29), 9, 0, 0x3022C, 0, 4});
    RunOn(gpu, dcb);
    EXPECT_EQ(dst, (std::vector<u32>{4, 0x5A5A5A5A, 0x5A5A5A5A, 0xDEADBEEF, 1, 2, 3, 0xDEADBEEF}));
}

// The time on the GPU's clock.
static u64 GpuTicksNow() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::high_resolution_clock::now().time_since_epoch())
        .count();
}

TEST(OberonTest, CopyData) {
    Oberon gpu;
    alignas(8) std::array<u64, 7> dst;
    dst.fill(~0ull);
    const std::array<u64, 2> src{0x1'0000'0002ull, 0x3'0000'0004ull};
    Dcb dcb;
    const auto copy = [&](u32 control, u64 from, const void* to) {
        dcb.Put({Pm4Header(6, 0x40, 0), control, static_cast<u32>(from),
                 static_cast<u32>(from >> 32), Lo(to), Hi(to)});
    };
    constexpr u32 Wide = 1u << 16;
    constexpr u32 Pfp = 1u << 30;
    const u64 before = GpuTicksNow();
    copy(9u | (2u << 8) | Wide, 0, &dst[0]);                              // the clock
    copy(4u | (1u << 8) | Wide | Pfp, 0, &dst[1]);                        // the PFP's
    copy(1u | (5u << 8), reinterpret_cast<u64>(&src[0]), &dst[2]);        // memory, 32 bits
    copy(2u | (2u << 8) | Wide, reinterpret_cast<u64>(&src[1]), &dst[3]); // and 64
    copy(5u | (2u << 8) | Wide, 0x5'0000'0006ull, &dst[4]);               // an immediate
    // From GDS, from a register and to null: skipped.
    copy(3u | (2u << 8), 0, &dst[5]);
    copy(0u | (2u << 8), 0x2000, &dst[6]);
    copy(5u | (2u << 8), 1, nullptr);
    RunOn(gpu, dcb);
    const u64 after = GpuTicksNow();
    EXPECT_GE(dst[0], before);
    EXPECT_LE(dst[0], dst[1]);
    EXPECT_LE(dst[1], after);
    EXPECT_EQ(dst[2], 0xFFFFFFFF'00000002ull);
    EXPECT_EQ(dst[3], src[1]);
    EXPECT_EQ(dst[4], 0x5'0000'0006ull);
    EXPECT_EQ(dst[5], ~0ull);
    EXPECT_EQ(dst[6], ~0ull);
}

TEST(OberonTest, ReleaseMemWrites) {
    Oberon gpu;
    alignas(8) u64 labels[6] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
    Dcb dcb;
    const auto release = [&](u32 int_sel, u32 data_sel, const volatile void* address, u64 data) {
        dcb.Put({Pm4Header(8, 0x49, 0), 0x14u | (5u << 8), (int_sel << 24) | (data_sel << 29),
                 Lo(address), Hi(address), static_cast<u32>(data), static_cast<u32>(data >> 32),
                 3});
    };
    const u64 before = GpuTicksNow();
    release(0, 1, &labels[0], 0x1'0000'0002ull);
    release(3, 2, &labels[1], 0x1'0000'0002ull);
    release(0, 3, &labels[2], 0);
    release(2, 0, &labels[3], 5);       // an interrupt alone
    release(4, 1, nullptr, 0);          // the context id alone
    release(0, 5, &labels[4], 0x10000); // from GDS, which there's none of
    release(1, 0, &labels[5], 7);
    RunOn(gpu, dcb);
    EXPECT_EQ(labels[0], 0xFFFFFFFF'00000002ull) << "32 bits";
    EXPECT_EQ(labels[1], 0x1'0000'0002ull);
    EXPECT_GE(labels[2], before) << "the time";
    EXPECT_LE(labels[2], GpuTicksNow());
    EXPECT_EQ(labels[3], ~0ull);
    EXPECT_EQ(labels[4], ~0ull);
    EXPECT_EQ(labels[5], ~0ull);
}

// Arkanoid - Eternal Battle writes a label and waits for it in the same buffer.
TEST(OberonTest, WriteDataEndsAWait) {
    Oberon gpu;
    alignas(8) std::array<u64, 2> labels{0, ~0ull};
    Dcb dcb;
    dcb.Put({Pm4Header(6, 0x37, 0), (5u << 8) | (1u << 20), Lo(&labels[0]), Hi(&labels[0]), 2, 1})
        .Put({Pm4Header(9, 0x93, 0), 0x10u | 3u, Lo(&labels[0]), Hi(&labels[0]), 2, 1, 0xFFFFFFFF,
              0xFFFFFFFF, 1})
        .Put({Pm4Header(3, 0x76, 0), 0x10, 1});
    RunOn(gpu, dcb);
    EXPECT_EQ(labels[0], 0x1'0000'0002ull);
    EXPECT_EQ(labels[1], ~0ull);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 1u);
}

// A branch goes on in another buffer, as a game does when one is full. Each buffer sets a register,
// and what's after a branch that's taken isn't run.
TEST(OberonTest, Branches) {
    using namespace Libraries::Agc;
    alignas(8) u64 value = 0x5'0000'0007;
    const auto set = [](u32 offset, u32 v) {
        return Dcb{}.Put({Pm4Header(3, 0x76, 0), offset, v});
    };
    const Dcb then_dcb = set(0x11, 1), else_dcb = set(0x12, 1);
    // Whether the then buffer, the else buffer and the rest were run.
    const auto run = [&](u8 mode, u8 function, const u64* address, u64 mask, u64 reference,
                         const Dcb* other) {
        std::array<u32, 14> packet{};
        CommandBuffer cb{};
        cb.bottom = cb.cursor_up = packet.data();
        cb.top = cb.cursor_down = packet.data() + packet.size();
        EXPECT_NE(sceAgcCbBranch(&cb, mode, function, address, mask, reference, 0,
                                 then_dcb.dwords.data(), static_cast<u32>(then_dcb.dwords.size()),
                                 0, other ? other->dwords.data() : nullptr,
                                 other ? static_cast<u32>(other->dwords.size()) : 0),
                  nullptr);
        Dcb dcb = set(0x10, 1);
        dcb.dwords.insert(dcb.dwords.end(), packet.begin(), packet.end());
        dcb.Put({Pm4Header(3, 0x76, 0), 0x13, 1});
        Oberon gpu;
        RunOn(gpu, dcb);
        const auto& regs = gpu.regs.reg_array;
        EXPECT_EQ(regs[Sh(0x10)], 1u);
        return std::array<u32, 3>{regs[Sh(0x11)], regs[Sh(0x12)], regs[Sh(0x13)]};
    };
    const std::array<u32, 3> Then{1, 0, 0}, Else{0, 1, 0}, Rest{0, 0, 1};
    constexpr u64 All = ~0ull;
    // Always, which has no address.
    EXPECT_EQ(run(1, 0, nullptr, 0, 0, nullptr), Then);
    // Equal, in all 64 bits, and under a mask.
    EXPECT_EQ(run(1, 3, &value, All, value, &else_dcb), Then);
    EXPECT_EQ(run(1, 3, &value, All, 7, &else_dcb), Rest) << "no else in this mode";
    EXPECT_EQ(run(1, 3, &value, 0xFFFFFFFF, 7, nullptr), Then);
    EXPECT_EQ(run(1, 3, &value, 0xFFFFFFFF00000000, 0x5'0000'0000, nullptr), Then);
    // If, then and else.
    EXPECT_EQ(run(2, 3, &value, All, value, &else_dcb), Then);
    EXPECT_EQ(run(2, 4, &value, All, value, &else_dcb), Else);
    EXPECT_EQ(run(2, 4, &value, All, value, nullptr), Rest) << "nothing to go to";
}

// A jump for good, or to a buffer the GPU comes back from, and one that depends on a value.
TEST(OberonTest, JumpsIfThePredicateSaysSo) {
    using namespace Libraries::Agc;
    for (const bool is_chain : {false, true}) {
        for (const u64 value : {0ull, 1ull << 40}) {
            for (const u8 runs_if_set : {0, 1}) {
                SCOPED_TRACE(testing::Message()
                             << is_chain << ", " << value << ", " << u32(runs_if_set));
                alignas(16) const u64 predicate = value;
                alignas(8) std::array<u32, 3> written{};
                const auto write = [](CommandBuffer* cb, u32* to) {
                    const u32 one = 1;
                    ASSERT_NE(
                        sceAgcDcbWriteData(cb, 5, 0, reinterpret_cast<u64>(to), &one, 1, 0, 0),
                        nullptr);
                };
                std::array<u32, 64> target{};
                CommandBuffer target_cb{};
                target_cb.bottom = target_cb.cursor_up = target.data();
                target_cb.top = target_cb.cursor_down = target.data() + target.size();
                write(&target_cb, &written[0]);
                std::array<u32, 64> main{};
                CommandBuffer cb{};
                cb.bottom = cb.cursor_up = main.data();
                cb.top = cb.cursor_down = main.data() + main.size();
                sceAgcDcbSetPredication(&cb, runs_if_set, 3, 0, &predicate, 0);
                u32* jump = sceAgcDcbJump(&cb, is_chain, 0, target.data(),
                                          static_cast<u32>(target_cb.cursor_up - target.data()));
                sceAgcSetPacketPredication(jump, 1);
                write(&cb, &written[1]);
                sceAgcDcbSetPredication(&cb, 0, 0, 0, nullptr, 0);
                sceAgcDcbStallCommandBufferParser(&cb);
                Oberon gpu;
                gpu.SubmitGfx({main.data(), static_cast<size_t>(cb.cursor_up - main.data())});
                gpu.WaitGpuIdle();
                const bool jumps = (value != 0) == (runs_if_set == 1);
                EXPECT_EQ(written[0], jumps ? 1u : 0u);
                EXPECT_EQ(written[1], jumps && is_chain ? 0u : 1u);
            }
        }
    }
}

// Buffers that go on in each other, and a wait and an unfinished packet in the last.
TEST(OberonTest, BranchesFromBufferToBuffer) {
    using namespace Libraries::Agc;
    alignas(4) u32 flag = 0;
    std::array<Dcb, 8> dcbs;
    for (u32 i = 0; i < dcbs.size(); ++i) {
        dcbs[i].Put({Pm4Header(3, 0x76, 0), 0x10 + i, i + 1});
    }
    dcbs.back()
        .Put({Pm4Header(7, 0x3C, 0), 0x10u | 3u, Lo(&flag), Hi(&flag), 1, 1, 1})
        .Put({Pm4Header(3, 0x76, 0), 0x20, 1})
        .Put({Pm4Header(3, 0x76, 0), 0x21});
    for (size_t i = dcbs.size() - 1; i-- > 0;) {
        const auto& next = dcbs[i + 1].dwords;
        std::array<u32, 14> packet{};
        CommandBuffer cb{};
        cb.bottom = cb.cursor_up = packet.data();
        cb.top = cb.cursor_down = packet.data() + packet.size();
        ASSERT_NE(sceAgcCbBranch(&cb, 1, 0, nullptr, 0, 0, 0, next.data(),
                                 static_cast<u32>(next.size()), 0, nullptr, 0),
                  nullptr);
        dcbs[i].dwords.insert(dcbs[i].dwords.end(), packet.begin(), packet.end());
    }
    Oberon gpu;
    gpu.SubmitGfx(dcbs[0].dwords);
    EXPECT_TRUE(StillBusy(gpu));
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x20)], 0u);
    std::atomic_ref<u32>{flag}.store(1);
    gpu.WaitGpuIdle();
    for (u32 i = 0; i < dcbs.size(); ++i) {
        EXPECT_EQ(gpu.regs.reg_array[Sh(0x10 + i)], i + 1);
    }
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x20)], 1u);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x21)], 0u);
}

TEST(OberonTest, WaitsUntilTheirTestPasses) {
    Oberon gpu;
    alignas(8) u32 flag = 0;
    alignas(8) u64 flag64 = 0;
    // 32 bits, under a mask, equal to 2; then a register set that shows it's done.
    Dcb dcb;
    dcb.Put({Pm4Header(7, 0x3C, 0), 0x10u | 3u, Lo(&flag), Hi(&flag), 2, 0xF, 1})
        .Put({Pm4Header(3, 0x76, 0), 0x10, 1});
    gpu.SubmitGfx(dcb.dwords);
    EXPECT_TRUE(StillBusy(gpu));
    std::atomic_ref<u32>{flag}.store(0x31); // 1 under the mask: still waiting
    EXPECT_TRUE(StillBusy(gpu));
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 0u);
    std::atomic_ref<u32>{flag}.store(0x32);
    gpu.WaitGpuIdle();
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 1u);

    // 64 bits: the high dword counts, and the address is 8-byte aligned.
    Dcb dcb64;
    dcb64
        .Put({Pm4Header(9, 0x93, 0), 0x10u | 5u, Lo(&flag64) | 4, Hi(&flag64), 0, 1, 0, 0xFFFFFFFF,
              1})
        .Put({Pm4Header(3, 0x76, 0), 0x10, 2});
    gpu.SubmitGfx(dcb64.dwords);
    EXPECT_TRUE(StillBusy(gpu));
    std::atomic_ref<u64>{flag64}.store(0xFFFFFFFF);
    EXPECT_TRUE(StillBusy(gpu));
    std::atomic_ref<u64>{flag64}.store(0x1'0000'0000ull);
    gpu.WaitGpuIdle();
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 2u);

    // On a register, and each comparison.
    const u32 reg = Sh(0x20);
    const auto passes = [&](u32 function, u32 value, u32 ref) {
        // Before the GPU, which may read it until it stops.
        const Dcb wait = Dcb{}.Put({Pm4Header(7, 0x3C, 0), function, reg, 0, ref, 0xFF, 1});
        Oberon other;
        other.regs.reg_array[reg] = value;
        other.SubmitGfx(wait.dwords);
        const bool busy = StillBusy(other);
        other.regs.reg_array[reg] = 0;
        if (busy) {
            // Its test passes now, whichever it is, or the GPU stops with it waiting.
            return false;
        }
        return true;
    };
    EXPECT_TRUE(passes(0, 1, 2)); // always
    EXPECT_TRUE(passes(1, 1, 2)); // less than
    EXPECT_FALSE(passes(1, 2, 2));
    EXPECT_TRUE(passes(2, 2, 2)); // less than or equal
    EXPECT_FALSE(passes(2, 3, 2));
    EXPECT_TRUE(passes(3, 0x102, 2)); // equal, under the mask
    EXPECT_FALSE(passes(3, 3, 2));
    EXPECT_TRUE(passes(4, 3, 2)); // not equal
    EXPECT_FALSE(passes(4, 2, 2));
    EXPECT_TRUE(passes(5, 2, 2)); // greater than or equal
    EXPECT_FALSE(passes(5, 1, 2));
    EXPECT_TRUE(passes(6, 3, 2)); // greater than
    EXPECT_FALSE(passes(6, 2, 2));
}

TEST(OberonTest, AWaitingGpuStops) {
    alignas(8) u32 flag = 0;
    Dcb dcb;
    dcb.Put({Pm4Header(7, 0x3C, 0), 0x10u | 3u, Lo(&flag), Hi(&flag), 1, 1, 1});
    {
        Oberon gpu;
        gpu.SubmitGfx(dcb.dwords);
        gpu.SubmitGfx(dcb.dwords);
        EXPECT_TRUE(StillBusy(gpu));
    }
    // And a submit after a wait runs once it's done.
    const Dcb after = Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x10, 5});
    Oberon gpu;
    gpu.SubmitGfx(dcb.dwords);
    gpu.SubmitGfx(after.dwords);
    EXPECT_TRUE(StillBusy(gpu));
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 0u);
    std::atomic_ref<u32>{flag}.store(1);
    gpu.WaitGpuIdle();
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 5u);
}

// The game's: packets written in a scratch buffer, copied into the command buffer, and patched
// there. The DMA clears the label, the end of pipe writes 1 to it, and the wait waits for that.
// Dead Cells writes a label, waits for it and resets it from the CPU as it builds the next frame,
// which can land between the two: the wait goes by what was written.
TEST(OberonTest, AWaitAfterItsWritePasses) {
    alignas(8) u64 label = 0;
    alignas(8) u64 other = 0;
    const Dcb both =
        Dcb{}
            .Put({Pm4Header(6, 0x37, 0), 5u << 8, Lo(&label), Hi(&label), 1, 0})
            .Tag(0xC8000000)
            .Put({Pm4Header(9, 0x93, 0), 0x113, Lo(&label), Hi(&label), 1, 0, ~0u, ~0u, 0x19})
            .Tag(0xC8000000)
            .Put({Pm4Header(7, 0x3C, 0), 0x13, Lo(&label), Hi(&label), 1, ~0u, 0x19});
    Dcb dcb;
    for (int i = 0; i < 20000; ++i) {
        dcb.dwords.insert(dcb.dwords.end(), both.dwords.begin(), both.dwords.end());
    }
    {
        Oberon gpu;
        std::atomic<bool> stop{};
        std::thread game{[&] {
            while (!stop) {
                std::atomic_ref<u64>{label}.store(0);
            }
        }};
        gpu.SubmitGfx(dcb.dwords);
        for (int i = 0; i < 100 && !gpu.IsGpuIdle(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        EXPECT_TRUE(gpu.IsGpuIdle());
        stop = true;
        game.join();
    }
    // Another address or another value still waits.
    const auto write = [&](u64* to, u32 value) {
        return Dcb{}.Put({Pm4Header(6, 0x37, 0), 5u << 8, Lo(to), Hi(to), value, 0});
    };
    const auto waits = [&](Dcb commands) {
        commands.Put({Pm4Header(9, 0x93, 0), 0x113, Lo(&label), Hi(&label), 1, 0, ~0u, ~0u, 1});
        label = 0;
        Oberon gpu;
        gpu.SubmitGfx(commands.dwords);
        return StillBusy(gpu);
    };
    EXPECT_TRUE(waits(write(&other, 1)));
    EXPECT_TRUE(waits(write(&label, 2)));
    EXPECT_FALSE(waits(write(&label, 1)));
    // Only the last write counts.
    EXPECT_TRUE(waits(
        write(&label, 1).Put({Pm4Header(6, 0x37, 0), 5u << 8, Lo(&label), Hi(&label), 2, 0})));
}

TEST(OberonTest, AgcSyncBlockAsTheGameBuildsIt) {
    using namespace Libraries::Agc;
    std::vector<u32> scratch(64, 0xDEADBEEF);
    CommandBuffer cb{};
    cb.bottom = scratch.data();
    cb.top = scratch.data() + scratch.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    u32* nop = sceAgcCbNop(&cb, 10);
    u32* dma = sceAgcDcbDmaData(&cb, 0, 0, 0, 0, 2, 0, 0, 4, 0, 0, 1);
    u32* eop = sceAgcCbReleaseMem(&cb, 0x14, 0, 1, 3, nullptr, 1, 1, 0, 1, 0, 0);
    u32* wait = sceAgcDcbWaitRegMem(&cb, 0, 3, 0, 3, nullptr, 1, 0xFFFFFFFF, 0x190);
    ASSERT_TRUE(nop && dma && eop && wait);
    const auto used = static_cast<u32>(cb.cursor_up - cb.bottom);
    EXPECT_EQ(used, 10u + 7 + 8 + 14);

    std::vector<u32> dcb(used + 3);
    std::memcpy(dcb.data(), scratch.data(), used * sizeof(u32));
    const auto moved = [&](u32* cmd) { return dcb.data() + (cmd - scratch.data()); };
    u32* payload = nullptr;
    ASSERT_EQ(sceAgcGetDataPacketPayloadAddress(&payload, moved(nop), 0), PROSPERO_OK);
    // The label is in the NOP's payload, 8-byte aligned.
    auto* label = reinterpret_cast<u32*>((reinterpret_cast<uintptr_t>(payload) + 7) & ~7ull);
    *label = 0xDEADBEEF;
    EXPECT_EQ(sceAgcDmaDataPatchSetDstAddressOrOffset(moved(dma), reinterpret_cast<u64>(label)),
              PROSPERO_OK);
    EXPECT_EQ(sceAgcQueueEndOfPipeActionPatchAddress(moved(eop), reinterpret_cast<u64*>(label)),
              PROSPERO_OK);
    EXPECT_EQ(sceAgcWaitRegMemPatchAddress(moved(wait), label), PROSPERO_OK);
    // A register set after it, which shows it's done.
    dcb[used] = Pm4Header(3, 0x76, 0);
    dcb[used + 1] = 0x10;
    dcb[used + 2] = 7;

    Oberon gpu;
    gpu.SubmitGfx(dcb);
    gpu.WaitGpuIdle();
    EXPECT_EQ(*label, 1u);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 7u);
    EXPECT_EQ(gpu.regs.reg_array[Uc(0x342)], Pm4::USERDATA_TAG_WAIT_END) << "the closing tag";

    // Without the end of pipe, the DMA's zero is waited on.
    dcb[10 + 7] = Pm4Header(8, 0x10, 0);
    Oberon other;
    other.SubmitGfx(dcb);
    EXPECT_TRUE(StillBusy(other));
    EXPECT_EQ(*label, 0u);
    std::atomic_ref<u32>{*label}.store(1);
    other.WaitGpuIdle();
    EXPECT_EQ(other.regs.reg_array[Sh(0x10)], 7u);
}

// A write and a branch made without their addresses, which are patched in later.
TEST(OberonTest, AgcPatchesWriteAndBranch) {
    using namespace Libraries::Agc;
    std::vector<u32> dcb(64, 0xDEADBEEF);
    CommandBuffer cb{};
    cb.bottom = dcb.data();
    cb.top = dcb.data() + dcb.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    alignas(8) u32 dst[4] = {1, 2, 3, 4};
    const u32 data[2] = {0x55, 0x66};
    const Dcb next = Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x10, 7});
    u32* write = sceAgcDcbWriteData(&cb, 5, 0, 0, data, 2, 0, 1);
    u32* branch = sceAgcCbBranch(&cb, 1, 0, nullptr, 0, 0, 0, nullptr, 0, 0, nullptr, 0);
    ASSERT_TRUE(write && branch);
    EXPECT_EQ(sceAgcWriteDataPatchSetAddressOrOffset(write, reinterpret_cast<u64>(&dst[1])),
              PROSPERO_OK);
    EXPECT_EQ(sceAgcBranchPatchSetThenTarget(branch, 0, next.dwords.data(),
                                             static_cast<u32>(next.dwords.size())),
              PROSPERO_OK);
    // Only on their own packets.
    EXPECT_NE(sceAgcWriteDataPatchSetAddressOrOffset(branch, 0), PROSPERO_OK);
    EXPECT_NE(sceAgcWriteDataPatchSetAddressOrOffset(nullptr, 0), PROSPERO_OK);
    EXPECT_NE(sceAgcBranchPatchSetThenTarget(write, 0, nullptr, 0), PROSPERO_OK);

    Oberon gpu;
    gpu.SubmitGfx({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
    gpu.WaitGpuIdle();
    EXPECT_EQ(dst[0], 1u);
    EXPECT_EQ(dst[1], 0x55u);
    EXPECT_EQ(dst[2], 0x66u);
    EXPECT_EQ(dst[3], 4u);
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 7u);
}

// The game's other block: a copy through L2 of 8 bytes, its source patched to a NOP's payload.
TEST(OberonTest, AgcCopyFromANopsPayload) {
    using namespace Libraries::Agc;
    std::vector<u32> dcb(16, 0xDEADBEEF);
    CommandBuffer cb{};
    cb.bottom = dcb.data();
    cb.top = dcb.data() + dcb.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    alignas(8) u64 dst = 0;
    u32* nop = sceAgcCbNop(&cb, 3);
    u32* copy = sceAgcDcbDmaData(&cb, 0, 0, 0, reinterpret_cast<u64>(&dst), 3, 0, 0, 8, 0, 0, 1);
    ASSERT_TRUE(nop && copy);
    u32* payload = nullptr;
    ASSERT_EQ(sceAgcGetDataPacketPayloadAddress(&payload, nop, 0), PROSPERO_OK);
    *reinterpret_cast<u64*>(payload) = 0x1'0000'0001ull;
    EXPECT_EQ(
        sceAgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate(copy, reinterpret_cast<u64>(payload)),
        PROSPERO_OK);
    Oberon gpu;
    gpu.SubmitGfx({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
    gpu.WaitGpuIdle();
    EXPECT_EQ(dst, 0x1'0000'0001ull);
}

TEST(OberonTest, WhatItDoesNotKnowStops) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    const auto stops = [](const Dcb& dcb) {
        EXPECT_DEATH(
            {
                Oberon gpu;
                RunOn(gpu, dcb);
            },
            "");
    };
    stops(Dcb{}.Put({Pm4Header(3, 0x69, 0), 0x400, 1}));             // context past the array
    stops(Dcb{}.Put({0x40000000u, 0}));                              // a type 1 packet
    stops(Dcb{}.Put({Pm4Header(4, 0x9F, 0), 0, 0, 1}));              // an indirect packet of 4
    stops(Dcb{}.Put({Pm4Header(5, 0x9F, 0), 0, 0, 0x80000000u, 1})); // regs at null
    stops(Dcb{}.Put({Pm4Header(4, 0x11, 0), 2, 0x1000, 0}));         // a base that isn't 1
    stops(Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x2FFF, 1}));            // SH past the array
    stops(Dcb{}.Put({Pm4Header(3, 0x79, 0), 0x1000, 1}));            // uconfig past the array

    // A wait's reserved test, a 64-bit wait on a register, and releases of data not kept.
    stops(Dcb{}.Put({Pm4Header(7, 0x3C, 0), 7, 0, 0, 0, 0, 1}));
    static u64 label = 0;
    // One that would pass, if memory were read.
    stops(Dcb{}.Put({Pm4Header(9, 0x93, 0), 3, static_cast<u32>(reinterpret_cast<u64>(&label)),
                     static_cast<u32>(reinterpret_cast<u64>(&label) >> 32), 0, 0, 0, 0, 1}));
    const auto release = [](u32 data_sel, u32 int_sel = 0) {
        return Dcb{}.Put({Pm4Header(8, 0x49, 0), 0x14, (int_sel << 24) | (data_sel << 29),
                          static_cast<u32>(reinterpret_cast<u64>(&label)),
                          static_cast<u32>(reinterpret_cast<u64>(&label) >> 32), 0, 0, 0});
    };
    stops(release(4)); // the performance counter
    stops(release(6));
    stops(release(1, 1)); // an interrupt alone with data

    // And what it knows doesn't.
    EXPECT_EXIT(
        {
            Oberon gpu;
            RunOn(gpu, Dcb{}
                           .Put({Pm4Header(3, 0x76, 0), 0x2FF, 1})
                           .Put({Pm4Header(3, 0x79, 0), 0xFFF, 1})
                           // An event with an address: there are no counts to write there.
                           .Put({Pm4Header(4, 0x46, 0), 0x139, 0x1000, 0}));
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

// Compute queues beside the graphics one: each waits for the other's label.
TEST(OberonTest, ComputeQueues) {
    alignas(8) u64 labels[4] = {};
    const auto write = [](Dcb& dcb, u64* to, u32 value) {
        dcb.Put({Pm4Header(8, 0x49, 0), 0x14, 2u << 29, Lo(to), Hi(to), value, 0, 0});
    };
    const auto wait = [](Dcb& dcb, u64* at) {
        dcb.Put({Pm4Header(9, 0x93, 0), 0x113, Lo(at), Hi(at), 1, 0, ~0u, ~0u, 1});
    };
    // A compute register, here a dispatch's size, and a wait for it to have a value.
    const auto set = [](Dcb& dcb, u32 value) { dcb.Put({Pm4Header(3, 0x76, 0), 0x201, value}); };
    const auto check = [](Dcb& dcb, u32 value) {
        dcb.Put({Pm4Header(7, 0x3C, 0), 3, 0x2E01, 0, value, ~0u, 1});
    };
    Dcb first;
    set(first, 11);
    wait(first, &labels[0]);
    check(first, 11);
    write(first, &labels[1], 1);
    Dcb second;
    set(second, 22);
    wait(second, &labels[1]);
    check(second, 22);
    write(second, &labels[2], 1);
    // The registers stay for the queue's next buffer, until it resets them.
    Dcb after;
    check(after, 11);
    after.Put({Pm4Header(2, 0x10, 9), 0});
    check(after, 0);
    Dcb graphics;
    set(graphics, 33);
    write(graphics, &labels[0], 1);
    wait(graphics, &labels[2]);
    check(graphics, 33);
    // After the buffers: the last one is still waiting when the test ends, and the GPU may read it
    // until it stops.
    Oberon gpu;
    gpu.SubmitCompute(0x20, first.dwords);
    gpu.SubmitCompute(0x57, second.dwords);
    gpu.SubmitCompute(0x20, after.dwords);
    EXPECT_TRUE(StillBusy(gpu));
    EXPECT_EQ(labels[1], 0u);
    gpu.SubmitGfx(graphics.dwords);
    for (int i = 0; i < 100 && !gpu.IsGpuIdle(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_TRUE(gpu.IsGpuIdle());
    EXPECT_EQ(labels[2], 1u);
    EXPECT_EQ(gpu.regs.cs_program.dim_x, 33u);

    // Commands run while a queue waits.
    labels[0] = 0;
    gpu.SubmitCompute(0x21, first.dwords);
    int ran = 0;
    gpu.SendCommand<true>([&] { ++ran; });
    EXPECT_EQ(ran, 1);
    EXPECT_FALSE(gpu.IsGpuIdle());
}

// The graphics queue's fence comes after the compute buffers that can run by then: a game takes
// them as free once its frame's fence is there.
TEST(OberonTest, ComputeQueuesKeepUp) {
    alignas(8) u64 gate = 0;
    alignas(8) u64 compute_time = 0;
    alignas(8) u64 graphics_time = 0;
    const auto wait = [&](Dcb& dcb) {
        dcb.Put({Pm4Header(9, 0x93, 0), 0x113, Lo(&gate), Hi(&gate), 1, 0, ~0u, ~0u, 1});
    };
    // The GPU's clock.
    const auto fence = [](Dcb& dcb, u64* to) {
        dcb.Put({Pm4Header(8, 0x49, 0), 0x14, 3u << 29, Lo(to), Hi(to), 0, 0, 0});
    };
    Dcb first;
    wait(first);
    Dcb last;
    fence(last, &compute_time);
    Dcb graphics;
    wait(graphics);
    fence(graphics, &graphics_time);
    const Dcb nothing = Dcb{}.Put({Pm4Header(2, 0x10, 0), 0});
    Oberon gpu;
    gpu.SubmitGfx(graphics.dwords);
    gpu.SubmitCompute(0x28, first.dwords);
    for (int i = 0; i < 20; ++i) {
        gpu.SubmitCompute(0x28, nothing.dwords);
    }
    gpu.SubmitCompute(0x28, last.dwords);
    std::atomic_ref{gate}.store(1);
    gpu.WaitGpuIdle();
    EXPECT_NE(compute_time, 0u);
    EXPECT_LE(compute_time, graphics_time);
}

// A buffer that turns into something else on the way is left there, and the next one runs.
TEST(OberonTest, ChangedBufferIsLeft) {
    Oberon gpu;
    RunOn(gpu, Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x10, 1})
                   .Put({0x63, 0, ~0u, ~0u, 0x19})
                   .Put({Pm4Header(3, 0x76, 0), 0x10, 2}));
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x10)], 1u);
    RunOn(gpu, Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x11, 3}));
    EXPECT_EQ(gpu.regs.reg_array[Sh(0x11)], 3u);
}

// The driver's side: a submit, and the event of the interrupt at its end.
TEST(OberonTest, ComputeSubmitTriggersItsEvent) {
    using namespace Libraries::Agc;
    using namespace Libraries::Kernel;
    ProsperoKernelEqueue eq{};
    ASSERT_EQ(sceKernelCreateEqueue(&eq, "AgcEqueue"), 0);
    int udata = 0;
    EXPECT_NE(sceAgcDriverAddEqEvent(eq + 100, 0x20, nullptr), 0);
    ASSERT_EQ(sceAgcDriverAddEqEvent(eq, 0, nullptr), 0);
    ASSERT_EQ(sceAgcDriverAddEqEvent(eq, 0x20, &udata), 0);

    alignas(8) u64 label = 0;
    std::array<u32, 8> acb{
        Pm4Header(8, 0x49, 0), 0x14, (2u << 29) | (2u << 24), Lo(&label), Hi(&label), 5, 0, 0x1234};
    const Packet packet{acb.data(), acb.size(), 0, {}};
    EXPECT_NE(sceAgcDriverSubmitAcb(0x20, nullptr), 0);
    EXPECT_NE(sceAgcDriverSubmitAcb(0, &packet), 0);
    EXPECT_NE(sceAgcDriverSubmitAcb(0x58, &packet), 0);
    ASSERT_EQ(sceAgcDriverSubmitAcb(0x20, &packet), 0);

    ProsperoKernelEvent events[2];
    int count = 0;
    ProsperoKernelUseconds timeout = 2'000'000;
    ASSERT_EQ(sceKernelWaitEqueue(eq, events, 2, &count, &timeout), 0);
    ASSERT_EQ(count, 1);
    EXPECT_EQ(events[0].ident, 0x20u);
    EXPECT_EQ(events[0].filter, ProsperoKernelEvent::Filter::GraphicsCore);
    EXPECT_EQ(events[0].data, 0x1234);
    EXPECT_EQ(sceAgcDriverGetEqContextId(&events[0]), 0x1234u);
    EXPECT_EQ(events[0].udata, &udata);
    EXPECT_EQ(label, 5u);

    // Without the event nothing comes.
    EXPECT_EQ(sceAgcDriverDeleteEqEvent(eq, 0x20), 0);
    EXPECT_NE(sceAgcDriverDeleteEqEvent(eq, 0x20), 0);
    ASSERT_EQ(sceAgcDriverSubmitAcb(0x20, &packet), 0);
    WaitGpuIdle();
    timeout = 1000;
    EXPECT_NE(sceKernelWaitEqueue(eq, events, 2, &count, &timeout), 0);
    ResetGpu();
    EXPECT_EQ(sceKernelDeleteEqueue(eq), 0);
}

TEST(OberonTest, AgcGpuResets) {
    using namespace Libraries::Agc;
    // Nothing to wait for or stop before the first submit.
    WaitGpuIdle();
    ResetGpu();
    std::vector<u32> dcb = {Pm4Header(3, 0x2D, 0), 3, 2};
    DebugState.IncFlipFrameNum();
    const float before = DebugState.GetDrawCallsAvg();
    const Packet packet{dcb.data(), 3, 0, {}};
    EXPECT_EQ(sceAgcDriverSubmitDcb(&packet), PROSPERO_OK);
    WaitGpuIdle();
    ResetGpu();
    EXPECT_EQ(sceAgcDriverSubmitDcb(&packet), PROSPERO_OK) << "made again";
    const Packet nothing{nullptr, 3, 0, {}};
    EXPECT_EQ(sceAgcDriverSubmitDcb(&nothing), PROSPERO_OK);
    WaitGpuIdle();
    DebugState.IncFlipFrameNum();
    EXPECT_FLOAT_EQ(DebugState.GetDrawCallsAvg(), before + (2.0f - before) * 0.05f);

    // The state goes with it, and the shaders the game made.
    EXPECT_EQ(Gpu().regs.num_indices, 3u);
    AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 4});
    ResetGpu();
    EXPECT_EQ(Gpu().regs.num_indices, 0u);
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
    ResetGpu();
}
