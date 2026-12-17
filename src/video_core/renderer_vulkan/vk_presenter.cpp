// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  A null presenter, cut down from shadPS4's vk_presenter.cpp: each frame is
//               cleared to black with dynamic rendering, the overlay hook draws over it, and
//               it's presented. Frames come from video out's flips, from its vblanks once the
//               game hasn't flipped for 100 ms, and every 200 ms without vblanks. The swapchain
//               follows the window's size, and nothing is drawn while it's hidden. No game
//               image, post-processing, FSR or screenshots yet.
//   2026-12-08  shadPS4's ImGui, with the devtools layer, drawn over each frame before the
//               overlay hook.

#include <algorithm>

#include <SDL3/SDL_thread.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/devtools/layer.h"
#include "core/emulator_settings.h"
#include "core/libraries/videoout/video_out.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"

namespace Vulkan {

std::unique_ptr<Presenter> Presenter::Create(const Frontend::WindowSDL& window) {
    std::unique_ptr<Presenter> presenter{new Presenter(window)};
    if (!presenter->Init()) {
        return nullptr;
    }
    return presenter;
}

Presenter::Presenter(const Frontend::WindowSDL& window_) : window{window_} {}

bool Presenter::Init() {
    instance =
        Instance::Create(EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled());
    if (!instance) {
        return false;
    }
    swapchain = Swapchain::Create(*instance, window);
    if (!swapchain) {
        return false;
    }

    const vk::Device device = instance->GetDevice();
    auto [pool_result, pool] = device.createCommandPoolUnique(vk::CommandPoolCreateInfo{
        .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
        .queueFamilyIndex = instance->GetGraphicsQueueFamilyIndex(),
    });
    if (pool_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create the command pool: {}",
                  vk::to_string(pool_result));
        return false;
    }
    command_pool = std::move(pool);

    auto [cmdbufs_result, cmdbufs] = device.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
        .commandPool = *command_pool,
        .level = vk::CommandBufferLevel::ePrimary,
        .commandBufferCount = FramesInFlight,
    });
    if (cmdbufs_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to allocate command buffers: {}",
                  vk::to_string(cmdbufs_result));
        return false;
    }
    for (u32 i = 0; i < FramesInFlight; i++) {
        frames[i].cmdbuf = cmdbufs[i];
        auto [fence_result, fence] = device.createFence(vk::FenceCreateInfo{
            .flags = vk::FenceCreateFlagBits::eSignaled,
        });
        if (fence_result != vk::Result::eSuccess) {
            LOG_ERROR(Render_Vulkan, "Failed to create a fence: {}", vk::to_string(fence_result));
            return false;
        }
        frames[i].fence = fence;
        SetObjectName(device, frames[i].cmdbuf, "Presenter CommandBuffer {}", i);
        SetObjectName(device, frames[i].fence, "Presenter Fence {}", i);
    }

    if (!EmulatorSettings.IsNullGPU()) {
        LOG_WARNING(Render_Vulkan, "There's no rasterizer yet: frames stay black");
    }
    ImGui::Layer::AddLayer(Common::Singleton<Core::Devtools::Layer>::Instance());
    ImGui::Core::Initialize(*instance, window, swapchain->GetImageCount(),
                            swapchain->GetSurfaceFormat().format);
    imgui_started = true;

    last_flip = std::chrono::steady_clock::now();
    Libraries::VideoOut::SetVblankCallback([this](bool flipped, u64) { OnVblank(flipped); });
    present_thread = std::jthread{[this](std::stop_token token) { PresentThread(token); }};
    return true;
}

Presenter::~Presenter() {
    Libraries::VideoOut::SetVblankCallback(nullptr);
    if (present_thread.joinable()) {
        present_thread.request_stop();
        present_thread.join();
    }
    if (!instance) {
        return;
    }
    const vk::Device device = instance->GetDevice();
    if (imgui_started) {
        ImGui::Layer::RemoveLayer(Common::Singleton<Core::Devtools::Layer>::Instance());
        ImGui::Core::Shutdown(device);
    }
    if (device) {
        const auto result = device.waitIdle();
        if (result != vk::Result::eSuccess) {
            LOG_WARNING(Render_Vulkan, "Failed to wait for the device: {}", vk::to_string(result));
        }
        for (auto& frame : frames) {
            if (frame.fence) {
                device.destroyFence(frame.fence);
            }
        }
    }
    command_pool.reset();
    swapchain.reset();
}

void Presenter::RequestFrame() {
    {
        std::scoped_lock lock{request_mutex};
        frame_requested = true;
    }
    request_cond.notify_one();
}

void Presenter::SetOverlay(OverlayHook hook) {
    std::scoped_lock lock{request_mutex};
    overlay = std::move(hook);
}

void Presenter::OnVblank(bool flipped) {
    const auto now = std::chrono::steady_clock::now();
    {
        std::scoped_lock lock{request_mutex};
        if (flipped) {
            last_flip = now;
            DebugState.IncFlipFrameNum();
        } else if (now - last_flip < FlipTimeout) {
            return;
        }
        frame_requested = true;
    }
    request_cond.notify_one();
}

