// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_video.h>

#include "common/logging/log.h"
#include "core/debug_state.h"
#include "core/devtools/widget/frame_graph.h"
#include "core/devtools/widget/shader_list.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/videoout/video_out.h"
#include "imgui_text.h"
#include "sdl_window.h"
#include "shader_recompiler/frontend/instruction_text.h"
#include "video_core/display_buffer.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "vulkan_window.h"

using namespace std::chrono_literals;
using Libraries::Kernel::ProsperoKernelEqueue;
using Libraries::Kernel::ProsperoKernelEvent;

namespace {

// Waits up to a second for pred.
template <typename Pred>
bool WaitFor(Pred pred) {
    const auto until = std::chrono::steady_clock::now() + 1s;
    while (!pred()) {
        if (std::chrono::steady_clock::now() > until) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// Video out's functions are sysv: called from sysv helpers, as MinGW's GCC fails otherwise.
s32 PS5_SYSV_ABI OpenMainPort() {
    return Libraries::VideoOut::sceVideoOutOpen(255, Libraries::VideoOut::BusTypeMain, 0, nullptr);
}

s32 PS5_SYSV_ABI FlipBlack(s32 handle) {
    return Libraries::VideoOut::sceVideoOutSubmitFlip(handle, Libraries::VideoOut::BufferIndexBlack,
                                                      Libraries::VideoOut::FlipModeVsync, 0);
}

ProsperoKernelEqueue PS5_SYSV_ABI FlipQueue(s32 handle) {
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(Libraries::Kernel::sceKernelCreateEqueue(&eq, "flips"), 0);
    EXPECT_EQ(Libraries::VideoOut::sceVideoOutAddFlipEvent(eq, handle, nullptr), 0);
    return eq;
}

s32 PS5_SYSV_ABI DeleteQueue(ProsperoKernelEqueue eq) {
    return Libraries::Kernel::sceKernelDeleteEqueue(eq);
}

s32 PS5_SYSV_ABI WaitForFlip(ProsperoKernelEqueue eq) {
    ProsperoKernelEvent ev{};
    int out = 0;
    Libraries::Kernel::ProsperoKernelUseconds timeout = 1'000'000;
    return Libraries::Kernel::sceKernelWaitEqueue(eq, &ev, 1, &out, &timeout);
}

// Handles every event SDL has queued.
void HandleEvents(Frontend::WindowSDL& window) {
    SDL_PumpEvents();
    while (SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0) {
        window.WaitEvent();
    }
}

// Sends an event as SDL would, and handles it, after the events before it.
void Send(Frontend::WindowSDL& window, SDL_Event event) {
    event.window.windowID = SDL_GetWindowID(window.GetSDLWindow());
    ASSERT_TRUE(SDL_PushEvent(&event));
    HandleEvents(window);
}

SDL_Event Event(u32 type) {
    SDL_Event event{};
    event.type = type;
    return event;
}

// SDL's offscreen video driver, presenting through a Vulkan device that can present without
// a display (lavapipe, say); the tests are skipped without one.
class PresenterTest : public ::testing::Test {
protected:
    void SetUp() override {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        if (!CanMakeVulkanWindows()) {
            GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
        }
        window = Frontend::WindowSDL::Create(640, 360, "shadPS5 test");
        ASSERT_NE(window, nullptr) << "SDL's offscreen driver makes a window";
        presenter = Vulkan::Presenter::Create(*window);
        if (presenter == nullptr) {
            GTEST_SKIP() << "no Vulkan device presents to SDL's offscreen windows";
        }
    }

    void TearDown() override {
        presenter.reset();
        window.reset();
        Libraries::VideoOut::Reset();
        Libraries::Kernel::ResetEqueues();
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    }

    u64 Frames() const {
        return presenter->FramesPresented();
    }

    // Runs inspect on the presenter's thread at the next frame, once ImGui has drawn it.
    template <typename Inspect>
    void AfterFrame(Inspect inspect) {
        auto done = std::make_shared<std::atomic<bool>>(false);
        presenter->SetOverlay([done, inspect](vk::CommandBuffer, vk::ImageView, vk::Extent2D) {
            if (!*done) {
                inspect();
                *done = true;
            }
        });
        presenter->RequestFrame();
        EXPECT_TRUE(WaitFor([&] { return done->load(); }));
        presenter->SetOverlay(nullptr);
    }

    // How many frames are presented meanwhile.
    u64 FramesDuring(std::chrono::milliseconds time) const {
        const u64 before = Frames();
        std::this_thread::sleep_for(time);
        return Frames() - before;
    }

    std::unique_ptr<Frontend::WindowSDL> window;
    std::unique_ptr<Vulkan::Presenter> presenter;
};

} // namespace

TEST(WindowTest, NoVideoDriverNoWindow) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "no such driver");
    EXPECT_EQ(Frontend::WindowSDL::Create(640, 360, "shadPS5 test"), nullptr);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
}

