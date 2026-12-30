// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  From sdl_audio_in.cpp, for SDL and OpenAL. Other than shadPS4's: the device is
//   found
//               by its name; one that's connected later is found too; silence takes as long as
//               sound, or a game's microphone thread would never rest; and what the game didn't
//               read in time is dropped, or its sound would stay late.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/audio/microphone.h"

namespace Libraries::AudioIn {

using namespace std::chrono_literals;

namespace {

constexpr auto LookInterval = 2s;
// How late a microphone's samples can be before silence takes their place.
constexpr auto MaxLate = 100ms;
// How many the game can leave unread, on top of a block.
constexpr u32 MaxUnreadMs = 200;

bool UsesOpenAL() {
    return EmulatorSettings.GetAudioBackend() == AudioBackend::OpenAL;
}

} // namespace

Microphone::Microphone(const MicrophoneFormat& format_)
    : format{format_}, block_time{u64{format.samples} * 1'000'000 / format.freq},
      device_name{UsesOpenAL() ? EmulatorSettings.GetOpenALMicDevice()
                               : EmulatorSettings.GetSDLMicDevice()},
      source{UsesOpenAL() ? MakeOpenALMicrophone(format) : MakeSDLMicrophone(format)} {
    if (device_name == "None") {
        LOG_INFO(Lib_AudioIn, "The microphone is off in the settings");
    }
    Refresh();
}

Microphone::~Microphone() {
    if (is_open) {
        source->Close();
    }
}

void Microphone::Open() {
    if (!device_name.empty() && device_name != "Default Device") {
        is_open = source->Open(device_name);
        if (!is_open && !has_warned) {
            LOG_WARNING(Lib_AudioIn, "Microphone '{}' not found, using the default one",
                        device_name);
        }
    }
    if (!is_open) {
        is_open = source->Open("");
    }
    if (!is_open) {
        // Once: it's tried again every two seconds.
        if (!has_warned) {
            LOG_WARNING(Lib_AudioIn, "No microphone, the game hears silence: {}",
                        source->GetError());
        }
        has_warned = true;
        return;
    }
    LOG_INFO(Lib_AudioIn, "Microphone '{}' opened: {} Hz, {} channels", source->GetName(),
             format.freq, format.channels);
    has_warned = false;
}

void Microphone::Refresh() {
    const auto now = Clock::now();
    if (device_name == "None" ||
        (last_look != Clock::time_point{} && now - last_look < LookInterval)) {
        return;
    }
    last_look = now;
    if (is_open && !source->IsConnected()) {
        LOG_WARNING(Lib_AudioIn, "Microphone '{}' disconnected", source->GetName());
        source->Close();
        is_open = false;
    }
    if (!is_open) {
        Open();
    }
}

void Microphone::Pace() {
    const auto now = Clock::now();
    // From now on after a while without silence, not all that was missed at once.
    if (next_silence + MaxLate < now) {
        next_silence = now;
    }
    next_silence += block_time;
    std::this_thread::sleep_until(next_silence);
}

void Microphone::Read(void* dest) {
    Refresh();
    u32 read = 0;
    u32 available = is_open ? source->Available() : 0;
    if (!is_open || (is_late && available < format.samples)) {
        // Some take a second to start: silence at its pace until then, not a wait for each block.
        Pace();
    } else {
        if (available > format.samples + format.freq / 1000 * MaxUnreadMs) {
            while (available != 0 && source->Read(dest, std::min(available, format.samples)) != 0) {
                available = source->Available();
            }
        }
        const auto deadline = Clock::now() + block_time + MaxLate;
        while ((available = source->Available()) < format.samples && Clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        is_late = available < format.samples;
        if (!is_late) {
            read = source->Read(dest, format.samples);
        }
    }
    std::memset(static_cast<u8*>(dest) + read * format.FrameSize(), 0,
                (format.samples - read) * format.FrameSize());
}

} // namespace Libraries::AudioIn
