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
//   2026-12-18  shadPS4's ImGui, with the devtools layer, drawn over each frame before the
//               overlay hook.
//   2026-12-18  The game frames, as shadPS4 makes them. Each flip of a buffer draws the buffer's
//               image through the post-process pass into a frame, on the thread that flips, and
//               the vblank that shows the flip shows that frame in shadPS4's "Display" window,
//               fitted to its content area, which is the size the frames are made for, with the
//               null GPU notice. Until there's a texture cache, the buffer's image is read from
//               the game's memory on the CPU and uploaded. Frames are prepared one at a time, a
//               timeline semaphore marks them drawn, and the queue's submits and presents take a
//               lock, as the threads that flip and the present thread both use it. Each game
//               frame has an ImGui texture.
//   2026-12-18  The rasterizer, made with the GPU Create is given and gone before the device, as
//               shadPS4's presenter makes it. It compiles the draws' shaders when null_gpu is off.
//               The game frames come from the texture cache: each flip draws the buffer's image
//               from it, through the post-process pass, into a frame on the GPU's thread, and a
//               flip from the CPU is sent there. The presenter makes the draw scheduler and runtime
//               the rasterizer uses, the frames are allocated with VMA, and the submits take the
//               scheduler's submit lock, as both use the graphics queue. The game frame's present
//               fence is reset, submitted and handed to the frame under a lock, and the GPU thread
//               polls it under that lock.
//   2026-12-29  A 10-bit sRGB buffer's gamma is undone before the post-process pass encodes it, as
//               no 10-bit view does it.

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>
#include <SDL3/SDL_thread.h>
#include <imgui.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/devtools/layer.h"
#include "core/emulator_settings.h"
#include "core/libraries/videoout/video_out.h"
#include "imgui/renderer/imgui_core.h"
#include "imgui/renderer/imgui_impl_vulkan.h"
#include "sdl_window.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/texture_cache/texture_cache.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height) {
    float frame_aspect = static_cast<float>(frame_width) / frame_height;
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

