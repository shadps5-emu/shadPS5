// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  A null presenter, cut down from shadPS4's vk_presenter.h: the instance, the
//               swapchain and a frame pool, and a thread that clears each frame to black and
//               presents it, at every flip, or at every vblank once the game hasn't flipped for
//               100 ms, or every 200 ms without vblanks. An overlay hook, for ImGui, draws over
//               the frame. No game image, post-processing, FSR or screenshots yet.
//   2026-12-08  shadPS4's game frames. Each flip of a buffer draws it,
//               through the post-process pass, into a frame on the thread that flips, and the
//               vblank that shows the flip shows that frame, fitted to the window. There's no
//               texture cache yet, so the buffer is read from the game's memory on the CPU and
//               uploaded, and no ImGui, so the frame is blitted into the swapchain's image. A
//               null GPU prepares no frames
//   2026-12-08  shadPS4's ImGui: the presenter starts it with the devtools layer, and each frame
//               draws it, with the game frame in its "Display" window, before the overlay hook.
//               Each game frame has an ImGui texture, read by its shader. Frames come every 16 ms
//               without vblanks while ImGui must keep drawing.
//   2026-12-10  The rasterizer, made with the GPU Create is given, as shadPS4's presenter makes it.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#include "common/types.h"
#include "video_core/renderer_vulkan/host_passes/pp_pass.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Frontend {
class WindowSDL;
}

namespace Libraries::VideoOut {
struct BufferAttribute2;
} // namespace Libraries::VideoOut

namespace AmdGpu {
struct Oberon;
}

namespace Vulkan {

class Instance;
class Rasterizer;
class Swapchain;

/// A game frame, as shadPS4's: the flipped buffer drawn by the post-process pass.
struct Frame {
    u32 width;
    u32 height;
    vk::DeviceMemory memory;
    vk::Image image;
    vk::ImageView image_view;
    vk::Fence present_done;
    u64 ready_tick;
    u8 id{};
    ImTextureID imgui_texture{};
    // Whether the image is in the layout ImGui's shader reads.
    bool shader_read{};

    // Until there's a texture cache: the buffer read from the game's memory, and the image it's
    // copied into, which the post-process pass samples.
    vk::CommandBuffer cmdbuf;
    vk::Buffer upload_buffer;
    vk::DeviceMemory upload_buffer_memory;
    u32* upload_pixels{};
    vk::Image upload_image;
    vk::DeviceMemory upload_image_memory;
    vk::ImageView upload_view;
    u32 upload_width{};
    u32 upload_height{};
    vk::Format upload_format{};
};

class Presenter {
public:
    /// Draws over a frame, whose image is a color attachment, and stays one.
    using OverlayHook = std::function<void(vk::CommandBuffer, vk::ImageView, vk::Extent2D)>;

    /// The presenter, presenting at video out's flips, or null if Vulkan can't present to the
    /// window. With the GPU, its rasterizer gets the GPU's draws, as shadPS4's does.
    static std::unique_ptr<Presenter> Create(const Frontend::WindowSDL& window,
                                             AmdGpu::Oberon* oberon = nullptr);
    ~Presenter();

    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    /// Asks for a frame. Those asked for while one is drawn make one more.
    void RequestFrame();

    /// The frames presented so far.
    u64 FramesPresented() const {
        return frames_presented;
    }

    /// The frames presented so far that showed a game frame.
    u64 GameFramesPresented() const {
        return game_frames_presented;
    }

    /// Set before frames are drawn: the hook runs on the presenter's thread.
    void SetOverlay(OverlayHook hook);

    const Instance& GetInstance() const {
        return *instance;
    }

    const Swapchain& GetSwapchain() const {
        return *swapchain;
    }

    /// The frames made from flipped buffers so far.
    u64 GameFramesPrepared() const {
        return game_frames_prepared;
    }

