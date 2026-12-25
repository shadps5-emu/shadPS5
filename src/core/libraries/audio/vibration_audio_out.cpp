// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  The vibration ports, whose samples are what the controller's two actuators do.
//               A DualSense on a cable has them as the back channels of its audio
//               device. Every other controller, and a DualSense on Bluetooth, gets the rumble
//               motors as strong as the samples are.

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <span>
#include <vector>
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>

#include "common/logging/log.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/audio/audioout_backend.h"
#include "core/user_settings.h"
#include "input/controller.h"

namespace Libraries::AudioOut {

namespace {

// The DualSense's audio device: headphones or speaker in front, the actuators in the back.
constexpr int DualSenseChannels = 4;
// The most that waits for the DualSense: what comes later than that is felt late.
constexpr u32 MaxQueuedMs = 40;
// How often to look for the DualSense's audio device.
constexpr u64 CheckIntervalMs = 2000;
// The motors take their strength this often, and stop by themselves after a while without one.
constexpr u32 RumbleIntervalMs = 20;
constexpr u32 RumbleDurationMs = 200;

float IntensityGain(s32 user_id) {
    const auto* user = UserManagement.GetUserByID(user_id);
    switch (user != nullptr ? user->accessibility.vibration
                            : UserService::PROSPERO_USER_SERVICE_INTENSITY_STRONG) {
    case UserService::PROSPERO_USER_SERVICE_INTENSITY_OFF:
        return 0.0f;
    case UserService::PROSPERO_USER_SERVICE_INTENSITY_MEDIUM:
        return 2.0f / 3.0f;
    case UserService::PROSPERO_USER_SERVICE_INTENSITY_WEAK:
        return 1.0f / 3.0f;
    default:
        return 1.0f;
    }
}

// Whether a gamepad is the only DualSense on a cable. SDL doesn't tell which audio device is
// whose, so with two of them the wrong one could shake.
bool IsOnlyWiredDualSense(int id) {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    int wired = 0;
    bool found = false;
    for (int i = 0; i < count; ++i) {
        auto* pad = SDL_GetGamepadFromID(ids[i]);
        if (pad != nullptr && SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5 &&
            SDL_GetGamepadConnectionState(pad) == SDL_JOYSTICK_CONNECTION_WIRED) {
            ++wired;
            found |= static_cast<int>(ids[i]) == id;
        }
    }
    SDL_free(ids);
    return found && wired == 1;
}

// The DualSense's audio device, or 0 without exactly one.
SDL_AudioDeviceID FindDualSenseDevice() {
    int count = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
    SDL_AudioDeviceID device = 0;
    int num_found = 0;
    for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetAudioDeviceName(ids[i]);
        SDL_AudioSpec spec{};
        if (name != nullptr &&
            (SDL_strcasestr(name, "DualSense") != nullptr ||
             SDL_strcasestr(name, "Wireless Controller") != nullptr) &&
            SDL_GetAudioDeviceFormat(ids[i], &spec, nullptr) &&
            spec.channels == DualSenseChannels) {
            device = ids[i];
            ++num_found;
        }
    }
    SDL_free(ids);
    return num_found == 1 ? device : 0;
}

class VibrationPortBackend final : public PortBackend {
public:
    explicit VibrationPortBackend(const PortOut& port)
        : user_id{port.userId}, format{port.format_info}, frames{port.buffer_frames},
          sample_rate{port.sample_rate}, has_audio{SDL_InitSubSystem(SDL_INIT_AUDIO)} {}

    ~VibrationPortBackend() override {
        SetMotors(GetController(), 0, 0);
        CloseActuators();
        if (has_audio) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }

    void Output(void* ptr) override {
        if (ptr == nullptr) {
            return;
        }
        ReadSamples(ptr);
        auto* controller = GetController();
        const int gamepad = controller != nullptr ? controller->GetActiveId() : -1;
        UpdateActuators(gamepad);
        if (actuators != nullptr) {
            // The DualSense's motors would turn its actuators off.
            SetMotors(controller, 0, 0);
            QueueActuators();
            return;
        }
        Rumble(controller);
    }

    void SetVolume(const std::array<int, 8>& ch_volumes) override {
        // The port has the balance between the channels in the samples already.
        const int max_volume = *std::ranges::max_element(
            std::span{ch_volumes}.first(std::min<size_t>(format.num_channels, ch_volumes.size())));
        volume = static_cast<float>(std::max(max_volume, 0)) / PROSPERO_AUDIO_OUT_VOLUME_0DB;
    }

    u32 GetOutputChannels() const override {
        return 0;
    }

    bool SharesMainDevice() const override {
        return false;
    }

private:
    Input::GameController* GetController() const {
        const auto* user = UserManagement.GetUserByID(user_id);
        return user != nullptr && user->logged_in ? Input::GetController(user->player_index)
                                                  : nullptr;
    }

