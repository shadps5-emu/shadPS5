// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  PS5 video out, without a presenter: ports, buffer registration, flip rate, the
//               flip, vblank and pre-vblank events, the CPU and GPU flip queue and its status,
//               paced by a 60 Hz vblank thread. A flip completes at the first vblank it's due
//               at, and nothing is shown. No flip master and slave ports, headset port, output
//               modes or process time counter yet. Bad arguments are errors.
//   2026-12-07  An event's data is signed, so its argument is read unsigned.
//   2026-12-07  Checked as libSceVideoOut checks: events are named by their kind and port,
//               deleting one that isn't there is an error, a port opens for the system user
//               only, a buffer set is checked in its order (its pitch, metadata, reserved
//               fields, option bits, resolution and pixel format too, and two buffers at
//               least), unregistering an unknown set is INVALID_VALUE, and a flip's index is
//               checked before its mode, with modes 1 to 4, 8 and 9 valid.
//   2026-12-07  A set's tiling mode, aspect ratio, option bits and DCC control are checked too,
//               a compressed set's DCC control against the pixel size and width.
//   2026-12-07  A callback at each vblank, for the presenter.
//   2026-12-08  each flip calls the flip callback, for the presenter, with
//               the buffer it shows before it's queued, outside the lock, the vblank callback
//               gets the tag the callback returned for the flip it shows. Setting the callback
//               waits for the calls of the old one that are running, as the presenter that goes
//               may be preparing a frame.

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "core/libraries/videoout/video_out.h"
#include "core/libraries/videoout/videoout_error.h"