    /// As shadPS4's: draws the buffer at address into a frame, and returns the frame's tag for
    /// its flip.
    u64 PrepareFrame(const Libraries::VideoOut::BufferAttribute2& attribute, VAddr address);

private:
    static constexpr u32 FramesInFlight = 2;
    // The game frames: the shown one, and the ones prepared for flips that are queued.
    static constexpr u32 NumGameFrames = 4;
    // How long without a flip before each vblank makes a frame.
    static constexpr auto FlipTimeout = std::chrono::milliseconds(100);
    // How long without a request before a frame is drawn anyway: video out isn't open.
    static constexpr auto IdleTimeout = std::chrono::milliseconds(200);
    // The same while ImGui must keep drawing, as when the devtools' menu bar is shown.
    static constexpr auto KeepDrawingTimeout = std::chrono::milliseconds(16);

    // A swapchain frame's command buffer and fence.
    struct SwapFrame {
        vk::CommandBuffer cmdbuf;
        vk::Fence fence;
    };

    explicit Presenter(const Frontend::WindowSDL& window);
    bool Init(AmdGpu::Oberon* oberon);
    void OnVblank(bool flipped, u64 frame_tag);
    /// The flip callback: prepares the frame on the thread that flips.
    u64 OnFlip(VAddr address, const Libraries::VideoOut::BufferAttribute2& attribute);
    Frame* GetRenderFrame();
    void RecreateFrame(Frame* frame, u32 width, u32 height);
    void DestroyFrame(Frame& frame);
    /// Makes the frame's upload fit the buffer; false if it can't.
    bool PrepareUpload(Frame& frame, u32 width, u32 height, vk::Format format);
    void DestroyUpload(Frame& frame);
    /// A memory type with the properties, of those the bits allow, or none.
    std::optional<u32> FindMemoryType(u32 type_bits, vk::MemoryPropertyFlags properties) const;
    void SetExpectedGameSize(s32 width, s32 height);
    void PresentThread(std::stop_token token);
    /// Draws and presents a frame, for a flip or not; false if there was nothing to present to.
    bool DrawFrame(bool flipped);

    const Frontend::WindowSDL& window;
    std::unique_ptr<Instance> instance;
    std::unique_ptr<Swapchain> swapchain;
    HostPasses::PostProcessingPass pp_pass;
    HostPasses::PostProcessingPass::Settings pp_settings{};
    std::array<Frame, NumGameFrames> game_frames{};
    std::vector<Frame*> free_frames;
    // The prepared frames by their flips' tags, the frame shown and its tag.
    std::vector<std::pair<u64, Frame*>> prepared_frames;
    Frame* shown_frame{};
    u64 next_frame_tag{1};
    std::mutex frames_mutex;
    // The present thread resets and submits the frames' fences while a flipping thread waits on
    // them for its game frames.
    std::mutex fence_mutex;
    std::condition_variable free_cv;
    // One frame is prepared at a time, with the game frames' command pool.
    std::mutex prepare_mutex;
    vk::UniqueCommandPool prepare_pool;
    // Signaled with each prepared frame's tick, once the post-process pass has drawn it.
    vk::UniqueSemaphore ready_semaphore;
    u64 ready_tick{0};
    // Both threads submit to the graphics queue.
    std::mutex queue_mutex;
    std::atomic<u64> game_frames_prepared{0};
    std::atomic<float> expected_ratio{1920.0f / 1080.0f};
    std::atomic<u32> expected_frame_width{1920};
    std::atomic<u32> expected_frame_height{1080};
    // Logs an unsupported buffer once.
    u64 unsupported_format{};
    u32 unsupported_tiling{};
    std::unique_ptr<Rasterizer> rasterizer;
    vk::UniqueCommandPool command_pool;
    std::array<SwapFrame, FramesInFlight> frames{};
    u32 frame_index = 0;
    OverlayHook overlay;
    bool imgui_started = false;

    std::mutex request_mutex;
    std::condition_variable_any request_cond;
    bool frame_requested = false;
    bool frame_flipped = false;
    // The flip's frame tag, for the present thread.
    u64 flipped_tag = 0;
    std::chrono::steady_clock::time_point last_flip;
    std::atomic<u64> frames_presented{0};
    std::atomic<u64> game_frames_presented{0};
    std::jthread present_thread;
};

} // namespace Vulkan
