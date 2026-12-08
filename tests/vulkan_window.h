// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <SDL3/SDL_init.h>
#include <SDL3/SDL_vulkan.h>

// The emulator's windows are Vulkan windows, which SDL only makes when it can load Vulkan (the
// macOS runners have no Vulkan loader). Whether it can, for the video driver the hint names.
inline bool CanMakeVulkanWindows() {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        return false;
    }
    const bool loaded = SDL_Vulkan_LoadLibrary(nullptr);
    if (loaded) {
        SDL_Vulkan_UnloadLibrary();
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return loaded;
}
