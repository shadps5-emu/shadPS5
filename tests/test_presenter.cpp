// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_video.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/address_space.h"
#include "core/debug_state.h"
#include "core/devtools/widget/frame_graph.h"
#include "core/devtools/widget/module_list.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/videoout/video_out.h"
#include "core/memory.h"
#include "imgui_text.h"
#include "sdl_window.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "vulkan_window.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace std::chrono_literals;
using Libraries::Kernel::ProsperoKernelEqueue;
using Libraries::Kernel::ProsperoKernelEvent;

namespace {

// Waits up to five seconds for pred: lavapipe's frames are slow while other tests run.
template <typename Pred>
bool WaitFor(Pred pred) {
    const auto until = std::chrono::steady_clock::now() + 5s;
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

// A key pressed or let go, with the modifier keys held.
SDL_Event Key(SDL_Keycode key, SDL_Scancode scancode, bool down, SDL_Keymod mod = SDL_KMOD_NONE) {
    SDL_Event event = Event(down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP);
    event.key.key = key;
    event.key.scancode = scancode;
    event.key.mod = mod;
    event.key.down = down;
    return event;
}

// SDL's offscreen video driver, presenting through a Vulkan device that can present without
// a display (lavapipe, say); the tests are skipped without one.
class PresenterTest : public ::testing::Test {
protected:
    void SetUp() override {
        // A user folder of the test's own, for ImGui's layout: another test program running
        // meanwhile, or an earlier run, would change what's shown.
        saved_user = Common::FS::GetUserPath(Common::FS::PathType::UserDir);
        user = std::filesystem::temp_directory_path() /
               ("shadps5_presenter_" + std::to_string(ProcessId()));
        std::filesystem::remove_all(user);
        std::filesystem::create_directories(user);
        Common::FS::SetUserPath(Common::FS::PathType::UserDir, user);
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
        Common::FS::SetUserPath(Common::FS::PathType::UserDir, saved_user);
        std::error_code ec;
        std::filesystem::remove_all(user, ec);
    }

    static u64 ProcessId() {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<u64>(getpid());
#endif
    }

    u64 Frames() const {
        return presenter->FramesPresented();
    }

    // How many frames are presented meanwhile.
    u64 FramesDuring(std::chrono::milliseconds time) const {
        const u64 before = Frames();
        std::this_thread::sleep_for(time);
        return Frames() - before;
    }

    static std::filesystem::path IniPath() {
        return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "imgui.ini";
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

    // Whether the ImGui window was drawn in the next frame.
    bool Drawn(const char* name) {
        bool drawn = false;
        AfterFrame([&] {
            const ImGuiWindow* imgui_window = ImGui::FindWindowByName(name);
            drawn = imgui_window != nullptr && imgui_window->Active;
        });
        return drawn;
    }

    // Presses and lets go of a key, with a frame between.
    void Press(SDL_Keycode key, SDL_Scancode scancode, SDL_Keymod mod = SDL_KMOD_NONE) {
        Send(*window, Key(key, scancode, true, mod));
        AfterFrame([] {});
        Send(*window, Key(key, scancode, false));
        AfterFrame([] {});
    }

    std::filesystem::path saved_user;
    std::filesystem::path user;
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
    const float frame_time = DebugState.FrameDeltaTime;
    const u64 idle = FramesDuring(1000ms);
    EXPECT_GE(idle, 3u);
    EXPECT_LE(idle, 7u);
    EXPECT_EQ(DebugState.FrameDeltaTime, frame_time) << "the game's frame time, from flips alone";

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

    // A frame per flip, each counted for the devtools, with the time since the last.
    u64 flips = 0;
    const u64 start = frames();
    const u32 flip_frames = DebugState.GetFrameNum();
    for (int i = 0; i < 20; i++) {
        EXPECT_EQ(FlipBlack(handle), 0);
        EXPECT_EQ(WaitForFlip(eq), 0);
        flips++;
    }
    EXPECT_TRUE(WaitFor([&] { return frames() - start >= flips - 2; }));
    EXPECT_LE(frames() - start, flips + 2);
    EXPECT_TRUE(WaitFor([&] { return DebugState.GetFrameNum() - flip_frames >= flips - 2; }));
    EXPECT_LE(DebugState.GetFrameNum() - flip_frames, flips);
    EXPECT_GT(DebugState.FrameDeltaTime, 0.005f);
    EXPECT_LT(DebugState.FrameDeltaTime, 0.05f);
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

// Whether the display window drew an image that isn't ImGui's fonts': the game's frame.
bool DisplayShowsAFrame() {
    const ImGuiWindow* display = ImGui::FindWindowByName("Display##game_display");
    if (display == nullptr || display->DrawList == nullptr) {
        return false;
    }
    for (const ImDrawCmd& cmd : display->DrawList->CmdBuffer) {
        if (cmd.ElemCount != 0 && cmd.TexRef._TexData == nullptr &&
            cmd.TexRef._TexID != ImTextureID_Invalid) {
            return true;
        }
    }
    return false;
}

// The window's presenter with the GPU, which reads the flipped buffers from the game's memory,
// and room there for a pair of tiled 1920 by 1080 display buffers.
class GameBuffers {
public:
    static constexpr u64 Size = 2 * 15 * 9 * 128 * 128 * sizeof(u32);

    GameBuffers(std::unique_ptr<Vulkan::Presenter>& presenter_, Frontend::WindowSDL& window)
        : presenter{presenter_} {
        EmulatorSettings.SetNullGPU(false);
        presenter.reset();
        errors = Vulkan::ValidationErrorCount();
        presenter = Vulkan::Presenter::Create(window, &gpu);
        if (presenter == nullptr || presenter->GetRasterizer() == nullptr ||
            !memory->SetupMemoryRegions({})) {
            return;
        }
        phys = memory->Allocate(0, memory->GetTotalDirectSize(), Size, 64_KB, 3);
        void* addr = nullptr;
        if (memory->MapMemory(&addr, 0, Size,
                              Core::MemoryProt::CpuReadWrite | Core::MemoryProt::GpuReadWrite,
                              Core::MemoryMapFlags::NoFlags, Core::VMAType::Direct, "display",
                              false, phys, 64_KB) == 0) {
            pixels = static_cast<u32*>(addr);
        }
    }

    ~GameBuffers() {
        presenter.reset();
        EXPECT_EQ(Vulkan::ValidationErrorCount(), errors)
            << "everything made on the device is gone with it";
        if (pixels != nullptr) {
            EXPECT_EQ(memory->UnmapMemory(reinterpret_cast<VAddr>(pixels), Size), 0);
            EXPECT_EQ(memory->Free(phys, Size, false), 0);
        }
        EXPECT_TRUE(memory->SetupMemoryRegions({}));
        EmulatorSettings.SetNullGPU(null_gpu);
    }

    // The buffers' memory, or null without the GPU's presenter.
    u32* Pixels() const {
        return pixels;
    }

private:
    std::unique_ptr<Vulkan::Presenter>& presenter;
    const bool null_gpu = EmulatorSettings.IsNullGPU();
    AmdGpu::Oberon gpu;
    Core::MemoryManager* memory = Core::Memory::Instance();
    u64 errors = 0;
    PAddr phys = 0;
    u32* pixels = nullptr;
};

} // namespace

// With the GPU, a flip of a buffer in the game's memory prepares its frame on the GPU's thread,
// and the vblank that shows the flip draws that frame in the display window. Black flips show
// none.
TEST_F(PresenterTest, FlipsShowTheGamesFrames) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    GameBuffers game{presenter, *window};
    ASSERT_NE(game.Pixels(), nullptr);
    std::fill_n(game.Pixels(), GameBuffers::Size / sizeof(u32), 0xFF0080FFu);
    const s32 handle = CallSysv(OpenPortOrFlip, false);
    ASSERT_EQ(handle, 1);
    ASSERT_EQ(CallSysv(RegisterBuffers, handle, game.Pixels(), GameBuffers::Size / sizeof(u32)), 0);
    const auto eq = CallSysv(FlipQueue, handle);
    EXPECT_EQ(presenter->GameFramesPrepared(), 0u);
    EXPECT_EQ(CallSysv(Flip, handle, 1), 0);
    EXPECT_EQ(CallSysv(WaitForFlip, eq), 0);
    EXPECT_EQ(presenter->GameFramesPrepared(), 1u);
    bool shown = false;
    for (int i = 0; i < 10 && !shown; i++) {
        AfterFrame([&] { shown = DisplayShowsAFrame(); });
    }
    EXPECT_TRUE(shown);

    EXPECT_EQ(CallSysv(FlipBlack, handle), 0);
    EXPECT_EQ(CallSysv(WaitForFlip, eq), 0);
    EXPECT_EQ(presenter->GameFramesPrepared(), 1u) << "no frame for a black flip";
    EXPECT_TRUE(WaitFor([&] {
        AfterFrame([&] { shown = DisplayShowsAFrame(); });
        return !shown;
    }));
    EXPECT_EQ(CallSysv(DeleteQueue, eq), 0);
}

// What the window shows: the flipped buffer, detiled, fitted and with its sRGB values kept.
TEST_F(PresenterTest, FlipsShowTheBuffersPixels) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    GameBuffers game{presenter, *window};
    u32* memory = game.Pixels();
    ASSERT_NE(memory, nullptr);
    const s32 handle = CallSysv(OpenPortOrFlip, false);
    ASSERT_EQ(handle, 1);
    // The left half red, the right half a mid grey, as R, G, B, A bytes.
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            memory[DemoOffset(x, y)] = x < 960 ? 0xFF0000FFu : 0xFF808080u;
        }
    }
    ASSERT_EQ(CallSysv(RegisterBuffers, handle, memory, GameBuffers::Size / sizeof(u32)), 0);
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
    ImVec2 imgui_size{};
    AfterFrame([&] { imgui_size = ImGui::GetIO().DisplaySize; });
    EXPECT_EQ(imgui_size.x, 800.0f) << "ImGui's too";
    EXPECT_EQ(imgui_size.y, 450.0f);

    // Nothing while minimized, once a frame already being drawn is done.
    Send(*window, Event(SDL_EVENT_WINDOW_MINIMIZED));
    ASSERT_TRUE(WaitFor([&] { return FramesDuring(300ms) == 0; }));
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

