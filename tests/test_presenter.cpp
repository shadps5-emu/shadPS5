// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <future>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_video.h>

#include "common/logging/log.h"
#include "core/debug_state.h"
#include "core/devtools/widget/frame_graph.h"
#include "core/devtools/widget/shader_list.h"
#include "core/emulator_settings.h"
#include "core/kernel/kernel.h"
#include "core/libraries/dialogs/save_data_dialog.h"
#include "core/libraries/dialogs/save_data_dialog_ui.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/np/trophy_ui.h"
#include "core/libraries/videoout/video_out.h"
#include "imgui/renderer/imgui_core.h"
#include "imgui_text.h"
#include "input/controller.h"
#include "sdl_window.h"
#include "shader_recompiler/frontend/instruction_text.h"
#include "video_core/amdgpu/oberon.h"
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

    // F11 toggles full screen: hotkeys.json's, through the input the emulator starts.
    Input::Initialize();
    SDL_Event f11 = Event(SDL_EVENT_KEY_DOWN);
    f11.key.key = SDLK_F11;
    SDL_Event f11_up = Event(SDL_EVENT_KEY_UP);
    f11_up.key.key = SDLK_F11;
    Send(*window, f11);
    SDL_SyncWindow(window->GetSDLWindow());
    EXPECT_NE(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u);
    f11.key.repeat = true;
    Send(*window, f11);
    SDL_SyncWindow(window->GetSDLWindow());
    EXPECT_NE(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u)
        << "a held key";
    f11.key.repeat = false;
    Send(*window, f11_up);
    Send(*window, f11);
    SDL_SyncWindow(window->GetSDLWindow());
    EXPECT_EQ(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u);
    Send(*window, f11_up);
    Input::Shutdown();

    // Closing.
    Send(*window, Event(SDL_EVENT_WINDOW_CLOSE_REQUESTED));
    EXPECT_FALSE(window->IsOpen());
    window.reset();

    window = Frontend::WindowSDL::Create(640, 360, "shadPS5 test");
    ASSERT_NE(window, nullptr);
    // What another thread posts is done by the one that handles the events.
    std::thread::id posted_on;
    std::thread poster([&] {
        Frontend::WindowSDL::Post([&](Frontend::WindowSDL& posted_to) {
            EXPECT_EQ(&posted_to, window.get());
            posted_on = std::this_thread::get_id();
            posted_to.ToggleFullscreen();
        });
    });
    poster.join();
    EXPECT_EQ(posted_on, std::thread::id{}) << "not before the events are handled";
    HandleEvents(*window);
    EXPECT_EQ(posted_on, std::this_thread::get_id());
    EXPECT_NE(SDL_GetWindowFlags(window->GetSDLWindow()) & SDL_WINDOW_FULLSCREEN, 0u);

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

    // A frame per flip, and the debug overlay counts each flip once.
    u64 flips = 0;
    const u64 start = frames();
    const u32 counted = DebugState.GetFrameNum();
    for (int i = 0; i < 20; i++) {
        EXPECT_EQ(FlipBlack(handle), 0);
        EXPECT_EQ(WaitForFlip(eq), 0);
        flips++;
    }
    EXPECT_TRUE(WaitFor([&] { return frames() - start >= flips - 2; }));
    EXPECT_LE(frames() - start, flips + 2);
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(DebugState.GetFrameNum() - counted, flips);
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

// The buffers' format: 8_8_8_8 sRGB, or a 10-bit one.
u64 buffer_format = 0x8000000022000000ULL;

