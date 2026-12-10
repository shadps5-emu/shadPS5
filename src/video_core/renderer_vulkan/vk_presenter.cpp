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
//   2026-12-08  the game frames, as shadPS4 makes them. Each flip of a
//               buffer draws the buffer's image through the post-process pass into a frame, on
//               the thread that flips, and the vblank that shows the flip shows that frame,
//               fitted to the window. The frames' sizes follow the window, as shadPS4's do. Until
//               there's a texture cache, the buffer's image is read from the game's memory on the
//               CPU and uploaded; until there's ImGui, the frame is blitted into the swapchain's
//               image instead of drawn in the "Display" window. Frames are prepared one at a
//               time, a timeline semaphore marks them drawn, and the queue's submits and presents
//               take a lock, as the threads that flip and the present thread both use it.
//   2026-12-08  shadPS4's ImGui: started with the devtools layer once the swapchain is made, and
//               shut down with the presenter, after the game frames. The game frame is drawn by
//               ImGui in shadPS4's "Display" window, fitted to its content area, which is the size
//               the frames are made for, instead of blitted, with the null GPU notice. Each game
//               frame has an ImGui texture. A flip counts a frame for the devtools, and frames
//               without one reuse ImGui's frame time. The thread frees SDL's data for it when it
//               ends.
//   2026-12-10  The rasterizer, made with the GPU Create is given and gone before the device, as
//               shadPS4's presenter makes it. It compiles the draws' shaders when null_gpu is off.

#include <algorithm>
#include <array>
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
#include "video_core/display_buffer.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"