TEST_F(PresenterTest, ImGuiStartsAndStopsWithIt) {
    EXPECT_NE(ImGui::GetCurrentContext(), nullptr);
    std::string ini;
    bool display = false;
    AfterFrame([&] {
        ini = ImGui::GetIO().IniFilename;
        display = ImGui::FindWindowByName("Display##game_display") != nullptr;
    });
    EXPECT_EQ(std::filesystem::path(ini), IniPath());
    EXPECT_TRUE(display) << "the game's window";
    EXPECT_EQ(DebugState.output_resolution, (std::pair<u32, u32>{640, 360}));
    EXPECT_TRUE(Drawn("Display##game_display"));

    presenter.reset();
    EXPECT_EQ(ImGui::GetCurrentContext(), nullptr);
    EXPECT_TRUE(std::filesystem::exists(IniPath())) << "the layout is saved";

    // Events without ImGui are the window's alone.
    Send(*window, Event(SDL_EVENT_WINDOW_MINIMIZED));
    EXPECT_FALSE(window->IsShown());
    Send(*window, Event(SDL_EVENT_WINDOW_EXPOSED));
    EXPECT_TRUE(window->IsShown());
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

TEST_F(PresenterTest, FpsCounterWithF10) {
    ASSERT_FALSE(Drawn("Video Info"));
    Press(SDLK_F10, SDL_SCANCODE_F10);
    EXPECT_TRUE(Drawn("Video Info"));
    Press(SDLK_F10, SDL_SCANCODE_F10);
    EXPECT_FALSE(Drawn("Video Info"));

    // Shown from the start by the setting.
    presenter.reset();
    EmulatorSettings.SetShowFpsCounter(true);
    presenter = Vulkan::Presenter::Create(*window);
    EmulatorSettings.SetShowFpsCounter(false);
    ASSERT_NE(presenter, nullptr);
    EXPECT_TRUE(Drawn("Video Info"));
    Press(SDLK_F10, SDL_SCANCODE_F10);
    EXPECT_FALSE(Drawn("Video Info"));
}

TEST_F(PresenterTest, DevtoolsWithCtrlF10) {
    ASSERT_FALSE(DebugState.IsShowingDebugMenuBar());
    Press(SDLK_F10, SDL_SCANCODE_F10, SDL_KMOD_LCTRL);
    EXPECT_TRUE(DebugState.IsShowingDebugMenuBar());
    EXPECT_TRUE(Drawn("##MainMenuBar"));
    EXPECT_TRUE(Drawn("Video debug info")) << "the frame info";
    EXPECT_FALSE(Drawn("Video Info")) << "not the FPS counter";
    // Frames keep coming while it's shown.
    EXPECT_GE(FramesDuring(500ms), 15u);

    // Kept in ImGui's layout, with the windows open.
    presenter.reset();
    DebugState.IsShowingDebugMenuBar() = false;
    presenter = Vulkan::Presenter::Create(*window);
    ASSERT_NE(presenter, nullptr);
    EXPECT_TRUE(Drawn("Video debug info"));
    EXPECT_TRUE(DebugState.IsShowingDebugMenuBar());

    Press(SDLK_F10, SDL_SCANCODE_F10, SDL_KMOD_LCTRL);
    EXPECT_FALSE(DebugState.IsShowingDebugMenuBar());
    EXPECT_FALSE(Drawn("##MainMenuBar"));
    EXPECT_FALSE(Drawn("Video debug info"));
    std::this_thread::sleep_for(50ms);
    EXPECT_LE(FramesDuring(500ms), 4u) << "every 200 ms again";
}

TEST_F(PresenterTest, TextInputDoesntWaitForTheMainThread) {
    // ImGui starts SDL's text input when a text field is active, from the presenter's thread.
    // The main thread may be waiting for ImGui's frame lock then, so it mustn't be waited for.
    const auto ime = [&](bool visible) {
        AfterFrame([visible] {
            ImGuiPlatformImeData data{};
            data.WantVisible = visible;
            data.InputPos = ImVec2{10.0f, 10.0f};
            data.InputLineHeight = 16.0f;
            ImGui::GetPlatformIO().Platform_SetImeDataFn(ImGui::GetCurrentContext(),
                                                         ImGui::GetMainViewport(), &data);
        });
        HandleEvents(*window); // which runs what was left for the main thread
    };
    SDL_StopTextInput(window->GetSDLWindow());
    ime(true);
    EXPECT_TRUE(SDL_TextInputActive(window->GetSDLWindow()));
    ime(false);
    EXPECT_FALSE(SDL_TextInputActive(window->GetSDLWindow()));
}

TEST_F(PresenterTest, DevtoolsWindowsFromTheLayout) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "the memory windows need the guest's ranges, where this sanitizer's "
                        "shadow memory is";
    }
    const auto layout = [&](int shown) {
        presenter.reset();
        std::ofstream{IniPath()} << "[DevtoolsLayer][Data]\n"
                                 << "show_advanced_debug=" << shown << "\n"
                                 << "show_memory_map=" << shown << "\n"
                                 << "show_disassembler=" << shown << "\n"
                                 << "show_memory_viewer=" << shown << "\n";
        presenter = Vulkan::Presenter::Create(*window);
        ASSERT_NE(presenter, nullptr);
    };
    layout(1);
    EXPECT_TRUE(Drawn("Memory map"));
    EXPECT_TRUE(Drawn("Disassembler"));
    EXPECT_TRUE(Drawn("Memory viewer"));
    presenter.reset();
    std::ifstream saved{IniPath()};
    const std::string ini{std::istreambuf_iterator<char>(saved), {}};
    EXPECT_NE(ini.find("show_memory_map=1"), std::string::npos) << ini;
    EXPECT_NE(ini.find("show_disassembler=1"), std::string::npos) << ini;
    EXPECT_NE(ini.find("show_memory_viewer=1"), std::string::npos) << ini;

    layout(0);
    EXPECT_FALSE(Drawn("Memory map"));
    EXPECT_FALSE(Drawn("Disassembler"));
    EXPECT_FALSE(Drawn("Memory viewer"));
    EXPECT_FALSE(DebugState.IsShowingDebugMenuBar());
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
    const std::string text = TestImGui::DrawnText([&] { graph.Draw(); });
    EXPECT_NE(text.find("Draw calls: 18"), std::string::npos) << text;
}

TEST(ModuleListTest, Modules) {
    using Core::Devtools::Widget::ModuleList;
    ModuleList::AddModule("eboot.bin", "/app0/eboot.bin");
    ModuleList::AddModule("libListedGame.prx", "/app0/sce_module/libListedGame.prx");
    ModuleList::AddModule("libSceListedHle");
    ModuleList::AddModule("libSceListedHle");
    ModuleList list;
    list.open = true;
    const std::string text = TestImGui::DrawnText([&] { list.Draw(); });
    EXPECT_NE(text.find("| libListedGame.prx | Game Module | LLE |"), std::string::npos) << text;
    EXPECT_NE(text.find("| libSceListedHle.prx | System Module | HLE |"), std::string::npos)
        << text;
    EXPECT_EQ(text.find("libSceListedHle.prx"), text.rfind("libSceListedHle.prx")) << "once";
    EXPECT_EQ(text.find("eboot.bin"), std::string::npos) << "the eboot isn't a module of the list";
}
