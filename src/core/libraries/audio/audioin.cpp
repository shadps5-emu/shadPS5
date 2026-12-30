// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  libSceAudioIn, from shadPS4's audioin.cpp: sceAudioInOpen, HqOpen, Input, Close and
//               GetSilentState, with its checks and handles. Reset closes the ports.

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/audio/audioin.h"
#include "core/libraries/audio/audioin_error.h"
#include "core/libraries/audio/microphone.h"
#include "core/libraries/libs.h"

namespace Libraries::AudioIn {

namespace {

struct PortIn {
    PortIn(u32 freq, u32 channels, u32 samples_)
        : samples{samples_}, microphone{{freq, channels, samples_}} {}

    const u32 samples;
    std::mutex mutex; // over the microphone
    Microphone microphone;
};

std::mutex g_ports_mutex;
std::array<std::shared_ptr<PortIn>, PROSPERO_AUDIO_IN_NUM_PORTS> g_ports;

// The port's number, or -1.
s32 PortId(s32 handle) {
    const s32 id = handle & 0xFF;
    return id < PROSPERO_AUDIO_IN_NUM_PORTS && (handle & 0x7F000000) == 0x30000000 ? id : -1;
}

std::shared_ptr<PortIn> FindPort(s32 id) {
    std::scoped_lock lock{g_ports_mutex};
    return g_ports[id];
}

} // namespace

int PS5_SYSV_ABI sceAudioInInit() {
    LOG_DEBUG(Lib_AudioIn, "called");
    return PROSPERO_OK;
}

int PS5_SYSV_ABI sceAudioInOpen(UserService::ProsperoUserServiceUserId userId, u32 type, u32 index,
                                u32 len, u32 freq, u32 param) {
    LOG_INFO(Lib_AudioIn,
             "called, userId = {}, type = {}, index = {}, len = {}, freq = {}, param = {:#x}",
             userId, type, index, len, freq, param);
    if (len == 0 || len > 2048) {
        LOG_ERROR(Lib_AudioIn, "Invalid size");
        return PROSPERO_AUDIO_IN_ERROR_INVALID_SIZE;
    }
    const auto format = static_cast<ProsperoAudioInParamFormat>(param);
    if (format != ProsperoAudioInParamFormat::S16Mono &&
        format != ProsperoAudioInParamFormat::S16Stereo) {
        LOG_ERROR(Lib_AudioIn, "Invalid format");
        return PROSPERO_AUDIO_IN_ERROR_INVALID_PARAM;
    }
    if (freq != 16000 && freq != 48000) {
        LOG_ERROR(Lib_AudioIn, "Invalid sample rate");
        return PROSPERO_AUDIO_IN_ERROR_INVALID_FREQ;
    }

    // The microphone can take a while to open: the other ports go on meanwhile.
    const u32 channels = format == ProsperoAudioInParamFormat::S16Stereo ? 2 : 1;
    auto port = std::make_shared<PortIn>(freq, channels, len);
    std::scoped_lock lock{g_ports_mutex};
    for (s32 id = 0; id < PROSPERO_AUDIO_IN_NUM_PORTS; id++) {
        if (!g_ports[id]) {
            g_ports[id] = std::move(port);
            return static_cast<s32>((type & 0xFF) << 16) | id | 0x30000000;
        }
    }
    LOG_ERROR(Lib_AudioIn, "No free ports");
    return PROSPERO_AUDIO_IN_ERROR_PORT_FULL;
}

int PS5_SYSV_ABI sceAudioInHqOpen(UserService::ProsperoUserServiceUserId userId, u32 type,
                                  u32 index, u32 len, u32 freq, u32 param) {
    return sceAudioInOpen(userId, type, index, len, freq, param);
}

int PS5_SYSV_ABI sceAudioInClose(s32 handle) {
    LOG_INFO(Lib_AudioIn, "called, handle = {:#x}", handle);
    const s32 id = PortId(handle);
    if (id < 0) {
        return PROSPERO_AUDIO_IN_ERROR_INVALID_HANDLE;
    }
    // Its microphone goes with the last one who has it, a thread that reads from it.
    std::shared_ptr<PortIn> port;
    {
        std::scoped_lock lock{g_ports_mutex};
        port = std::move(g_ports[id]);
    }
    return port ? PROSPERO_OK : PROSPERO_AUDIO_IN_ERROR_NOT_OPENED;
}

int PS5_SYSV_ABI sceAudioInInput(s32 handle, void* dest) {
    LOG_TRACE(Lib_AudioIn, "called, handle = {:#x}, dest = {}", handle, fmt::ptr(dest));
    const s32 id = PortId(handle);
    if (id < 0) {
        LOG_ERROR(Lib_AudioIn, "Invalid handle {:#x}", handle);
        return PROSPERO_AUDIO_IN_ERROR_INVALID_HANDLE;
    }
    if (dest == nullptr) {
        LOG_ERROR(Lib_AudioIn, "Nowhere to put the samples");
        return PROSPERO_AUDIO_IN_ERROR_INVALID_POINTER;
    }
    const auto port = FindPort(id);
    if (!port) {
        LOG_ERROR(Lib_AudioIn, "Port {} isn't open", id);
        return PROSPERO_AUDIO_IN_ERROR_NOT_OPENED;
    }
    std::scoped_lock lock{port->mutex};
    port->microphone.Read(dest);
    return static_cast<int>(port->samples);
}

int PS5_SYSV_ABI sceAudioInGetSilentState(s32 handle) {
    LOG_TRACE(Lib_AudioIn, "called, handle = {:#x}", handle);
    const s32 id = PortId(handle);
    if (id < 0) {
        LOG_ERROR(Lib_AudioIn, "Invalid handle {:#x}", handle);
        return PROSPERO_AUDIO_IN_ERROR_INVALID_HANDLE;
    }
    const auto port = FindPort(id);
    if (!port) {
        LOG_ERROR(Lib_AudioIn, "Port {} isn't open", id);
        return PROSPERO_AUDIO_IN_ERROR_NOT_OPENED;
    }
    // A game can wait for a microphone here before it reads. A thread that reads looks itself.
    if (std::unique_lock lock{port->mutex, std::try_to_lock}; lock.owns_lock()) {
        port->microphone.Refresh();
    }
    return port->microphone.IsOpen() ? 0 : PROSPERO_AUDIO_IN_SILENT_STATE_DEVICE_NONE;
}

void Reset() {
    decltype(g_ports) ports;
    {
        std::scoped_lock lock{g_ports_mutex};
        ports.swap(g_ports);
    }
    // Those that read finish first, in a block's time, but not one whose thread was ended.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{500};
    for (const auto& port : ports) {
        while (port && port.use_count() > 1 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAudioIn", 1, "libSceAudioIn");
    lib.Export<&sceAudioInClose>("Jh6WbHhnI68");
    lib.Export<&sceAudioInGetSilentState>("BohEAQ7DlUE");
    lib.Export<&sceAudioInHqOpen>("nya-R5gDYhM");
    lib.Export<&sceAudioInInit>("SxQprgjttKE");
    lib.Export<&sceAudioInInput>("LozEOU8+anM");
    lib.Export<&sceAudioInOpen>("5NE8Sjc7VC8");
}

} // namespace Libraries::AudioIn
