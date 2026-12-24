// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-04  Copied from shadPS4 Emulator Project. Functions use PS5_SYSV_ABI. The output
//               threads are shadPS4's Kernel::Thread from shadPS5's kernel/threads.h. Mastering is
//               not copied: sceAudioOutMastering* are stubs and nothing masters the output. Reset
//               closes the ports and undoes sceAudioOutInit, for the tests and the next game.
//   2026-12-23  libSceAudioOut2, in audioout2.cpp, plays through these ports.
//   2026-12-24  PendingOutputs, for its queue level.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stop_token>
#include <thread>
#include <vector>
#include <fmt/format.h>
#include <magic_enum/magic_enum.hpp>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "common/thread.h"
#include "core/emulator_settings.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/audio/audioout2.h"
#include "core/libraries/audio/audioout_backend.h"
#include "core/libraries/audio/audioout_error.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"
#include "core/libraries/user_service/user_service.h"
#include "core/user_settings.h"

namespace Libraries::AudioOut {

// Port table with shared_ptr - use std::shared_mutex for RW locking
std::array<std::shared_ptr<PortOut>, PROSPERO_AUDIO_OUT_NUM_PORTS> port_table{};
std::shared_mutex port_table_mutex;
std::mutex port_allocation_mutex;

static std::unique_ptr<AudioOutBackend> audio;
static std::atomic<int> lazy_init{0};
// Set when only libSceAudioOut2 initialized it: the game's own sceAudioOutInit still succeeds.
static std::atomic<bool> init_for_audio_out2{false};

// Port allocation ranges
constexpr struct PortRange {
    s32 start;
    s32 end;
    s32 count() const {
        return end - start + 1;
    }
} port_ranges[] = {
    {0, 7},   // MAIN
    {8, 11},  // BGM
    {12, 15}, // VOICE
    {20, 23}, // PERSONAL
    {16, 19}, // PADSPK
    {32, 32}, // Type 5 and 8
    {31, 31}, // Type 6 and 7
    {24, 24}, // AUX (127)
    {29, 29}, // Type 125
    {25, 28}, // VIBRATION
    {30, 30}, // Audio3d (126): not a type the PS5 opens, in the place of its type 14
};

static std::atomic<u32> loudness_measurement{PROSPERO_AUDIO_OUT_DEBUG_STATE_LOUDNESS_STOP};

static AudioFormatInfo GetFormatInfo(const ProsperoAudioOutParamFormat format) {
    // The plain 8CH formats have the side pair, then the back; the Std ones, as the host, the back
    // pair first.
    static constexpr std::array<AudioFormatInfo, 8> format_infos = {{
        // S16Mono
        {false, 2, 1, {0}, false},
        // S16Stereo
        {false, 2, 2, {0, 1}, false},
        // S16_8CH
        {false, 2, 8, {0, 1, 2, 3, 6, 7, 4, 5}, false},
        // FloatMono
        {true, 4, 1, {0}, false},
        // FloatStereo
        {true, 4, 2, {0, 1}, false},
        // Float_8CH
        {true, 4, 8, {0, 1, 2, 3, 6, 7, 4, 5}, false},
        // S16_8CH_Std
        {false, 2, 8, {0, 1, 2, 3, 4, 5, 6, 7}, true},
        // Float_8CH_Std
        {true, 4, 8, {0, 1, 2, 3, 4, 5, 6, 7}, true},
    }};
    const auto index = static_cast<u32>(format);
    ASSERT_MSG(index < format_infos.size(), "Unknown audio format {}", index);
    return format_infos[index];
}

/*
 * Helper functions
 **/
static int GetPortRange(ProsperoAudioOutPort type) {
    s32 _type = static_cast<s32>(type);

    switch (_type) {
    case 0:
        return 0; // MAIN
    case 1:
        return 1; // BGM
    case 2:
        return 2; // VOICE
    case 3:
        return 3; // PERSONAL
    case 4:
        return 4; // PADSPK
    case 5:
    case 8:
        return 5; // Type 5 and 8
    case 6:
    case 7:
        return 6; // Type 6 and 7
    case 10:
        return 9; // VIBRATION
    case 125:
        return 8; // Type 125
    case 126:
        return 10; // Audio3d
    case 127:
        return 7; // AUX
    default:
        return -1;
    }
}

static int GetPortId(s32 handle) {
    const int port_id = handle & 0xFF;

    if (port_id >= PROSPERO_AUDIO_OUT_NUM_PORTS) {
        LOG_DEBUG(Lib_AudioOut, "Invalid handle {:#x}: port index {} out of range (max {})", handle,
                  port_id, PROSPERO_AUDIO_OUT_NUM_PORTS - 1);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }

    if ((handle & 0x3F000000) != 0x20000000) {
        LOG_DEBUG(Lib_AudioOut, "Invalid handle {:#x}: bad magic {:#x}, expected {:#x}", handle,
                  handle & 0x3F000000, 0x20000000);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }

    return port_id;
}

static s32 GetPortType(s32 handle) {
    return (handle >> 16) & 0xFF;
}

static bool IsValidHandlePortType(s32 handle) {
    const s32 port_type = GetPortType(handle);
    return (port_type >= 0 && port_type <= 4) || port_type == 10 || port_type == 14 ||
           port_type == 126 || port_type == 127;
}

static int AllocatePort(ProsperoAudioOutPort type) {
    int range_idx = GetPortRange(type);
    if (range_idx < 0) {
        return -1;
    }

    const auto& range = port_ranges[range_idx];
    for (int i = range.start; i <= range.end; i++) {
        std::shared_lock read_lock{port_table_mutex};
        if (!port_table[i]) {
            return i;
        }
    }
    return -1;
}

void AdjustVol() {
    if (lazy_init.load(std::memory_order_relaxed) == 0 && audio == nullptr) {
        return;
    }

    std::shared_lock read_lock{port_table_mutex};
    for (int i = 0; i < PROSPERO_AUDIO_OUT_NUM_PORTS; i++) {
        if (auto port = port_table[i]) {
            std::unique_lock lock{port->mutex, std::try_to_lock};
            if (lock.owns_lock()) {
                port->impl->SetVolume(port->volume);
            }
        }
    }
}

static void ApplyChannelBalance(void* buffer, u32 frames, const AudioFormatInfo& format,
                                const std::array<s32, 8>& volume) {
    const u32 num_channels = std::min<u32>(format.num_channels, PROSPERO_AUDIO_OUT_CHANNEL_MAX);
    if (buffer == nullptr || num_channels < 2) {
        return;
    }

    const auto first = volume.begin();
    const auto last = first + num_channels;
    const s32 max_volume = *std::max_element(first, last);
    if (max_volume <= 0 || std::all_of(first, last, [&](s32 v) { return v == max_volume; })) {
        return;
    }

    std::array<float, PROSPERO_AUDIO_OUT_CHANNEL_MAX> gain{};
    for (u32 pos = 0; pos < num_channels; pos++) {
        const u32 channel =
            (format.is_std && pos >= PROSPERO_AUDIO_OUT_CHANNEL_LS) ? (pos ^ 2) : pos;
        gain[pos] = static_cast<float>(std::max(volume[channel], 0)) / max_volume;
    }

    if (format.is_float) {
        auto* samples = static_cast<float*>(buffer);
        for (u32 frame = 0; frame < frames; frame++) {
            for (u32 pos = 0; pos < num_channels; pos++) {
                *samples++ *= gain[pos];
            }
        }
    } else {
        auto* samples = static_cast<s16*>(buffer);
        for (u32 frame = 0; frame < frames; frame++) {
            for (u32 pos = 0; pos < num_channels; pos++) {
                *samples = static_cast<s16>(*samples * gain[pos]);
                samples++;
            }
        }
    }
}

static void ApplyGain(void* buffer, u32 frames, const AudioFormatInfo& format, float gain) {
    if (buffer == nullptr || gain == 1.0f) {
        return;
    }
    const u32 num_samples = frames * format.num_channels;
    if (format.is_float) {
        auto* samples = static_cast<float*>(buffer);
        for (u32 i = 0; i < num_samples; i++) {
            samples[i] *= gain;
        }
    } else {
        auto* samples = static_cast<s16*>(buffer);
        for (u32 i = 0; i < num_samples; i++) {
            samples[i] = static_cast<s16>(samples[i] * gain);
        }
    }
}

// shadPS4's Common::AccurateTimer: holds a loop to an interval, making up for late wakes.
class AccurateTimer {
public:
    explicit AccurateTimer(std::chrono::nanoseconds interval_) : interval{interval_} {}