namespace Vulkan {

namespace {

vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width, s32 swapchain_height) {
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

vk::Format GetFrameViewFormat(u64 pixel_format) {
    switch (pixel_format) {
    case 0x8000000022000000ULL:
        return vk::Format::eR8G8B8A8Srgb;
    case 0x8000000000000000ULL:
        return vk::Format::eB8G8R8A8Srgb;
    case 0x8100000022000000ULL:
    case 0x8100000622000000ULL:
        return vk::Format::eA2B10G10R10UnormPack32;
    case 0x8100000000000000ULL:
    case 0x8100000600000000ULL:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        return vk::Format::eUndefined;
    }
}

constexpr vk::ImageSubresourceRange ColorRange = {
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .levelCount = 1,
    .layerCount = 1,
};

constexpr vk::ImageSubresourceLayers ColorLayers = {
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .layerCount = 1,
};

} // namespace

std::unique_ptr<Presenter> Presenter::Create(const Frontend::WindowSDL& window,
                                             AmdGpu::Oberon* oberon) {
    std::unique_ptr<Presenter> presenter{new Presenter(window)};
    if (!presenter->Init(oberon)) {
        return nullptr;
    }
    return presenter;
}

Presenter::Presenter(const Frontend::WindowSDL& window_) : window{window_} {}

bool Presenter::Init(AmdGpu::Oberon* oberon) {
    instance =
        Instance::Create(EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled());
    if (!instance) {
        return false;
    }
    if (oberon) {
        rasterizer = std::make_unique<Rasterizer>(*instance, oberon);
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

    // The game frames, with their command buffers and the semaphore that marks them drawn.
    auto [prepare_pool_result, prepare_pool_] =
        device.createCommandPoolUnique(vk::CommandPoolCreateInfo{
            .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
            .queueFamilyIndex = instance->GetGraphicsQueueFamilyIndex(),
        });
    if (prepare_pool_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create the game frames' command pool: {}",
                  vk::to_string(prepare_pool_result));
        return false;
    }
    prepare_pool = std::move(prepare_pool_);
    auto [prepare_cmdbufs_result, prepare_cmdbufs] =
        device.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
            .commandPool = *prepare_pool,
            .level = vk::CommandBufferLevel::ePrimary,
            .commandBufferCount = NumGameFrames,
        });
    if (prepare_cmdbufs_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to allocate the game frames' command buffers: {}",
                  vk::to_string(prepare_cmdbufs_result));
        return false;
    }
    for (u32 i = 0; i < NumGameFrames; i++) {
        game_frames[i].id = static_cast<u8>(i);
        game_frames[i].cmdbuf = prepare_cmdbufs[i];
        free_frames.push_back(&game_frames[i]);
    }
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, semaphore] =
        device.createSemaphoreUnique(semaphore_chain.get<vk::SemaphoreCreateInfo>());
    if (semaphore_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create the frames' semaphore: {}",
                  vk::to_string(semaphore_result));
        return false;
    }
    ready_semaphore = std::move(semaphore);
    pp_pass.Create(device, swapchain->GetSurfaceFormat().format);

    ImGui::Layer::AddLayer(Common::Singleton<Core::Devtools::Layer>::Instance());
    ImGui::Core::Initialize(*instance, window, swapchain->GetImageCount(),
                            swapchain->GetSurfaceFormat().format);
    imgui_started = true;

    if (!EmulatorSettings.IsNullGPU()) {
        LOG_WARNING(Render_Vulkan, "The rasterizer only compiles shaders yet: only what the "
                                   "CPU writes to the flipped buffers is seen");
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
    if (device) {
        // The frames' presents and preparations end first.
        const auto result = device.waitIdle();
        if (result != vk::Result::eSuccess) {
            LOG_WARNING(Render_Vulkan, "Failed to wait for the device: {}", vk::to_string(result));
        }
        // The frames' ImGui textures are removed before ImGui shuts down.
        for (auto& frame : game_frames) {
            DestroyFrame(frame);
            DestroyUpload(frame);
        }
    }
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
    ready_semaphore.reset();
    prepare_pool.reset();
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

    // The game frame shown: drawn by ImGui once the post-process pass has drawn it.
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
                .subresourceRange = ColorRange,
            };
            cmdbuf.pipelineBarrier2(vk::DependencyInfo{
                .imageMemoryBarrierCount = 1,
                .pImageMemoryBarriers = &to_read,
            });
            game_frame->shader_read = true;
        }
    }

    const vk::Image image = swapchain->Image();
    const vk::ImageMemoryBarrier2 to_attachment = {
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = image,
        .subresourceRange = ColorRange,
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

    DebugState.output_resolution = {extent.width, extent.height};
    const ImGuiID dockId = ImGui::Core::NewFrame(!flipped);
    { // Draw the game
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
        ImGui::SetNextWindowDockID(dockId, ImGuiCond_Once);
        if (ImGui::Begin("Display##game_display", nullptr, ImGuiWindowFlags_NoNav)) {
            // The frames that come are made for the content area's size.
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
    if (flipped) {
        DebugState.IncFlipFrameNum();
    }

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
        .subresourceRange = ColorRange,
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
            .semaphore = *ready_semaphore,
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
    // The threads that flip submit to the graphics queue too.
    std::unique_lock queue_lock{queue_mutex};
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
    ASSERT_MSG(submit_result == vk::Result::eSuccess, "Failed to submit the frame: {}",
               vk::to_string(submit_result));

    swapchain->Present();
    queue_lock.unlock();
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
    // There's no GPU thread yet: the frame is prepared on the thread that flips.
    return PrepareFrame(attribute, address);
}

u64 Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttribute2& attribute, VAddr address) {
    std::scoped_lock prepare_lock{prepare_mutex};
    const VideoCore::DisplayBuffer buffer{
        .data = reinterpret_cast<const void*>(address),
        .pixel_format = attribute.pixel_format,
        .tiling_mode = attribute.tiling_mode,
        .width = attribute.width,
        .height = attribute.height,
        .pitch = attribute.pitch_in_pixel != 0 ? attribute.pitch_in_pixel : attribute.width,
    };
    const vk::Format view_format = GetFrameViewFormat(attribute.pixel_format);
    const bool readable = view_format != vk::Format::eUndefined &&
                          VideoCore::GetDisplayFormat(attribute.pixel_format) !=
                              VideoCore::DisplayFormat::Unsupported &&
                          (attribute.tiling_mode == Libraries::VideoOut::TilingModeTile ||
                           attribute.tiling_mode == Libraries::VideoOut::TilingModeLinear) &&
                          attribute.width != 0 && attribute.height != 0;
    if (!readable) {
        if (unsupported_format != attribute.pixel_format ||
            unsupported_tiling != attribute.tiling_mode) {
            unsupported_format = attribute.pixel_format;
            unsupported_tiling = attribute.tiling_mode;
            LOG_WARNING(Render_Vulkan, "Can't show pixel format {:#x} with tiling mode {} yet",
                        attribute.pixel_format, attribute.tiling_mode);
        }
        std::scoped_lock lock{frames_mutex};
        const u64 tag = next_frame_tag++;
        prepared_frames.emplace_back(tag, nullptr);
        return tag;
    }

    Frame* frame = GetRenderFrame();
    // Until there's a texture cache: the buffer's image, read on the CPU.
    if (!PrepareUpload(*frame, attribute.width, attribute.height, view_format) ||
        !VideoCore::ReadDisplayBuffer(
            buffer,
            {frame->upload_pixels, static_cast<size_t>(attribute.width) * attribute.height})) {
        std::scoped_lock lock{frames_mutex};
        free_frames.push_back(frame);
        free_cv.notify_all();
        const u64 tag = next_frame_tag++;
        prepared_frames.emplace_back(tag, nullptr);
        return tag;
    }
    expected_ratio = static_cast<float>(attribute.width) / static_cast<float>(attribute.height);

    const vk::CommandBuffer cmdbuf = frame->cmdbuf;
    Check<"begin the game frame">(cmdbuf.begin(vk::CommandBufferBeginInfo{
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    }));
    const vk::ImageMemoryBarrier2 to_copy = {
        .srcStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .image = frame->upload_image,
        .subresourceRange = ColorRange,
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &to_copy,
    });
    const vk::BufferImageCopy copy = {
        .imageSubresource = ColorLayers,
        .imageExtent = {attribute.width, attribute.height, 1},
    };
    cmdbuf.copyBufferToImage(frame->upload_buffer, frame->upload_image,
                             vk::ImageLayout::eTransferDstOptimal, copy);
    const std::array pre_barriers = {
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = frame->upload_image,
            .subresourceRange = ColorRange,
        },
        vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .image = frame->image,
            .subresourceRange = ColorRange,
        },
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = static_cast<u32>(pre_barriers.size()),
        .pImageMemoryBarriers = pre_barriers.data(),
    });

    pp_pass.Render(cmdbuf, frame->upload_view, {attribute.width, attribute.height}, *frame,
                   pp_settings);
    Check<"end the game frame">(cmdbuf.end());

    // Submitted marking the frame drawn at its tick.
    frame->ready_tick = ++ready_tick;
    frame->shader_read = false;
    const vk::SemaphoreSubmitInfo signal_info = {
        .semaphore = *ready_semaphore,
        .value = frame->ready_tick,
        .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
    };
    const vk::CommandBufferSubmitInfo cmdbuf_info = {
        .commandBuffer = cmdbuf,
    };
    {
        std::scoped_lock queue_lock{queue_mutex};
        Check<"submit the game frame">(instance->GetGraphicsQueue().submit2(vk::SubmitInfo2{
            .commandBufferInfoCount = 1,
            .pCommandBufferInfos = &cmdbuf_info,
            .signalSemaphoreInfoCount = 1,
            .pSignalSemaphoreInfos = &signal_info,
        }));
    }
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
            ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                       "Device lost during waiting for a frame");
            if (result == vk::Result::eSuccess) {
                frame->present_done = nullptr;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    // A frame whose flip never showed was never presented: its drawing ends too.
    if (frame->ready_tick != 0) {
        const vk::Semaphore semaphore = *ready_semaphore;
        Check<"wait for a game frame">(device.waitSemaphores(
            vk::SemaphoreWaitInfo{
                .semaphoreCount = 1,
                .pSemaphores = &semaphore,
                .pValues = &frame->ready_tick,
            },
            UINT64_MAX));
    }

    const u32 width = expected_frame_width;
    const u32 height = expected_frame_height;
    if (frame->width != width || frame->height != height || !frame->image) {
        RecreateFrame(frame, width, height);
    }
    return frame;
}

