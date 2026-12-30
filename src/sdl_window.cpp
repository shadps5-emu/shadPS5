// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's sdl_window.cpp: the window, its full screen mode, and resize,
//               minimize, expose and quit. No input, icon, ImGui or debug events yet. F11
//               toggles full screen, which shadPS4's input config binds. Errors in starting SDL
//               or making the window are returned instead of stopping.
//   2026-12-08  The window is made a Vulkan window: "flags" isn't an SDL property, so it was made
//               with no graphics flag, which on macOS is an OpenGL window.
//   2026-12-18  Events go to ImGui first, and the window's size too, as in shadPS4. F10 toggles
//               the FPS counter, which shadPS4's input config binds.
//   2026-12-20  The shadPS4 pad input, with its default bindings fixed: keys and
//               SDL gamepads drive the pad, gamepads connect as they're added, and losing the
//               focus lets go of every key. SDL's gamepads are started with the window.
//   2026-12-21  The keyboard and each gamepad have their own bindings and drive their own
//               player. A gamepad comes with SDL's description, which gives it back to its saved
//               user; a button on a gamepad without a user goes to the user picker, not the game.
//               F5 and F4 add and remove a user, as shadPS4's hotkeys.
//   2026-12-21  Keys, mouse buttons, the wheel and gamepads go to the router's bindings engine as
//               they come; the hotkeys are hotkeys.json's, not fixed keys. F3 shows the port
//               overlay.
//   2026-12-29  Post, for the launcher's commands.
//   2026-12-30  The gamepads' touchpads.
//   2026-12-30  On macOS Vulkan is the KosmicKrisp driver next to the executable, as in shadPS4.

#ifdef __APPLE__
#include <array>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif
#include <memory>
#include <string>
#include <utility>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>

#include "common/logging/log.h"
#include "core/devtools/layer.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "input/controller.h"
#include "input/port_config.h"
#include "sdl_window.h"

namespace Frontend {

#ifdef __APPLE__
// macOS has no Vulkan: the build puts the loader and the KosmicKrisp driver next to the executable.
// SDL loads Vulkan as it makes the window, so this comes before. Without them, as with
// ENABLE_SYSTEM_VULKAN, SDL looks for the Mac's own.
static void UseBundledVulkan() {
    std::array<char, 4096> path{};
    u32 size = path.size();
    if (_NSGetExecutablePath(path.data(), &size) != 0) {
        return;
    }
    std::error_code ec;
    const auto dir = std::filesystem::canonical(path.data(), ec).parent_path();
    const auto loader = dir / "libvulkan.dylib";
    const auto driver = dir / "kosmickrisp_mesa_icd.json";
    if (ec || !std::filesystem::exists(loader, ec) || !std::filesystem::exists(driver, ec)) {
        LOG_INFO(Frontend, "No Vulkan driver next to the emulator, using the Mac's own");
        return;
    }
    // Even over a Vulkan SDK's, which has another driver.
    setenv("VK_DRIVER_FILES", driver.c_str(), 1);
    SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, loader.c_str());

    int is_translated = 0;
    std::size_t length = sizeof(is_translated);
    if (sysctlbyname("sysctl.proc_translated", &is_translated, &length, nullptr, 0) != 0 ||
        is_translated == 0) {
        LOG_ERROR(Frontend, "The KosmicKrisp Vulkan driver only supports Macs with Apple Silicon");
    }
}
#endif

std::unique_ptr<WindowSDL> WindowSDL::Create(s32 width, s32 height, std::string_view window_title) {
    std::unique_ptr<WindowSDL> window{new WindowSDL(width, height)};
    if (!window->Init(window_title)) {
        return nullptr;
    }
    return window;
}

WindowSDL::WindowSDL(s32 width_, s32 height_) : width{width_}, height{height_} {}