    void Start() {
        const auto begin_sleep = std::chrono::steady_clock::now();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(total_wait).count();
        if (us > 0) {
            Kernel::sceKernelUsleep(static_cast<u32>(us));
        }
        start_time = std::chrono::steady_clock::now();
        total_wait -= start_time - begin_sleep;
    }

    void End() {
        total_wait += interval - (std::chrono::steady_clock::now() - start_time);
    }

private:
    std::chrono::nanoseconds interval;
    std::chrono::nanoseconds total_wait{};
    std::chrono::steady_clock::time_point start_time;
};

static void AudioOutputThread(std::shared_ptr<PortOut> port, const std::stop_token& stop) {
    {
        const auto thread_name = fmt::format("shadPS5:AudioOutputThread:{}", fmt::ptr(port.get()));
        Common::SetCurrentThreadName(thread_name.c_str());
    }

    AccurateTimer timer(
        std::chrono::nanoseconds(1000000000ULL * port->buffer_frames / port->sample_rate));

    while (true) {
        timer.Start();

        {
            std::unique_lock lock{port->mutex};
            if (!port->impl || stop.stop_requested()) {
                break;
            }

            if (port->output_ready) {
                ApplyChannelBalance(port->output_buffer, port->buffer_frames, port->format_info,
                                    port->volume);
                if (port->padspk_mixed_to_main) {
                    // PADSPK audio mixed with MAIN is attenuated by the mix level.
                    const float mix_gain =
                        std::clamp(port->mixLevelPadSpk, 0,
                                   PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_0DB) /
                        static_cast<float>(PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_0DB);
                    ApplyGain(port->output_buffer, port->buffer_frames, port->format_info,
                              mix_gain);
                }
                port->impl->Output(port->output_buffer);
                port->output_ready = false;
            }
        }

        port->output_cv.notify_all();

        if (stop.stop_requested()) {
            break;
        }

        timer.End();
    }

    {
        std::unique_lock lock{port->mutex};
        port->closing = true;
        port->output_ready = false;
    }
    port->output_cv.notify_all();
}

// A port that keeps its pace and isn't heard. For the vibration ports, whose samples drive the
// controller's motors: on the main output they'd be noise.
class SilentPortBackend final : public PortBackend {
public:
    void Output(void*) override {}
    void SetVolume(const std::array<int, 8>&) override {}
    u32 GetOutputChannels() const override {
        return 0;
    }
    bool SharesMainDevice() const override {
        return false;
    }
};

// The attributes a port of this type takes, as the PS5's library checks them.
static u32 AllowedAttributes(ProsperoAudioOutPort type) {
    constexpr u32 SDK_3_00 = 0x03000000;
    u32 allowed = PROSPERO_AUDIO_OUT_PARAM_ATTR_RESTRICTED;
    switch (type) {
    case ProsperoAudioOutPort::Voice:
    case ProsperoAudioOutPort::PadSpk:
        return allowed;
    case ProsperoAudioOutPort::Personal:
        return allowed | PROSPERO_AUDIO_OUT_PARAM_ATTR_MIX_TO_MAIN;
    case ProsperoAudioOutPort::Vibration:
        allowed |= PROSPERO_AUDIO_OUT_PARAM_ATTR_VR_CONTROLLER;
        break;
    default:
        allowed |= PROSPERO_AUDIO_OUT_PARAM_ATTR_CHANNEL_PASSTHROUGH;
        break;
    }
    // Neither of those before SDK 3.00.
    if (Core::CurProc().p_dynlib.sdk_version < SDK_3_00) {
        allowed = PROSPERO_AUDIO_OUT_PARAM_ATTR_RESTRICTED;
    }
    return allowed;
}

/*
 * sceAudioOut implementation
 **/
void InitForAudioOut2() {
    if (lazy_init.load(std::memory_order_acquire) == 0 && sceAudioOutInit() == PROSPERO_OK) {
        init_for_audio_out2 = true;
    }
}

s32 PS5_SYSV_ABI sceAudioOutInit() {
    LOG_TRACE(Lib_AudioOut, "called");

    int expected = 0;
    if (!lazy_init.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        if (init_for_audio_out2.exchange(false)) {
            return PROSPERO_OK;
        }
        return PROSPERO_AUDIO_OUT_ERROR_ALREADY_INIT;
    }

    if (EmulatorSettings.GetAudioBackend() == AudioBackend::OpenAL) {
        audio = std::make_unique<OpenALAudioOut>();
    } else {
        audio = std::make_unique<SDLAudioOut>();
    }

    LOG_INFO(Lib_AudioOut, "Audio system initialized");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutOpen(UserService::ProsperoUserServiceUserId user_id,
                                 ProsperoAudioOutPort port_type, s32 index, u32 length,
                                 u32 sample_rate,
                                 ProsperoAudioOutParamExtendedInformation param_type) {
    LOG_INFO(Lib_AudioOut,
             "called, user_id={}, port_type={}({}), index={}, length={}, "
             "sample_rate={}, data_format={}({}), attributes={}({})",
             user_id, magic_enum::enum_name(port_type), static_cast<u32>(port_type), index, length,
             sample_rate, magic_enum::enum_name(param_type.data_format.Value()),
             static_cast<u32>(param_type.data_format.Value()),
             magic_enum::enum_name(param_type.attributes.Value()),
             static_cast<u32>(param_type.attributes.Value()));

    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "Audio out not initialized");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    if (length == 0 || length > 2048 || (length & 0xFF) != 0) {
        LOG_ERROR(Lib_AudioOut, "Invalid size");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE;
    }

    s32 _type = static_cast<s32>(port_type);
    u32 param_raw = param_type.Unpack();

    // Extract attributes
    bool is_restricted = (param_raw & PROSPERO_AUDIO_OUT_PARAM_ATTR_RESTRICTED) != 0;
    bool is_mix_to_main = (param_raw & PROSPERO_AUDIO_OUT_PARAM_ATTR_MIX_TO_MAIN) != 0;

    if (_type != 3 && is_mix_to_main) {
        LOG_ERROR(Lib_AudioOut, "Invalid format");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT;
    }

    if ((param_raw & PROSPERO_AUDIO_OUT_PARAM_RESERVED_MASK) != 0) {
        LOG_ERROR(Lib_AudioOut, "Reserved bits in the format {:#x}", param_raw);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT;
    }

    if (_type != 0 && (param_raw & 0x70000000) != 0) {
        LOG_ERROR(Lib_AudioOut, "Invalid format");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT;
    }

    if ((port_type < ProsperoAudioOutPort::Main || port_type > ProsperoAudioOutPort::PadSpk) &&
        (port_type != ProsperoAudioOutPort::Vibration &&
         port_type != ProsperoAudioOutPort::Audio3d && port_type != ProsperoAudioOutPort::Aux)) {
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }
    if (sample_rate != 48000) {
        LOG_ERROR(Lib_AudioOut, "Invalid sample rate");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_SAMPLE_FREQ;
    }

    if (index != 0) {
        LOG_ERROR(Lib_AudioOut, "index is not valid !=0 {}", index);
    }

    const auto format = param_type.data_format.Value();
    if (format < ProsperoAudioOutParamFormat::S16Mono ||
        format > ProsperoAudioOutParamFormat::Float_8CH_Std) {
        LOG_ERROR(Lib_AudioOut, "Invalid format");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT;
    }
    if ((param_raw & PROSPERO_AUDIO_OUT_PARAM_ATTR_MASK & ~AllowedAttributes(port_type)) != 0) {
        LOG_ERROR(Lib_AudioOut, "Invalid format attribute");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT;
    }
    const bool is_user_port =
        port_type == ProsperoAudioOutPort::Voice || port_type == ProsperoAudioOutPort::Personal ||
        port_type == ProsperoAudioOutPort::PadSpk || port_type == ProsperoAudioOutPort::Vibration;
    const bool is_shared_port = port_type == ProsperoAudioOutPort::Main ||
                                port_type == ProsperoAudioOutPort::Bgm ||
                                port_type == ProsperoAudioOutPort::Aux;
    if (is_user_port) {
        if (user_id < 0 || user_id == UserService::PROSPERO_USER_SERVICE_USER_ID_SYSTEM) {
            LOG_ERROR(Lib_AudioOut, "Invalid user id {} for per-user port type {}", user_id,
                      magic_enum::enum_name(port_type));
            return PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER;
        }
        if (UserManagement.GetUserByID(user_id) == nullptr) {
            LOG_ERROR(Lib_AudioOut, "User {} is not logged in", user_id);
            return PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN;
        }
    } else if (is_shared_port && user_id != UserService::PROSPERO_USER_SERVICE_USER_ID_SYSTEM) {
        LOG_WARNING(Lib_AudioOut, "Shared port type {} opened with user id {} instead of SYSTEM",
                    magic_enum::enum_name(port_type), user_id);
    }

    std::unique_lock lock{port_allocation_mutex};

    // Allocate port
    int port_id = AllocatePort(port_type);
    if (port_id < 0) {
        LOG_ERROR(Lib_AudioOut, "Error allocated port");
        return PROSPERO_AUDIO_OUT_ERROR_PORT_FULL;
    }

    // Create port object
    std::shared_ptr<PortOut> port;
    try {
        port = std::make_shared<PortOut>();

        port->userId = user_id;
        port->type = static_cast<ProsperoAudioOutPort>(_type);
        port->format_info = GetFormatInfo(param_type.data_format.Value());
        port->sample_rate = sample_rate;
        port->buffer_frames = length;
        port->volume.fill(PROSPERO_AUDIO_OUT_VOLUME_0DB);
        port->mixLevelPadSpk = PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_DEFAULT;

        // Set attributes
        port->is_restricted = is_restricted;
        port->is_mix_to_main = is_mix_to_main;

        // Log attributes if present
        if (is_restricted) {
            LOG_INFO(Lib_AudioOut, "Audio port opened with RESTRICTED attribute");
        }
        if (is_mix_to_main) {
            LOG_INFO(Lib_AudioOut, "Audio port opened with MIX_TO_MAIN attribute");
        }

        // Create backend
        if (port->type == ProsperoAudioOutPort::Vibration) {
            LOG_WARNING(Lib_AudioOut, "Vibration ports aren't played yet");
            port->impl = std::make_unique<SilentPortBackend>();
        } else {
            port->impl = audio->Open(*port);
        }
        if (!port->impl) {
            throw std::runtime_error("Failed to create audio backend");
        }

        // A PADSPK port without a dedicated controller speaker device is mixed with MAIN.
        port->padspk_mixed_to_main =
            port->type == ProsperoAudioOutPort::PadSpk && port->impl->SharesMainDevice();
        if (port->padspk_mixed_to_main) {
            LOG_INFO(Lib_AudioOut, "PADSPK port has no dedicated device: mixing with MAIN");
        }

        // Allocate buffer
        port->output_buffer = std::malloc(port->BufferSize());
        if (!port->output_buffer) {
            throw std::bad_alloc();
        }

        // Start output thread - pass shared_ptr by value to keep port alive
        if (!port->output_thread.Run(
                [port](std::stop_token stop) { AudioOutputThread(port, stop); })) {
            std::free(port->output_buffer);
            throw std::runtime_error("Failed to create the output thread");
        }

        // Set initial volume
        port->impl->SetVolume(port->volume);

    } catch (const std::bad_alloc&) {
        return PROSPERO_AUDIO_OUT_ERROR_MEMORY;
    } catch (const std::exception& e) {
        LOG_ERROR(Lib_AudioOut, "Failed to open audio port: {}", e.what());
        return PROSPERO_AUDIO_OUT_ERROR_TRANS_EVENT;
    }

    {
        std::unique_lock write_lock{port_table_mutex};
        port_table[port_id] = port;
    }

    // Create handle
    s32 handle = (_type << 16) | port_id | 0x20000000;
    LOG_INFO(Lib_AudioOut, "opened port_type={}({}) -> port_id={}, handle={:#x}",
             magic_enum::enum_name(port_type), _type, port_id, handle);
    return handle;
}

static s32 ClosePort(s32 handle, bool force) {
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "Audio out not initialized");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    int port_id = GetPortId(handle);
    if (port_id < 0) {
        LOG_ERROR(Lib_AudioOut, "Invalid port id for handle {:#x}", handle);
        return port_id;
    }

