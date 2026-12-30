// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The host's microphone, through SDL.
//   2026-12-30  Through OpenAL too, when it's the audio backend: a MicrophoneSource for each.

#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

#include "common/types.h"

namespace Libraries::AudioIn {

/// What a microphone gives: signed 16-bit samples, in blocks.
struct MicrophoneFormat {
    u32 freq;
    u32 channels;
    u32 samples; // in a block, for each channel

    u32 FrameSize() const {
        return channels * sizeof(s16);
    }
};

/// A library that records. Opened and closed as microphones come and go. Its counts are of samples
/// for each channel.
class MicrophoneSource {
public:
    virtual ~MicrophoneSource() = default;

    /// Opens the microphone with that name, or the default one for "", and starts it.
    virtual bool Open(const std::string& name) = 0;
    virtual void Close() = 0;
    /// The open one's name.
    virtual std::string GetName() = 0;
    /// Why the last Open failed.
    virtual std::string GetError() = 0;
    /// False when the open one was unplugged and won't give more.
    virtual bool IsConnected() = 0;
    virtual u32 Available() = 0;
    /// Up to that many, and how many it gave.
    virtual u32 Read(void* dest, u32 samples) = 0;
};

std::unique_ptr<MicrophoneSource> MakeSDLMicrophone(const MicrophoneFormat& format);
std::unique_ptr<MicrophoneSource> MakeOpenALMicrophone(const MicrophoneFormat& format);

/// The host's microphone, as the settings have it. One thread at a time, except for IsOpen.
class Microphone {
public:
    explicit Microphone(const MicrophoneFormat& format);
    ~Microphone();
    Microphone(const Microphone&) = delete;
    Microphone& operator=(const Microphone&) = delete;

    /// Waits for a block. Without a microphone it's silence, and takes as long.
    void Read(void* dest);

    /// Looks for a microphone that came or went, at most every two seconds.
    void Refresh();

    bool IsOpen() const {
        return is_open;
    }

private:
    using Clock = std::chrono::steady_clock;

    void Open();
    /// Waits until the next silent block is due.
    void Pace();

    const MicrophoneFormat format;
    const std::chrono::microseconds block_time;
    const std::string device_name;
    const std::unique_ptr<MicrophoneSource> source;
    std::atomic<bool> is_open{false};
    Clock::time_point last_look{};
    Clock::time_point next_silence{};
    bool has_warned = false;
    bool is_late = false; // the open one gave no block in time
};

} // namespace Libraries::AudioIn
