// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  A PNG for the layers to draw, read by SDL.

#include <memory>
#include <mutex>
#include <utility>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>

#include "common/logging/log.h"
#include "imgui/imgui_texture.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace ImGui {

Picture::Picture(std::span<const u8> png) {
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    // The size is given to SDL, which refuses to read nothing.
    const Surface decoded{
        png.empty() ? nullptr : SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data(), png.size()), true),
        SDL_DestroySurface};
    const Surface pixels{decoded ? SDL_ConvertSurface(decoded.get(), SDL_PIXELFORMAT_RGBA32)
                                 : nullptr,
                         SDL_DestroySurface};
    if (!pixels) {
        LOG_ERROR(ImGui, "Can't read a PNG of {} bytes: {}", png.size(), SDL_GetError());
        return;
    }
    const u32 width = static_cast<u32>(pixels->w);
    const u32 height = static_cast<u32>(pixels->h);
    // Four bytes a pixel, so SDL's lines have nothing between them.
    m_data = Vulkan::UploadTexture(pixels->pixels, vk::Format::eR8G8B8A8Unorm, width, height,
                                   u64{width} * height * 4);
    // The rasterizer submits to the queue too.
    std::scoped_lock lock{::Vulkan::Scheduler::submit_mutex};
    m_data.Upload();
}

Picture::~Picture() {
    if (*this) {
        std::scoped_lock lock{::Vulkan::Scheduler::submit_mutex};
        m_data.Destroy();
    }
}

Picture::Picture(Picture&& other) noexcept : m_data(std::exchange(other.m_data, {})) {}

Picture& Picture::operator=(Picture&& other) noexcept {
    std::swap(m_data, other.m_data);
    return *this;
}

} // namespace ImGui
