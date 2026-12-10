// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <iterator>
#include <thread>
#include <vector>

#include "core/libraries/agc/agc.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/videoout/video_out.h"
#include "core/libraries/videoout/videoout_error.h"
#include "guest_test.h"
#include "video_core/display_buffer.h"

using namespace Guest;
using namespace Libraries::VideoOut;

namespace {

class VideoOutTest : public GameTest {};

template <typename F>
F Hle(const char* nid, const char* lib) {
    return Guest::Hle<F>(nid, lib, lib);
}

template <typename F>
F VideoOut(const char* nid) {
    return Hle<F>(nid, "libSceVideoOut");
}

using OpenFn = s32(PS5_SYSV_ABI*)(s32, s32, s32, const void*);
using HandleFn = s32(PS5_SYSV_ABI*)(s32);
using SetAttributeFn = void(PS5_SYSV_ABI*)(BufferAttribute2*, u64, u32, u32, u32, u64, u32, u64);
using AddOptionFn = void(PS5_SYSV_ABI*)(BufferAttribute2*, u64);
using RegisterFn = s32(PS5_SYSV_ABI*)(s32, s32, s32, const Buffers*, s32, const BufferAttribute2*,
                                      s32, void*);
using HandleIntFn = s32(PS5_SYSV_ABI*)(s32, s32);
using AddVideoEventFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, s32, void*);
using DeleteVideoEventFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, s32);
using SubmitFlipFn = s32(PS5_SYSV_ABI*)(s32, s32, s32, s64);
using FlipStatusFn = s32(PS5_SYSV_ABI*)(s32, FlipStatus*);
using VblankStatusFn = s32(PS5_SYSV_ABI*)(s32, VblankStatus*);
using EventFn = s32(PS5_SYSV_ABI*)(const ProsperoKernelEvent*);
using EventDataFn = s32(PS5_SYSV_ABI*)(const ProsperoKernelEvent*, s64*);
using SetFlipFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u32, s32, u32, s64);
using SubmitDcbFn = s32(PS5_SYSV_ABI*)(const Libraries::Agc::Packet*);
using SubmitMultiDcbsFn = s32(PS5_SYSV_ABI*)(u32* const*, const u32*, u32);

OpenFn Open() {
    return VideoOut<OpenFn>("Up36PTk687E");
}
HandleFn Close() {
    return VideoOut<HandleFn>("uquVH4-Du78");
}
RegisterFn RegisterBuffers() {
    return VideoOut<RegisterFn>("rKBUtgRrtbk");
}
AddVideoEventFn AddFlipEvent() {
    return VideoOut<AddVideoEventFn>("HXzjK9yI30k");
}
SubmitFlipFn SubmitFlip() {
    return VideoOut<SubmitFlipFn>("U46NwOiJpys");
}
FlipStatusFn GetFlipStatus() {
    return VideoOut<FlipStatusFn>("SbU3dwp80lQ");
}
EventFn GetEventId() {
    return VideoOut<EventFn>("U2JJtSqNKZI");
}
EventDataFn GetEventData() {
    return VideoOut<EventDataFn>("rWUTcKdkUzQ");
}
EventFn GetEventCount() {
    return VideoOut<EventFn>("Mt4QHHkxkOc");
}
HandleFn IsFlipPending() {
    return VideoOut<HandleFn>("zgXifHT9ErY");
}

// Waits for the port's next flip event: its argument.
s64 PS5_SYSV_ABI WaitForFlip(ProsperoKernelEqueue eq) {
    ProsperoKernelEvent ev{};
    int out = -1;
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
    EXPECT_EQ(GetEventId()(&ev), 0);
    EXPECT_EQ(ev.filter, ProsperoKernelEvent::Filter::VideoOut);
    s64 arg = 0;
    EXPECT_EQ(GetEventData()(&ev, &arg), PROSPERO_OK);
    return arg;
}