TEST(WindowTest, Events) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!CanMakeVulkanWindows()) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
    }
    auto window = Frontend::WindowSDL::Create(800, 450, "shadPS5 test");
    ASSERT_NE(window, nullptr);
    EXPECT_EQ(window->GetWidth(), 800);
    EXPECT_EQ(window->GetHeight(), 450);
    EXPECT_TRUE(window->IsOpen());
    EXPECT_TRUE(window->IsShown());
    EXPECT_STREQ(SDL_GetWindowTitle(window->GetSDLWindow()), "shadPS5 test");

    // Its size follows the window's.
    SDL_SetWindowSize(window->GetSDLWindow(), 1024, 576);
    for (int i = 0; i < 10 && window->GetWidth() != 1024; i++) {
        Send(*window, Event(SDL_EVENT_USER));
    }
    EXPECT_EQ(window->GetWidth(), 1024);
    EXPECT_EQ(window->GetHeight(), 576);

    // Hidden while minimized, until shown again.
    Send(*window, Event(SDL_EVENT_WINDOW_MINIMIZED));
    EXPECT_FALSE(window->IsShown());
    Send(*window, Event(SDL_EVENT_WINDOW_EXPOSED));
    EXPECT_TRUE(window->IsShown());

    // F11 toggles full screen.
    SDL_Event f11 = Event(SDL_EVENT_KEY_DOWN);
    f11.key.key = SDLK_F11;
    Send(*window, f11);
    SDL_SyncWindow(window->GetSDLWindow());
    EXPECT_NE(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u);
    f11.key.repeat = true;
    Send(*window, f11);
    SDL_SyncWindow(window->GetSDLWindow());
    EXPECT_NE(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u)
        << "a held key";
    f11.key.repeat = false;
    Send(*window, f11);
    SDL_SyncWindow(window->GetSDLWindow());
    EXPECT_EQ(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u);

    // Closing.
    Send(*window, Event(SDL_EVENT_WINDOW_CLOSE_REQUESTED));
    EXPECT_FALSE(window->IsOpen());
    window.reset();

    window = Frontend::WindowSDL::Create(640, 360, "shadPS5 test");
    ASSERT_NE(window, nullptr);
    std::thread closer([&] { window->RequestClose(); });
    closer.join();
    HandleEvents(*window);
    EXPECT_FALSE(window->IsOpen()) << "closed from another thread";
    window.reset();
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
}

TEST_F(PresenterTest, Device) {
    const auto& instance = presenter->GetInstance();
    EXPECT_GE(instance.ApiVersion(), VK_API_VERSION_1_3);
    EXPECT_FALSE(instance.GetModelName().empty());
    EXPECT_TRUE(instance.GetDevice());
    const auto& swapchain = presenter->GetSwapchain();
    EXPECT_EQ(swapchain.GetWidth(), 640u);
    EXPECT_EQ(swapchain.GetHeight(), 360u);
    EXPECT_GE(swapchain.GetImageCount(), 2u);
}

TEST_F(PresenterTest, NoDeviceNoPresenter) {
    presenter.reset();
    const s32 saved = EmulatorSettings.GetGpuId();
    EmulatorSettings.SetGpuId(1000);
    EXPECT_EQ(Vulkan::Presenter::Create(*window), nullptr) << "a device that isn't there";
    EmulatorSettings.SetGpuId(saved);
}

TEST_F(PresenterTest, FramesWithoutVideoOut) {
    // Every 200 ms, as nothing asks for them.
    ASSERT_TRUE(WaitFor([&] { return Frames() >= 1; }));
    const u64 idle = FramesDuring(1000ms);
    EXPECT_GE(idle, 3u);
    EXPECT_LE(idle, 7u);

    // One asked for comes at once.
    const u64 before = Frames();
    presenter->RequestFrame();
    EXPECT_TRUE(WaitFor([&] { return Frames() > before; }));
    EXPECT_LT(FramesDuring(0ms), 2u);
}

