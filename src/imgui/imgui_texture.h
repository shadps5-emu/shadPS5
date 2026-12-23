// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  A PNG for the layers to draw.

#pragma once

#include <span>
#include <imgui.h>

#include "common/types.h"
#include "imgui/renderer/imgui_impl_vulkan.h"

namespace ImGui {

// A picture on the GPU. It's made and ended on the presenter's thread, while ImGui is there: a
// layer that has one lets go of it in OnShutdown().
class Picture {
public:
    Picture() = default;
    // Empty if png isn't one.
    explicit Picture(std::span<const u8> png);
    ~Picture();
    Picture(Picture&& other) noexcept;
    Picture& operator=(Picture&& other) noexcept;

    explicit operator bool() const {
        return m_data.im_texture != ImTextureID{};
    }
    ImTextureID Id() const {
        return m_data.im_texture;
    }

private:
    Vulkan::UploadTextureData m_data{};
};

} // namespace ImGui