    // The left and right actuators' samples: the first two channels, or a mono port's one.
    void ReadSamples(const void* ptr) {
        const float gain = volume * IntensityGain(user_id);
        const u32 right = format.num_channels > 1 ? 1 : 0;
        const auto read = [&](size_t index) {
            const float value = format.is_float ? static_cast<const float*>(ptr)[index]
                                                : static_cast<const s16*>(ptr)[index] / 32768.0f;
            return std::isfinite(value) ? std::clamp(value * gain, -1.0f, 1.0f) : 0.0f;
        };
        samples.resize(frames * size_t{2});
        for (size_t i = 0; i < frames; ++i) {
            samples[i * 2] = read(i * format.num_channels);
            samples[i * 2 + 1] = read(i * format.num_channels + right);
        }
    }

    void UpdateActuators(int gamepad) {
        const u64 now = SDL_GetTicks();
        if (gamepad == last_gamepad && now < next_check) {
            return;
        }
        last_gamepad = gamepad;
        next_check = now + CheckIntervalMs;
        const SDL_AudioDeviceID found =
            has_audio && gamepad >= 0 && IsOnlyWiredDualSense(gamepad) ? FindDualSenseDevice() : 0;
        if (found == device) {
            return;
        }
        CloseActuators();
        if (found == 0) {
            return;
        }
        const SDL_AudioSpec spec{SDL_AUDIO_F32, DualSenseChannels, static_cast<int>(sample_rate)};
        actuators = SDL_OpenAudioDeviceStream(found, &spec, nullptr, nullptr);
        if (actuators == nullptr || !SDL_ResumeAudioStreamDevice(actuators)) {
            LOG_WARNING(Lib_AudioOut, "No haptics on '{}', rumble instead: {}",
                        SDL_GetAudioDeviceName(found), SDL_GetError());
            CloseActuators();
        } else {
            LOG_INFO(Lib_AudioOut, "Vibration plays on '{}'", SDL_GetAudioDeviceName(found));
        }
        // One that can't be opened isn't tried again until it changes.
        device = found;
    }

    void CloseActuators() {
        SDL_DestroyAudioStream(actuators);
        actuators = nullptr;
        device = 0;
    }

    void QueueActuators() {
        const int bytes_per_ms =
            static_cast<int>(sample_rate / 1000 * DualSenseChannels * sizeof(float));
        if (SDL_GetAudioStreamQueued(actuators) > static_cast<int>(MaxQueuedMs) * bytes_per_ms) {
            // The device is behind the game: this block is left out for it to catch up.
            return;
        }
        quad.assign(frames * size_t{DualSenseChannels}, 0.0f);
        for (size_t i = 0; i < frames; ++i) {
            quad[i * DualSenseChannels + 2] = samples[i * 2];
            quad[i * DualSenseChannels + 3] = samples[i * 2 + 1];
        }
        (void)SDL_PutAudioStreamData(actuators, quad.data(),
                                     static_cast<int>(quad.size() * sizeof(float)));
    }

    // The left samples' peak for the large motor and the right's for the small one.
    void Rumble(Input::GameController* controller) {
        for (size_t i = 0; i < frames; ++i) {
            peak_left = std::max(peak_left, std::abs(samples[i * 2]));
            peak_right = std::max(peak_right, std::abs(samples[i * 2 + 1]));
        }
        peak_frames += frames;
        if (peak_frames < sample_rate * RumbleIntervalMs / 1000) {
            return;
        }
        // Half of full scale is all that a motor has.
        const auto to_motor = [](float peak) {
            return static_cast<u8>(std::lround(std::min(peak * 2.0f, 1.0f) * 255.0f));
        };
        SetMotors(controller, to_motor(peak_left), to_motor(peak_right));
        peak_left = peak_right = 0.0f;
        peak_frames = 0;
    }

    // Silence stops the motors once, and leaves them to scePadSetVibration after.
    void SetMotors(Input::GameController* controller, u8 large, u8 small) {
        const bool is_on = large != 0 || small != 0;
        if (controller != nullptr && (is_on || is_rumbling)) {
            controller->SetVibration(large, small, RumbleDurationMs);
        }
        is_rumbling = is_on;
    }

    const s32 user_id;
    const AudioFormatInfo format;
    const u32 frames;
    const u32 sample_rate;
    const bool has_audio;
    float volume = 1.0f;
    std::vector<float> samples;
    std::vector<float> quad;

    SDL_AudioStream* actuators = nullptr;
    SDL_AudioDeviceID device = 0;
    int last_gamepad = -1;
    u64 next_check = 0;

    float peak_left = 0.0f;
    float peak_right = 0.0f;
    u32 peak_frames = 0;
    bool is_rumbling = false;
};

} // namespace

std::unique_ptr<PortBackend> VibrationAudioOut::Open(PortOut& port) {
    return std::make_unique<VibrationPortBackend>(port);
}

} // namespace Libraries::AudioOut
