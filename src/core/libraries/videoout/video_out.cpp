// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  PS5 video out, without a presenter: ports, buffer registration, flip rate, the
//               flip, vblank and pre-vblank events, the CPU and GPU flip queue and its status,
//               paced by a 60 Hz vblank thread. A flip completes at the first vblank it's due
//               at, and nothing is shown. No flip master and slave ports, headset port, output
//               modes or process time counter yet. Bad arguments are errors.
//   2026-12-07  An event's data is signed, so its argument is read unsigned.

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

// The open port with this handle, or null. g_mutex is held.
Port* GetPort(s32 handle) {
    if (handle < 1 || handle > NumPorts) {
        return nullptr;
    }
    Port& port = g_ports[handle - 1];
    return port.opened ? &port : nullptr;
}

void TriggerEvents(Port& port, EventId id, u64 arg) {
    for (const auto eq : port.events[EventSlot(id)]) {
        if (const auto queue = Kernel::GetEqueue(eq)) {
            queue->TriggerEvent(static_cast<u64>(id), ProsperoKernelEvent::Filter::VideoOut,
                                reinterpret_cast<void*>(arg));
        }
    }
}

// A flip is due once flip_rate + 1 vblanks have passed since the last one.
bool IsFlipDue(const Port& port) {
    const u64 interval = static_cast<u64>(port.flip_rate) + 1;
    return interval <= 1 || port.vblank_status.count - port.flip_vblank >= interval;
}

void Vblank() {
    std::scoped_lock lock{g_mutex};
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
        }
        port.vblank_status.count++;
        port.vblank_status.process_time = Kernel::sceKernelGetProcessTime();
        TriggerEvents(port, EventId::Vblank, port.vblank_status.count);
        port.vblank_cond.notify_all();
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

// There are no master and slave ports, so their modes aren't valid either.
bool IsValidFlipMode(s32 mode) {
    return mode >= FlipModeVsync && mode <= FlipModeVsyncMulti;
}

s32 ReserveFlip(s32 handle, s32 index, s32 flip_mode, s64 flip_arg, bool from_gpu) {
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    if (!IsValidFlipMode(flip_mode)) {
        LOG_ERROR(Lib_VideoOut, "unsupported flip_mode = {}", flip_mode);
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE;
    }
    if (!IsValidBufferIndex(index) ||
        (!IsSpecialBufferIndex(index) && !port->buffers[index].Occupied())) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX;
    }
    if (static_cast<u32>(port->flip_status.flip_pending_num) >= FlipQueueCapacity) {
        return PROSPERO_VIDEO_OUT_ERROR_FLIP_QUEUE_FULL;
    }
    port->flips.push_back({index, flip_arg, from_gpu});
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
    event.event.ident = static_cast<u64>(id);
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
    // One that isn't there is deleted too.
    queue->RemoveEvent(static_cast<u64>(id), ProsperoKernelEvent::Filter::VideoOut);
    std::erase(port->events[EventSlot(id)], eq);
    return PROSPERO_OK;
}

// Deletes the port's events from their queues. g_mutex is held.
void ClosePort(Port& port) {
    for (size_t slot = 0; slot < port.events.size(); slot++) {
        const auto id =
            slot == 0 ? EventId::Flip : (slot == 1 ? EventId::Vblank : EventId::PreVblankStart);
        for (const auto eq : port.events[slot]) {
            if (const auto queue = Kernel::GetEqueue(eq)) {
                queue->RemoveEvent(static_cast<u64>(id), ProsperoKernelEvent::Filter::VideoOut);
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
    if (bus == Buses.end() || index != 0) {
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
    std::scoped_lock lock{g_mutex};
    Port* port = GetPort(handle);
    if (port == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE;
    }
    if (buffers == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS;
    }
    if (attribute == nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION;
    }
    if (set_index < 0 || set_index >= MaxDisplayBufferGroups || buffer_index_start < 0 ||
        buffer_num < 1 || buffer_index_start + buffer_num > MaxDisplayBuffers) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    LOG_INFO(Lib_VideoOut,
             "handle = {}, set_index = {}, start = {}, num = {}, pixel_format = {:#x}, "
             "tiling_mode = {}, {}x{}, option = {:#x}, category = {}",
             handle, set_index, buffer_index_start, buffer_num, attribute->pixel_format,
             attribute->tiling_mode, attribute->width, attribute->height, attribute->option,
             category);
    if (option != nullptr) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION;
    }
    if (category != BufferAttributeCategoryUncompressed &&
        category != BufferAttributeCategoryCompressed) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_CATEGORY;
    }
    if (port->groups[set_index].occupied) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX;
    }
    for (s32 i = 0; i < buffer_num; i++) {
        if (port->buffers[buffer_index_start + i].Occupied()) {
            return PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
        }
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
    if (set_index < 0 || set_index >= MaxDisplayBufferGroups || !port->groups[set_index].occupied) {
        return PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX;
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
    switch (static_cast<EventId>(ev->ident)) {
    case EventId::Flip:
    case EventId::Vblank:
    case EventId::PreVblankStart:
    case EventId::SetMode:
        return static_cast<s32>(ev->ident);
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
    if (ev->ident == static_cast<u64>(EventId::Flip) && (raw & 0x8000000000000000ULL) != 0) {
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