namespace {

u64 FramesDuring(const Vulkan::Presenter& presenter, std::chrono::milliseconds time) {
    const u64 before = presenter.FramesPresented();
    std::this_thread::sleep_for(time);
    return presenter.FramesPresented() - before;
}

// Sysv, as MinGW's GCC fails on its calls otherwise.
void PS5_SYSV_ABI FramesAtFlipsAndVblanks(const Vulkan::Presenter& presenter) {
    const auto frames = [&] { return presenter.FramesPresented(); };
    const s32 handle = OpenMainPort();
    EXPECT_EQ(handle, 1);
    if (handle != 1) {
        return;
    }

    // No flips for 100 ms: a frame each vblank.
    std::this_thread::sleep_for(150ms);
    const u64 vblanks = FramesDuring(presenter, 500ms);
    EXPECT_GE(vblanks, 20u);
    EXPECT_LE(vblanks, 32u);

    // After a flip, its frame alone until 100 ms have passed.
    const auto eq = FlipQueue(handle);
    const u64 before = frames();
    EXPECT_EQ(FlipBlack(handle), 0);
    EXPECT_EQ(WaitForFlip(eq), 0);
    EXPECT_TRUE(WaitFor([&] { return frames() > before; }));
    const u64 after_flip = FramesDuring(presenter, 60ms);
    EXPECT_LE(after_flip, 1u) << "the vblanks since the flip";
    std::this_thread::sleep_for(100ms);
    EXPECT_GE(FramesDuring(presenter, 200ms), 8u) << "the vblanks again";

    // A frame per flip.
    u64 flips = 0;
    const u64 start = frames();
    for (int i = 0; i < 20; i++) {
        EXPECT_EQ(FlipBlack(handle), 0);
        EXPECT_EQ(WaitForFlip(eq), 0);
        flips++;
    }
    EXPECT_TRUE(WaitFor([&] { return frames() - start >= flips - 2; }));
    EXPECT_LE(frames() - start, flips + 2);
    EXPECT_EQ(DeleteQueue(eq), 0);
}

// The main port opened, or a black flip on it: the result.
s32 PS5_SYSV_ABI OpenPortOrFlip(bool flip) {
    return flip ? FlipBlack(1) : OpenMainPort();
}

[[gnu::noinline]] s32 CallSysv(s32(PS5_SYSV_ABI* fn)(bool), bool arg) {
    return fn(arg);
}

// Calls a sysv function from a small host one, which MinGW's GCC compiles: it fails on such
// calls in a test's body.
[[gnu::noinline]] void CallSysv(void(PS5_SYSV_ABI* fn)(const Vulkan::Presenter&),
                                const Vulkan::Presenter& presenter) {
    fn(presenter);
}

} // namespace

TEST_F(PresenterTest, FramesAtFlipsAndVblanks) {
    CallSysv(FramesAtFlipsAndVblanks, *presenter);
}

TEST_F(PresenterTest, OverlayDrawsOnEachFrame) {
    std::atomic<u32> calls{0};
    std::atomic<u32> width{0};
    std::atomic<u32> height{0};
    std::atomic<bool> view{false};
    presenter->SetOverlay(
        [&](vk::CommandBuffer cmdbuf, vk::ImageView image_view, vk::Extent2D extent) {
            view = cmdbuf && image_view;
            width = extent.width;
            height = extent.height;
            calls++;
        });
    presenter->RequestFrame();
    ASSERT_TRUE(WaitFor([&] { return calls >= 1; }));
    EXPECT_TRUE(view);
    EXPECT_EQ(width, 640u);
    EXPECT_EQ(height, 360u);
    presenter->SetOverlay(nullptr);
    const u32 before = calls;
    const u64 frames = Frames();
    presenter->RequestFrame();
    ASSERT_TRUE(WaitFor([&] { return Frames() > frames; }));
    EXPECT_EQ(calls, before) << "taken away";
}

TEST_F(PresenterTest, FollowsTheWindow) {
    // A new size: the swapchain is made again.
    SDL_SetWindowSize(window->GetSDLWindow(), 800, 450);
    for (int i = 0; i < 10 && window->GetWidth() != 800; i++) {
        Send(*window, Event(SDL_EVENT_USER));
    }
    ASSERT_EQ(window->GetWidth(), 800);
    u64 before = Frames();
    presenter->RequestFrame();
    ASSERT_TRUE(WaitFor([&] { return Frames() > before; }));
    EXPECT_EQ(presenter->GetSwapchain().GetWidth(), 800u);
    EXPECT_EQ(presenter->GetSwapchain().GetHeight(), 450u);

    // Nothing while minimized.
    Send(*window, Event(SDL_EVENT_WINDOW_MINIMIZED));
    std::this_thread::sleep_for(50ms);
    before = Frames();
    presenter->RequestFrame();
    EXPECT_EQ(FramesDuring(450ms), 0u);
    EXPECT_EQ(Frames(), before);
    Send(*window, Event(SDL_EVENT_WINDOW_EXPOSED));
    presenter->RequestFrame();
    EXPECT_TRUE(WaitFor([&] { return Frames() > before; }));
}

TEST_F(PresenterTest, StopsFramesWhenGone) {
    ASSERT_EQ(CallSysv(OpenPortOrFlip, false), 1);
    ASSERT_TRUE(WaitFor([&] { return Frames() >= 1; }));
    presenter.reset();
    // The vblanks go on, without it.
    std::this_thread::sleep_for(100ms);
    ASSERT_EQ(CallSysv(OpenPortOrFlip, true), 0);
    std::this_thread::sleep_for(50ms);
    // Another can be made after it.
    presenter = Vulkan::Presenter::Create(*window);
    ASSERT_NE(presenter, nullptr);
    EXPECT_TRUE(WaitFor([&] { return Frames() >= 1; }));
}

TEST(VideoOutTest, SettingTheFlipCallbackWaitsForItsCalls) {
    ASSERT_EQ(CallSysv(OpenPortOrFlip, false), 1);
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    Libraries::VideoOut::SetFlipCallback(
        [&](VAddr address, const Libraries::VideoOut::BufferAttribute2&) -> u64 {
            EXPECT_EQ(address, 0u) << "a black flip";
            started = true;
            std::this_thread::sleep_for(200ms);
            finished = true;
            return 1;
        });
    std::thread flipper([] { EXPECT_EQ(CallSysv(OpenPortOrFlip, true), 0); });
    EXPECT_TRUE(WaitFor([&] { return started.load(); }));
    Libraries::VideoOut::SetFlipCallback(nullptr);
    EXPECT_TRUE(finished);
    flipper.join();
    Libraries::VideoOut::Reset();
}