void Presenter::PresentThread(std::stop_token token) {
    while (!token.stop_requested()) {
        {
            std::unique_lock lock{request_mutex};
            const auto timeout =
                ImGui::Core::MustKeepDrawing() ? KeepDrawingTimeout : IdleTimeout;
            request_cond.wait_for(lock, token, timeout, [this] { return frame_requested; });
            if (token.stop_requested()) {
                break;
            }
            frame_requested = false;
        }
        DrawFrame();
    }
    // SDL's data for this thread, made by ImGui's frames.
    SDL_CleanupTLS();
}

bool Presenter::DrawFrame() {
    const u32 width = static_cast<u32>(std::max(window.GetWidth(), 0));
    const u32 height = static_cast<u32>(std::max(window.GetHeight(), 0));
    if (!window.IsShown() || width == 0 || height == 0) {
        return false;
    }
    if (swapchain->NeedsRecreation() || width != swapchain->GetWidth() ||
        height != swapchain->GetHeight()) {
        if (!swapchain->Recreate(width, height)) {
            LOG_ERROR(Render_Vulkan, "Failed to recreate the swapchain at {}x{}", width, height);
            return false;
        }
    }

    const vk::Device device = instance->GetDevice();
    Frame& frame = frames[frame_index];
    const auto wait_result = device.waitForFences(frame.fence, true, UINT64_MAX);
    ASSERT_MSG(wait_result == vk::Result::eSuccess, "Failed to wait for the frame: {}",
               vk::to_string(wait_result));

    if (!swapchain->AcquireNextImage()) {
        // Out of date: recreated at the next frame.
        return false;
    }
    const auto reset_result = device.resetFences(frame.fence);
    ASSERT_MSG(reset_result == vk::Result::eSuccess, "Failed to reset the frame's fence: {}",
               vk::to_string(reset_result));

    const vk::CommandBuffer cmdbuf = frame.cmdbuf;
    const auto begin_result = cmdbuf.begin(vk::CommandBufferBeginInfo{
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    });
    ASSERT_MSG(begin_result == vk::Result::eSuccess, "Failed to begin the frame: {}",
               vk::to_string(begin_result));

    const vk::Image image = swapchain->Image();
    const vk::ImageSubresourceRange range = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const vk::ImageMemoryBarrier2 to_attachment = {
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = image,
        .subresourceRange = range,
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &to_attachment,
    });

    const vk::Extent2D extent = swapchain->GetExtent();
    const vk::RenderingAttachmentInfo color_attachment = {
        .imageView = swapchain->ImageView(),
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{vk::ClearColorValue{std::array{0.0f, 0.0f, 0.0f, 1.0f}}},
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {.extent = extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color_attachment,
    });
    cmdbuf.endRendering();

    // ImGui draws over the cleared image.
    const vk::MemoryBarrier2 after_clear = {
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead |
                         vk::AccessFlagBits2::eColorAttachmentWrite,
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &after_clear,
    });
    DebugState.output_resolution = {extent.width, extent.height};
    ImGui::Core::NewFrame();
    ImGui::Core::Render(cmdbuf, swapchain->ImageView(), extent);

    OverlayHook hook;
    {
        std::scoped_lock lock{request_mutex};
        hook = overlay;
    }
    if (hook) {
        hook(cmdbuf, swapchain->ImageView(), extent);
    }

    const vk::ImageMemoryBarrier2 to_present = {
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eBottomOfPipe,
        .dstAccessMask = vk::AccessFlagBits2::eNone,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::ePresentSrcKHR,
        .image = image,
        .subresourceRange = range,
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &to_present,
    });
    const auto end_result = cmdbuf.end();
    ASSERT_MSG(end_result == vk::Result::eSuccess, "Failed to end the frame: {}",
               vk::to_string(end_result));

    const vk::SemaphoreSubmitInfo wait_info = {
        .semaphore = swapchain->GetImageAcquiredSemaphore(),
        .stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
    };
    const vk::SemaphoreSubmitInfo signal_info = {
        .semaphore = swapchain->GetPresentReadySemaphore(),
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };
    const vk::CommandBufferSubmitInfo cmdbuf_info = {
        .commandBuffer = cmdbuf,
    };
    const auto submit_result = instance->GetGraphicsQueue().submit2(
        vk::SubmitInfo2{
            .waitSemaphoreInfoCount = 1,
            .pWaitSemaphoreInfos = &wait_info,
            .commandBufferInfoCount = 1,
            .pCommandBufferInfos = &cmdbuf_info,
            .signalSemaphoreInfoCount = 1,
            .pSignalSemaphoreInfos = &signal_info,
        },
        frame.fence);
    ASSERT_MSG(submit_result == vk::Result::eSuccess, "Failed to submit the frame: {}",
               vk::to_string(submit_result));

    swapchain->Present();
    frame_index = (frame_index + 1) % FramesInFlight;
    frames_presented++;
    return true;
}

} // namespace Vulkan