    if (!IsValidHandlePortType(handle)) {
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }

    std::unique_lock lock{port_allocation_mutex};

    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }

    if (!port) {
        LOG_ERROR(Lib_AudioOut, "Port wasn't open {}", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    {
        std::unique_lock port_lock{port->mutex};
        if (!force && port->output_waiters > 0) {
            LOG_ERROR(Lib_AudioOut, "Port {} is busy outputting, cannot close", port_id);
            return PROSPERO_AUDIO_OUT_ERROR_BUSY;
        }
        port->closing = true;
        port->output_ready = false;
    }
    port->output_cv.notify_all();

    {
        std::unique_lock write_lock{port_table_mutex};
        port_table[port_id].reset();
    }

    // Stop the output thread.
    port->output_thread.Stop();

    {
        std::unique_lock port_lock{port->mutex};
        std::free(port->output_buffer);
        port->output_buffer = nullptr;
    }

    LOG_DEBUG(Lib_AudioOut, "Closed audio port {}", port_id);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutClose(s32 handle) {
    LOG_INFO(Lib_AudioOut, "handle = {:#x}", handle);
    return ClosePort(handle, false);
}

s32 ForceClosePort(s32 handle) {
    LOG_INFO(Lib_AudioOut, "handle = {:#x}", handle);
    return ClosePort(handle, true);
}

u32 PendingOutputs(s32 handle) {
    const int port_id = GetPortId(handle);
    if (port_id < 0) {
        return 0;
    }
    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }
    if (!port) {
        return 0;
    }
    std::scoped_lock lock{port->mutex};
    return (port->output_ready ? 1 : 0) + port->output_waiters;
}

void Reset() {
    AudioOut2::Reset();
    std::vector<s32> handles;
    {
        std::shared_lock read_lock{port_table_mutex};
        for (s32 port_id = 0; port_id < PROSPERO_AUDIO_OUT_NUM_PORTS; port_id++) {
            if (const auto& port = port_table[port_id]) {
                handles.push_back((static_cast<s32>(port->type) << 16) | port_id | 0x20000000);
            }
        }
    }
    for (const s32 handle : handles) {
        ForceClosePort(handle);
    }
    audio.reset();
    init_for_audio_out2 = false;
    lazy_init.store(0, std::memory_order_release);
}

s32 PS5_SYSV_ABI sceAudioOutGetLastOutputTime(s32 handle, u64* output_time) {
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    int port_id = GetPortId(handle);
    if (port_id < 0) {
        LOG_DEBUG(Lib_AudioOut, "Invalid port id for handle {:#x}", handle);
        return port_id;
    }

    if (!IsValidHandlePortType(handle)) {
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }

    if (!output_time) {
        LOG_ERROR(Lib_AudioOut, "Invalid pointer");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }

    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }

    if (!port) {
        LOG_ERROR(Lib_AudioOut, "Port not opened {}", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    std::unique_lock lock{port->mutex};
    *output_time = port->last_output_time;

    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetPortState(s32 handle, ProsperoAudioOutPortState* state) {
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    int port_id = GetPortId(handle);
    if (port_id < 0) {
        LOG_DEBUG(Lib_AudioOut, "Invalid port id for handle {:#x}", handle);
        return port_id;
    }

    if (!IsValidHandlePortType(handle)) {
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }

    if (!state) {
        LOG_ERROR(Lib_AudioOut, "Invalid pointer");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }

    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }

    if (!port) {
        LOG_ERROR(Lib_AudioOut, "Port is not open {}", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    std::unique_lock lock{port->mutex};

    const u8 format_channels = port->format_info.num_channels;

    const auto shared_device_channels = [&]() -> u8 {
        if (format_channels <= 2) {
            return format_channels;
        }
        const u32 out = port->impl ? port->impl->GetOutputChannels() : 0;
        return (out == 6 || out == 8) ? static_cast<u8>(out) : u8{2};
    };

    bool reports_external = false;

    state->volume = -1; // only meaningful for PADSPK

    switch (port->type) {
    case ProsperoAudioOutPort::Main:
    case ProsperoAudioOutPort::Bgm:
        state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_PRIMARY;
        state->channel = shared_device_channels();
        reports_external = true;
        break;
    case ProsperoAudioOutPort::Audio3d:
        state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_PRIMARY;
        state->channel = shared_device_channels();
        break;
    case ProsperoAudioOutPort::Voice:
    case ProsperoAudioOutPort::Personal:
        state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_HEADPHONE;
        state->channel = format_channels;
        reports_external = true;
        break;
    case ProsperoAudioOutPort::PadSpk:
        if (port->padspk_mixed_to_main) {
            state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_PRIMARY;
        } else {
            state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_TERTIARY;
            state->volume = 127; // max
        }
        state->channel = 1;
        reports_external = true;
        break;
    case ProsperoAudioOutPort::Aux:
        state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_UNKNOWN;
        state->channel = 0; // PROSPERO_AUDIO_OUT_STATE_CHANNEL_UNKNOWN
        break;
    default:
        state->output = PROSPERO_AUDIO_OUT_STATE_OUTPUT_UNKNOWN;
        state->channel = 0;
        break;
    }

    if (reports_external && !port->is_restricted) {
        state->output |= PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_EXTERNAL;
    }

    state->reserved8_1[0] = 0;
    state->reserved64[0] = 0;
    state->reserved64[1] = 0;
    state->rerouteCounter = 0;
    state->flag = 0;
    LOG_DEBUG(Lib_AudioOut,
              "called, handle={:#x}, state={}, output={}, channel={}, volume={}, "
              "rerouteCounter={}, flag={}",
              handle, fmt::ptr(state), state->output, state->channel, state->volume,
              state->rerouteCounter, state->flag);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutOutput(s32 handle, void* ptr) {
    LOG_TRACE(Lib_AudioOut, "called, handle={:#x}, ptr={}", handle, fmt::ptr(ptr));

    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    int port_id = GetPortId(handle);
    if (port_id < 0) {
        LOG_ERROR(Lib_AudioOut, "invalid port id for handle {:#x}", handle);
        return port_id;
    }

    if (!IsValidHandlePortType(handle)) {
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }

    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }

    if (!port) {
        LOG_ERROR(Lib_AudioOut, "Port is not opened {}", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    const u64 output_time = Kernel::sceKernelGetProcessTime();
    std::unique_lock lock{port->mutex};
    if (port->output_waiters > 0) {
        LOG_ERROR(Lib_AudioOut, "Port {} is in another thread's output", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_BUSY;
    }
    port->output_waiters++;
    port->output_cv.wait(lock, [&] { return !port->output_ready || port->closing; });
    port->output_waiters--;

    if (port->closing) {
        LOG_DEBUG(Lib_AudioOut, "Port {} closed while waiting for drain", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    if (ptr != nullptr) {
        std::memcpy(port->output_buffer, ptr, port->BufferSize());
        port->output_ready = true;
    }
    port->last_output_time = output_time;
    return static_cast<s32>(port->buffer_frames);
}

s32 PS5_SYSV_ABI sceAudioOutOutputs(ProsperoAudioOutOutputParam* param, u32 num) {
    if (param) {
        LOG_TRACE(Lib_AudioOut, "called, param={}, num={}", fmt::ptr(param), num);
        for (u32 i = 0; i < num; i++) {
            LOG_TRACE(Lib_AudioOut, "  [{}] handle={:#x}, ptr={}", i, param[i].handle,
                      fmt::ptr(param[i].ptr));
        }
    } else {
        LOG_TRACE(Lib_AudioOut, "called, param=nullptr, num={}", num);
    }
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    if (num == 0) {
        LOG_ERROR(Lib_AudioOut, "no ports");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PARAM;
    }
    if (num > PROSPERO_AUDIO_OUT_NUM_PORTS) {
        LOG_ERROR(Lib_AudioOut, "ports is full");
        return PROSPERO_AUDIO_OUT_ERROR_PORT_FULL;
    }

    if (!param) {
        LOG_ERROR(Lib_AudioOut, "invalid pointer");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }

    // Each port is reserved, then waited for by itself: no two ports' mutexes are held at once, so
    // threads that name the same ports in another order can't lock each other out.
    std::vector<std::shared_ptr<PortOut>> ports;
    ports.reserve(num);
    size_t released = 0;
    SCOPE_EXIT {
        for (size_t i = released; i < ports.size(); i++) {
            std::scoped_lock lock{ports[i]->mutex};
            ports[i]->output_waiters--;
        }
    };

    const auto reserve = [&](s32 handle) -> s32 {
        const int port_id = GetPortId(handle);
        if (port_id < 0) {
            return port_id;
        }
        if (!IsValidHandlePortType(handle)) {
            return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
        }
        std::shared_ptr<PortOut> port;
        {
            std::shared_lock read_lock{port_table_mutex};
            port = port_table[port_id];
        }
        if (!port) {
            return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
        }
        std::scoped_lock lock{port->mutex};
        if (port->closing) {
            return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
        }
        // In another thread's output, or twice in this one.
        if (port->output_waiters > 0) {
            return PROSPERO_AUDIO_OUT_ERROR_BUSY;
        }
        if (!ports.empty() && port->buffer_frames != ports.front()->buffer_frames) {
            return PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE;
        }
        port->output_waiters++;
        ports.push_back(std::move(port));
        return PROSPERO_OK;
    };
    for (u32 i = 0; i < num; i++) {
        if (const s32 result = reserve(param[i].handle); result != PROSPERO_OK) {
            LOG_ERROR(Lib_AudioOut, "Can't output to handle {:#x}: {:#x}", param[i].handle,
                      static_cast<u32>(result));
            return result;
        }
    }

    // No port takes its samples until all of them can.
    const u64 output_time = Kernel::sceKernelGetProcessTime();
    for (const auto& port : ports) {
        std::unique_lock lock{port->mutex};
        port->output_cv.wait(lock, [&] { return !port->output_ready || port->closing; });
        if (port->closing) {
            LOG_DEBUG(Lib_AudioOut, "Port closed while waiting for drain");
            return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
        }
    }
    for (u32 i = 0; i < num; i++) {
        auto& port = *ports[i];
        std::scoped_lock lock{port.mutex};
        // Force closed since: its buffer may be gone.
        if (!port.closing) {
            if (param[i].ptr != nullptr) {
                std::memcpy(port.output_buffer, param[i].ptr, port.BufferSize());
                port.output_ready = true;
            }
            port.last_output_time = output_time;
        }
        port.output_waiters--;
        released = i + 1;
    }

    return static_cast<s32>(ports.front()->buffer_frames);
}

s32 PS5_SYSV_ABI sceAudioOutSetVolume(s32 handle, s32 flag, s32* vol) {
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    int port_id = GetPortId(handle);
    if (port_id < 0) {
        LOG_ERROR(Lib_AudioOut, "invalid port_id");
        return port_id;
    }

    if (!IsValidHandlePortType(handle)) {
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }

    if (!vol) {
        LOG_ERROR(Lib_AudioOut, "Invalid pointer");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }

    if ((flag & 0xFF) == 0) {
        LOG_ERROR(Lib_AudioOut, "No channels in the flag {:#x}", flag);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FLAG;
    }

    // Get port with shared lock (read-only access to table)
    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }

    if (!port) {
        LOG_ERROR(Lib_AudioOut, "Port not opened {}", port_id);
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    std::unique_lock lock{port->mutex};

    const u32 num_channels =
        std::min<u32>(port->format_info.num_channels, PROSPERO_AUDIO_OUT_CHANNEL_MAX);
    const bool is_std = port->format_info.is_std;
    const auto channel_for_bit = [is_std](u32 bit) -> u32 {
        if (is_std && bit >= PROSPERO_AUDIO_OUT_CHANNEL_LS) {
            return bit ^ 2; // 4<->6, 5<->7
        }
        return bit;
    };

    for (u32 bit = 0; bit < num_channels; bit++) {
        if ((flag & (1u << bit)) == 0) {
            continue;
        }
        const s32 value = vol[channel_for_bit(bit)];
        if (value < 0 || value > PROSPERO_AUDIO_OUT_VOLUME_0DB) {
            LOG_ERROR(Lib_AudioOut, "Invalid volume {} for channel {}", value,
                      channel_for_bit(bit));
            return PROSPERO_AUDIO_OUT_ERROR_INVALID_VOLUME;
        }
    }

    for (u32 bit = 0; bit < num_channels; bit++) {
        if ((flag & (1u << bit)) == 0) {
            continue;
        }
        const u32 channel = channel_for_bit(bit);
        port->volume[channel] = vol[channel];
    }

    port->impl->SetVolume(port->volume);

    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetMixLevelPadSpk(s32 handle, s32 mixLevel) {
    LOG_INFO(Lib_AudioOut, "called, handle = {:#x}, mixLevel = {}", handle, mixLevel);
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    int port_id = GetPortId(handle);
    if (port_id < 0) {
        LOG_ERROR(Lib_AudioOut, "Invalid port_id");
        return port_id;
    }

    if (GetPortType(handle) != 4) { // PadSpk
        LOG_ERROR(Lib_AudioOut, "Invalid port type");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
    }

    if (mixLevel < 0 || mixLevel > PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_0DB) {
        LOG_ERROR(Lib_AudioOut, "Invalid mix level");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_MIXLEVEL;
    }

    std::shared_ptr<PortOut> port;
    {
        std::shared_lock read_lock{port_table_mutex};
        port = port_table[port_id];
    }

    if (!port) {
        LOG_ERROR(Lib_AudioOut, "Port not opened");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED;
    }

    std::unique_lock lock{port->mutex};
    // Applied by the output thread whenever the port is mixed with MAIN.
    port->mixLevelPadSpk = mixLevel;

    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetSystemState(ProsperoAudioOutSystemState* state) {
    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }
    if (state == nullptr) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    memset(state, 0, sizeof(*state));
    if (loudness_measurement.load(std::memory_order_relaxed) !=
        PROSPERO_AUDIO_OUT_DEBUG_STATE_LOUDNESS_STOP) {
        state->loudness = PROSPERO_AUDIO_OUT_STATE_LOUDNESS_MIN;
    }
    LOG_DEBUG(Lib_AudioOut, "called");
    return PROSPERO_OK;
}

/*
 * Stubbed functions
 **/
s32 PS5_SYSV_ABI sceAudioOutDeviceIdOpen() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioDeviceControlGet() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioDeviceControlSet() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutA3dControl() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutA3dExit() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutA3dInit() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutAttachToApplicationByPid() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutChangeAppModuleState() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutDetachFromApplicationByPid() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutExConfigureOutputMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutExGetSystemInfo() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutExPtClose() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutExPtGetLastOutputTime() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutExPtOpen() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutExSystemInfoIsSupportedAudioOutExMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetFocusEnablePid() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetHandleStatusInfo() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetInfo() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetInfoOpenNum() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutOpenEx() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetSimulatedBusUsableStatusByBusType() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetSimulatedHandleStatusInfo() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetSimulatedHandleStatusInfo2() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutGetSparkVss() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutInitIpmiGetSession() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutMasteringGetState(ProsperoAudioOutMasteringStatesHeader* state) {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutMasteringInit(u32 flags) {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutMasteringSetParam(const ProsperoAudioOutMasteringParamsHeader* param,
                                              u32 flags) {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutMasteringTerm() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutMbusInit() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutPtClose() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutPtGetLastOutputTime() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutPtOpen() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetConnections() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetConnectionsForUser() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetDevConnection() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetHeadphoneOutMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetJediJackVolume() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetJediSpkVolume() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetMainOutput() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetMorpheusParam() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetMorpheusWorkingMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetPortConnections() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetPortStatuses() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetRecMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetSparkParam() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetUsbVolume() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetVolumeDown() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutStartAuxBroadcast() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutStartSharePlay() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutStopAuxBroadcast() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutStopSharePlay() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSuspendResume() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSysConfigureOutputMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSysGetHdmiMonitorInfo() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSysGetSystemInfo() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSysHdmiMonitorInfoIsSupportedAudioOutMode() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSystemControlGet() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSystemControlSet() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSparkControlSetEqCoef() {
    LOG_ERROR(Lib_AudioOut, "(STUBBED) called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOutSetSystemDebugState(ProsperoAudioOutSystemDebugStateElement element,
                                                ProsperoAudioOutSystemDebugStateParam* param) {
    LOG_INFO(Lib_AudioOut, "called, element = {}, param = {}", static_cast<u32>(element),
             fmt::ptr(param));

    if (lazy_init.load(std::memory_order_relaxed) == 0 || audio == nullptr) {
        LOG_ERROR(Lib_AudioOut, "audio is not init");
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }

    if (param == nullptr) {
        LOG_ERROR(Lib_AudioOut, "Invalid pointer");
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }

    if (element != ProsperoAudioOutSystemDebugStateElement::Loudness) {
        LOG_ERROR(Lib_AudioOut, "Invalid debug state element {}", static_cast<u32>(element));
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_ARG;
    }

    if (param->value > PROSPERO_AUDIO_OUT_DEBUG_STATE_LOUDNESS_START_QUIET) {
        LOG_ERROR(Lib_AudioOut, "Invalid loudness debug state {}", param->value);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PARAM;
    }

    loudness_measurement.store(param->value, std::memory_order_relaxed);
    return PROSPERO_OK;
}

void RegisterLib(HleModuleDefinition& module) {
    AudioOut2::RegisterLib(module);
    auto& lib = module.AddLibrary("libSceAudioOut", 1, "libSceAudioOut");
    lib.Export<&sceAudioOutA3dControl>("Iz9X7ISldhs");
    lib.Export<&sceAudioOutA3dExit>("9RVIoocOVAo");
    lib.Export<&sceAudioOutA3dInit>("n7KgxE8rOuE");
    lib.Export<&sceAudioOutAttachToApplicationByPid>("WBAO6-n0-4M");
    lib.Export<&sceAudioOutChangeAppModuleState>("O3FM2WXIJaI");
    lib.Export<&sceAudioOutClose>("s1--uE9mBFw");
    lib.Export<&sceAudioOutDetachFromApplicationByPid>("ol4LbeTG8mc");
    lib.Export<&sceAudioOutExConfigureOutputMode>("r1V9IFEE+Ts");
    lib.Export<&sceAudioOutExGetSystemInfo>("wZakRQsWGos");
    lib.Export<&sceAudioOutExPtClose>("xjjhT5uw08o");
    lib.Export<&sceAudioOutExPtGetLastOutputTime>("DsST7TNsyfo");
    lib.Export<&sceAudioOutExPtOpen>("4UlW3CSuCa4");
    lib.Export<&sceAudioOutExSystemInfoIsSupportedAudioOutExMode>("Xcj8VTtnZw0");
    lib.Export<&sceAudioOutGetFocusEnablePid>("I3Fwcmkg5Po");
    lib.Export<&sceAudioOutGetHandleStatusInfo>("Y3lXfCFEWFY");
    lib.Export<&sceAudioOutGetInfo>("-00OAutAw+c");
    lib.Export<&sceAudioOutGetInfoOpenNum>("RqmKxBqB8B4");
    lib.Export<&sceAudioOutGetLastOutputTime>("Ptlts326pds");
    lib.Export<&sceAudioOutGetPortState>("GrQ9s4IrNaQ");
    lib.Export<&sceAudioOutGetSimulatedBusUsableStatusByBusType>("c7mVozxJkPU");
    lib.Export<&sceAudioOutGetSimulatedHandleStatusInfo>("pWmS7LajYlo");
    lib.Export<&sceAudioOutGetSimulatedHandleStatusInfo2>("oPLghhAWgMM");
    lib.Export<&sceAudioOutGetSparkVss>("5+r7JYHpkXg");
    lib.Export<&sceAudioOutGetSystemState>("R5hemoKKID8");
    lib.Export<&sceAudioOutInit>("JfEPXVxhFqA");
    lib.Export<&sceAudioOutInitIpmiGetSession>("n16Kdoxnvl0");
    lib.Export<&sceAudioOutMasteringGetState>("r+qKw+ueD+Q");
    lib.Export<&sceAudioOutMasteringInit>("xX4RLegarbg");
    lib.Export<&sceAudioOutMasteringSetParam>("4055yaUg3EY");
    lib.Export<&sceAudioOutMasteringTerm>("RVWtUgoif5o");
    lib.Export<&sceAudioOutMbusInit>("-LXhcGARw3k");
    lib.Export<&sceAudioOutOpen>("ekNvsT22rsY");
    lib.Export<&sceAudioOutOpenEx>("qLpSK75lXI4");
    lib.Export<&sceAudioOutOutput>("QOQtbeDqsT4");
    lib.Export<&sceAudioOutOutputs>("w3PdaSTSwGE");
    lib.Export<&sceAudioOutPtClose>("MapHTgeogbk");
    lib.Export<&sceAudioOutPtGetLastOutputTime>("YZaq+UKbriQ");
    lib.Export<&sceAudioOutPtOpen>("xyT8IUCL3CI");
    lib.Export<&sceAudioOutSetConnections>("o4OLQQqqA90");
    lib.Export<&sceAudioOutSetConnectionsForUser>("QHq2ylFOZ0k");
    lib.Export<&sceAudioOutSetDevConnection>("r9KGqGpwTpg");
    lib.Export<&sceAudioOutSetHeadphoneOutMode>("08MKi2E-RcE");
    lib.Export<&sceAudioOutSetJediJackVolume>("18IVGrIQDU4");
    lib.Export<&sceAudioOutSetJediSpkVolume>("h0o+D4YYr1k");
    lib.Export<&sceAudioOutSetMainOutput>("KI9cl22to7E");
    lib.Export<&sceAudioOutSetMixLevelPadSpk>("wVwPU50pS1c");
    lib.Export<&sceAudioOutSetMorpheusParam>("eeRsbeGYe20");
    lib.Export<&sceAudioOutSetMorpheusWorkingMode>("IZrItPnflBM");
    lib.Export<&sceAudioOutSetPortConnections>("Gy0ReOgXW00");
    lib.Export<&sceAudioOutSetPortStatuses>("oRBFflIrCg0");
    lib.Export<&sceAudioOutSetRecMode>("ae-IVPMSWjU");
    lib.Export<&sceAudioOutSetSparkParam>("d3WL2uPE1eE");
    lib.Export<&sceAudioOutSetUsbVolume>("X7Cfsiujm8Y");
    lib.Export<&sceAudioOutSetVolume>("b+uAV89IlxE");
    lib.Export<&sceAudioOutSetVolumeDown>("rho9DH-0ehs");
    lib.Export<&sceAudioOutStartAuxBroadcast>("I91P0HAPpjw");
    lib.Export<&sceAudioOutStartSharePlay>("uo+eoPzdQ-s");
    lib.Export<&sceAudioOutStopAuxBroadcast>("AImiaYFrKdc");
    lib.Export<&sceAudioOutStopSharePlay>("teCyKKZPjME");
    lib.Export<&sceAudioOutSuspendResume>("95bdtHdNUic");
    lib.Export<&sceAudioOutSysConfigureOutputMode>("oRJZnXxok-M");
    lib.Export<&sceAudioOutSysGetHdmiMonitorInfo>("Tf9-yOJwF-A");
    lib.Export<&sceAudioOutSysGetSystemInfo>("y2-hP-KoTMI");
    lib.Export<&sceAudioOutSysHdmiMonitorInfoIsSupportedAudioOutMode>("YV+bnMvMfYg");
    lib.Export<&sceAudioOutSystemControlGet>("JEHhANREcLs");
    lib.Export<&sceAudioOutSystemControlSet>("9CHWVv6r3Dg");

    auto& device_service = module.AddLibrary("libSceAudioOutDeviceService", 1, "libSceAudioOut");
    device_service.Export<&sceAudioOutDeviceIdOpen>("cx2dYFbzIAg");

    auto& device_control = module.AddLibrary("libSceAudioDeviceControl", 1, "libSceAudioOut");
    device_control.Export<&sceAudioDeviceControlGet>("tKumjQSzhys");
    device_control.Export<&sceAudioDeviceControlSet>("5ChfcHOf3SM");

    auto& spark_control = module.AddLibrary("libSceAudioOutSparkControl", 1, "libSceAudioOut");
    spark_control.Export<&sceAudioOutSparkControlSetEqCoef>("Mt7JB3lOyJk");

    auto& dbg = module.AddLibrary("libSceDbgAudioOut", 1, "libSceAudioOut");
    dbg.Export<&sceAudioOutSetSystemDebugState>("7UsdDOEvjlk");
}

} // namespace Libraries::AudioOut