namespace Libraries::VideoOut {

using Kernel::ProsperoKernelEqueue;
using Kernel::ProsperoKernelEvent;

namespace {

// The buses a port opens on; a port's handle is its bus's place here, plus one.
constexpr std::array Buses{BusTypeMain, BusTypeOverlay, BusTypeSub};
constexpr s32 NumPorts = static_cast<s32>(Buses.size());

constexpr auto VblankPeriod = std::chrono::nanoseconds(1'000'000'000 / 60);

// The only user a port opens for.
constexpr s32 SystemUserId = 0xff;

// The kinds of event a port's are, in their idents' top 16 bits.
constexpr u16 InternalFlip = 0x06;
constexpr u16 InternalVblank = 0x07;
constexpr u16 InternalPreVblankStart = 0x59;

constexpr std::array<u64, 30> PixelFormats{
    0x8000000000000000ULL, 0x8000000022000000ULL, 0x8000000600000000ULL, 0x8000020200000000ULL,
    0x8000020207000000ULL, 0x8000030200000000ULL, 0x8000030207000000ULL, 0x8000040200000000ULL,
    0x8000050200000000ULL, 0x80000d0200000000ULL, 0x8100000000000000ULL, 0x8100000022000000ULL,
    0x8100000600000000ULL, 0x8100000622000000ULL, 0x8100030207000000ULL, 0x8100070200000000ULL,
    0x8100070400000000ULL, 0x8100070422000000ULL, 0x8100070800000000ULL, 0x8100080200000000ULL,
    0x8100080207000000ULL, 0x8100080400000000ULL, 0x8100080407000000ULL, 0x8100090022000000ULL,
    0x8601070800000000ULL, 0xc001000600000000ULL, 0xc001000622000000ULL, 0xc001070700000000ULL,
    0xc001070722000000ULL, 0xc001120400000000ULL,
};

// These two formats come in the first six resolutions only.
constexpr u64 PixelFormatHdrA = 0x80000d0200000000ULL;
constexpr u64 PixelFormatHdrB = 0xc001120400000000ULL;

struct Resolution {
    u32 width;
    u32 height;
};

constexpr std::array<Resolution, 32> Resolutions{{
    {3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720},  {960, 540},   {640, 360},
    {3680, 2070}, {3520, 1980}, {3360, 1890}, {3200, 1800}, {3040, 1710}, {2880, 1620},
    {2720, 1530}, {2400, 1350}, {2240, 1260}, {2080, 1170}, {3680, 2160}, {3520, 2160},
    {3360, 2160}, {3200, 2160}, {3040, 2160}, {2880, 2160}, {7680, 4320}, {4000, 2040},
    {5120, 2880}, {6400, 3600}, {3840, 1600}, {3440, 1440}, {2560, 1080}, {3840, 1080},
    {720, 480},   {720, 576},
}};
constexpr size_t NumHdrResolutions = 6;

struct Buffer {
    s32 group_index = -1;
    u64 data_address = 0;
    u64 metadata_address = 0;

    bool Occupied() const {
        return group_index >= 0;
    }
};

struct BufferGroup {
    BufferAttribute2 attribute{};
    s32 category = BufferAttributeCategoryUncompressed;
    bool occupied = false;
};

struct FlipRequest {
    s32 index;
    s64 flip_arg;
    bool from_gpu;
    // What the flip callback returned for it.
    u64 frame_tag;
};

struct Port {
    bool opened = false;
    s32 bus = 0;
    s32 flip_rate = 0;
    u64 pre_vblanks = 0;
    // The vblank count at the last flip.
    u64 flip_vblank = 0;
    FlipStatus flip_status;
    VblankStatus vblank_status;
    std::array<Buffer, MaxDisplayBuffers> buffers;
    std::array<BufferGroup, MaxDisplayBufferGroups> groups;
    // The flip packets name a buffer by its label.
    std::array<u64, MaxDisplayBuffers> labels{};
    std::deque<FlipRequest> flips;
    // The queues each event kind is added to: flip, vblank, pre-vblank start.
    std::array<std::vector<ProsperoKernelEqueue>, 3> events;
    std::condition_variable vblank_cond;
};

std::mutex g_mutex;
std::array<Port, NumPorts> g_ports;
std::jthread g_vblank_thread;
std::function<void(bool, u64)> g_vblank_callback;
FlipCallback g_flip_callback;
// The flip callback's calls that are running, and their end.
u32 g_flip_callbacks_running = 0;
std::condition_variable g_flip_callbacks_done;

size_t EventSlot(EventId id) {
    switch (id) {
    case EventId::Flip:
        return 0;
    case EventId::Vblank:
        return 1;
    default:
        return 2;
    }
}

// An event's ident: its kind, then its port's handle.
u64 MakeIdent(EventId id, s32 handle) {
    const u16 internal = id == EventId::Flip     ? InternalFlip
                         : id == EventId::Vblank ? InternalVblank
                                                 : InternalPreVblankStart;
    return (static_cast<u64>(internal) << 48) | (static_cast<u64>(handle) << 40);
}

// The open port with this handle, or null. g_mutex is held.
Port* GetPort(s32 handle) {
    if (handle < 1 || handle > NumPorts) {
        return nullptr;
    }
    Port& port = g_ports[handle - 1];
    return port.opened ? &port : nullptr;
}

s32 HandleOf(const Port& port) {
    return static_cast<s32>(&port - g_ports.data()) + 1;
}

void TriggerEvents(Port& port, EventId id, u64 arg) {
    const u64 ident = MakeIdent(id, HandleOf(port));
    for (const auto eq : port.events[EventSlot(id)]) {
        if (const auto queue = Kernel::GetEqueue(eq)) {
            queue->TriggerEvent(ident, ProsperoKernelEvent::Filter::VideoOut,
                                reinterpret_cast<void*>(arg));
        }
    }
}

bool IsValidResolution(u64 pixel_format, u32 width, u32 height) {
    const bool hdr = pixel_format == PixelFormatHdrA || pixel_format == PixelFormatHdrB;
    const size_t count = hdr ? NumHdrResolutions : Resolutions.size();
    for (size_t i = 0; i < count; i++) {
        if (Resolutions[i].width == width && Resolutions[i].height == height) {
            return true;
        }
    }
    // And any 16:9 one between 720p and 1080p, its width a multiple of 32.
    return !hdr && width >= 1280 && width < 1920 && width % 32 == 0 && height == width / 32 * 18;
}

// A set's attribute, after its arguments: INVALID_VALUE, INVALID_OPTION, INVALID_RESOLUTION,
// INVALID_PIXEL_FORMAT, INVALID_TILING_MODE, INVALID_ASPECT_RATIO or INVALID_DCC_CONTROL, else OK.
s32 ValidateAttribute(const BufferAttribute2& attribute, s32 category) {
    if (attribute.reserved0 != 0 || attribute.reserved1[0] != 0 || attribute.reserved1[1] != 0 ||
        attribute.reserved1[2] != 0) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if ((attribute.option & 0x80000007ULL) == 0x80000007ULL) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION;
    }
    if (!IsValidResolution(attribute.pixel_format, attribute.width, attribute.height)) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_RESOLUTION;
    }
    if (std::ranges::find(PixelFormats, attribute.pixel_format) == PixelFormats.end()) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_PIXEL_FORMAT;
    }
    // A PS5 process has tiling modes 0 to 4.
    if (attribute.tiling_mode > 4) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }
    if (attribute.aspect_ratio != 0) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    // Options 0 to 2 go together; 3, 4, 5 and 31 stand alone.
    const u64 low = attribute.option & 7;
    if ((low != 0 && low != 7) || (attribute.option & ~0x8000003FULL) != 0) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION;
    }
    if (category == BufferAttributeCategoryCompressed) {
        if (attribute.tiling_mode != TilingModeTile && attribute.tiling_mode != 4) {
            return PROSPERO_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
        }
        // Some are for 64 bits a pixel or widths up to 2560 only.
        const bool wide = (attribute.pixel_format >> 62) == 3;
        const bool narrow = attribute.width <= 2560;
        switch (attribute.dcc_control) {
        case 0x208:
            break;
        case 0x24:
        case 0x100024:
            if (!wide && !narrow) {
                return PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL;
            }
            break;
        case 0x48:
            if (!narrow) {
                return PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL;
            }
            break;
        default:
            return PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL;
        }
    } else if (attribute.dcc_control != 0) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL;
    }
    return PROSPERO_OK;
}

