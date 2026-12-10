// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  PS5 video out: its buffer attribute, buffers, flip and vblank status, and the
//               ports' flip queue, paced by a 60 Hz vblank thread. Flips are counted and their
//               events sent; nothing is shown yet. No flip master and slave ports, headset port,
//               output modes or process time counter yet.
//   2026-12-07  Flip modes 8 and 9 are valid, as libSceVideoOut has them for a PS5 process.
//   2026-12-07  Named the ASAP and window flip modes, the tiling modes and two attribute
//               options.
//   2026-12-07  A callback at each vblank, for the presenter.
//   2026-12-08  SetFlipCallback, which the presenter prepares the flipped
//               buffer's frame with, and which waits for the old callback's calls, and the flip's
//               tag at each vblank.
//   2026-12-10  SetFlipCallback, which the presenter prepares the flipped buffer's frame with, and
//               which waits for the old callback's calls, and the flip's tag at each vblank.

#pragma once

#include <functional>

#include "common/types.h"
#include "core/libraries/kernel/equeue.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::VideoOut {

constexpr s32 BusTypeMain = 0;
constexpr s32 BusTypeOverlay = 1;
constexpr s32 BusTypeSub = 2;

constexpr s32 FlipModeVsync = 1;
constexpr s32 FlipModeAsap = 2;
constexpr s32 FlipModeWindow = 3;
constexpr s32 FlipModeVsyncMulti = 4;
constexpr s32 FlipModeSlave = 8;
constexpr s32 FlipModeMaster = 9;

constexpr s32 BufferIndexBlack = -2;
constexpr s32 BufferIndexBlank = -1;
constexpr s32 MaxDisplayBuffers = 16;
constexpr s32 MaxDisplayBufferGroups = 4;
constexpr u32 FlipQueueCapacity = 16;

constexpr s32 BufferAttributeCategoryUncompressed = 0;
constexpr s32 BufferAttributeCategoryCompressed = 1;

constexpr u32 TilingModeTile = 0;
constexpr u32 TilingModeLinear = 1;

constexpr u64 BufferAttributeOptionStrictColorimetry = 1ULL << 3;
constexpr u64 BufferAttributeOptionAlphaPremultiplied = 1ULL << 5;

enum class EventId : s16 {
    Flip = 0,
    Vblank = 1,
    PreVblankStart = 2,
    SetMode = 8,
};

struct BufferAttribute2 {
    u32 reserved0;
    u32 tiling_mode;
    u32 aspect_ratio;
    u32 width;
    u32 height;
    u32 pitch_in_pixel;
    u64 option;
    u64 pixel_format;
    u64 dcc_cb_register_clear_color;
    u32 dcc_control;
    u32 pad0;
    u64 reserved1[3];
};
static_assert(sizeof(BufferAttribute2) == 0x50);

struct Buffers {
    const void* data;
    const void* metadata;
    const void* reserved[2];
};
static_assert(sizeof(Buffers) == 0x20);

// The PS5's layout.
struct FlipStatus {
    u64 count = 0;
    u64 process_time = 0;
    u64 reserved0 = 0;
    s64 flip_arg = 0;
    u64 reserved1 = 0;
    u64 process_time_counter = 0;
    s32 gc_queue_num = 0;
    s32 flip_pending_num = 0;
    s32 current_buffer = 0;
    u32 reserved2 = 0;
    u64 submit_process_time_counter = 0;
    u64 reserved3[7] = {};
};
static_assert(sizeof(FlipStatus) == 0x80);

// The PS5's layout.
struct VblankStatus {
    u64 count = 0;
    u64 process_time = 0;
    u64 reserved = 0;
    u64 process_time_counter = 0;
    u8 flags = 0;
    u8 phase = 0;
    u8 pad1[6] = {};
};
static_assert(sizeof(VblankStatus) == 0x28);

s32 PS5_SYSV_ABI sceVideoOutOpen(s32 user_id, s32 bus_type, s32 index, const void* param);
s32 PS5_SYSV_ABI sceVideoOutClose(s32 handle);
void PS5_SYSV_ABI sceVideoOutSetBufferAttribute2(BufferAttribute2* attribute, u64 pixel_format,
                                                 u32 tiling_mode, u32 width, u32 height, u64 option,
                                                 u32 dcc_control, u64 dcc_cb_register_clear_color);
s32 PS5_SYSV_ABI sceVideoOutRegisterBuffers2(s32 handle, s32 set_index, s32 buffer_index_start,
                                             const Buffers* buffers, s32 buffer_num,
                                             const BufferAttribute2* attribute, s32 category,
                                             void* option);
s32 PS5_SYSV_ABI sceVideoOutAddFlipEvent(Kernel::ProsperoKernelEqueue eq, s32 handle, void* udata);
s32 PS5_SYSV_ABI sceVideoOutSubmitFlip(s32 handle, s32 index, s32 flip_mode, s64 flip_arg);
s32 PS5_SYSV_ABI sceVideoOutGetFlipStatus(s32 handle, FlipStatus* status);
s32 PS5_SYSV_ABI sceVideoOutGetEventData(const Kernel::ProsperoKernelEvent* ev, s64* data);

/// A flip that a submitted command buffer asks for, queued as sceVideoOutSubmitFlip queues one.
s32 SubmitFlipFromGpu(s32 handle, s32 index, s32 flip_mode, s64 flip_arg);
/// The port's labels, one per buffer, and its bus; null if the port isn't open.
u64* GetBufferLabels(s32 handle, s32* bus);
/// Called at each vblank on the vblank thread, with whether a port flipped at it and the tag the
/// flip callback returned for the flip; null for none. The ports are locked meanwhile, so it
/// should only signal.
void SetVblankCallback(std::function<void(bool flipped, u64 frame_tag)> callback);

/// Called for each flip before it's queued, on the thread that flips, with the buffer's address
/// and attribute, or a null address for a blank or black flip. It returns a tag for the flip.
/// Setting it returns once the old one's calls are done.
using FlipCallback = std::function<u64(VAddr address, const BufferAttribute2& attribute)>;
void SetFlipCallback(FlipCallback callback);
/// Closes the ports and stops the vblank thread, as a game that ends leaves them.
void Reset();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::VideoOut