// The view format of a flipped buffer, of the PS5's video out formats: the image is RGBA for the
// texture cache, and a BGRA buffer is viewed as BGRA.
static vk::Format GetFrameViewFormat(u64 pixel_format) {
    switch (pixel_format) {
    case 0x8000000022000000ULL:
        return vk::Format::eR8G8B8A8Srgb;
    case 0x8000000000000000ULL:
        return vk::Format::eB8G8R8A8Srgb;
    case 0x8100000022000000ULL:
    case 0x8100000622000000ULL:
    case 0x8100070422000000ULL:
        return vk::Format::eA2B10G10R10UnormPack32;
    case 0x8100000000000000ULL:
    case 0x8100000600000000ULL:
    case 0x8100070400000000ULL:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={:#x}", pixel_format);
    return {};
}

// Whether a buffer has sRGB values that its view gives as they are: there's no 10-bit sRGB format.
static bool HasEncodedView(u64 pixel_format) {
    return pixel_format == 0x8100000022000000ULL || pixel_format == 0x8100000000000000ULL;
}

std::unique_ptr<Presenter> Presenter::Create(const Frontend::WindowSDL& window,
                                             AmdGpu::Oberon* oberon) {
    std::unique_ptr<Presenter> presenter{new Presenter(window)};
    if (!presenter->Init(oberon)) {
        return nullptr;
    }
    return presenter;
}

Presenter::Presenter(const Frontend::WindowSDL& window_) : window{window_} {}

bool Presenter::Init(AmdGpu::Oberon* oberon_) {
    instance =
        Instance::Create(EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled());
    if (!instance) {
        return false;
    }
    swapchain = Swapchain::Create(*instance, window);
    if (!swapchain) {
        return false;
    }
    oberon = oberon_;
    if (oberon) {
        // As shadPS4's presenter: the rasterizer draws with the presenter's draw scheduler.
        draw_scheduler = std::make_unique<Scheduler>(*instance);
        runtime = std::make_unique<Runtime>(*instance, *draw_scheduler);
        rasterizer = std::make_unique<Rasterizer>(*instance, *draw_scheduler, *runtime, oberon);
        pp_pass.Create(instance->GetDevice(), swapchain->GetSurfaceFormat().format);
        for (u32 i = 0; i < NumGameFrames; i++) {
            game_frames[i].id = static_cast<u8>(i);
            free_frames.push_back(&game_frames[i]);
        }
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

    ImGui::Layer::AddLayer(Common::Singleton<Core::Devtools::Layer>::Instance());
    ImGui::Core::Initialize(*instance, window, swapchain->GetImageCount(),
                            swapchain->GetSurfaceFormat().format);
    imgui_started = true;

    if (rasterizer && !EmulatorSettings.IsNullGPU()) {
        Libraries::VideoOut::SetFlipCallback(
            [this](VAddr address, const Libraries::VideoOut::BufferAttribute2& attribute) {
                return OnFlip(address, attribute);
            });
    }
    last_flip = std::chrono::steady_clock::now();
    Libraries::VideoOut::SetVblankCallback(
        [this](bool flipped, u64 frame_tag) { OnVblank(flipped, frame_tag); });
    present_thread = std::jthread{[this](std::stop_token token) { PresentThread(token); }};
    return true;
}

Presenter::~Presenter() {
    Libraries::VideoOut::SetFlipCallback(nullptr);
    Libraries::VideoOut::SetVblankCallback(nullptr);
    if (present_thread.joinable()) {
        present_thread.request_stop();
        present_thread.join();
    }
    // The GPU stops drawing with it first.
    rasterizer.reset();
    if (!instance) {
        return;
    }
    const vk::Device device = instance->GetDevice();
    if (draw_scheduler) {
        draw_scheduler->Finish();
    }
    if (device) {
        // The frames' presents end first.
        const auto result = device.waitIdle();
        if (result != vk::Result::eSuccess) {
            LOG_WARNING(Render_Vulkan, "Failed to wait for the device: {}", vk::to_string(result));
        }
    }
    for (auto& frame : game_frames) {
        DestroyFrame(frame);
    }
    runtime.reset();
    draw_scheduler.reset();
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

void Presenter::OnVblank(bool flipped, u64 frame_tag) {
    const auto now = std::chrono::steady_clock::now();
    {
        std::scoped_lock lock{request_mutex};
        if (flipped) {
            last_flip = now;
            DebugState.IncFlipFrameNum();
            frame_flipped = true;
            flipped_tag = frame_tag;
        } else if (now - last_flip < FlipTimeout) {
            return;
        }
        frame_requested = true;
    }
    request_cond.notify_one();
}

void Presenter::PresentThread(std::stop_token token) {
    while (!token.stop_requested()) {
        const auto timeout = ImGui::Core::MustKeepDrawing() ? KeepDrawingTimeout : IdleTimeout;
        bool flipped = false;
        u64 tag = 0;
        {
            std::unique_lock lock{request_mutex};
            request_cond.wait_for(lock, token, timeout, [this] { return frame_requested; });
            if (token.stop_requested()) {
                break;
            }
            frame_requested = false;
            flipped = std::exchange(frame_flipped, false);
            tag = std::exchange(flipped_tag, 0);
        }
        if (flipped && tag != 0) {
            // The flip's frame is shown; the one shown before and those of flips that never
            // showed are free again.
            std::scoped_lock lock{frames_mutex};
            Frame* shown = nullptr;
            std::erase_if(prepared_frames, [&](const auto& entry) {
                if (entry.first > tag) {
                    return false;
                }
                if (entry.first == tag) {
                    shown = entry.second;
                } else if (entry.second) {
                    free_frames.push_back(entry.second);
                }
                return true;
            });
            if (shown_frame && shown_frame != shown) {
                free_frames.push_back(shown_frame);
            }
            shown_frame = shown;
            free_cv.notify_all();
        }
        DrawFrame(flipped);
    }
    // ImGui's SDL backend runs on this thread, which SDL didn't make: its thread data is freed
    // here.
    SDL_CleanupTLS();
}

bool Presenter::DrawFrame(bool flipped) {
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
    SwapFrame& frame = frames[frame_index];
    const auto wait_result = device.waitForFences(frame.fence, true, UINT64_MAX);
    if (wait_result == vk::Result::eErrorDeviceLost) {
        instance->LogDeviceLost();
    }
    ASSERT_MSG(wait_result == vk::Result::eSuccess, "Failed to wait for the frame: {}",
               vk::to_string(wait_result));

    if (!swapchain->AcquireNextImage()) {
        // Out of date: recreated at the next frame.
        return false;
    }
    vk::Result reset_result{};
    {
        std::scoped_lock lock{fence_mutex};
        reset_result = device.resetFences(frame.fence);
    }
    ASSERT_MSG(reset_result == vk::Result::eSuccess, "Failed to reset the frame's fence: {}",
               vk::to_string(reset_result));

    const vk::CommandBuffer cmdbuf = frame.cmdbuf;
    const auto begin_result = cmdbuf.begin(vk::CommandBufferBeginInfo{
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    });
    ASSERT_MSG(begin_result == vk::Result::eSuccess, "Failed to begin the frame: {}",
               vk::to_string(begin_result));

    // The game frame shown: ImGui samples it once the post-process pass has drawn it.
    Frame* game_frame = nullptr;
    {
        std::scoped_lock lock{frames_mutex};
        game_frame = shown_frame;
    }
    if (game_frame) {
        {
            std::scoped_lock lock{fence_mutex};
            game_frame->present_done = frame.fence;
        }
        if (!game_frame->shader_read) {
            const vk::ImageMemoryBarrier2 to_read = {
                .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .image = game_frame->image,
                .subresourceRange{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
            };
            cmdbuf.pipelineBarrier2(vk::DependencyInfo{
                .imageMemoryBarrierCount = 1,
                .pImageMemoryBarriers = &to_read,
            });
            game_frame->shader_read = true;
        }
    }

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
        .dstAccessMask =
            vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite,
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &after_clear,
    });

    DebugState.output_resolution = {extent.width, extent.height};
    const ImGuiID dockId = ImGui::Core::NewFrame(!flipped);
    { // Draw the game
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
        ImGui::SetNextWindowDockID(dockId, ImGuiCond_Once);
        if (ImGui::Begin("Display##game_display", nullptr, ImGuiWindowFlags_NoNav)) {
            const ImVec2 content_area = ImGui::GetContentRegionAvail();
            SetExpectedGameSize(static_cast<s32>(content_area.x), static_cast<s32>(content_area.y));
            if (game_frame) {
                const auto image_rect =
                    FitImage(game_frame->width, game_frame->height,
                             static_cast<s32>(content_area.x), static_cast<s32>(content_area.y));
                const ImVec2 offset{
                    static_cast<float>(image_rect.offset.x),
                    static_cast<float>(image_rect.offset.y),
                };
                const ImVec2 size{
                    static_cast<float>(image_rect.extent.width),
                    static_cast<float>(image_rect.extent.height),
                };
                const ImVec2 start = ImGui::GetCursorStartPos();
                ImGui::SetCursorPos(ImVec2{start.x + offset.x, start.y + offset.y});
                ImGui::Image(game_frame->imgui_texture, size);
            }
            if (EmulatorSettings.IsNullGPU()) {
                Core::Devtools::Layer::DrawNullGpuNotice();
            }
        }
        ImGui::End();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor();
    }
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

    std::array<vk::SemaphoreSubmitInfo, 2> wait_infos{{
        {
            .semaphore = swapchain->GetImageAcquiredSemaphore(),
            .stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        },
    }};
    u32 num_waits = 1;
    if (game_frame) {
        // The post-process pass's submit draws the frame.
        wait_infos[num_waits++] = {
            .semaphore = game_frame->ready_semaphore,
            .value = game_frame->ready_tick,
            .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
        };
    }
    const vk::SemaphoreSubmitInfo signal_info = {
        .semaphore = swapchain->GetPresentReadySemaphore(),
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };
    const vk::CommandBufferSubmitInfo cmdbuf_info = {
        .commandBuffer = cmdbuf,
    };
    // The rasterizer submits to the graphics queue too.
    std::unique_lock submit_lock{Scheduler::submit_mutex};
    std::unique_lock fence_lock{fence_mutex};
    const auto submit_result = instance->GetGraphicsQueue().submit2(
        vk::SubmitInfo2{
            .waitSemaphoreInfoCount = num_waits,
            .pWaitSemaphoreInfos = wait_infos.data(),
            .commandBufferInfoCount = 1,
            .pCommandBufferInfos = &cmdbuf_info,
            .signalSemaphoreInfoCount = 1,
            .pSignalSemaphoreInfos = &signal_info,
        },
        frame.fence);
    fence_lock.unlock();
    if (submit_result == vk::Result::eErrorDeviceLost) {
        instance->LogDeviceLost();
    }
    ASSERT_MSG(submit_result == vk::Result::eSuccess, "Failed to submit the frame: {}",
               vk::to_string(submit_result));

    swapchain->Present();
    submit_lock.unlock();
    frame_index = (frame_index + 1) % FramesInFlight;
    frames_presented++;
    if (game_frame) {
        game_frames_presented++;
    }
    return true;
}

u64 Presenter::OnFlip(VAddr address, const Libraries::VideoOut::BufferAttribute2& attribute) {
    if (address == 0) {
        // A blank or black flip shows no frame.
        std::scoped_lock lock{frames_mutex};
        const u64 tag = next_frame_tag++;
        prepared_frames.emplace_back(tag, nullptr);
        return tag;
    }
    // As shadPS4's video out: a flip from the GPU prepares its frame on the GPU's thread, and
    // one from the CPU sends it there.
    if (std::this_thread::get_id() == oberon->GetGpuCommandProcessorThread()) {
        return PrepareFrame(attribute, address);
    }
    u64 tag = 0;
    oberon->SendCommand<true>([&] { tag = PrepareFrame(attribute, address); });
    return tag;
}

u64 Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttribute2& attribute, VAddr address) {
    auto& texture_cache = rasterizer->GetTextureCache();
    auto desc = VideoCore::TextureCache::ImageDesc{attribute, address};
    const auto image_id = texture_cache.FindImage(desc);
    texture_cache.UpdateImage(image_id);

    Frame* frame = GetRenderFrame();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler->EndRendering();
    const auto cmdbuf = draw_scheduler->CommandBuffer();
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = AmdGpu::CompSwizzle::One;

    auto& image = texture_cache.GetImage(image_id);
    auto image_view = *image.FindView(view_info).image_view;
    const vk::Extent2D image_size = {image.info.size.width, image.info.size.height};
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);

    runtime->Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                     vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
    runtime->FlushBarriers();

    pp_settings.srgb_input = HasEncodedView(attribute.pixel_format);
    pp_pass.Render(cmdbuf, image_view, image_size, *frame, pp_settings);

    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler->GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler->CurrentTick();
    frame->shader_read = false;
    SubmitInfo info{};
    draw_scheduler->Flush(info);
    ++game_frames_prepared;

    std::scoped_lock lock{frames_mutex};
    const u64 tag = next_frame_tag++;
    prepared_frames.emplace_back(tag, frame);
    return tag;
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    {
        std::unique_lock lock{frames_mutex};
        free_cv.wait(lock, [this] { return !free_frames.empty(); });
        frame = free_frames.back();
        free_frames.pop_back();
    }

    // Wait for the presentation to be finished so all frame resources are free. The fence is
    // polled under the lock the present thread resets and submits it under.
    const vk::Device device = instance->GetDevice();
    for (;;) {
        {
            std::scoped_lock lock{fence_mutex};
            if (!frame->present_done) {
                break;
            }
            const vk::Result result = device.getFenceStatus(frame->present_done);
            if (result == vk::Result::eErrorDeviceLost) {
                instance->LogDeviceLost();
            }
            ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                       "Device lost during waiting for a frame");
            if (result == vk::Result::eSuccess) {
                frame->present_done = nullptr;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    const u32 width = expected_frame_width;
    const u32 height = expected_frame_height;
    if (frame->width != width || frame->height != height || !frame->image) {
        RecreateFrame(frame, width, height);
    }
    return frame;
}

void Presenter::DestroyFrame(Frame& frame) {
    const vk::Device device = instance->GetDevice();
    if (frame.imgui_texture) {
        ImGui::Vulkan::RemoveTexture(frame.imgui_texture);
        frame.imgui_texture = {};
    }
    if (frame.image_view) {
        device.destroyImageView(frame.image_view);
        frame.image_view = nullptr;
    }
    if (frame.image) {
        vmaDestroyImage(instance->GetAllocator(), frame.image, frame.allocation);
        frame.image = nullptr;
    }
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance->GetDevice();
    DestroyFrame(*frame);

    const vk::Format format = swapchain->GetSurfaceFormat().format;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    VkResult result = vmaCreateImage(instance->GetAllocator(), &unsafe_image_info, &alloc_info,
                                     &unsafe_image, &frame->allocation, nullptr);
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->imgui_texture = ImGui::Vulkan::AddTexture(view, vk::ImageLayout::eShaderReadOnlyOptimal);
    frame->is_hdr = false;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return;
    }
    const float ratio = (float)width / (float)height;

    u32 frame_height = height;
    u32 frame_width = width;
    if (ratio > expected_ratio) {
        frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        frame_height = static_cast<s32>(width / expected_ratio);
    }
    expected_frame_width = std::max(frame_width, 1u);
    expected_frame_height = std::max(frame_height, 1u);
}

} // namespace Vulkan