// A flip is due once flip_rate + 1 vblanks have passed since the last one.
bool IsFlipDue(const Port& port) {
    const u64 interval = static_cast<u64>(port.flip_rate) + 1;
    return interval <= 1 || port.vblank_status.count - port.flip_vblank >= interval;
}

void Vblank() {
    std::scoped_lock lock{g_mutex};
    bool flipped = false;
    u64 frame_tag = 0;
    for (auto& port : g_ports) {
        if (!port.opened) {
            continue;
        }
        TriggerEvents(port, EventId::PreVblankStart, ++port.pre_vblanks);
        if (!port.flips.empty() && IsFlipDue(port)) {
            const FlipRequest flip = port.flips.front();
            port.flips.pop_front();
            port.flip_vblank = port.vblank_status.count;
            auto& status = port.flip_status;
            status.count++;
            status.process_time = Kernel::sceKernelGetProcessTime();
            status.flip_arg = flip.flip_arg;
            status.current_buffer = flip.index;
            status.flip_pending_num--;
            status.gc_queue_num -= flip.from_gpu ? 1 : 0;
            TriggerEvents(port, EventId::Flip, static_cast<u64>(flip.flip_arg));
            flipped = true;
            frame_tag = flip.frame_tag;
        }
        port.vblank_status.count++;
        port.vblank_status.process_time = Kernel::sceKernelGetProcessTime();
        TriggerEvents(port, EventId::Vblank, port.vblank_status.count);
        port.vblank_cond.notify_all();
    }
    if (g_vblank_callback) {
        g_vblank_callback(flipped, frame_tag);
    }
}

void VblankThread(std::stop_token token) {
    using Clock = std::chrono::steady_clock;
    auto next = Clock::now() + VblankPeriod;
    while (!token.stop_requested()) {
        std::this_thread::sleep_until(next);
        if (token.stop_requested()) {
            break;
        }
        Vblank();
        next += VblankPeriod;
        // A host that fell behind starts the count again rather than catching up.
        if (Clock::now() > next + VblankPeriod) {
            next = Clock::now() + VblankPeriod;
        }
    }
}

bool IsValidBufferIndex(s32 index) {
    return index >= BufferIndexBlack && index < MaxDisplayBuffers;
}

bool IsSpecialBufferIndex(s32 index) {
    return index == BufferIndexBlank || index == BufferIndexBlack;
}

// A PS5 process's: 5 and 6 are a PS4 process's only, and 7 is no mode.
bool IsValidFlipMode(s32 mode) {
    return (mode >= FlipModeVsync && mode <= FlipModeVsyncMulti) || mode == FlipModeSlave ||
           mode == FlipModeMaster;
}