namespace {

// A pair of tiled 1920 by 1080 display buffers of 8_8_8_8 sRGB in memory, as buffers 0 and 1.
s32 PS5_SYSV_ABI RegisterBuffers(s32 handle, u32* memory, size_t size) {
    Libraries::VideoOut::BufferAttribute2 attribute{};
    Libraries::VideoOut::sceVideoOutSetBufferAttribute2(&attribute, 0x8000000022000000ULL,
                                                        Libraries::VideoOut::TilingModeTile, 1920,
                                                        1080, 0, 0, 0);
    const Libraries::VideoOut::Buffers buffers[2] = {{memory, nullptr, {}},
                                                     {memory + size / 2, nullptr, {}}};
    return Libraries::VideoOut::sceVideoOutRegisterBuffers2(handle, 0, 0, buffers, 2, &attribute, 0,
                                                            nullptr);
}

// The flips still queued.
s32 PS5_SYSV_ABI FlipsPending(s32 handle) {
    Libraries::VideoOut::FlipStatus status{};
    EXPECT_EQ(Libraries::VideoOut::sceVideoOutGetFlipStatus(handle, &status), 0);
    return status.flip_pending_num;
}

s32 PS5_SYSV_ABI Flip(s32 handle, s32 index) {
    return Libraries::VideoOut::sceVideoOutSubmitFlip(handle, index,
                                                      Libraries::VideoOut::FlipModeVsync, 0);
}

[[gnu::noinline]] s32 CallSysv(s32(PS5_SYSV_ABI* fn)(s32, s32), s32 a, s32 b) {
    return fn(a, b);
}

[[gnu::noinline]] s32 CallSysv(s32(PS5_SYSV_ABI* fn)(s32, u32*, size_t), s32 a, u32* b, size_t c) {
    return fn(a, b, c);
}

[[gnu::noinline]] s32 CallSysv(s32(PS5_SYSV_ABI* fn)(s32), s32 a) {
    return fn(a);
}

[[gnu::noinline]] ProsperoKernelEqueue CallSysv(ProsperoKernelEqueue(PS5_SYSV_ABI* fn)(s32),
                                                s32 a) {
    return fn(a);
}

[[gnu::noinline]] s32 CallSysv(s32(PS5_SYSV_ABI* fn)(ProsperoKernelEqueue),
                               ProsperoKernelEqueue eq) {
    return fn(eq);
}

} // namespace

TEST_F(PresenterTest, FlipsShowTheGamesFrames) {
    const s32 handle = CallSysv(OpenPortOrFlip, false);
    ASSERT_EQ(handle, 1);
    std::vector<u32> memory(2 * 15 * 9 * 128 * 128, 0xFF0080FFu);
    ASSERT_EQ(CallSysv(RegisterBuffers, handle, memory.data(), memory.size()), 0);
    const auto eq = CallSysv(FlipQueue, handle);
    EXPECT_EQ(presenter->GameFramesPrepared(), 0u);
    const u32 flips_counted = DebugState.GetFrameNum();
    EXPECT_EQ(CallSysv(Flip, handle, 1), 0);
    EXPECT_EQ(CallSysv(WaitForFlip, eq), 0);
    EXPECT_TRUE(WaitFor([&] { return DebugState.GetFrameNum() > flips_counted; }))
        << "the devtools count the flip";
    EXPECT_EQ(presenter->GameFramesPrepared(), 1u) << "prepared before the flip was queued";
    EXPECT_TRUE(WaitFor([&] { return presenter->GameFramesPresented() >= 1; }));

    // Flips faster than the frames are shown reuse the frames that are free.
    for (int i = 0; i < 12; i++) {
        EXPECT_EQ(CallSysv(Flip, handle, i % 2), 0);
    }
    EXPECT_TRUE(WaitFor([&] { return CallSysv(FlipsPending, handle) == 0; }));
    EXPECT_EQ(presenter->GameFramesPrepared(), 13u);

    EXPECT_EQ(CallSysv(FlipBlack, handle), 0);
    EXPECT_EQ(CallSysv(WaitForFlip, eq), 0);
    EXPECT_EQ(presenter->GameFramesPrepared(), 13u) << "no frame for a black flip";
    std::this_thread::sleep_for(50ms);
    const u64 shown = presenter->GameFramesPresented();
    const u64 frames = Frames();
    EXPECT_TRUE(WaitFor([&] { return Frames() > frames + 3; }));
    EXPECT_EQ(presenter->GameFramesPresented(), shown) << "black";
    EXPECT_EQ(CallSysv(DeleteQueue, eq), 0);
}