// A pair of tiled 1920 by 1080 display buffers in memory, as buffers 0 and 1.
s32 PS5_SYSV_ABI RegisterBuffers(s32 handle, u32* memory, size_t size) {
    Libraries::VideoOut::BufferAttribute2 attribute{};
    Libraries::VideoOut::sceVideoOutSetBufferAttribute2(&attribute, buffer_format,
                                                        Libraries::VideoOut::TilingModeTile, 1920,
                                                        1080, 0, 0, 0);
    const Libraries::VideoOut::Buffers buffers[2] = {{memory, nullptr, {}},
                                                     {memory + size / 2, nullptr, {}}};
    return Libraries::VideoOut::sceVideoOutRegisterBuffers2(handle, 0, 0, buffers, 2, &attribute, 0,
                                                            nullptr);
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
        if (memory->GetDmemManager().Allocate(0, memory->GetTotalDirectSize(), Size, 64_KB, 3,
                                              &phys) != Core::KernelError::Ok) {
            return;
        }
        VAddr addr = 0;
        if (memory->MapDirectMemory(&addr, Size, Core::DmemMemoryType::WcGarlic,
                                    Core::MemoryProt::CpuReadWrite | Core::MemoryProt::GpuReadWrite,
                                    Core::MemoryMapFlags::NoFlags, phys,
                                    16) == Core::KernelError::Ok) {
            pixels = reinterpret_cast<u32*>(addr);
        }
    }

    ~GameBuffers() {
        presenter.reset();
        EXPECT_EQ(Vulkan::ValidationErrorCount(), errors)
            << "everything made on the device is gone with it";
        if (pixels != nullptr) {
            EXPECT_EQ(memory->UnmapMemory(reinterpret_cast<VAddr>(pixels), Size),
                      Core::KernelError::Ok);
            EXPECT_EQ(memory->GetDmemManager().Free(phys, Size, false), Core::KernelError::Ok);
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
    const u32 flips_counted = DebugState.GetFrameNum();
    EXPECT_EQ(CallSysv(Flip, handle, 1), 0);
    EXPECT_EQ(CallSysv(WaitForFlip, eq), 0);
    EXPECT_TRUE(WaitFor([&] { return DebugState.GetFrameNum() > flips_counted; }))
        << "the devtools count the flip";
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

// Shows a buffer with a left half of one pixel and a right half of another, which are red and a mid
// grey in its format.
class PixelsTest : public PresenterTest {
protected:
    void ShowBuffersPixels(u32 red, u32 grey);
};

void PixelsTest::ShowBuffersPixels(u32 red, u32 grey) {
    GameBuffers game{presenter, *window};
    u32* memory = game.Pixels();
    ASSERT_NE(memory, nullptr);
    const s32 handle = CallSysv(OpenPortOrFlip, false);
    ASSERT_EQ(handle, 1);
    // The left half red, the right half a mid grey, as R, G, B, A bytes.
    for (u32 y = 0; y < 1080; y++) {
        for (u32 x = 0; x < 1920; x++) {
            memory[DemoOffset(x, y)] = x < 960 ? red : grey;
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

// What the window shows: the flipped buffer, detiled, fitted and with its sRGB values kept.
TEST_F(PixelsTest, FlipsShowTheBuffersPixels) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    ShowBuffersPixels(0xFF0000FFu, 0xFF808080u);
}

// A 10-bit buffer's are kept too.
TEST_F(PixelsTest, FlipsShowTenBitPixels) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    buffer_format = 0x8100000022000000ULL;
    ShowBuffersPixels(0xC00003FFu, 0xC0000000u | 0x202u * 0x100401u);
    buffer_format = 0x8000000022000000ULL;
}

// What a lost device's log says of an address.
TEST(AddressLogTest, Describes) {
    Vulkan::AddressLog log;
    const auto set = [&](vk::DeviceAddressBindingTypeEXT type, u64 address, u64 handle) {
        log.Add({.baseAddress = address, .size = 0x1000, .bindingType = type},
                vk::ObjectType::eImage, handle);
    };
    EXPECT_EQ(log.Describe(0x5000, 0x1000),
              (std::vector<std::string>{"0x5000 is in none of 0 ranges"}));
    set(vk::DeviceAddressBindingTypeEXT::eBind, 0x1000, 1);
    set(vk::DeviceAddressBindingTypeEXT::eBind, 0x5000, 2);
    EXPECT_EQ(log.Describe(0x5800, 1),
              (std::vector<std::string>{"0x5800 is in Image 0x2, 0x1000 bytes at 0x5000"}));
    set(vk::DeviceAddressBindingTypeEXT::eUnbind, 0x5000, 2);
    set(vk::DeviceAddressBindingTypeEXT::eUnbind, 0x9000, 3); // it never had it
    EXPECT_EQ(log.Describe(0x5800, 1),
              (std::vector<std::string>{
                  "0x5800 is in none of 1 ranges, and after Image 0x1, 0x1000 bytes at 0x1000",
                  "0x5800 was in Image 0x2, 0x1000 bytes at 0x5000, until 1 changes ago"}));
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

// A PNG that's all of one color.
std::vector<u8> ColorPng(u8 r, u8 g, u8 b) {
    SDL_Surface* surface = SDL_CreateSurface(16, 16, SDL_PIXELFORMAT_RGBA32);
    SDL_FillSurfaceRect(surface, nullptr, SDL_MapSurfaceRGB(surface, r, g, b));
    SDL_IOStream* stream = SDL_IOFromDynamicMem();
    EXPECT_TRUE(SDL_SavePNG_IO(surface, stream, false));
    std::vector<u8> png(static_cast<size_t>(SDL_TellIO(stream)));
    SDL_SeekIO(stream, 0, SDL_IO_SEEK_SET);
    EXPECT_EQ(SDL_ReadIO(stream, png.data(), png.size()), png.size());
    SDL_CloseIO(stream);
    SDL_DestroySurface(surface);
    return png;
}

// One comes after the other, with its picture on the right and its grade's on the left.
TEST_F(PresenterTest, Trophies) {
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    static Libraries::Np::Trophies::TrophyUI trophy_ui;
    ImGui::Layer::AddLayer(&trophy_ui);
    const auto show = [&](char grade, std::vector<u8> icon) {
        trophy_ui.Show({0x10000000, 1, grade, "A trophy", std::move(icon)});
    };
    const auto set = [](double duration, const char* side) {
        EmulatorSettings.SetTrophyNotificationDuration(duration);
        EmulatorSettings.SetTrophyNotificationSide(side);
    };
    using Color = std::array<u32, 3>;
    constexpr Color red{255, 0, 0};
    constexpr Color blue{0, 0, 255};

    Readback readback{*presenter, 640, 360};
    presenter->SetOverlay([&](vk::CommandBuffer cmdbuf, vk::ImageView, vk::Extent2D extent) {
        if (extent.width == 640 && extent.height == 360) {
            readback.Record(cmdbuf);
        }
    });
    // Whether the pixel becomes the color, in the frames meanwhile.
    const auto becomes = [&](u32 x, u32 y, const Color& color) {
        const auto until = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < until) {
            presenter->RequestFrame();
            std::this_thread::sleep_for(5ms);
            if (readback.Rgb(x, y) == color) {
                return true;
            }
        }
        return false;
    };
    // The 1080p layout at a third: the pictures are 16 pixels wide.
    constexpr u32 icon_x = 516 + 96 + 8;
    constexpr u32 grade_x = 516 + 16;
    constexpr u32 y = 28;
    ASSERT_TRUE(WaitFor([&] { return Frames() >= 3; }));
    const Color background = readback.Rgb(icon_x, y);
    EXPECT_FALSE(trophy_ui.ShouldKeepDrawing());

    set(2.0, "right");
    show('G', ColorPng(255, 0, 0));
    show('P', ColorPng(0, 0, 255));
    EXPECT_TRUE(trophy_ui.ShouldKeepDrawing());
    ASSERT_TRUE(becomes(icon_x, y, red));
    // Gold has more red than blue.
    const auto gold = readback.Rgb(grade_x, y);
    EXPECT_GT(gold[0], gold[2] + 40) << gold[0] << ' ' << gold[1] << ' ' << gold[2];
    ASSERT_TRUE(becomes(icon_x, y, blue));
    EXPECT_NE(readback.Rgb(grade_x, y), gold);
    ASSERT_TRUE(becomes(icon_x, y, background)) << "it goes";
    EXPECT_TRUE(WaitFor([&] {
        presenter->RequestFrame();
        return !trophy_ui.ShouldKeepDrawing();
    }));

    // From the other sides. What isn't a picture is grey.
    for (const auto& [side, x, side_y] : {std::tuple{"left", 6u + 96 + 8, y},
                                          {"top", 262u + 96 + 8, 18u},
                                          {"bottom", 262u + 96 + 8, 342u}}) {
        set(0.0, side);
        show('B', {1, 2, 3});
        const auto grey = [&] {
            const auto rgb = readback.Rgb(x, side_y);
            return rgb[0] > 120 && rgb[0] == rgb[1] && rgb[1] == rgb[2];
        };
        const auto until = std::chrono::steady_clock::now() + 5s;
        while (!grey() && std::chrono::steady_clock::now() < until) {
            presenter->RequestFrame();
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_TRUE(grey()) << side;
        EXPECT_TRUE(becomes(x, side_y, background)) << side;
    }

    // The last one is let go of at the next frame.
    EXPECT_TRUE(WaitFor([&] {
        presenter->RequestFrame();
        return !trophy_ui.ShouldKeepDrawing();
    }));
    EmulatorSettings.SetTrophyPopupDisabled(true);
    show('S', {});
    EXPECT_FALSE(trophy_ui.ShouldKeepDrawing());
    EmulatorSettings.SetTrophyPopupDisabled(false);

    // The window may close with one shown and one waiting.
    set(6.0, "right");
    show('S', ColorPng(255, 0, 0));
    show('S', {});
    EXPECT_TRUE(becomes(icon_x, y, red));
    presenter->SetOverlay(nullptr);
    const u64 frames = Frames();
    ASSERT_TRUE(WaitFor([&] { return Frames() >= frames + 3; }));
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

// One long frame, as when shaders are compiled, is over a second later, and a game that stops
// goes down.
TEST(FlipRateTest, CountsTheLastSecond) {
    using namespace std::chrono_literals;
    DebugStateType::FlipRate rate;
    DebugStateType::FlipRate::Clock::time_point now{};
    const auto flip = [&](std::chrono::milliseconds time, int count) {
        for (int i = 0; i < count; ++i) {
            now += time;
            rate.Add(now);
        }
        return rate.Get(now);
    };
    EXPECT_EQ(rate.Get(now), 0.0f);
    EXPECT_EQ(flip(20ms, 1), 0.0f);
    EXPECT_NEAR(flip(20ms, 100), 50.0f, 0.1f);
    EXPECT_NEAR(flip(5000ms, 1), 0.2f, 0.01f);
    EXPECT_NEAR(flip(20ms, 52), 50.0f, 0.1f);
    EXPECT_NEAR(flip(100ms, 20), 10.0f, 0.1f);
    EXPECT_NEAR(rate.Get(now + 100ms), 10.0f, 0.1f);
    EXPECT_NEAR(rate.Get(now + 4s), 0.25f, 0.01f);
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

// The player answers with the keyboard, which is ImGui's too.
TEST_F(PresenterTest, SaveDataDialog) {
    using namespace Libraries::SaveDataDialog;
    namespace CommonDialog = Libraries::CommonDialog;
    using CommonDialog::Status;
    static SaveDataDialogLayer layer;
    ImGui::Layer::AddLayer(&layer);
    Reset();
    CommonDialog::Reset();
    ASSERT_EQ(CommonDialog::sceCommonDialogInitialize(), CommonDialog::Error::OK);
    ASSERT_EQ(sceSaveDataDialogInitialize(), CommonDialog::Error::OK);

    auto readback = std::make_unique<Readback>(*presenter, 640, 360);
    presenter->SetOverlay([&](vk::CommandBuffer cmdbuf, vk::ImageView, vk::Extent2D extent) {
        if (extent.width == 640 && extent.height == 360) {
            readback->Record(cmdbuf);
        }
    });
    const auto frames = [&](u64 count) {
        const u64 until = Frames() + count;
        EXPECT_TRUE(WaitFor([&] {
            presenter->RequestFrame();
            return Frames() >= until;
        }));
    };
    const auto press = [&](SDL_Keycode code, SDL_Scancode scancode) {
        for (const u32 type : {SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP}) {
            SDL_Event event = Event(type);
            event.key.key = code;
            event.key.scancode = scancode;
            event.key.down = type == SDL_EVENT_KEY_DOWN;
            Send(*window, event);
            frames(3);
        }
    };
    const auto confirm = [&] { press(SDLK_SPACE, SDL_SCANCODE_SPACE); };
    using Color = std::array<u32, 3>;
    // The new save's picture, in the middle of it.
    const auto picture = [&](u32 x, u32 y) { return readback->Rgb(x, y); };

    const auto icon = ColorPng(255, 0, 0);
    ProsperoSaveDataDialogNewItem new_item{"A save", icon.data(), icon.size(), {}};
    ProsperoSaveDataDialogItems items{};
    items.new_item = &new_item;
    ProsperoSaveDataDialogUserMessageParam user_msg{};
    user_msg.msg = "Save?";
    user_msg.button_type = ButtonType::YesNo;
    ProsperoSaveDataDialogProgressBarParam prog_bar{};
    ProsperoSaveDataDialogParam param{};
    param.base_param.size = sizeof(param.base_param);
    param.size = sizeof(param);
    param.disp_type = Type::Save;
    param.items = &items;
    param.user_msg_param = &user_msg;
    param.prog_bar_param = &prog_bar;
    ProsperoSaveDataDialogResult result{};
    const auto open = [&](Mode mode) {
        param.mode = mode;
        EXPECT_EQ(sceSaveDataDialogOpen(&param), CommonDialog::Error::OK);
        EXPECT_TRUE(layer.ShouldKeepDrawing());
        frames(5);
        EXPECT_TRUE(ImGui::Core::IsGamepadInputCaptured());
    };
    const auto answer = [&] {
        EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::FINISHED);
        EXPECT_EQ(sceSaveDataDialogGetResult(&result), CommonDialog::Error::OK);
        frames(3);
        EXPECT_FALSE(layer.ShouldKeepDrawing());
        EXPECT_FALSE(ImGui::Core::IsGamepadInputCaptured());
        return std::pair{result.result, result.button_id};
    };
    using Answer = std::pair<CommonDialog::Result, ButtonId>;
    constexpr auto ok = CommonDialog::Result::OK;
    constexpr auto canceled = CommonDialog::Result::USER_CANCELED;

    frames(3);
    EXPECT_FALSE(layer.ShouldKeepDrawing());
    // 600 by 300, in the middle.
    constexpr u32 x = 20 + 8 + 8 + 76;
    constexpr u32 y = 30 + 90;
    const Color background = picture(x, y);
    open(Mode::UserMessage);
    EXPECT_EQ(picture(x, y), (Color{255, 0, 0}));
    EXPECT_EQ(sceSaveDataDialogUpdateStatus(), Status::RUNNING) << "nobody has answered";
    // It starts at No.
    confirm();
    EXPECT_EQ(answer(), (Answer{ok, ButtonId::No}));
    EXPECT_EQ(picture(x, y), background);
    open(Mode::UserMessage);
    press(SDLK_LEFT, SDL_SCANCODE_LEFT);
    confirm();
    EXPECT_EQ(answer(), (Answer{ok, ButtonId::Yes}));

    // A click outside doesn't take the keys from it.
    open(Mode::UserMessage);
    SDL_Event motion = Event(SDL_EVENT_MOUSE_MOTION);
    motion.motion.x = 5.0f;
    motion.motion.y = 5.0f;
    Send(*window, motion);
    frames(3);
    for (const u32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
        SDL_Event click = Event(type);
        click.button.button = SDL_BUTTON_LEFT;
        click.button.x = 5.0f;
        click.button.y = 5.0f;
        click.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        Send(*window, click);
        frames(3);
    }
    press(SDLK_LEFT, SDL_SCANCODE_LEFT);
    confirm();
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::FINISHED);
    frames(3);

    // From a list, where the last one is chosen or below it the way back. 440 by 260.
    open(Mode::List);
    EXPECT_EQ(picture(100 + 8 + 8 + 76, 50 + 90), (Color{255, 0, 0}));
    confirm();
    EXPECT_EQ(answer(), (Answer{ok, ButtonId::Invalid}));
    open(Mode::List);
    press(SDLK_DOWN, SDL_SCANCODE_DOWN);
    confirm();
    EXPECT_EQ(answer(), (Answer{canceled, ButtonId::Invalid}));
    items.new_item = nullptr;
    open(Mode::List);
    confirm();
    EXPECT_EQ(answer(), (Answer{canceled, ButtonId::Invalid})) << "nothing to choose";

    // The bar fills, and no key ends it.
    open(Mode::ProgressBar);
    const u32 bar_y = 330 - 45 + 5 + 4;
    const Color empty = picture(400, bar_y);
    EXPECT_EQ(sceSaveDataDialogProgressBarSetValue(ProgressBarTarget::Default, 95),
              CommonDialog::Error::OK);
    frames(3);
    EXPECT_NE(picture(400, bar_y), empty);
    confirm();
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::RUNNING);
    // The game ends it.
    EXPECT_EQ(sceSaveDataDialogClose(nullptr), CommonDialog::Error::OK);
    EXPECT_EQ(answer(), (Answer{ok, ButtonId::Invalid}));

    // One without buttons, which goes away by itself when the game ends it.
    user_msg.button_type = ButtonType::None;
    open(Mode::UserMessage);
    confirm();
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::RUNNING);
    EXPECT_EQ(sceSaveDataDialogClose(nullptr), CommonDialog::Error::OK);
    EXPECT_TRUE(WaitFor([] { return !ImGui::Core::IsGamepadInputCaptured(); }));

    // The window closes with one open: it isn't answered.
    open(Mode::UserMessage);
    presenter->SetOverlay(nullptr);
    frames(5);
    readback.reset();
    presenter.reset();
    EXPECT_FALSE(ImGui::Core::IsGamepadInputCaptured());
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::RUNNING);
    Reset();
    CommonDialog::Reset();
    ImGui::Layer::RemoveLayer(&layer);
}
