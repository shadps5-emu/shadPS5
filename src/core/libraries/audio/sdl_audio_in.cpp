// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The host's microphone, through SDL.

#include <algorithm>
#include <memory>
#include <string>
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>

#include "core/libraries/audio/microphone.h"

namespace Libraries::AudioIn {

namespace {

// The connected microphone with a name, or 0.
SDL_AudioDeviceID FindDevice(const std::string& name) {
    int count = 0;
    SDL_AudioDeviceID* devices = SDL_GetAudioRecordingDevices(&count);
    if (devices == nullptr) {
        return 0;
    }
    SDL_AudioDeviceID found = 0;
    for (int i = 0; i < count && found == 0; i++) {
        const char* device_name = SDL_GetAudioDeviceName(devices[i]);
        if (device_name != nullptr && name == device_name) {
            found = devices[i];
        }
    }
    SDL_free(devices);
    return found;
}

class SDLMicrophone final : public MicrophoneSource {
public:
    explicit SDLMicrophone(const MicrophoneFormat& format_)
        : format{format_}, has_audio{SDL_InitSubSystem(SDL_INIT_AUDIO)} {}

    ~SDLMicrophone() override {
        Close();
        if (has_audio) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }

    bool Open(const std::string& name) override {
        named_device = 0;
        if (!name.empty()) {
            named_device = FindDevice(name);
            if (named_device == 0) {
                return false;
            }
        }
        const SDL_AudioSpec spec = {
            .format = SDL_AUDIO_S16LE,
            .channels = static_cast<int>(format.channels),
            .freq = static_cast<int>(format.freq),
        };
        stream = SDL_OpenAudioDeviceStream(named_device != 0 ? named_device
                                                             : SDL_AUDIO_DEVICE_DEFAULT_RECORDING,
                                           &spec, nullptr, nullptr);
        if (stream != nullptr && !SDL_ResumeAudioStreamDevice(stream)) {
            Close();
        }
        return stream != nullptr;
    }

    void Close() override {
        if (stream != nullptr) {
            SDL_DestroyAudioStream(stream);
            stream = nullptr;
        }
    }

    std::string GetName() override {
        const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream));
        return name != nullptr ? name : "";
    }

    std::string GetError() override {
        return SDL_GetError();
    }

    bool IsConnected() override {
        // SDL goes on with the next default one by itself.
        if (named_device == 0) {
            return true;
        }
        int count = 0;
        SDL_AudioDeviceID* devices = SDL_GetAudioRecordingDevices(&count);
        const bool found = devices != nullptr &&
                           std::find(devices, devices + count, named_device) != devices + count;
        SDL_free(devices);
        return found;
    }

    u32 Available() override {
        return static_cast<u32>(std::max(SDL_GetAudioStreamAvailable(stream), 0)) /
               format.FrameSize();
    }

    u32 Read(void* dest, u32 samples) override {
        const int size = static_cast<int>(samples * format.FrameSize());
        return static_cast<u32>(std::max(SDL_GetAudioStreamData(stream, dest, size), 0)) /
               format.FrameSize();
    }

private:
    const MicrophoneFormat format;
    const bool has_audio;
    SDL_AudioStream* stream = nullptr;
    // The one that was asked for by its name, or 0 for the default one.
    SDL_AudioDeviceID named_device = 0;
};

} // namespace

std::unique_ptr<MicrophoneSource> MakeSDLMicrophone(const MicrophoneFormat& format) {
    return std::make_unique<SDLMicrophone>(format);
}

} // namespace Libraries::AudioIn