namespace {

// The window's pixels, read back after each frame through the overlay hook.
class Readback {
public:
    Readback(const Vulkan::Presenter& presenter_, u32 width_, u32 height_)
        : presenter{presenter_}, width{width_}, height{height_} {
        const vk::Device device = presenter.GetInstance().GetDevice();
        buffer = device
                     .createBuffer(vk::BufferCreateInfo{
                         .size = Size(),
                         .usage = vk::BufferUsageFlagBits::eTransferDst,
                     })
                     .value;
        const auto needs = device.getBufferMemoryRequirements(buffer);
        const auto properties = presenter.GetInstance().GetPhysicalDevice().getMemoryProperties();
        u32 type = 0;
        while (!(needs.memoryTypeBits & (1u << type)) ||
               !(properties.memoryTypes[type].propertyFlags &
                 vk::MemoryPropertyFlagBits::eHostVisible) ||
               !(properties.memoryTypes[type].propertyFlags &
                 vk::MemoryPropertyFlagBits::eHostCoherent)) {
            type++;
        }
        memory = device
                     .allocateMemory(vk::MemoryAllocateInfo{
                         .allocationSize = needs.size,
                         .memoryTypeIndex = type,
                     })
                     .value;
        EXPECT_EQ(device.bindBufferMemory(buffer, memory, 0), vk::Result::eSuccess);
        void* mapped = nullptr;
        EXPECT_EQ(device.mapMemory(memory, 0, Size(), {}, &mapped), vk::Result::eSuccess);
        pixels = static_cast<const u32*>(mapped);
    }

    // Once the frames that copied into it are done: the present thread still uses the queue.
    ~Readback() {
        const vk::Device device = presenter.GetInstance().GetDevice();
        device.unmapMemory(memory);
        device.destroyBuffer(buffer);
        device.freeMemory(memory);
    }

    // Copies the frame's image, a color attachment, into the buffer, and leaves it one.
    void Record(vk::CommandBuffer cmdbuf) {
        const vk::Image image = presenter.GetSwapchain().Image();
        const vk::ImageSubresourceRange range = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .levelCount = 1,
            .layerCount = 1,
        };
        const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to) {
            const vk::ImageMemoryBarrier2 b = {
                .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .dstAccessMask =
                    vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
                .oldLayout = from,
                .newLayout = to,
                .image = image,
                .subresourceRange = range,
            };
            cmdbuf.pipelineBarrier2(vk::DependencyInfo{
                .imageMemoryBarrierCount = 1,
                .pImageMemoryBarriers = &b,
            });
        };
        barrier(vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eTransferSrcOptimal);
        cmdbuf.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, buffer,
                                 vk::BufferImageCopy{
                                     .imageSubresource =
                                         {
                                             .aspectMask = vk::ImageAspectFlagBits::eColor,
                                             .layerCount = 1,
                                         },
                                     .imageExtent = {width, height, 1},
                                 });
        barrier(vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::eColorAttachmentOptimal);
    }

    // A pixel as R, G, B, whatever order the swapchain has them in.
    std::array<u32, 3> Rgb(u32 x, u32 y) const {
        const u32 pixel = pixels[y * width + x];
        const std::array<u32, 3> as_is = {pixel & 0xFF, (pixel >> 8) & 0xFF, (pixel >> 16) & 0xFF};
        if (presenter.GetSwapchain().GetSurfaceFormat().format == vk::Format::eB8G8R8A8Unorm) {
            return {as_is[2], as_is[1], as_is[0]};
        }
        return as_is;
    }

private:
    vk::DeviceSize Size() const {
        return static_cast<vk::DeviceSize>(width) * height * sizeof(u32);
    }

    const Vulkan::Presenter& presenter;
    u32 width;
    u32 height;
    vk::Buffer buffer;
    vk::DeviceMemory memory;
    const u32* pixels = nullptr;
};

// The SharpEmu demo's tiled offset of a pixel of a 1920 by 1080 buffer.
u32 DemoOffset(u32 x, u32 y) {
    const auto bit = [](u32 v, u32 n) { return (v >> n) & 1u; };
    const u32 tx = x % 512;
    const u32 ty = y % 128;
    const u32 in_tile = bit(tx, 0) | bit(tx, 1) << 1 | bit(ty, 0) << 2 | bit(ty, 1) << 3 |
                        bit(ty, 2) << 4 | bit(tx, 2) << 5 | (bit(tx, 3) ^ bit(ty, 3)) << 6 |
                        (bit(tx, 4) ^ bit(ty, 4)) << 7 | (bit(tx, 6) ^ bit(ty, 5)) << 8 |
                        (bit(tx, 5) ^ bit(ty, 6)) << 9 | bit(ty, 3) << 10 | bit(tx, 4) << 11 |
                        bit(ty, 6) << 12 | bit(tx, 6) << 13 | bit(tx, 7) << 14 | bit(tx, 8) << 15;
    return (y / 128) * (128 * 1920) + (x / 512) * (512 * 128) + in_tile;
}

} // namespace