std::optional<u32> Presenter::FindMemoryType(u32 type_bits,
                                             vk::MemoryPropertyFlags properties) const {
    const auto memory = instance->GetPhysicalDevice().getMemoryProperties();
    for (u32 i = 0; i < memory.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) != 0 &&
            (memory.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return std::nullopt;
}

void Presenter::DestroyFrame(Frame& frame) {
    const vk::Device device = instance->GetDevice();
    if (frame.imgui_texture) {
        ImGui::Vulkan::RemoveTexture(frame.imgui_texture);
        frame.imgui_texture = nullptr;
    }
    if (frame.image_view) {
        device.destroyImageView(frame.image_view);
        frame.image_view = nullptr;
    }
    if (frame.image) {
        device.destroyImage(frame.image);
        frame.image = nullptr;
    }
    if (frame.memory) {
        device.freeMemory(frame.memory);
        frame.memory = nullptr;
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
                 vk::ImageUsageFlagBits::eSampled,
    };
    // Until there's an allocator: its own device memory.
    frame->image = Check<"create frame image">(device.createImage(image_info));
    const auto needs = device.getImageMemoryRequirements(frame->image);
    const auto type =
        FindMemoryType(needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
    ASSERT_MSG(type.has_value(), "No device memory for a frame image");
    frame->memory = Check<"allocate frame image">(device.allocateMemory(vk::MemoryAllocateInfo{
        .allocationSize = needs.size,
        .memoryTypeIndex = *type,
    }));
    Check<"bind frame image">(device.bindImageMemory(frame->image, frame->memory, 0));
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
    frame->imgui_texture = ImGui::Vulkan::AddTexture(view, vk::ImageLayout::eShaderReadOnlyOptimal);
    frame->width = width;
    frame->height = height;
}

void Presenter::DestroyUpload(Frame& frame) {
    const vk::Device device = instance->GetDevice();
    if (frame.upload_pixels != nullptr) {
        device.unmapMemory(frame.upload_buffer_memory);
    }
    if (frame.upload_buffer) {
        device.destroyBuffer(frame.upload_buffer);
    }
    if (frame.upload_buffer_memory) {
        device.freeMemory(frame.upload_buffer_memory);
    }
    if (frame.upload_view) {
        device.destroyImageView(frame.upload_view);
    }
    if (frame.upload_image) {
        device.destroyImage(frame.upload_image);
    }
    if (frame.upload_image_memory) {
        device.freeMemory(frame.upload_image_memory);
    }
    frame.upload_pixels = nullptr;
    frame.upload_buffer = nullptr;
    frame.upload_buffer_memory = nullptr;
    frame.upload_view = nullptr;
    frame.upload_image = nullptr;
    frame.upload_image_memory = nullptr;
    frame.upload_width = 0;
    frame.upload_height = 0;
    frame.upload_format = vk::Format::eUndefined;
}

bool Presenter::PrepareUpload(Frame& frame, u32 width, u32 height, vk::Format format) {
    if (frame.upload_image && frame.upload_width == width && frame.upload_height == height &&
        frame.upload_format == format) {
        return true;
    }
    DestroyUpload(frame);
    const vk::Device device = instance->GetDevice();
    const vk::DeviceSize size = static_cast<vk::DeviceSize>(width) * height * sizeof(u32);

    auto [buffer_result, buffer] = device.createBuffer(vk::BufferCreateInfo{
        .size = size,
        .usage = vk::BufferUsageFlagBits::eTransferSrc,
        .sharingMode = vk::SharingMode::eExclusive,
    });
    if (buffer_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create an upload buffer: {}",
                  vk::to_string(buffer_result));
        return false;
    }
    frame.upload_buffer = buffer;
    const auto buffer_needs = device.getBufferMemoryRequirements(buffer);
    const auto buffer_type =
        FindMemoryType(buffer_needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eHostVisible |
                                                        vk::MemoryPropertyFlagBits::eHostCoherent);
    if (!buffer_type) {
        LOG_ERROR(Render_Vulkan, "No host visible memory for an upload buffer");
        DestroyUpload(frame);
        return false;
    }
    auto [buffer_memory_result, buffer_memory] = device.allocateMemory(vk::MemoryAllocateInfo{
        .allocationSize = buffer_needs.size,
        .memoryTypeIndex = *buffer_type,
    });
    if (buffer_memory_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to allocate an upload buffer: {}",
                  vk::to_string(buffer_memory_result));
        DestroyUpload(frame);
        return false;
    }
    frame.upload_buffer_memory = buffer_memory;
    void* mapped = nullptr;
    if (device.bindBufferMemory(buffer, buffer_memory, 0) != vk::Result::eSuccess ||
        device.mapMemory(buffer_memory, 0, size, {}, &mapped) != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to map an upload buffer");
        DestroyUpload(frame);
        return false;
    }
    frame.upload_pixels = static_cast<u32*>(mapped);

    auto [image_result, image] = device.createImage(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    if (image_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create an upload image: {}",
                  vk::to_string(image_result));
        DestroyUpload(frame);
        return false;
    }
    frame.upload_image = image;
    const auto image_needs = device.getImageMemoryRequirements(image);
    const auto image_type =
        FindMemoryType(image_needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
    if (!image_type) {
        LOG_ERROR(Render_Vulkan, "No device memory for an upload image");
        DestroyUpload(frame);
        return false;
    }
    auto [image_memory_result, image_memory] = device.allocateMemory(vk::MemoryAllocateInfo{
        .allocationSize = image_needs.size,
        .memoryTypeIndex = *image_type,
    });
    if (image_memory_result != vk::Result::eSuccess ||
        device.bindImageMemory(image, image_memory, 0) != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to allocate an upload image");
        if (image_memory_result == vk::Result::eSuccess) {
            frame.upload_image_memory = image_memory;
        }
        DestroyUpload(frame);
        return false;
    }
    frame.upload_image_memory = image_memory;
    // Alpha is left out of the frame, as shadPS4 leaves it out to avoid blending with the UI.
    auto [view_result, view] = device.createImageView(vk::ImageViewCreateInfo{
        .image = image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .components = {.a = vk::ComponentSwizzle::eOne},
        .subresourceRange = ColorRange,
    });
    if (view_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create an upload view: {}", vk::to_string(view_result));
        DestroyUpload(frame);
        return false;
    }
    frame.upload_view = view;
    frame.upload_width = width;
    frame.upload_height = height;
    frame.upload_format = format;
    return true;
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
