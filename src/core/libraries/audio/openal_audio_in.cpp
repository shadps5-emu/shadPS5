// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The host's microphone, through OpenAL.

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

#include "core/libraries/audio/microphone.h"

namespace Libraries::AudioIn {

namespace {

// OpenAL's name for the microphone that the settings call that, or "". OpenAL Soft can put its own
// name before the device's: "OpenAL Soft on Microphone".
std::string FindDevice(std::string_view name) {
    // Each ends with a null, and the list with another.
    const ALCchar* names = alcGetString(nullptr, ALC_CAPTURE_DEVICE_SPECIFIER);
    std::string found;
    while (names != nullptr && *names != '\0') {
        const std::string_view device{names};
        if (device == name) {
            return std::string{device};
        }
        if (found.empty() && device.ends_with(name)) {
            found = device;
        }
        names += device.size() + 1;
    }
    return found;
}

class OpenALMicrophone final : public MicrophoneSource {
public:
    explicit OpenALMicrophone(const MicrophoneFormat& format_) : format{format_} {}

    ~OpenALMicrophone() override {
        Close();
    }

    bool Open(const std::string& name) override {
        std::string device_name;
        if (!name.empty()) {
            device_name = FindDevice(name);
            if (device_name.empty()) {
                return false;
            }
        }
        // Room for a second. When it's full, OpenAL drops what comes, not what's there.
        device = alcCaptureOpenDevice(name.empty() ? nullptr : device_name.c_str(), format.freq,
                                      format.channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16,
                                      static_cast<ALCsizei>(format.freq));
        error = alcGetError(device);
        if (device == nullptr) {
            return false;
        }
        alcCaptureStart(device);
        error = alcGetError(device);
        if (error != ALC_NO_ERROR) {
            Close();
        }
        return device != nullptr;
    }

    void Close() override {
        if (device != nullptr) {
            alcCaptureCloseDevice(device);
            device = nullptr;
        }
    }

    std::string GetName() override {
        const ALCchar* name = alcGetString(device, ALC_CAPTURE_DEVICE_SPECIFIER);
        return name != nullptr ? name : "";
    }

    std::string GetError() override {
        const ALCchar* text = alcGetString(nullptr, error);
        return text != nullptr ? text : "";
    }

    bool IsConnected() override {
        ALCint connected = ALC_TRUE;
        if (alcIsExtensionPresent(device, "ALC_EXT_disconnect")) {
            alcGetIntegerv(device, ALC_CONNECTED, 1, &connected);
        }
        return connected != ALC_FALSE;
    }

    u32 Available() override {
        ALCint samples = 0;
        alcGetIntegerv(device, ALC_CAPTURE_SAMPLES, 1, &samples);
        return static_cast<u32>(std::max(samples, 0));
    }

    u32 Read(void* dest, u32 samples) override {
        alcCaptureSamples(device, dest, static_cast<ALCsizei>(samples));
        return alcGetError(device) == ALC_NO_ERROR ? samples : 0;
    }

private:
    const MicrophoneFormat format;
    ALCdevice* device = nullptr;
    ALCenum error = ALC_NO_ERROR;
};

} // namespace

std::unique_ptr<MicrophoneSource> MakeOpenALMicrophone(const MicrophoneFormat& format) {
    return std::make_unique<OpenALMicrophone>(format);
}

} // namespace Libraries::AudioIn