// What the window shows: the flipped buffer, detiled, fitted and with its sRGB values kept.
TEST_F(PresenterTest, FlipsShowTheBuffersPixels) {
    const s32 handle = CallSysv(OpenPortOrFlip, false);
    ASSERT_EQ(handle, 1);
    // The left half red, the right half a mid grey, as R, G, B, A bytes.
    std::vector<u32> memory(2 * 15 * 9 * 128 * 128, 0);
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            memory[DemoOffset(x, y)] = x < 960 ? 0xFF0000FFu : 0xFF808080u;
        }
    }
    ASSERT_EQ(CallSysv(RegisterBuffers, handle, memory.data(), memory.size()), 0);
    const auto eq = CallSysv(FlipQueue, handle);
    // The window is 640 by 360: 16:9, as the buffer.
    Readback readback{*presenter, 640, 360};
    std::atomic<u64> read_frames{0};
    presenter->SetOverlay([&](vk::CommandBuffer cmdbuf, vk::ImageView, vk::Extent2D extent) {
        if (extent.width == 640 && extent.height == 360) {
            readback.Record(cmdbuf);
            read_frames++;
        }
    });
    EXPECT_EQ(CallSysv(Flip, handle, 0), 0);
    EXPECT_EQ(CallSysv(WaitForFlip, eq), 0);
    const u64 shown = presenter->GameFramesPresented();
    ASSERT_TRUE(WaitFor([&] { return presenter->GameFramesPresented() >= shown + 2; }));
    const u64 after = read_frames;
    ASSERT_TRUE(WaitFor([&] { return read_frames > after; }));
    presenter->SetOverlay(nullptr);
    // Each frame waits for the one drawn two frames before it: those that copied are done.
    const u64 frames = Frames();
    ASSERT_TRUE(WaitFor([&] { return Frames() >= frames + 3; }));

    for (const u32 y : {5u, 180u, 354u}) {
        for (const u32 x : {5u, 160u, 310u}) {
            EXPECT_EQ(readback.Rgb(x, y), (std::array<u32, 3>{255, 0, 0})) << x << ", " << y;
        }
        for (const u32 x : {330u, 480u, 634u}) {
            const auto rgb = readback.Rgb(x, y);
            for (const u32 channel : rgb) {
                EXPECT_NEAR(channel, 0x80u, 2u) << x << ", " << y << ": sRGB kept";
            }
        }
    }
    EXPECT_EQ(CallSysv(DeleteQueue, eq), 0);
}

// A buffer it can't read gives its frame back: there are only four.
TEST_F(PresenterTest, UnreadableBuffersFreeTheirFrames) {
    std::vector<u32> pixels(64 * 64, 0xFF0000FFu);
    Libraries::VideoOut::BufferAttribute2 attribute{};
    attribute.tiling_mode = Libraries::VideoOut::TilingModeLinear;
    attribute.pixel_format = 0x8000000022000000ULL;
    attribute.width = 64;
    attribute.height = 64;
    attribute.pitch_in_pixel = 32; // under the width
    const auto address = reinterpret_cast<VAddr>(pixels.data());
    auto prepared = std::async(std::launch::async, [&] {
        for (int i = 0; i < 8; i++) {
            presenter->PrepareFrame(attribute, address);
        }
        attribute.pitch_in_pixel = 64;
        presenter->PrepareFrame(attribute, address);
    });
    ASSERT_EQ(prepared.wait_for(5s), std::future_status::ready) << "a frame was kept";
    EXPECT_EQ(presenter->GameFramesPrepared(), 1u);
}

TEST_F(PresenterTest, NullGpuNotice) {
    const auto display_vertices = [&] {
        int vertices = -1;
        AfterFrame([&] {
            if (const ImGuiWindow* display = ImGui::FindWindowByName("Display##game_display")) {
                vertices = display->DrawList->VtxBuffer.Size;
            }
        });
        return vertices;
    };
    // Off by default, so turned on for the notice, and put back after.
    const bool null_gpu = EmulatorSettings.IsNullGPU();
    EmulatorSettings.SetNullGPU(true);
    const int with_notice = display_vertices();
    EmulatorSettings.SetNullGPU(false);
    const int without = display_vertices();
    EmulatorSettings.SetNullGPU(null_gpu);
    EXPECT_GE(without, 0);
    EXPECT_GT(with_notice, without + 100) << "its letters";
}

// --- Display buffers, read on the CPU ----------------------------------------------

namespace {

u32 DemoTileOffset(u32 x, u32 y) {
    const auto bit = [](u32 v, u32 n) { return (v >> n) & 1u; };
    return bit(x, 0) | bit(x, 1) << 1 | bit(y, 0) << 2 | bit(y, 1) << 3 | bit(y, 2) << 4 |
           bit(x, 2) << 5 | (bit(x, 3) ^ bit(y, 3)) << 6 | (bit(x, 4) ^ bit(y, 4)) << 7 |
           (bit(x, 6) ^ bit(y, 5)) << 8 | (bit(x, 5) ^ bit(y, 6)) << 9 | bit(y, 3) << 10 |
           bit(x, 4) << 11 | bit(y, 6) << 12 | bit(x, 6) << 13 | bit(x, 7) << 14 | bit(x, 8) << 15;
}

u32 Pixel(u32 x, u32 y) {
    return x | (y << 16);
}

} // namespace