void* PS5_SYSV_ABI VideoOutPorts(void*) {
    // Opening: the main port is 1, and opens once.
    EXPECT_EQ(Open()(255, 7, 0, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE) << "no such bus";
    EXPECT_EQ(Open()(255, BusTypeMain, 1, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(Open()(0, BusTypeMain, 0, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE)
        << "the system user's only";
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    EXPECT_EQ(handle, 1);
    EXPECT_EQ(Open()(255, BusTypeMain, 0, nullptr), PROSPERO_VIDEO_OUT_ERROR_RESOURCE_BUSY);
    const s32 sub = Open()(255, BusTypeSub, 0, nullptr);
    EXPECT_EQ(sub, 3);
    EXPECT_EQ(Close()(sub), PROSPERO_OK);
    EXPECT_EQ(Close()(sub), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Close()(0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Close()(4), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);

    // The attribute: everything else zero.
    BufferAttribute2 attribute;
    std::memset(&attribute, 0xCC, sizeof(attribute));
    VideoOut<SetAttributeFn>("PjS5uASwcV8")(&attribute, 0x8000000022000000ULL, 1, 1920, 1080, 4, 5,
                                            6);
    EXPECT_EQ(attribute.pixel_format, 0x8000000022000000ULL);
    EXPECT_EQ(attribute.tiling_mode, 1u);
    EXPECT_EQ(attribute.width, 1920u);
    EXPECT_EQ(attribute.height, 1080u);
    EXPECT_EQ(attribute.option, 4u);
    EXPECT_EQ(attribute.dcc_control, 5u);
    EXPECT_EQ(attribute.dcc_cb_register_clear_color, 6u);
    EXPECT_EQ(attribute.reserved0, 0u);
    EXPECT_EQ(attribute.aspect_ratio, 0u);
    EXPECT_EQ(attribute.pitch_in_pixel, 0u);
    EXPECT_EQ(attribute.pad0, 0u);
    EXPECT_EQ(attribute.reserved1[2], 0u);
    VideoOut<AddOptionFn>("MBlv8YWoyOk")(&attribute, 0x20);
    EXPECT_EQ(attribute.option, 0x24u);
    attribute.option = BufferAttributeOptionAlphaPremultiplied;
    attribute.dcc_control = 0;

    // Registering buffers: checked in this order.
    std::vector<u32> pixels(64);
    const Buffers buffers[2] = {{pixels.data(), nullptr, {}}, {pixels.data() + 32, nullptr, {}}};
    EXPECT_EQ(RegisterBuffers()(2, 0, 0, nullptr, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS)
        << "before the handle";
    EXPECT_EQ(RegisterBuffers()(2, 0, 0, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, nullptr, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, nullptr, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    int option = 0;
    EXPECT_EQ(RegisterBuffers()(handle, 4, 0, buffers, 2, &attribute, 0, &option),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION);
    BufferAttribute2 bad = attribute;
    bad.pitch_in_pixel = 1920;
    EXPECT_EQ(RegisterBuffers()(handle, 4, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_PITCH);
    EXPECT_EQ(RegisterBuffers()(handle, 4, -1, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(RegisterBuffers()(handle, -1, 0, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(RegisterBuffers()(handle, 0, -1, buffers, 2, &attribute, 9, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 15, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 0, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 2, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_CATEGORY);
    const Buffers with_metadata[2] = {{pixels.data(), pixels.data(), {}},
                                      {pixels.data() + 32, pixels.data(), {}}};
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, with_metadata, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS)
        << "uncompressed: no metadata";
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 1, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE)
        << "two at least";
    bad = attribute;
    bad.reserved0 = 1;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    bad = attribute;
    bad.reserved1[1] = 1;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    bad = attribute;
    bad.option = 0x80000007;
    bad.width = 1000;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION);
    bad = attribute;
    bad.width = 1000;
    bad.pixel_format = 0x1234;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_RESOLUTION);
    bad.width = 1920;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_PIXEL_FORMAT);
    bad = attribute;
    bad.pixel_format = 0xc001120400000000ULL;
    bad.width = 3840;
    bad.height = 1600;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_RESOLUTION)
        << "not in this format";
    bad = attribute;
    bad.tiling_mode = 5;
    bad.aspect_ratio = 1;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_TILING_MODE);
    bad.tiling_mode = TilingModeTile;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO);
    bad = attribute;
    bad.option = 4;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION)
        << "options 0 to 2 go together";
    bad.option = 0x40;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION);
    bad = attribute;
    bad.dcc_control = 0x24;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL)
        << "uncompressed";
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 1, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_TILING_MODE)
        << "compressed, linear";
    BufferAttribute2 compressed = attribute;
    compressed.tiling_mode = TilingModeTile;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &compressed, 1, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL)
        << "compressed, without DCC";
    compressed.dcc_control = 0x48;
    compressed.width = 3840;
    compressed.height = 2160;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &compressed, 1, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL)
        << "too wide for it";
    compressed.dcc_control = 0x208;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 14, buffers, 2, &compressed, 1, nullptr), PROSPERO_OK)
        << "the last two";
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED)
        << "the set's taken";
    EXPECT_EQ(RegisterBuffers()(handle, 1, 13, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED);
    const auto unregister = VideoOut<HandleIntFn>("N5KDtkIjjJ4");
    EXPECT_EQ(unregister(handle, 1), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(unregister(handle, 4), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(unregister(2, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(unregister(handle, 0), PROSPERO_OK);
    EXPECT_EQ(SubmitFlip()(handle, 14, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX)
        << "unregistered";
    bad = attribute;
    bad.width = 1600;
    bad.height = 900;
    EXPECT_EQ(RegisterBuffers()(handle, 1, 13, buffers, 2, &bad, 0, nullptr), PROSPERO_OK)
        << "free again, at a 16:9 size of its own";
    EXPECT_EQ(unregister(handle, 1), PROSPERO_OK);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 0, nullptr), PROSPERO_OK);

    // Flip rates.
    const auto set_flip_rate = VideoOut<HandleIntFn>("CBiu4mCE1DA");
    EXPECT_EQ(set_flip_rate(2, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(set_flip_rate(handle, 3), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(set_flip_rate(handle, -1), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);

    // Flips: errors, then one each way.
    FlipStatus status;
    EXPECT_EQ(GetFlipStatus()(handle, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(GetFlipStatus()(2, &status), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 0u);
    EXPECT_EQ(status.flip_arg, -1);
    EXPECT_EQ(status.current_buffer, -1);
    EXPECT_EQ(SubmitFlip()(2, 0, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(SubmitFlip()(handle, 0, 0, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE);
    EXPECT_EQ(SubmitFlip()(handle, 0, 5, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE)
        << "a PS4 process's";
    EXPECT_EQ(SubmitFlip()(handle, 0, 7, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE);
    EXPECT_EQ(SubmitFlip()(handle, 0, 10, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE);
    EXPECT_EQ(SubmitFlip()(handle, 16, 0, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX)
        << "before the mode";
    EXPECT_EQ(SubmitFlip()(handle, 16, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(SubmitFlip()(handle, -3, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(SubmitFlip()(handle, 2, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);

    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "flips"), PROSPERO_OK);
    int udata = 0;
    EXPECT_EQ(AddFlipEvent()(eq + 1000, handle, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(AddFlipEvent()(eq, 2, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(AddFlipEvent()(eq, handle, &udata), PROSPERO_OK);
    EXPECT_EQ(AddFlipEvent()(eq, handle, &udata), PROSPERO_OK) << "again";

    // From the CPU.
    EXPECT_EQ(SubmitFlip()(handle, 1, FlipModeVsync, -5), PROSPERO_OK);
    {
        ProsperoKernelEvent ev{};
        int out = -1;
        EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
        EXPECT_EQ(out, 1);
        EXPECT_EQ(ev.udata, &udata);
        EXPECT_EQ(ev.ident, (0x06ULL << 48) | (static_cast<u64>(handle) << 40))
            << "its kind and port";
        EXPECT_EQ(GetEventCount()(&ev), 1);
        EXPECT_EQ(ev.fflags, 1u);
        s64 arg = 0;
        EXPECT_EQ(GetEventData()(&ev, &arg), PROSPERO_OK);
        EXPECT_EQ(arg, -5) << "signed";
        EXPECT_EQ(GetEventData()(&ev, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        EXPECT_EQ(GetEventData()(nullptr, &arg), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        EXPECT_EQ(GetEventId()(nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        EXPECT_EQ(GetEventCount()(nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        ProsperoKernelEvent other = ev;
        other.filter = ProsperoKernelEvent::Filter::User;
        EXPECT_EQ(GetEventId()(&other), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        EXPECT_EQ(GetEventData()(&other, &arg), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        EXPECT_EQ(GetEventCount()(&other), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        other = ev;
        other.ident = 3;
        EXPECT_EQ(GetEventId()(&other), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        other.ident = 0x51ULL << 48;
        EXPECT_EQ(GetEventId()(&other), 8);
        other.ident = 0x60ULL << 48;
        EXPECT_EQ(GetEventId()(&other), 0xe);
        other.ident = 0x07ULL << 48;
        other.data = static_cast<s64>(0x8000000000000000ULL);
        EXPECT_EQ(GetEventData()(&other, &arg), PROSPERO_OK);
        EXPECT_EQ(arg, 0x800000000000) << "a vblank's isn't signed";
    }
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 1u);
    EXPECT_EQ(status.flip_arg, -5);
    EXPECT_EQ(status.current_buffer, 1);
    EXPECT_EQ(status.flip_pending_num, 0);
    EXPECT_EQ(status.gc_queue_num, 0);
    EXPECT_GT(status.process_time, 0u);

    // From a command buffer: the packet and its flip.
    std::vector<u32> memory(80, 0xDEADBEEF);
    Libraries::Agc::CommandBuffer cb{};
    cb.bottom = memory.data();
    cb.top = memory.data() + memory.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    const auto set_flip = Hle<SetFlipFn>("YUeqkyT7mEQ", "libSceAgc");
    EXPECT_EQ(set_flip(nullptr, handle, 0, FlipModeVsync, 7), nullptr);
    EXPECT_EQ(set_flip(&cb, 2, 0, FlipModeVsync, 7), nullptr) << "not open";
    EXPECT_EQ(set_flip(&cb, handle, 16, FlipModeVsync, 7), nullptr);
    EXPECT_EQ(set_flip(&cb, handle, -3, FlipModeVsync, 7), nullptr);
    EXPECT_EQ(cb.cursor_up, cb.bottom) << "nothing written";
    u32* cmd = set_flip(&cb, handle, 0, FlipModeVsync, 0x123456789A);
    EXPECT_EQ(cmd, memory.data());
    EXPECT_EQ(cb.cursor_up - cb.bottom, 64);
    EXPECT_EQ(memory[64], 0xDEADBEEFu);
    s32 bus = -1;
    const u64 label = reinterpret_cast<u64>(GetBufferLabels(handle, &bus));
    EXPECT_EQ(bus, BusTypeMain);
    const u32 expected[19] = {
        0xC0027900u | (1 << 2),
        0x342,
        0xC7010107,
        0,
        0xC0043700u | (1 << 2),
        0x06010000,
        0xC343,
        0,
        0x3456789A,
        0x12,
        0xC0064900u,
        0x06200504,
        0x42010000,
        static_cast<u32>(label),
        static_cast<u32>(label >> 32),
        1,
        0,
        1,
        0xC02C1000u,
    };
    for (size_t i = 0; i < std::size(expected); i++) {
        EXPECT_EQ(cmd[i], expected[i]) << i;
    }
    const Libraries::Agc::Packet packet{cmd, 64, 0, {}};
    const auto submit_dcb = Hle<SubmitDcbFn>("UglJIZjGssM", "libSceAgcDriver");
    EXPECT_EQ(submit_dcb(nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(submit_dcb(&packet), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 0x123456789A);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 2u);
    EXPECT_EQ(status.current_buffer, 0);
    EXPECT_EQ(status.gc_queue_num, 0);

    // A blank buffer, among other packets, in several command buffers.
    cb.cursor_up = cb.bottom;
    memory[0] = 0xC0001000u; // a NOP of two dwords
    memory[1] = 0;
    memory[2] = 0x80000000u; // filler
    cb.cursor_up += 3;
    cmd = set_flip(&cb, handle, BufferIndexBlank, FlipModeVsync, 9);
    EXPECT_EQ(cmd[2], 0xC70101FFu);
    EXPECT_EQ(cmd[12], 0x02010000u);
    EXPECT_EQ(cmd[13], 0u);
    EXPECT_EQ(cmd[15], 0u);
    std::vector<u32> empty;
    u32* const dcbs[3] = {memory.data(), nullptr, empty.data()};
    const u32 sizes[3] = {67, 5, 0};
    const auto submit_multi = Hle<SubmitMultiDcbsFn>("6UzEidRZwkg", "libSceAgcDriver");
    EXPECT_EQ(submit_multi(nullptr, sizes, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(submit_multi(dcbs, nullptr, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(submit_multi(nullptr, nullptr, 0), PROSPERO_OK);
    EXPECT_EQ(submit_multi(dcbs, sizes, 3), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 9);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.current_buffer, BufferIndexBlank);

    // One cut short, or with a broken block, does nothing. The GPU runs them on its own thread,
    // so each is done before the buffer changes.
    const Libraries::Agc::Packet short_packet{memory.data(), 66, 0, {}};
    EXPECT_EQ(submit_dcb(&short_packet), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    const Libraries::Agc::Packet whole{memory.data(), 67, 0, {}};
    memory[3 + 10] = 0;
    EXPECT_EQ(submit_dcb(&whole), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    memory[3 + 10] = 0xC0064900u;
    memory[3 + 4] = 0;
    EXPECT_EQ(submit_dcb(&whole), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    memory[3 + 4] = 0xC0043704u;
    EXPECT_EQ(IsFlipPending()(handle), 0);
    EXPECT_EQ(IsFlipPending()(2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);

    // Found among draw packets, and after a NOP of the largest count, which is one dword.
    using DrawAutoFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u32, u64);
    using EventWriteFn =
        u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u8, const volatile void*);
    std::vector<u32> draws(128, 0xDEADBEEF);
    cb.bottom = draws.data();
    cb.top = draws.data() + draws.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    EXPECT_NE(Hle<DrawAutoFn>("Yw0jKSqop+E", "libSceAgc")(&cb, 3, 0), nullptr);
    *cb.cursor_up++ = 0xFFFF1000u;
    EXPECT_NE(Hle<EventWriteFn>("aJf+j5yntiU", "libSceAgc")(&cb, 0x10, nullptr), nullptr);
    EXPECT_NE(set_flip(&cb, handle, 1, FlipModeVsync, 11), nullptr);
    const Libraries::Agc::Packet drawn{
        draws.data(), static_cast<u32>(cb.cursor_up - cb.bottom), 0, {}};
    EXPECT_EQ(drawn.dw_num, 3u + 1 + 2 + 64);
    EXPECT_EQ(submit_dcb(&drawn), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 11);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.current_buffer, 1);

    // A flip rate of 2: one flip every third vblank.
    EXPECT_EQ(set_flip_rate(handle, 2), PROSPERO_OK);
    VblankStatus vblank{};
    const auto get_vblank_status = VideoOut<VblankStatusFn>("1FZBKy8HeNU");
    EXPECT_EQ(get_vblank_status(handle, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(get_vblank_status(2, &vblank), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(SubmitFlip()(handle, 0, FlipModeVsync, 1), PROSPERO_OK);
    EXPECT_EQ(SubmitFlip()(handle, 1, FlipModeVsyncMulti, 2), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 1);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    const u64 first = vblank.count;
    EXPECT_EQ(WaitForFlip(eq), 2);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    EXPECT_GE(vblank.count - first, 2u) << "not at the next vblank";
    EXPECT_LE(vblank.count - first, 4u);
    EXPECT_EQ(set_flip_rate(handle, 0), PROSPERO_OK);

    // The queue holds 16.
    s32 result = PROSPERO_OK;
    int queued = 0;
    while (queued < 20 && (result = SubmitFlip()(handle, 0, FlipModeVsync, 0)) == PROSPERO_OK) {
        queued++;
    }
    EXPECT_EQ(result, PROSPERO_VIDEO_OUT_ERROR_FLIP_QUEUE_FULL);
    EXPECT_GE(queued, 16);
    EXPECT_LE(queued, 17) << "a vblank may take one";
    EXPECT_GE(IsFlipPending()(handle), 15);

    // Vblank events, and waits.
    const auto add_vblank_event = VideoOut<AddVideoEventFn>("Xru92wHJRmg");
    const auto add_pre_vblank_event = VideoOut<AddVideoEventFn>("keipklF0pMY");
    ProsperoKernelEqueue vblanks = 0;
    EXPECT_EQ(CreateEqueue()(&vblanks, "vblanks"), PROSPERO_OK);
    EXPECT_EQ(add_vblank_event(vblanks, handle, nullptr), PROSPERO_OK);
    EXPECT_EQ(add_pre_vblank_event(vblanks, handle, nullptr), PROSPERO_OK);
    EXPECT_EQ(add_vblank_event(vblanks, 2, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    // Two vblanks since the events were added, however slow the machine.
    const auto wait_vblank = VideoOut<HandleFn>("j6RaAUlaLv0");
    EXPECT_EQ(wait_vblank(handle), PROSPERO_OK);
    EXPECT_EQ(wait_vblank(handle), PROSPERO_OK);
    ProsperoKernelEvent evs[2]{};
    int out = -1;
    u32 timeout = 1'000'000;
    EXPECT_EQ(WaitEqueue()(vblanks, evs, 2, &out, &timeout), PROSPERO_OK);
    EXPECT_EQ(out, 2);
    bool seen[2] = {};
    for (const auto& ev : evs) {
        const s32 id = GetEventId()(&ev);
        EXPECT_TRUE(id == 1 || id == 2) << id;
        if (id == 1 || id == 2) {
            seen[id - 1] = true;
            EXPECT_GE(GetEventCount()(&ev), 2) << "two vblanks or more since added";
        }
    }
    EXPECT_TRUE(seen[0] && seen[1]);
    EXPECT_EQ(wait_vblank(2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    const u64 before = vblank.count;
    EXPECT_EQ(wait_vblank(handle), PROSPERO_OK);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    EXPECT_GT(vblank.count, before);
    EXPECT_GT(vblank.process_time, 0u);

    // Deleting events.
    const auto delete_vblank_event = VideoOut<DeleteVideoEventFn>("oNOQn3knW6s");
    const auto delete_pre_vblank_event = VideoOut<DeleteVideoEventFn>("elWQ9vERF-Q");
    const auto delete_flip_event = VideoOut<DeleteVideoEventFn>("-Ozn0F1AFRg");
    EXPECT_EQ(delete_vblank_event(vblanks, 2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(delete_vblank_event(vblanks + 1000, handle),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(delete_vblank_event(vblanks, handle), PROSPERO_OK);
    EXPECT_EQ(delete_vblank_event(vblanks, handle), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT)
        << "twice";
    EXPECT_EQ(delete_pre_vblank_event(vblanks, handle), PROSPERO_OK);
    EXPECT_EQ(delete_flip_event(vblanks, handle), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT)
        << "never added";
    timeout = 0;
    while (WaitEqueue()(vblanks, evs, 2, &out, &timeout) == PROSPERO_OK) {
    }
    timeout = 60'000;
    EXPECT_EQ(WaitEqueue()(vblanks, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "deleted";

    // Closing ends the flips and deletes the events from their queues, triggered or not.
    while (IsFlipPending()(handle) != 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(SubmitFlip()(handle, 0, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(GetBufferLabels(handle, &bus), nullptr);
    timeout = 0;
    EXPECT_EQ(WaitEqueue()(eq, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "the last flips' event";
    EXPECT_EQ(Open()(255, BusTypeMain, 0, nullptr), handle) << "opens again";
    EXPECT_EQ(SubmitFlip()(handle, 0, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX)
        << "no buffers";
    EXPECT_EQ(SubmitFlip()(handle, BufferIndexBlack, FlipModeVsync, 0), PROSPERO_OK);
    timeout = 60'000;
    EXPECT_EQ(WaitEqueue()(eq, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "no flip event";
    // A slow machine may not have flipped yet.
    while (IsFlipPending()(handle) != 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 1u) << "a new port";
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(vblanks), PROSPERO_OK);
    return nullptr;
}

u32 DemoTileOffset(u32 x, u32 y) {
    const auto bit = [](u32 v, u32 n) { return (v >> n) & 1u; };
    return bit(x, 0) | bit(x, 1) << 1 | bit(y, 0) << 2 | bit(y, 1) << 3 | bit(y, 2) << 4 |
           bit(x, 2) << 5 | (bit(x, 3) ^ bit(y, 3)) << 6 | (bit(x, 4) ^ bit(y, 4)) << 7 |
           (bit(x, 6) ^ bit(y, 5)) << 8 | (bit(x, 5) ^ bit(y, 6)) << 9 | bit(y, 3) << 10 |
           bit(x, 4) << 11 | bit(y, 6) << 12 | bit(x, 6) << 13 | bit(x, 7) << 14 | bit(x, 8) << 15;
}

u32 DemoOffset(u32 x, u32 y) {
    return (y / 128) * (128 * 1920) + (x / 512) * (512 * 128) + DemoTileOffset(x % 512, y % 128);
}

u32 Pixel(u32 x, u32 y) {
    return x | (y << 16);
}

} // namespace

TEST(DisplayBufferTest, Formats) {
    using VideoCore::DisplayFormat;
    using VideoCore::GetDisplayFormat;
    EXPECT_EQ(GetDisplayFormat(0x8000000022000000ULL), DisplayFormat::R8G8B8A8);
    EXPECT_EQ(GetDisplayFormat(0x8000000000000000ULL), DisplayFormat::B8G8R8A8);
    EXPECT_EQ(GetDisplayFormat(0x8100000022000000ULL), DisplayFormat::A2B10G10R10);
    EXPECT_EQ(GetDisplayFormat(0x8100000600000000ULL), DisplayFormat::A2R10G10B10);
    EXPECT_EQ(GetDisplayFormat(0xc001000622000000ULL), DisplayFormat::Unsupported) << "64 bits";
}

TEST(DisplayBufferTest, RenderTargetBlocks) {
    // Each pixel of a block has its own element.
    std::vector<bool> seen(128 * 128);
    for (u32 y = 0; y < 128; y++) {
        for (u32 x = 0; x < 128; x++) {
            const u32 element = VideoCore::RenderTargetElement(x, y);
            ASSERT_LT(element, seen.size());
            EXPECT_FALSE(seen[element]) << x << ", " << y;
            seen[element] = true;
            EXPECT_EQ(element, DemoTileOffset(x, y)) << x << ", " << y;
        }
    }
}

TEST(DisplayBufferTest, ReadsTheDemosTiledBuffer) {
    // 15 blocks a row, 9 rows of them.
    std::vector<u32> tiled(15 * 9 * 128 * 128, 0xDEADBEEF);
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            tiled[DemoOffset(x, y)] = Pixel(x, y);
        }
    }
    const VideoCore::DisplayBuffer buffer{
        tiled.data(), 0x8000000022000000ULL, TilingModeTile, 1920, 1080, 1920};
    std::vector<u32> linear(1920 * 1080);
    ASSERT_TRUE(VideoCore::ReadDisplayBuffer(buffer, linear));
    u32 wrong = 0;
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            wrong += linear[y * 1920 + x] != Pixel(x, y) ? 1 : 0;
        }
    }
    EXPECT_EQ(wrong, 0u);
}

TEST(DisplayBufferTest, ReadsLinearBuffersWithAPitch) {
    std::vector<u32> rows(4 * 3, 0xDEADBEEF);
    for (u32 y = 0; y < 3; y++) {
        for (u32 x = 0; x < 2; x++) {
            rows[y * 4 + x] = Pixel(x, y);
        }
    }
    const VideoCore::DisplayBuffer buffer{
        rows.data(), 0x8000000000000000ULL, TilingModeLinear, 2, 3, 4};
    std::vector<u32> linear(6);
    ASSERT_TRUE(VideoCore::ReadDisplayBuffer(buffer, linear));
    EXPECT_EQ(linear, (std::vector<u32>{Pixel(0, 0), Pixel(1, 0), Pixel(0, 1), Pixel(1, 1),
                                        Pixel(0, 2), Pixel(1, 2)}));
}

TEST(DisplayBufferTest, WhatItCantRead) {
    std::vector<u32> pixels(4);
    std::vector<u32> out(4);
    VideoCore::DisplayBuffer buffer{
        pixels.data(), 0xc001000622000000ULL, TilingModeLinear, 2, 2, 2};
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out)) << "64 bits";
    buffer.pixel_format = 0x8000000022000000ULL;
    buffer.tiling_mode = 4;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out)) << "tiling mode";
    buffer.tiling_mode = TilingModeLinear;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, std::span<u32>{out}.first(3))) << "too small";
    buffer.pitch = 1;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out)) << "pitch under the width";
    buffer.pitch = 2;
    buffer.data = nullptr;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out));
}

TEST_F(VideoOutTest, Ports) {
    RunMain(VideoOutPorts);
}
