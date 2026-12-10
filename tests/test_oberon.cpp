// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstdlib>
#include <initializer_list>
#include <thread>
#include <vector>

#include "core/debug_state.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/error_codes.h"
#include "video_core/amdgpu/oberon.h"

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

} // namespace

TEST(OberonTest, RegisterSets) {
    Oberon gpu;
    EXPECT_TRUE(gpu.IsGpuIdle());
    // The PS5's indirect pairs: bank bits dropped, the sentinel skipped, a context one past the
    // context registers skipped.
    const std::vector<u32> cx = {0x10,  0x111, 0x70000011, 0x222, 0xFFFFFFFF,
                                 0x333, 0x400, 0x444,      0x3FF, 0x555};
    const std::vector<u32> sh = {0x4C, 0x666, 0x2FF, 0x777};
    const std::vector<u32> uc = {0x243, 0x888, 0x10000FFF, 0x999};
    Dcb dcb;
    dcb.Put({Pm4Header(4, 0x76, 0), 0x0C, 0xA, 0xB})
        .Put({Pm4Header(3, 0x7A, 0), 0x20000243, 0x481})
        .Put({Pm4Header(3, 0x79, 0), 0x342, 0x12345678})
        .Indirect(0x9F, cx, 5)
        .Indirect(0x63, sh, 2)
        .Indirect(0x64, uc, 2)
        .Indirect(0x9F, cx, 0);
    RunOn(gpu, dcb);
    const auto& regs = gpu.regs.reg_array;
    EXPECT_EQ(regs[Sh(0x0C)], 0xAu);
    EXPECT_EQ(regs[Sh(0x0D)], 0xBu);
    EXPECT_EQ(regs[Sh(0x0E)], 0u);
    EXPECT_EQ(regs[Uc(0x243)], 0x888u) << "the indirect one came after";
    EXPECT_EQ(regs[Uc(0x342)], 0x12345678u) << "not a tag: the register's written";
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

    // A push saves the context, a pop puts it back.
    Oberon gpu;
    RunOn(gpu, Dcb{}.Indirect(0x9F, three, 1).Tag(0xCA000001u).Indirect(0x9F, five, 1));
    EXPECT_EQ(value(gpu), 5u);
    RunOn(gpu, Dcb{}.Tag(0xCA000002u));
    EXPECT_EQ(value(gpu), 3u);
    // Popped once only.
    RunOn(gpu, Dcb{}.Indirect(0x9F, five, 1).Tag(0xCA000002u));
    EXPECT_EQ(value(gpu), 5u) << "nothing pushed";

    // One context is pushed: a second push is ignored.
    Oberon once;
    RunOn(once, Dcb{}
                    .Indirect(0x9F, three, 1)
                    .Tag(0xCA000001u)
                    .Indirect(0x9F, five, 1)
                    .Tag(0xCA000001u)
                    .Indirect(0x9F, seven, 1)
                    .Tag(0xCA000002u));
    EXPECT_EQ(value(once), 3u);

    // A clear zeros the context; a push and clear saves first.
    Oberon cleared;
    RunOn(cleared, Dcb{}.Indirect(0x9F, three, 1).Tag(0xCA000003u));
    EXPECT_EQ(value(cleared), 0u);
    RunOn(cleared, Dcb{}.Tag(0xCA000002u));
    EXPECT_EQ(value(cleared), 3u);
    RunOn(cleared, Dcb{}.Tag(0xCA000000u));
    EXPECT_EQ(value(cleared), 0u);
    RunOn(cleared, Dcb{}.Indirect(0x9F, five, 1).Tag(0xCA000004u));
    EXPECT_EQ(value(cleared), 5u) << "an operation it doesn't know";

    // A queue reset pops a pushed context first, then clears what it names.
    Oberon popped;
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
        u32* const cmd = Libraries::Agc::sceAgcDcbContextStateOp(&buf, operation);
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

    // Two draws in this frame.
    DebugState.IncFlipFrameNum();
    EXPECT_FLOAT_EQ(DebugState.GetDrawCallsAvg(), before + (2.0f - before) * 0.05f);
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
    static const std::vector<u32> sh_past = {0x300, 1};
    static const std::vector<u32> uc_past = {0x1000, 1};
    stops(Dcb{}.Put({Pm4Header(3, 0x69, 0), 0x10, 1}));              // SET_CONTEXT_REG: not yet
    stops(Dcb{}.Put({0x40000000u, 0}));                              // a type 1 packet
    stops(Dcb{}.Put({0x00000000u, 0}));                              // a type 0 packet
    stops(Dcb{}.Indirect(0x63, sh_past, 1));                         // SH past the SH registers
    stops(Dcb{}.Indirect(0x64, uc_past, 1));                         // uconfig past the array
    stops(Dcb{}.Put({Pm4Header(4, 0x9F, 0), 0, 0, 1}));              // an indirect packet of 4
    stops(Dcb{}.Put({Pm4Header(5, 0x9F, 0), 0, 0, 0x80000000u, 1})); // regs at null
    stops(Dcb{}.Put({Pm4Header(4, 0x46, 0), 0x139, 0x1000, 0}));     // an event with an address
    stops(Dcb{}.Put({Pm4Header(4, 0x11, 0), 2, 0x1000, 0}));         // a base that isn't 1
    stops(Dcb{}.Put({Pm4Header(3, 0x76, 0), 0x2FFF, 1}));            // SH past the array
    stops(Dcb{}.Put({Pm4Header(3, 0x79, 0), 0x1000, 1}));            // uconfig past the array

    // And what it knows doesn't.
    EXPECT_EXIT(
        {
            Oberon gpu;
            RunOn(gpu, Dcb{}
                           .Put({Pm4Header(3, 0x76, 0), 0x2FF, 1})
                           .Put({Pm4Header(3, 0x79, 0), 0xFFF, 1}));
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "");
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

    // The state goes with it.
    EXPECT_EQ(Gpu().regs.num_indices, 3u);
    ResetGpu();
    EXPECT_EQ(Gpu().regs.num_indices, 0u);
    ResetGpu();
}