TEST(DisplayBufferTest, Formats) {
    using VideoCore::DisplayFormat;
    using VideoCore::GetDisplayFormat;
    EXPECT_EQ(GetDisplayFormat(0x8000000022000000ULL), DisplayFormat::R8G8B8A8);
    EXPECT_EQ(GetDisplayFormat(0x8000000000000000ULL), DisplayFormat::B8G8R8A8);
    EXPECT_EQ(GetDisplayFormat(0x8100000022000000ULL), DisplayFormat::A2B10G10R10);
    EXPECT_EQ(GetDisplayFormat(0x8100000600000000ULL), DisplayFormat::A2R10G10B10);
    EXPECT_EQ(GetDisplayFormat(0xc001000622000000ULL), DisplayFormat::Unsupported) << "64 bits";
}

TEST(DisplayBufferTest, RenderTargetBlocks) {
    // Each pixel of a block has its own element.
    std::vector<bool> seen(128 * 128);
    for (u32 y = 0; y < 128; y++) {
        for (u32 x = 0; x < 128; x++) {
            const u32 element = VideoCore::RenderTargetElement(x, y);
            ASSERT_LT(element, seen.size());
            EXPECT_FALSE(seen[element]) << x << ", " << y;
            seen[element] = true;
            EXPECT_EQ(element, DemoTileOffset(x, y)) << x << ", " << y;
        }
    }
}

TEST(DisplayBufferTest, ReadsTheDemosTiledBuffer) {
    // 15 blocks a row, 9 rows of them.
    std::vector<u32> tiled(15 * 9 * 128 * 128, 0xDEADBEEF);
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            tiled[DemoOffset(x, y)] = Pixel(x, y);
        }
    }
    const VideoCore::DisplayBuffer buffer{
        tiled.data(), 0x8000000022000000ULL, Libraries::VideoOut::TilingModeTile, 1920, 1080, 1920};
    std::vector<u32> linear(1920 * 1080);
    ASSERT_TRUE(VideoCore::ReadDisplayBuffer(buffer, linear));
    u32 wrong = 0;
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            wrong += linear[y * 1920 + x] != Pixel(x, y) ? 1 : 0;
        }
    }
    EXPECT_EQ(wrong, 0u);
}

TEST(DisplayBufferTest, TiledRowsRoundUpToWholeBlocks) {
    // 200 pixels: two blocks a row, the second only partly used.
    const u32 blocks_per_row = 2;
    std::vector<u32> tiled(blocks_per_row * 2 * 128 * 128, 0xDEADBEEF);
    for (u32 y = 0; y < 130; y++) {
        for (u32 x = 0; x < 200; x++) {
            tiled[(y / 128) * blocks_per_row * 128 * 128 + (x / 128) * 128 * 128 +
                  VideoCore::RenderTargetElement(x, y)] = Pixel(x, y);
        }
    }
    const VideoCore::DisplayBuffer buffer{
        tiled.data(), 0x8000000022000000ULL, Libraries::VideoOut::TilingModeTile, 200, 130, 200};
    std::vector<u32> linear(200 * 130);
    ASSERT_TRUE(VideoCore::ReadDisplayBuffer(buffer, linear));
    EXPECT_EQ(linear[129 * 200 + 5], Pixel(5, 129));
    EXPECT_EQ(linear[129 * 200 + 199], Pixel(199, 129));
}

TEST(DisplayBufferTest, ReadsLinearBuffersWithAPitch) {
    std::vector<u32> rows(4 * 3, 0xDEADBEEF);
    for (u32 y = 0; y < 3; y++) {
        for (u32 x = 0; x < 2; x++) {
            rows[y * 4 + x] = Pixel(x, y);
        }
    }
    const VideoCore::DisplayBuffer buffer{
        rows.data(), 0x8000000000000000ULL, Libraries::VideoOut::TilingModeLinear, 2, 3, 4};
    std::vector<u32> linear(6);
    ASSERT_TRUE(VideoCore::ReadDisplayBuffer(buffer, linear));
    EXPECT_EQ(linear, (std::vector<u32>{Pixel(0, 0), Pixel(1, 0), Pixel(0, 1), Pixel(1, 1),
                                        Pixel(0, 2), Pixel(1, 2)}));
}

TEST(DisplayBufferTest, WhatItCantRead) {
    std::vector<u32> pixels(4);
    std::vector<u32> out(4);
    VideoCore::DisplayBuffer buffer{
        pixels.data(), 0xc001000622000000ULL, Libraries::VideoOut::TilingModeLinear, 2, 2, 2};
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out)) << "64 bits";
    buffer.pixel_format = 0x8000000022000000ULL;
    buffer.tiling_mode = 4;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out)) << "tiling mode";
    buffer.tiling_mode = Libraries::VideoOut::TilingModeLinear;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, std::span<u32>{out}.first(3))) << "too small";
    buffer.pitch = 1;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out)) << "pitch under the width";
    buffer.pitch = 2;
    buffer.data = nullptr;
    EXPECT_FALSE(VideoCore::ReadDisplayBuffer(buffer, out));
}