bool WindowSDL::Init(std::string_view window_title) {
    if (!SDL_SetHint(SDL_HINT_APP_NAME, "shadPS5")) {
        LOG_ERROR(Frontend, "Failed to set SDL window hint: {}", SDL_GetError());
        return false;
    }
#ifdef __APPLE__
    UseBundledVulkan();
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOG_ERROR(Frontend, "Failed to initialize SDL video subsystem: {}", SDL_GetError());
        return false;
    }
    sdl_started = true;
    // Without it the keyboard is the only pad.
    gamepads_started = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!gamepads_started) {
        LOG_ERROR(Frontend, "Failed to initialize SDL gamepad subsystem: {}", SDL_GetError());
    }
    // For libSceAudioOut. Without it the game plays silently.
    audio_started = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!audio_started) {
        LOG_ERROR(Frontend, "Failed to initialize SDL audio subsystem: {}", SDL_GetError());
    }

    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING,
                          std::string(window_title).c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
    // A Vulkan window: SDL loads Vulkan to make it, and without Vulkan there is no window to
    // present to. Without a graphics flag at all, SDL on macOS makes an OpenGL window, and
    // fails where there's no OpenGL (its offscreen driver).
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    // Creating the window directly in fullscreen avoids a visible windowed -> fullscreen
    // transition on startup. SDL sizes the window to the display and keeps the requested
    // width/height as the windowed size to restore when leaving fullscreen.
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN,
                           EmulatorSettings.IsFullScreen());
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (window == nullptr) {
        LOG_ERROR(Frontend, "Failed to create window handle: {}", SDL_GetError());
        return false;
    }

    SDL_SetWindowMinimumSize(window, 640, 360);

    bool error = false;
    const SDL_DisplayID displayIndex = SDL_GetDisplayForWindow(window);
    if (displayIndex == 0) {
        LOG_ERROR(Frontend, "Error getting display index: {}", SDL_GetError());
        error = true;
    }
    const SDL_DisplayMode* displayMode = nullptr;
    if (!error && (displayMode = SDL_GetCurrentDisplayMode(displayIndex)) == nullptr) {
        LOG_ERROR(Frontend, "Error getting display mode: {}", SDL_GetError());
        error = true;
    }
    if (!error) {
        SDL_SetWindowFullscreenMode(
            window, EmulatorSettings.GetFullScreenMode() == "Fullscreen" ? displayMode : NULL);
    }
    SDL_SetWindowFullscreen(window, EmulatorSettings.IsFullScreen());
    SDL_SyncWindow(window);
    // The window geometry is only final once the fullscreen transition has settled; refresh
    // the cached size so the first swapchain uses the real drawable size.
    OnResize();
    LOG_INFO(Frontend, "Window {}x{}, video driver {}", width.load(), height.load(),
             SDL_GetCurrentVideoDriver());
    return true;
}

WindowSDL::~WindowSDL() {
    if (window != nullptr) {
        SDL_DestroyWindow(window);
    }
    if (gamepads_started) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }
    if (audio_started) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    if (sdl_started) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
}

void WindowSDL::WaitEvent() {
    SDL_Event event;
    if (!SDL_WaitEvent(&event)) {
        return;
    }
    if (ImGui::Core::ProcessEvent(&event)) {
        return;
    }
    HandleEvent(event);
}

void WindowSDL::RequestClose() {
    SDL_Event event{};
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event);
}

// In data2 of Post's events, to tell them from any other user event.
static char g_posted_event;

void WindowSDL::Post(std::function<void(WindowSDL&)> func) {
    auto posted = std::make_unique<std::function<void(WindowSDL&)>>(std::move(func));
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.data1 = posted.get();
    event.user.data2 = &g_posted_event;
    // SDL doesn't take it before the window is made.
    if (SDL_PushEvent(&event)) {
        posted.release();
    }
}

void WindowSDL::ToggleFullscreen() {
    const bool full_screen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(window, !full_screen);
}