// The flip's checks; on success, the buffer it shows, none for a special index. g_mutex is held.
s32 CheckFlip(Port* port, s32 index, s32 flip_mode, VAddr* address, BufferAttribute2* attribute) {
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    if (!IsValidBufferIndex(index) ||
        (!IsSpecialBufferIndex(index) && !port->buffers[index].Occupied())) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX;
    }
    if (!IsValidFlipMode(flip_mode)) {
        LOG_ERROR(Lib_VideoOut, "unsupported flip_mode = {}", flip_mode);
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE;
    }
    if (static_cast<u32>(port->flip_status.flip_pending_num) >= FlipQueueCapacity) {
        return PROSPERO_VIDEO_OUT_ERROR_FLIP_QUEUE_FULL;
    }
    *address = 0;
    *attribute = {};
    if (!IsSpecialBufferIndex(index)) {
        const Buffer& buffer = port->buffers[index];
        *address = buffer.data_address;
        *attribute = port->groups[buffer.group_index].attribute;
    }
    return PROSPERO_OK;
}

s32 ReserveFlip(s32 handle, s32 index, s32 flip_mode, s64 flip_arg, bool from_gpu) {
    VAddr address{};
    BufferAttribute2 attribute{};
    FlipCallback callback;
    {
        std::scoped_lock lock{g_mutex};
        const s32 result = CheckFlip(GetPort(handle), index, flip_mode, &address, &attribute);
        if (result != PROSPERO_OK) {
            return result;
        }
        callback = g_flip_callback;
        g_flip_callbacks_running += callback ? 1 : 0;
    }
    // The presenter prepares the frame before the flip is queued, outside the lock, as the
    // vblank thread takes it.
    const u64 frame_tag = callback ? callback(address, attribute) : 0;

    std::scoped_lock lock{g_mutex};
    if (callback) {
        --g_flip_callbacks_running;
        g_flip_callbacks_done.notify_all();
    }
    Port* port = GetPort(handle);
    const s32 result = CheckFlip(port, index, flip_mode, &address, &attribute);
    if (result != PROSPERO_OK) {
        return result;
    }
    port->flips.push_back({index, flip_arg, from_gpu, frame_tag});
    port->flip_status.flip_pending_num++;
    port->flip_status.gc_queue_num += from_gpu ? 1 : 0;
    return PROSPERO_OK;
}

s32 AddEvent(ProsperoKernelEqueue eq, s32 handle, EventId id, void* udata) {
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    const auto queue = Kernel::GetEqueue(eq);
    if (!queue) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE;
    }
    Kernel::EqueueEvent event{};
    event.event.ident = MakeIdent(id, handle);
    event.event.filter = ProsperoKernelEvent::Filter::VideoOut;
    event.event.flags = ProsperoKernelEvent::Flags::Add;
    event.event.udata = udata;
    if (!queue->AddEvent(event)) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE;
    }
    auto& queues = port->events[EventSlot(id)];
    if (std::ranges::find(queues, eq) == queues.end()) {
        queues.push_back(eq);
    }
    return PROSPERO_OK;
}

s32 DeleteEvent(ProsperoKernelEqueue eq, s32 handle, EventId id) {
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    const auto queue = Kernel::GetEqueue(eq);
    if (!queue) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE;
    }
    std::erase(port->events[EventSlot(id)], eq);
    if (!queue->RemoveEvent(MakeIdent(id, handle), ProsperoKernelEvent::Filter::VideoOut)) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT;
    }
    return PROSPERO_OK;
}

// Deletes the port's events from their queues. g_mutex is held.
void ClosePort(Port& port) {
    const s32 handle = HandleOf(port);
    for (size_t slot = 0; slot < port.events.size(); slot++) {
        const auto id =
            slot == 0 ? EventId::Flip : (slot == 1 ? EventId::Vblank : EventId::PreVblankStart);
        for (const auto eq : port.events[slot]) {
            if (const auto queue = Kernel::GetEqueue(eq)) {
                queue->RemoveEvent(MakeIdent(id, handle), ProsperoKernelEvent::Filter::VideoOut);
            }
        }
        port.events[slot].clear();
    }
    port.opened = false;
    port.flip_rate = 0;
    port.flips.clear();
    port.buffers = {};
    port.groups = {};
    port.vblank_cond.notify_all();
}

} // namespace

