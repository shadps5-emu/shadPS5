// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  A null presenter, cut down from shadPS4's vk_presenter.h: the instance, the
//               swapchain and a frame pool, and a thread that clears each frame to black and
//               presents it, at every flip, or at every vblank once the game hasn't flipped for
//               100 ms, or every 200 ms without vblanks. An overlay hook, for ImGui, draws over
//               the frame. No game image, post-processing, FSR or screenshots yet.
//   2026-12-18  ImGui draws as long as it has to, between frames.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Frontend {
class WindowSDL;
}

namespace Vulkan {

class Instance;
class Swapchain;

class Presenter {
public:
    /// Draws over a frame, whose image is a color attachment, and stays one.
    using OverlayHook = std::function<void(vk::CommandBuffer, vk::ImageView, vk::Extent2D)>;

    /// The presenter, presenting at video out's flips, or null if Vulkan can't present to the
    /// window.
    static std::unique_ptr<Presenter> Create(const Frontend::WindowSDL& window);
    ~Presenter();

    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    /// Asks for a frame. Those asked for while one is drawn make one more.
    void RequestFrame();

    /// The frames presented so far.
    u64 FramesPresented() const {
        return frames_presented;
    }

    /// Set before frames are drawn: the hook runs on the presenter's thread.
    void SetOverlay(OverlayHook hook);

    const Instance& GetInstance() const {
        return *instance;
    }

    const Swapchain& GetSwapchain() const {
        return *swapchain;
    }

private:
    static constexpr u32 FramesInFlight = 2;
    // How long without a flip before each vblank makes a frame.
    static constexpr auto FlipTimeout = std::chrono::milliseconds(100);
    // How long without a request before a frame is drawn anyway: video out isn't open.
    static constexpr auto IdleTimeout = std::chrono::milliseconds(200);
    // Between frames while ImGui has to keep drawing.
    static constexpr auto KeepDrawingTimeout = std::chrono::milliseconds(16);

    struct Frame {
        vk::CommandBuffer cmdbuf;
        vk::Fence fence;
    };

    explicit Presenter(const Frontend::WindowSDL& window);
    bool Init();
    void OnVblank(bool flipped);
    void PresentThread(std::stop_token token);
    /// Draws and presents a frame; false if there was nothing to present to.
    bool DrawFrame();

    const Frontend::WindowSDL& window;
    std::unique_ptr<Instance> instance;
    std::unique_ptr<Swapchain> swapchain;
    vk::UniqueCommandPool command_pool;
    std::array<Frame, FramesInFlight> frames{};
    u32 frame_index = 0;
    OverlayHook overlay;
    bool imgui_started = false;

    std::mutex request_mutex;
    std::condition_variable_any request_cond;
    bool frame_requested = false;
    std::chrono::steady_clock::time_point last_flip;
    std::atomic<u64> frames_presented{0};
    std::jthread present_thread;
};

} // namespace Vulkan
