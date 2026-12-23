// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's trophy_ui.cpp: its pictures, sound, layout and movement. A trophy
//               waits for the one before it to go. The user can't replace the pictures or the
//               sound yet.

#include <algorithm>
#include <span>
#include <utility>
#include <SDL3/SDL_init.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/np/trophy_ui.h"
#include "imgui/imgui_std.h"

#include "resources/bronze.png.g.cpp"
#include "resources/gold.png.g.cpp"
#include "resources/platinum.png.g.cpp"
#include "resources/silver.png.g.cpp"
#include "resources/trophy.wav.g.cpp"

namespace Libraries::Np::Trophies {

namespace {

constexpr float COMING_TIME = 0.5f;
constexpr float GOING_TIME = 1.0f;

std::span<const u8> GradePicture(char grade) {
    switch (grade) {
    case 'P':
        return platinum_png_data;
    case 'G':
        return gold_png_data;
    case 'S':
        return silver_png_data;
    default:
        return bronze_png_data;
    }
}

// The device the game's sound goes to, if SDL plays it.
SDL_AudioDeviceID SoundDevice() {
    SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (EmulatorSettings.GetAudioBackend() != AudioBackend::SDL) {
        return found;
    }
    int count = 0;
    SDL_AudioDeviceID* devices = SDL_GetAudioPlaybackDevices(&count);
    for (int i = 0; i < count; i++) {
        const char* name = SDL_GetAudioDeviceName(devices[i]);
        if (name != nullptr && EmulatorSettings.GetSDLMainOutputDevice() == name) {
            found = devices[i];
        }
    }
    SDL_free(devices);
    return found;
}

void DrawIcon(const ImGui::Picture& icon, ImVec2 size) {
    if (icon) {
        ImGui::Image(icon.Id(), size);
        return;
    }
    const ImVec2 position = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(position, position + size,
                                              ImGui::GetColorU32(ImVec4{0.7f, 0.7f, 0.7f, 1.0f}));
    ImGui::Dummy(size);
}

} // namespace

TrophyUI::~TrophyUI() = default;

void TrophyUI::Show(const UnlockedTrophy& trophy) {
    if (EmulatorSettings.IsTrophyPopupDisabled()) {
        return;
    }
    std::scoped_lock lock{m_mutex};
    m_queue.push_back(trophy);
}

bool TrophyUI::ShouldKeepDrawing() {
    std::scoped_lock lock{m_mutex};
    return m_shown.has_value() || !m_queue.empty();
}

void TrophyUI::OnShutdown() {
    std::scoped_lock lock{m_mutex};
    m_queue.clear();
    m_shown.reset();
    m_grade_icons.clear();
    if (m_sound != nullptr) {
        SDL_DestroyAudioStream(m_sound);
        m_sound = nullptr;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
}

void TrophyUI::PlaySound() {
    SDL_AudioSpec spec{};
    u8* samples = nullptr;
    u32 size = 0;
    if (!SDL_LoadWAV_IO(SDL_IOFromConstMem(trophy_wav_data, trophy_wav_size), true, &spec, &samples,
                        &size)) {
        LOG_ERROR(Lib_NpTrophy2, "Can't read the trophies' sound: {}", SDL_GetError());
        return;
    }
    // It stays for the next trophy.
    if (m_sound == nullptr && SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        m_sound = SDL_OpenAudioDeviceStream(SoundDevice(), &spec, nullptr, nullptr);
        if (m_sound == nullptr) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }
    // A bit louder than the game.
    const float gain = static_cast<float>(EmulatorSettings.GetVolumeSlider()) * 0.01f * 1.2f;
    if (m_sound == nullptr || !SDL_SetAudioStreamGain(m_sound, gain) ||
        !SDL_PutAudioStreamData(m_sound, samples, static_cast<int>(size)) ||
        !SDL_FlushAudioStream(m_sound) || !SDL_ResumeAudioStreamDevice(m_sound)) {
        LOG_ERROR(Lib_NpTrophy2, "Can't play the trophies' sound: {}", SDL_GetError());
    }
    SDL_free(samples);
}

void TrophyUI::Draw() {
    std::unique_lock lock{m_mutex};
    if (m_shown && m_shown->time >= m_shown->duration) {
        m_shown.reset();
    }
    if (!m_shown) {
        if (m_queue.empty()) {
            return;
        }
        const auto trophy = std::move(m_queue.front());
        m_queue.pop_front();
        const auto duration = static_cast<float>(EmulatorSettings.GetTrophyNotificationDuration());
        m_shown.emplace(Shown{trophy.name, trophy.grade,
                              trophy.icon.empty() ? ImGui::Picture{} : ImGui::Picture{trophy.icon},
                              EmulatorSettings.GetTrophyNotificationSide(),
                              std::max(duration, COMING_TIME + GOING_TIME)});
        if (!m_grade_icons.contains(trophy.grade)) {
            m_grade_icons.emplace(trophy.grade, ImGui::Picture{GradePicture(trophy.grade)});
        }
        PlaySound();
    }
    lock.unlock();

    auto& shown = *m_shown;
    const auto& io = ImGui::GetIO();
    // The first frame's time is from before it came.
    const float coming = std::min(shown.time / COMING_TIME, 1.0f);
    const float opacity = std::clamp((shown.duration - shown.time) / GOING_TIME, 0.0f, coming);
    shown.time += io.DeltaTime;

    const ImVec2 scale = io.DisplaySize / ImVec2{1920.0f, 1080.0f};
    const ImVec2 size = ImVec2{350.0f, 70.0f} * scale;
    ImVec2 from{io.DisplaySize.x, 50.0f * scale.y};
    ImVec2 to{io.DisplaySize.x - size.x - 20.0f * scale.x, from.y};
    if (shown.side == "left") {
        from.x = -size.x;
        to.x = 20.0f * scale.x;
    } else if (shown.side == "top") {
        from = {(io.DisplaySize.x - size.x) * 0.5f, -size.y};
        to = {from.x, 20.0f * scale.y};
    } else if (shown.side == "bottom") {
        from = {(io.DisplaySize.x - size.x) * 0.5f, io.DisplaySize.y};
        to = {from.x, io.DisplaySize.y - size.y - 20.0f * scale.y};
    }

    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowPos(from + (to - from) * coming);
    ImGui::SetNextWindowCollapsed(false);
    ImGui::KeepNavHighlight();
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, opacity);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2{1.0f, 1.0f});
    if (ImGui::Begin("##Trophy", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoFocusOnAppearing)) {
        // Over the game, also after a click on it.
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        const ImVec2 icon_size = ImVec2{50.0f, 50.0f} * scale;
        const float icon_y = (size.y - icon_size.y) * 0.5f;
        const float text_end = size.x - 60.0f * scale.x;

        ImGui::SetCursorPosY(icon_y);
        DrawIcon(m_grade_icons.at(shown.grade), icon_size);
        ImGui::SameLine();

        // The name takes two lines or more if it's long, in smaller letters.
        const char* name = shown.name.c_str();
        const float width = text_end - ImGui::GetCursorPosX();
        ImGui::SetWindowFontScale(1.2f * scale.y);
        const float name_width = ImGui::CalcTextSize(name).x;
        if (name_width > width) {
            ImGui::SetWindowFontScale((name_width > width * 2 ? 0.95f : 1.1f) * scale.y);
        }
        const std::string text = "Trophy earned!\n" + shown.name;
        const float height = ImGui::CalcTextSize(text.c_str(), nullptr, false, width).y;
        ImGui::SetCursorPosY(std::max((size.y - height) * 0.5f, 0.0f));
        ImGui::PushTextWrapPos(text_end);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();

        ImGui::SameLine(text_end);
        ImGui::SetCursorPosY(icon_y);
        DrawIcon(shown.icon, icon_size);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

} // namespace Libraries::Np::Trophies