s32 PS5_SYSV_ABI sceVideoOutOpen(s32 user_id, s32 bus_type, s32 index, const void* param) {
    LOG_INFO(Lib_VideoOut, "user_id = {}, bus_type = {}, index = {}, param = {}", user_id, bus_type,
             index, fmt::ptr(param));
    const auto bus = std::ranges::find(Buses, bus_type);
    if (bus == Buses.end() || index != 0 || user_id != SystemUserId) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    std::scoped_lock lock{g_mutex};
    const s32 handle = static_cast<s32>(bus - Buses.begin()) + 1;
    Port& port = g_ports[handle - 1];
    if (port.opened) {
        return PROSPERO_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    port.opened = true;
    port.bus = bus_type;
    port.pre_vblanks = 0;
    port.flip_vblank = 0;
    port.flip_status = {};
    port.flip_status.flip_arg = -1;
    port.flip_status.current_buffer = -1;
    port.vblank_status = {};
    if (!g_vblank_thread.joinable()) {
        g_vblank_thread = std::jthread{VblankThread};
    }
    return handle;
}

s32 PS5_SYSV_ABI sceVideoOutClose(s32 handle) {
    LOG_INFO(Lib_VideoOut, "handle = {}", handle);
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    ClosePort(*port);
    return PROSPERO_OK;
}

void PS5_SYSV_ABI sceVideoOutAddBufferAttributeOption(BufferAttribute2* attribute, u64 option) {
    if (attribute == nullptr) {
        LOG_ERROR(Lib_VideoOut, "attribute is null");
        return;
    }
    attribute->option |= option;
}

void PS5_SYSV_ABI sceVideoOutSetBufferAttribute2(BufferAttribute2* attribute, u64 pixel_format,
                                                 u32 tiling_mode, u32 width, u32 height, u64 option,
                                                 u32 dcc_control, u64 dcc_cb_register_clear_color) {
    LOG_INFO(Lib_VideoOut,
             "pixel_format = {:#x}, tiling_mode = {}, width = {}, height = {}, option = {:#x}, "
             "dcc_control = {:#x}, dcc_cb_register_clear_color = {:#x}",
             pixel_format, tiling_mode, width, height, option, dcc_control,
             dcc_cb_register_clear_color);
    if (attribute == nullptr) {
        LOG_ERROR(Lib_VideoOut, "attribute is null");
        return;
    }
    std::memset(attribute, 0, sizeof(BufferAttribute2));
    attribute->tiling_mode = tiling_mode;
    attribute->width = width;
    attribute->height = height;
    attribute->option = option;
    attribute->pixel_format = pixel_format;
    attribute->dcc_cb_register_clear_color = dcc_cb_register_clear_color;
    attribute->dcc_control = dcc_control;
}

s32 PS5_SYSV_ABI sceVideoOutRegisterBuffers2(s32 handle, s32 set_index, s32 buffer_index_start,
                                             const Buffers* buffers, s32 buffer_num,
                                             const BufferAttribute2* attribute, s32 category,
                                             void* option) {
    if (buffers == nullptr || attribute == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    LOG_INFO(Lib_VideoOut,
             "handle = {}, set_index = {}, start = {}, num = {}, pixel_format = {:#x}, "
             "tiling_mode = {}, {}x{}, option = {:#x}, dcc_control = {:#x}, category = {}",
             handle, set_index, buffer_index_start, buffer_num, attribute->pixel_format,
             attribute->tiling_mode, attribute->width, attribute->height, attribute->option,
             attribute->dcc_control, category);
    if (option != nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION;
    }
    if (attribute->pitch_in_pixel != 0) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (static_cast<u32>(set_index) >= MaxDisplayBufferGroups) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX;
    }
    if (static_cast<u32>(buffer_index_start) > MaxDisplayBuffers || buffer_num < 1 ||
        buffer_num > MaxDisplayBuffers || buffer_index_start + buffer_num > MaxDisplayBuffers) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (static_cast<u32>(category) > BufferAttributeCategoryCompressed) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_CATEGORY;
    }
    // Only a compressed buffer has metadata.
    if (category == BufferAttributeCategoryUncompressed) {
        for (s32 i = 0; i < buffer_num; i++) {
            if (buffers[i].metadata != nullptr) {
                return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
            }
        }
    }
    // A PS5 process's set has two buffers at least.
    if (buffer_num < 2) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (port->groups[set_index].occupied) {
        return PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }
    for (s32 i = 0; i < buffer_num; i++) {
        if (port->buffers[buffer_index_start + i].Occupied()) {
            return PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
        }
    }
    if (const s32 result = ValidateAttribute(*attribute, category); result != PROSPERO_OK) {
        LOG_ERROR(Lib_VideoOut, "invalid attribute: {:#x}", static_cast<u32>(result));
        return result;
    }
    port->groups[set_index] = {*attribute, category, true};
    for (s32 i = 0; i < buffer_num; i++) {
        port->buffers[buffer_index_start + i] = {set_index, reinterpret_cast<u64>(buffers[i].data),
                                                 reinterpret_cast<u64>(buffers[i].metadata)};
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {}, metadata = {}", buffer_index_start + i,
                 fmt::ptr(buffers[i].data), fmt::ptr(buffers[i].metadata));
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutUnregisterBuffers(s32 handle, s32 set_index) {
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    // Nothing locks a buffer yet, so none is busy.
    if (static_cast<u32>(set_index) >= MaxDisplayBufferGroups ||
        !port->groups[set_index].occupied) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    port->groups[set_index] = {};
    for (auto& buffer : port->buffers) {
        if (buffer.group_index == set_index) {
            buffer = {};
        }
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutSetFlipRate(s32 handle, s32 rate) {
    LOG_INFO(Lib_VideoOut, "handle = {}, rate = {}", handle, rate);
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    if (rate < 0 || rate > 2) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    port->flip_rate = rate;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutAddFlipEvent(ProsperoKernelEqueue eq, s32 handle, void* udata) {
    return AddEvent(eq, handle, EventId::Flip, udata);
}

s32 PS5_SYSV_ABI sceVideoOutDeleteFlipEvent(ProsperoKernelEqueue eq, s32 handle) {
    return DeleteEvent(eq, handle, EventId::Flip);
}

s32 PS5_SYSV_ABI sceVideoOutAddVblankEvent(ProsperoKernelEqueue eq, s32 handle, void* udata) {
    return AddEvent(eq, handle, EventId::Vblank, udata);
}

s32 PS5_SYSV_ABI sceVideoOutDeleteVblankEvent(ProsperoKernelEqueue eq, s32 handle) {
    return DeleteEvent(eq, handle, EventId::Vblank);
}

s32 PS5_SYSV_ABI sceVideoOutAddPreVblankStartEvent(ProsperoKernelEqueue eq, s32 handle,
                                                   void* udata) {
    return AddEvent(eq, handle, EventId::PreVblankStart, udata);
}

s32 PS5_SYSV_ABI sceVideoOutDeletePreVblankStartEvent(ProsperoKernelEqueue eq, s32 handle) {
    return DeleteEvent(eq, handle, EventId::PreVblankStart);
}

s32 PS5_SYSV_ABI sceVideoOutSubmitFlip(s32 handle, s32 index, s32 flip_mode, s64 flip_arg) {
    LOG_TRACE(Lib_VideoOut, "handle = {}, index = {}, flip_mode = {}, flip_arg = {}", handle, index,
              flip_mode, flip_arg);
    return ReserveFlip(handle, index, flip_mode, flip_arg, false);
}

s32 SubmitFlipFromGpu(s32 handle, s32 index, s32 flip_mode, s64 flip_arg) {
    LOG_TRACE(Lib_VideoOut, "handle = {}, index = {}, flip_mode = {}, flip_arg = {}", handle, index,
              flip_mode, flip_arg);
    return ReserveFlip(handle, index, flip_mode, flip_arg, true);
}

u64* GetBufferLabels(s32 handle, s32* bus) {
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return nullptr;
    }
    *bus = port->bus;
    return port->labels.data();
}

s32 PS5_SYSV_ABI sceVideoOutGetFlipStatus(s32 handle, FlipStatus* status) {
    if (status == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    *status = port->flip_status;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutIsFlipPending(s32 handle) {
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    return port->flip_status.flip_pending_num;
}

s32 PS5_SYSV_ABI sceVideoOutGetVblankStatus(s32 handle, VblankStatus* status) {
    if (status == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    *status = port->vblank_status;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutWaitVblank(s32 handle) {
    std::unique_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    const u64 count = port->vblank_status.count;
    port->vblank_cond.wait(
        lock, [port, count] { return !port->opened || port->vblank_status.count != count; });
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutGetEventId(const ProsperoKernelEvent* ev) {
    if (ev == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    if (ev->filter != ProsperoKernelEvent::Filter::VideoOut) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT;
    }
    switch (ev->ident >> 48) {
    case 0x06:
    case 0x65:
        return static_cast<s32>(EventId::Flip);
    case 0x07:
    case 0x63:
    case 0x64:
    case 0x70:
        return static_cast<s32>(EventId::Vblank);
    case 0x59:
    case 0x76:
        return static_cast<s32>(EventId::PreVblankStart);
    case 0x51:
    case 0x66:
    case 0x73:
        return static_cast<s32>(EventId::SetMode);
    case 0x0a:
    case 0x67:
        return 0xa;
    case 0x58:
        return 0xc;
    case 0x60:
        return 0xe;
    case 0x62:
    case 0x77:
        return 0xf;
    case 0x53:
        return 0x10;
    default:
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT;
    }
}

s32 PS5_SYSV_ABI sceVideoOutGetEventData(const ProsperoKernelEvent* ev, s64* data) {
    if (ev == nullptr || data == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    if (ev->filter != ProsperoKernelEvent::Filter::VideoOut) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT;
    }
    // The argument's 48 bits; a flip's is signed.
    const u64 raw = static_cast<u64>(ev->data);
    u64 event_data = raw >> 16;
    if ((ev->ident >> 48) == InternalFlip && (raw & 0x8000000000000000ULL) != 0) {
        event_data |= 0xffff000000000000ULL;
    }
    *data = static_cast<s64>(event_data);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceVideoOutGetEventCount(const ProsperoKernelEvent* ev) {
    if (ev == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    if (ev->filter != ProsperoKernelEvent::Filter::VideoOut) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT;
    }
    return static_cast<s32>((ev->data >> 12) & 0xf);
}

void SetVblankCallback(std::function<void(bool flipped, u64 frame_tag)> callback) {
    std::scoped_lock lock{g_mutex};
    g_vblank_callback = std::move(callback);
}

void SetFlipCallback(FlipCallback callback) {
    std::unique_lock lock{g_mutex};
    g_flip_callback = std::move(callback);
    g_flip_callbacks_done.wait(lock, [] { return g_flip_callbacks_running == 0; });
}

void Reset() {
    if (g_vblank_thread.joinable()) {
        g_vblank_thread.request_stop();
        g_vblank_thread.join();
    }
    std::scoped_lock lock{g_mutex};
    for (auto& port : g_ports) {
        if (port.opened) {
            ClosePort(port);
        }
    }
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("Up36PTk687E", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutOpen);
    LIB_FUNCTION("uquVH4-Du78", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutClose);
    LIB_FUNCTION("MBlv8YWoyOk", "libSceVideoOut", 1, "libSceVideoOut",
                 sceVideoOutAddBufferAttributeOption);
    LIB_FUNCTION("PjS5uASwcV8", "libSceVideoOut", 1, "libSceVideoOut",
                 sceVideoOutSetBufferAttribute2);
    LIB_FUNCTION("rKBUtgRrtbk", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutRegisterBuffers2);
    LIB_FUNCTION("N5KDtkIjjJ4", "libSceVideoOut", 1, "libSceVideoOut",
                 sceVideoOutUnregisterBuffers);
    LIB_FUNCTION("CBiu4mCE1DA", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutSetFlipRate);
    LIB_FUNCTION("HXzjK9yI30k", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutAddFlipEvent);
    LIB_FUNCTION("-Ozn0F1AFRg", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutDeleteFlipEvent);
    LIB_FUNCTION("Xru92wHJRmg", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutAddVblankEvent);
    LIB_FUNCTION("oNOQn3knW6s", "libSceVideoOut", 1, "libSceVideoOut",
                 sceVideoOutDeleteVblankEvent);
    LIB_FUNCTION("keipklF0pMY", "libSceVideoOut", 1, "libSceVideoOut",
                 sceVideoOutAddPreVblankStartEvent);
    LIB_FUNCTION("elWQ9vERF-Q", "libSceVideoOut", 1, "libSceVideoOut",
                 sceVideoOutDeletePreVblankStartEvent);
    LIB_FUNCTION("U46NwOiJpys", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutSubmitFlip);
    LIB_FUNCTION("SbU3dwp80lQ", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutGetFlipStatus);
    LIB_FUNCTION("zgXifHT9ErY", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutIsFlipPending);
    LIB_FUNCTION("1FZBKy8HeNU", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutGetVblankStatus);
    LIB_FUNCTION("j6RaAUlaLv0", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutWaitVblank);
    LIB_FUNCTION("U2JJtSqNKZI", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutGetEventId);
    LIB_FUNCTION("rWUTcKdkUzQ", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutGetEventData);
    LIB_FUNCTION("Mt4QHHkxkOc", "libSceVideoOut", 1, "libSceVideoOut", sceVideoOutGetEventCount);
}

} // namespace Libraries::VideoOut
