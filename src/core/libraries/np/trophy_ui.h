// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's trophy_ui.h: one layer, there from the start, that shows the
//               trophies one after the other. Only the presenter's thread makes and ends what it
//               draws with.

#pragma once

#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <SDL3/SDL_audio.h>

#include "common/types.h"
#include "core/libraries/np/trophies.h"
#include "imgui/imgui_layer.h"
#include "imgui/imgui_texture.h"

namespace Libraries::Np::Trophies {

// Tells the players of the trophies they get.
class TrophyUI final : public ImGui::Layer {
public:
    ~TrophyUI() override;

    // Shows it after those before it, unless the settings have them off. From any thread.
    void Show(const UnlockedTrophy& trophy);

    void Draw() override;
    bool ShouldKeepDrawing() override;
    void OnShutdown() override;

private:
    struct Shown {
        std::string name;
        char grade;
        ImGui::Picture icon;
        std::string side;
        float duration;
        float time = 0.0f; // since it came
    };

    void PlaySound();

    std::mutex m_mutex;
    std::deque<UnlockedTrophy> m_queue;

    // The presenter's thread's own.
    std::optional<Shown> m_shown;
    std::map<char, ImGui::Picture> m_grade_icons;
    SDL_AudioStream* m_sound = nullptr;
};

} // namespace Libraries::Np::Trophies
