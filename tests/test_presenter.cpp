// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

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