void WindowSDL::HandleEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_USER && event.user.data2 == &g_posted_event) {
        const std::unique_ptr<std::function<void(WindowSDL&)>> posted{
            static_cast<std::function<void(WindowSDL&)>*>(event.user.data1)};
        (*posted)(*this);
        return;
    }
    HandleInputEvent(event);
    switch (event.type) {
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        OnResize();
        break;
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_EXPOSED:
        is_shown = event.type == SDL_EVENT_WINDOW_EXPOSED;
        OnResize();
        break;
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        is_open = false;
        break;
    default:
        break;
    }
}

// Keys, the mouse's buttons and wheel, and each gamepad's controls go to the router, which runs
// them through the bindings on the player each device belongs to.
void WindowSDL::HandleInputEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (!event.key.repeat) {
            Input::KeyEvent(static_cast<int>(event.key.key), event.type == SDL_EVENT_KEY_DOWN);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        Input::MouseButtonEvent(event.button.button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        Input::MouseWheelEvent(static_cast<int>(event.wheel.x), static_cast<int>(event.wheel.y));
        break;
    case SDL_EVENT_GAMEPAD_ADDED: {
        const int id = static_cast<int>(event.gdevice.which);
        if (SDL_OpenGamepad(event.gdevice.which) == nullptr) {
            LOG_ERROR(Frontend, "Can't open gamepad {}: {}", id, SDL_GetError());
            break;
        }
        LOG_INFO(Frontend, "Gamepad {} connected: {}", id,
                 SDL_GetGamepadNameForID(event.gdevice.which));
        Input::Connect(id, Input::DescribeGamepad(id));
        break;
    }
    case SDL_EVENT_GAMEPAD_REMOVED: {
        const int id = static_cast<int>(event.gdevice.which);
        LOG_INFO(Frontend, "Gamepad {} disconnected", id);
        Input::Disconnect(id);
        if (auto* pad = SDL_GetGamepadFromID(event.gdevice.which); pad != nullptr) {
            SDL_CloseGamepad(pad);
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        // A gamepad without a user is the picker's; the router knows.
        Input::PadButton(static_cast<int>(event.gbutton.which), event.gbutton.button,
                         event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        Input::PadAxis(static_cast<int>(event.gaxis.which), event.gaxis.axis, event.gaxis.value);
        break;
    case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
        Input::PadTouch(static_cast<int>(event.gtouchpad.which), event.gtouchpad.touchpad,
                        event.gtouchpad.finger, event.type != SDL_EVENT_GAMEPAD_TOUCHPAD_UP,
                        event.gtouchpad.x, event.gtouchpad.y);
        return;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        // A key or button whose release the window won't see would stay down.
        Input::ReleaseAll();
        break;
    default:
        return;
    }
    RunHotkeys();
}

// The hotkeys hotkeys.json binds, as their keys come down.
void WindowSDL::RunHotkeys() {
    for (const auto& hotkey : Input::TakeHotkeys()) {
        if (hotkey == "hotkey_fullscreen") {
            ToggleFullscreen();
        } else if (hotkey == "hotkey_show_fps") {
            // Ctrl with it is the devtools' own.
            if ((SDL_GetModState() & SDL_KMOD_CTRL) == 0) {
                Overlay::ToggleSimpleFps();
            }
        } else if (hotkey == "hotkey_add_virtual_user") {
            Input::AddUser();
        } else if (hotkey == "hotkey_remove_virtual_user") {
            Input::RemoveUser();
        } else if (hotkey == "hotkey_port_config") {
            Input::PortConfig::Toggle();
        } else if (hotkey == "hotkey_quit") {
            is_open = false;
        } else {
            LOG_WARNING(Frontend, "Nothing to do for the hotkey {}", hotkey);
        }
    }
}

void WindowSDL::OnResize() {
    int w = 0;
    int h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    ImGui::Core::OnResize();
}

} // namespace Frontend