TEST(FrameGraphTest, DrawCalls) {
    // 18 draws a frame for long enough, as Dreaming Sarah's title.
    for (int frame = 0; frame < 300; ++frame) {
        for (int draw = 0; draw < 18; ++draw) {
            DebugState.IncDrawCall();
        }
        DebugState.IncFlipFrameNum();
    }
    EXPECT_NEAR(DebugState.GetDrawCallsAvg(), 18.0f, 0.01f);
    Core::Devtools::Widget::FrameGraph graph;
    graph.is_open = true;
    const std::string text = TestImGui::DrawnText([&] { graph.Draw(); });
    const auto at = text.find("Draw calls: 18");
    ASSERT_NE(at, std::string::npos) << text;
    // A whole number.
    EXPECT_TRUE(at + 14 == text.size() || (!std::isdigit(text[at + 14]) && text[at + 14] != '.'))
        << text;
}

// --- The shader list --------------------------------------------------------------

TEST(ShaderListTest, Window) {
    struct Reset {
        ~Reset() {
            EmulatorSettings.SetShaderCollect(false);
            std::scoped_lock lock{DebugState.shader_dump_list_mutex};
            DebugState.shader_dump_list.clear();
        }
    } reset;
    Core::Devtools::Widget::ShaderList list;
    list.open = true;
    const auto draw = [&] { list.Draw(); };
    EXPECT_NE(TestImGui::DrawnText(draw).find("Enable 'shader_collect' in config to see shaders"),
              std::string::npos);

    // One shader, collected once.
    EmulatorSettings.SetShaderCollect(true);
    const std::string name = "ps_0x0123456789abcdef";
    DebugStateType::ShaderDump dump{
        .name = name,
        .address = 0x12'3456'7800,
        .size = 0x40,
        .header = "type: ps (1)\n",
        .isa = {0xBE8003FF, 0x00000001, 0xBF810000, 0x12, 0xABCDEF01},
    };
    DebugState.CollectShader(dump);
    DebugState.CollectShader(dump);
    {
        std::scoped_lock lock{DebugState.shader_dump_list_mutex};
        ASSERT_EQ(DebugState.shader_dump_list.size(), 1u) << "once, by name";
    }

    // Listed, and opened in a window of its own.
    TestImGui::Session session;
    const std::string listed = session.Frame(draw);
    EXPECT_NE(listed.find(name), std::string::npos) << listed;
    session.Frame(draw);
    const ImGuiWindow* window = ImGui::FindWindowByName("Shader list");
    ASSERT_NE(window, nullptr);
    // The search box, then the first shader's button.
    const ImVec2 button{window->ContentRegionRect.Min.x + 40.0f,
                        window->ContentRegionRect.Min.y + ImGui::GetFrameHeightWithSpacing() +
                            8.0f};
    session.Click(button, draw);
    const std::string opened = session.Frame(draw);
    EXPECT_NE(opened.find("Shader " + name), std::string::npos) << opened;
    EXPECT_NE(opened.find("Code at 0000001234567800, 64 bytes"), std::string::npos) << opened;

    // Its instructions first, decoded once.
    {
        std::scoped_lock lock{DebugState.shader_dump_list_mutex};
        const auto& disasm = DebugState.shader_dump_list[0].cache_isa_disasm;
        EXPECT_EQ(disasm, Shader::Gcn::DisassembleProgram(dump.isa));
        EXPECT_EQ(disasm.rfind("0x0000: S_MOV_B32 s0, ", 0), 0u) << disasm;
        EXPECT_NE(opened.find(disasm.substr(0, disasm.find('\n'))), std::string::npos) << opened;
        // Once: the text stays as it was.
        DebugState.shader_dump_list[0].isa = {0xBF810000};
    }
    session.Frame(draw);
    {
        std::scoped_lock lock{DebugState.shader_dump_list_mutex};
        EXPECT_EQ(DebugState.shader_dump_list[0].cache_isa_disasm,
                  Shader::Gcn::DisassembleProgram(dump.isa));
    }
    EXPECT_EQ(opened.find("type: ps (1)"), std::string::npos) << "not the header: " << opened;

    // Then its header, a click away.
    const ImGuiWindow* shader_window = ImGui::FindWindowByName(("Shader " + name).c_str());
    ASSERT_NE(shader_window, nullptr);
    const ImVec2 toggle{shader_window->ContentRegionRect.Min.x + 20.0f,
                        shader_window->ContentRegionRect.Min.y +
                            ImGui::GetFrameHeightWithSpacing() * 2 + 8.0f};
    session.Click(toggle, draw);
    const std::string header = session.Frame(draw);
    EXPECT_NE(header.find("type: ps (1)"), std::string::npos) << "its header: " << header;
    session.Click(toggle, draw);
    EXPECT_EQ(session.Frame(draw).find("type: ps (1)"), std::string::npos) << "and back";
}
