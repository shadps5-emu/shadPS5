// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's sdl_window.h, without input, the icon or the window system info:
//               the presenter makes its surface through SDL. Create fails instead of stopping,
//               so the emulator can run without a window.
//   2026-12-20  The pad's input: the window's keys and gamepads, through the default bindings.
//   2026-12-21  Each gamepad has its own bindings, so that each drives its own player.
//   2026-12-21  The bindings and hotkeys from the router's input engine and its JSON files.
//   2026-12-29  Post, for the launcher's commands.

#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string_view>

#include "common/types.h"

struct SDL_Window;
union SDL_Event;

namespace Frontend {

class WindowSDL {
public:
    /// The window, or null if SDL's video or the window can't be started.
    static std::unique_ptr<WindowSDL> Create(s32 width, s32 height, std::string_view window_title);
    ~WindowSDL();

    WindowSDL(const WindowSDL&) = delete;
    WindowSDL& operator=(const WindowSDL&) = delete;

    s32 GetWidth() const {
        return width;
    }

    s32 GetHeight() const {
        return height;
    }

    bool IsOpen() const {
        return is_open;
    }

    /// Whether the window can be drawn to: shown and not minimized.
    bool IsShown() const {
        return is_shown;
    }

    [[nodiscard]] SDL_Window* GetSDLWindow() const {
        return window;
    }

    /// Waits for the next event and handles it. Called on the main thread.
    void WaitEvent();

    /// Ends WaitEvent's loop from any thread: the window closes at the next event.
    static void RequestClose();

    /// Calls func on the main thread at the next event, from any thread. Not if there's no window.
    static void Post(std::function<void(WindowSDL&)> func);

    void ToggleFullscreen();

private:
    WindowSDL(s32 width, s32 height);
    bool Init(std::string_view window_title);
    void OnResize();
    void HandleEvent(const SDL_Event& event);
    void HandleInputEvent(const SDL_Event& event);
    void RunHotkeys();

    // Read by the presenter's thread.
    std::atomic<s32> width;
    std::atomic<s32> height;
    SDL_Window* window{};
    bool sdl_started{};
    bool gamepads_started{};
    bool audio_started{};
    std::atomic<bool> is_shown{true};
    bool is_open{true};
};

} // namespace Frontend
