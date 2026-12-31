// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <SDL3/SDL_hints.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "core/libraries/agc/agc.h"
#include "sdl_window.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/hit_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/shader_map.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/blit_helper.h"

#include "running_game.h"
#include "test_programs.h"
#include "vulkan_window.h"

using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;

namespace {

using namespace TestPrograms;

// The descriptors' layouts, as the PS5's are.
TEST(Ps5Descriptors, Gfx10Formats) {
    EXPECT_EQ(AmdGpu::Gfx10Format(0).data_format, DataFormat::FormatInvalid);
    EXPECT_EQ(AmdGpu::Gfx10Format(1).data_format, DataFormat::Format8);
    EXPECT_EQ(AmdGpu::Gfx10Format(1).num_format, NumberFormat::Unorm);
    EXPECT_EQ(AmdGpu::Gfx10Format(13).data_format, DataFormat::Format16);
    EXPECT_EQ(AmdGpu::Gfx10Format(13).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format32Float).data_format, DataFormat::Format32);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format32Float).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(30).data_format, DataFormat::Format10_11_11);
    EXPECT_EQ(AmdGpu::Gfx10Format(43).data_format, DataFormat::Format11_11_10);
    EXPECT_EQ(AmdGpu::Gfx10Format(43).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(44).data_format, DataFormat::Format10_10_10_2);
    EXPECT_EQ(AmdGpu::Gfx10Format(50).data_format, DataFormat::Format2_10_10_10);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format8_8_8_8Unorm).data_format, DataFormat::Format8_8_8_8);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format8_8_8_8Unorm).num_format, NumberFormat::Unorm);
    EXPECT_EQ(AmdGpu::Gfx10Format(61).num_format, NumberFormat::Sint);
    EXPECT_EQ(AmdGpu::Gfx10Format(64).data_format, DataFormat::Format32_32);
    EXPECT_EQ(AmdGpu::Gfx10Format(71).data_format, DataFormat::Format16_16_16_16);
    EXPECT_EQ(AmdGpu::Gfx10Format(71).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(Format32_32_32Float).data_format, DataFormat::Format32_32_32);
    EXPECT_EQ(AmdGpu::Gfx10Format(77).data_format, DataFormat::Format32_32_32_32);
    EXPECT_EQ(AmdGpu::Gfx10Format(77).num_format, NumberFormat::Float);
    EXPECT_EQ(AmdGpu::Gfx10Format(78).data_format, DataFormat::FormatInvalid);
    EXPECT_EQ(AmdGpu::Gfx10Format(130).data_format, DataFormat::Format8_8_8_8);
    EXPECT_EQ(AmdGpu::Gfx10Format(130).num_format, NumberFormat::Srgb);
    EXPECT_EQ(AmdGpu::Gfx10Format(133).data_format, DataFormat::Format5_6_5);
    EXPECT_EQ(AmdGpu::Gfx10Format(169).data_format, DataFormat::FormatBc1);
    EXPECT_EQ(AmdGpu::Gfx10Format(170).num_format, NumberFormat::Srgb);
    EXPECT_EQ(AmdGpu::Gfx10Format(176).data_format, DataFormat::FormatBc4);
    EXPECT_EQ(AmdGpu::Gfx10Format(176).num_format, NumberFormat::Snorm);
    EXPECT_EQ(AmdGpu::Gfx10Format(182).data_format, DataFormat::FormatBc7);
    EXPECT_EQ(AmdGpu::Gfx10Format(182).num_format, NumberFormat::Srgb);
    EXPECT_EQ(AmdGpu::Gfx10Format(183).data_format, DataFormat::FormatInvalid);
}

TEST(Ps5Descriptors, BufferLayout) {
    // A V# as a game writes it: a 48-bit address, a stride of 12, 7 records, XYZ1, the
    // format 32_32_32_FLOAT and the index stride 3.
    const std::array<u32, 4> words = {0x89ABCDEF, 0x000C4567, 7,
                                      0x3AC | (Format32_32_32Float << 12) | (3u << 21)};
    AmdGpu::Buffer buffer;
    std::memcpy(&buffer, words.data(), sizeof(buffer));
    EXPECT_EQ(buffer.base_address, 0x456789ABCDEFULL);
    EXPECT_EQ(buffer.GetStride(), 12u);
    EXPECT_EQ(buffer.num_records, 7u);
    EXPECT_EQ(buffer.GetSize(), 84u);
    EXPECT_EQ(buffer.format, Format32_32_32Float);
    EXPECT_EQ(buffer.GetDataFmt(), DataFormat::Format32_32_32);
    EXPECT_EQ(buffer.GetNumberFmt(), NumberFormat::Float);
    EXPECT_EQ(buffer.index_stride, 3u);
    EXPECT_EQ(buffer.GetIndexStride(), 64u);
    EXPECT_EQ(buffer.GetElementSize(), 4u);
    const auto dst = buffer.DstSelect();
    EXPECT_EQ(dst.r, AmdGpu::CompSwizzle::Red);
    EXPECT_EQ(dst.g, AmdGpu::CompSwizzle::Green);
    EXPECT_EQ(dst.b, AmdGpu::CompSwizzle::Blue);
    EXPECT_EQ(dst.a, AmdGpu::CompSwizzle::One);
    EXPECT_TRUE(buffer.Valid());
    EXPECT_FALSE(buffer.swizzle_enable);
}

TEST(Ps5Descriptors, ImageLayout) {
    // A T# of a 1280x720 2D image with 11 levels, 8_8_8_8_UNORM and the RGBA swizzle,
    // tiled, at 0x12'3456'7800.
    std::array<u32, 8> words{};
    words[0] = 0x34567800 >> 8 | (0x12u << 24);
    words[1] = (Format8_8_8_8Unorm << 20) | (1279u & 3) << 30;
    words[2] = (1279u >> 2) | (719u << 14) | (1u << 31);
    words[3] = 0xFAC | (10u << 16) | (9u << 20) | (9u << 28);
    AmdGpu::Image image;
    std::memcpy(&image, words.data(), sizeof(image));
    EXPECT_EQ(image.Address(), 0x1234567800ULL);
    EXPECT_EQ(image.Width(), 1279u);
    EXPECT_EQ(image.Pitch(), 1280u);
    EXPECT_EQ(image.height, 719u);
    EXPECT_EQ(image.GetType(), AmdGpu::ImageType::Color2D);
    EXPECT_EQ(image.GetDataFmt(), DataFormat::Format8_8_8_8);
    EXPECT_EQ(image.GetNumberFmt(), NumberFormat::Unorm);
    EXPECT_EQ(image.NumLevels(), 11u);
    EXPECT_EQ(image.NumLayers(), 1u);
    EXPECT_TRUE(image.IsTiled());
    EXPECT_TRUE(image.Valid());
    const auto dst = image.DstSelect();
    EXPECT_EQ(dst.r, AmdGpu::CompSwizzle::Red);
    EXPECT_EQ(dst.a, AmdGpu::CompSwizzle::Alpha);

    // A 2D array's last layer is its depth field, and its first is base_array.
    words[3] = 0xFAC | (13u << 28);
    words[4] = 5u | (2u << 16);
    std::memcpy(&image, words.data(), sizeof(image));
    EXPECT_EQ(image.GetType(), AmdGpu::ImageType::Color2DArray);
    EXPECT_EQ(image.NumLayers(), 6u);
    EXPECT_EQ(image.base_array, 2u);
    EXPECT_EQ(image.NumViewLayers(true), 4u);
    EXPECT_FALSE(image.IsTiled());

    // A null T# is a linear 2D image.
    const auto null_color = AmdGpu::Image::Null(false);
    EXPECT_EQ(null_color.GetDataFmt(), DataFormat::Format8_8_8_8);
    EXPECT_FALSE(null_color.IsTiled());
    EXPECT_EQ(AmdGpu::Image::Null(true).GetDataFmt(), DataFormat::Format32);
    EXPECT_EQ(AmdGpu::Image::Null(true).GetNumberFmt(), NumberFormat::Float);

    // A cube's depth is its last face: this one has 6 layers.
    image.type = static_cast<u64>(AmdGpu::ImageType::Cube);
    image.depth = 5;
    image.base_array = 0;
    EXPECT_EQ(image.NumLayers(), 6u);
    EXPECT_EQ(image.NumViewLayers(true), 6u);
}

TEST(Ps5Descriptors, ShaderProgramUserData) {
    // The PS5's 32 user data: the count's top bit is RSRC2's bit 27.
    AmdGpu::ShaderProgram program{};
    program.settings.num_user_regs = 8;
    EXPECT_EQ(program.NumUserRegs(), 8u);
    std::array<u32, 4> words{};
    std::memcpy(words.data(), &program, sizeof(words));
    EXPECT_EQ(words[3], 8u << 1);
    words[3] |= 1u << 27;
    std::memcpy(&program, words.data(), sizeof(words));
    EXPECT_EQ(program.NumUserRegs(), 40u);
    words[2] = 1u << 29;
    std::memcpy(&program, words.data(), sizeof(words));
    EXPECT_EQ(program.settings.gs_vgpr_comp_cnt, 1u);
}

TEST(ShaderMap, AddFindReset) {
    AmdGpu::ShaderMapReset();
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
    AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 64, .hash = 0x1234, .attrib_table_ud = 6});
    AmdGpu::ShaderMapAdd(0x2000, {.code_size_bytes = 32, .hash = 0x5678});
    const auto found = AmdGpu::ShaderMapFind(0x1000);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->code_size_bytes, 64u);
    EXPECT_EQ(found->hash, 0x1234u);
    EXPECT_EQ(found->attrib_table_ud, 6);
    EXPECT_EQ(found->buffer_table_ud, -1);
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1004).has_value());
    AmdGpu::ShaderMapAdd(0x1000, {.code_size_bytes = 16, .hash = 0x9999});
    EXPECT_EQ(AmdGpu::ShaderMapFind(0x1000)->hash, 0x9999u);
    AmdGpu::ShaderMapReset();
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x1000).has_value());
    EXPECT_FALSE(AmdGpu::ShaderMapFind(0x2000).has_value());
}

// The pipeline cache compiling a draw's shaders on a Vulkan device with the validation layer,
// as the game's draws do: lavapipe, say. The tests are skipped without one.
class ShaderCompileTest : public ::testing::Test {
protected:
    void SetUp() override {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        if (!CanMakeVulkanWindows()) {
            GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
        }
        // SDL names the instance's extensions once its video is up, which a window does.
        window = Frontend::WindowSDL::Create(64, 64, "shadPS5 shader test");
        ASSERT_NE(window, nullptr);
        instance = Vulkan::Instance::Create(-1, true);
        if (instance == nullptr) {
            GTEST_SKIP() << "no Vulkan device";
        }
        gpu = std::make_unique<AmdGpu::Oberon>();
        scheduler = std::make_unique<Vulkan::Scheduler>(*instance);
        runtime = std::make_unique<Vulkan::Runtime>(*instance, *scheduler);
        // The page shift's the buffer cache's, which the flat buffer's reads use: 2 GB here.
        cache = std::make_unique<Vulkan::PipelineCache>(*instance, *scheduler, gpu.get(), 31);
        AmdGpu::ShaderMapReset();
        errors = Vulkan::ValidationErrorCount();
    }

    void TearDown() override {
        pipeline.reset();
        pipeline_layout.reset();
        set_layout.reset();
        cache.reset();
        runtime.reset();
        scheduler.reset();
        gpu.reset();
        instance.reset();
        window.reset();
        AmdGpu::ShaderMapReset();
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    }

    AmdGpu::Regs& Regs() {
        return gpu->regs;
    }

    // A pixel shader writing color buffer 0, of 8_8_8_8 unorm, with one interpolated input.
    void SetPixelShader(std::span<const u32> code, u32 num_user_regs, u32 export_format) {
        const auto address = reinterpret_cast<VAddr>(code.data());
        AmdGpu::ShaderMapAdd(address, {.code_size_bytes = static_cast<u32>(code.size_bytes()),
                                       .hash = 0x5000 + address % 0x1000});
        auto& regs = Regs();
        regs.ps_program.address = address >> 8;
        regs.ps_program.settings.num_vgprs = 1;
        regs.ps_program.settings.num_user_regs = num_user_regs;
        regs.ps_input_ena.persp_center_ena = 1;
        regs.ps_input_addr.persp_center_ena = 1;
        regs.num_interp = 1;
        regs.color_control.mode = AmdGpu::ColorControl::OperationMode::Normal;
        regs.color_target_mask.raw = 0xF;
        regs.color_shader_mask.raw = 0xF;
        regs.color_export_format.raw = export_format;
        regs.color_buffers[0].base_address = 0x100;
        regs.color_buffers[0].info.format = u32(DataFormat::Format8_8_8_8);
    }

    // An NGG vertex shader, its tables in user data 4 and 6 when it fetches.
    void SetVertexShader(std::span<const u32> code, bool fetches) {
        const auto address = reinterpret_cast<VAddr>(code.data());
        AmdGpu::ShaderMapEntry entry{.code_size_bytes = static_cast<u32>(code.size_bytes()),
                                     .hash = 0x6000 + address % 0x1000};
        if (fetches) {
            entry.attrib_table_ud = 6;
            entry.buffer_table_ud = 4;
            entry.input_semantics = semantics;
        }
        AmdGpu::ShaderMapAdd(address, entry);
        auto& regs = Regs();
        regs.stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x02002000);
        regs.es_program_address = address >> 8;
        regs.gs_program.settings.num_vgprs = 3;
        regs.gs_program.settings.num_user_regs = 8;
        std::span<u32> ud{regs.gs_program.user_data};
        Put(ud, 0, MakeBuffer(constants.data(), 0, sizeof(constants), Format32Float));
        Put(ud, 4, buffer_table.data());
        Put(ud, 6, attrib_table.data());
    }

    // The texture, sampler and constant buffer the textured pixel shader reads.
    void SetTextureUserData() {
        std::span<u32> ud{Regs().ps_program.user_data};
        std::array<u32, 8> tsharp{};
        tsharp[0] = static_cast<u32>(reinterpret_cast<VAddr>(texels.data()) >> 8);
        tsharp[1] = static_cast<u32>(reinterpret_cast<VAddr>(texels.data()) >> 40) |
                    (Format8_8_8_8Unorm << 20) | (3u << 30);
        tsharp[2] = 1u | (7u << 14) | (1u << 31);
        tsharp[3] = 0xFAC | (9u << 28);
        Put(ud, 0, tsharp);
        Put(ud, 12, MakeBuffer(constants.data(), 0, sizeof(constants), Format32Float));
    }

    // The vertex attribute semantic 0 reads: 3 floats from buffer 0, at offset 0.
    void SetVertexTables() {
        constexpr u32 AttribFormat = (Format32_32_32Float << 2) | 2;
        attrib_table[0] = 0 | (AttribFormat << 5);
        const auto buffer = MakeBuffer(vertices.data(), 12, 3, Format32Float);
        std::memcpy(buffer_table.data(), &buffer, sizeof(buffer));
    }

    bool Compile() {
        return cache->RefreshGraphicsKey();
    }

    const Shader::Info* StageInfo(Shader::SwStage stage) {
        return cache->GetStageInfos()[static_cast<u32>(stage)];
    }

    vk::ShaderModule StageModule(Shader::SwStage stage) {
        return cache->GetStageModules()[static_cast<u32>(stage)];
    }

    bool NoValidationErrors() const {
        return Vulkan::ValidationErrorCount() == errors;
    }

    // A graphics pipeline of the stages, as shadPS4's GraphicsPipeline lays out their
    // descriptors, for lavapipe to compile: the vertex input reads vertices.
    vk::Result BuildPipeline() {
        return CreatePipeline(vk::Format::eR8G8B8A8Unorm, true);
    }

    vk::Result CreatePipeline(vk::Format color_format, bool vertex_input) {
        const auto device = instance->GetDevice();
        std::vector<vk::DescriptorSetLayoutBinding> bindings;
        std::vector<vk::PipelineShaderStageCreateInfo> stages;
        u32 binding = 0;
        for (const auto stage : {Shader::SwStage::Fragment, Shader::SwStage::Vertex}) {
            const auto* info = StageInfo(stage);
            if (info == nullptr) {
                continue;
            }
            const auto bit = stage == Shader::SwStage::Fragment ? vk::ShaderStageFlagBits::eFragment
                                                                : vk::ShaderStageFlagBits::eVertex;
            for (size_t i = 0; i < info->buffers.size(); i++) {
                bindings.push_back({binding++, vk::DescriptorType::eStorageBuffer, 1, bit});
            }
            for (const auto& image : info->images) {
                bindings.push_back({binding++,
                                    image.is_written ? vk::DescriptorType::eStorageImage
                                                     : vk::DescriptorType::eSampledImage,
                                    1, bit});
            }
            for (size_t i = 0; i < info->samplers.size(); i++) {
                bindings.push_back({binding++, vk::DescriptorType::eSampler, 1, bit});
            }
            stages.push_back({.stage = bit, .module = StageModule(stage), .pName = "main"});
        }
        set_bindings = bindings;
        auto [set_result, set] = device.createDescriptorSetLayoutUnique(
            {.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
             .bindingCount = static_cast<u32>(bindings.size()),
             .pBindings = bindings.data()});
        if (set_result != vk::Result::eSuccess) {
            return set_result;
        }
        set_layout = std::move(set);
        const vk::PushConstantRange push_constants = {
            .stageFlags = vk::ShaderStageFlagBits::eAllGraphics,
            .offset = 0,
            .size = sizeof(Shader::PushData),
        };
        const vk::DescriptorSetLayout set_layouts[] = {*set_layout};
        auto [layout_result, layout] =
            device.createPipelineLayoutUnique({.setLayoutCount = 1,
                                               .pSetLayouts = set_layouts,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push_constants});
        if (layout_result != vk::Result::eSuccess) {
            return layout_result;
        }
        pipeline_layout = std::move(layout);
        const vk::VertexInputBindingDescription vertex_binding = {0, 12,
                                                                  vk::VertexInputRate::eVertex};
        const vk::VertexInputAttributeDescription vertex_attribute = {
            0, 0, vk::Format::eR32G32B32Sfloat, 0};
        const vk::PipelineVertexInputStateCreateInfo vertex_input_state = {
            .vertexBindingDescriptionCount = vertex_input ? 1u : 0u,
            .pVertexBindingDescriptions = &vertex_binding,
            .vertexAttributeDescriptionCount = vertex_input ? 1u : 0u,
            .pVertexAttributeDescriptions = &vertex_attribute,
        };
        const vk::PipelineInputAssemblyStateCreateInfo input_assembly = {
            .topology = vk::PrimitiveTopology::eTriangleList};
        const vk::PipelineViewportStateCreateInfo viewport = {.viewportCount = 1,
                                                              .scissorCount = 1};
        const vk::PipelineRasterizationStateCreateInfo rasterization = {.lineWidth = 1.0f};
        const vk::PipelineMultisampleStateCreateInfo multisample = {
            .rasterizationSamples = vk::SampleCountFlagBits::e1};
        const vk::PipelineColorBlendAttachmentState blend_attachment = {
            .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                              vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA};
        const vk::PipelineColorBlendStateCreateInfo blend = {.attachmentCount = 1,
                                                             .pAttachments = &blend_attachment};
        const vk::DynamicState dynamic_states[] = {vk::DynamicState::eViewport,
                                                   vk::DynamicState::eScissor};
        const vk::PipelineDynamicStateCreateInfo dynamic = {.dynamicStateCount = 2,
                                                            .pDynamicStates = dynamic_states};
        const vk::PipelineRenderingCreateInfo rendering = {
            .colorAttachmentCount = 1, .pColorAttachmentFormats = &color_format};
        const vk::GraphicsPipelineCreateInfo pipeline_ci = {
            .pNext = &rendering,
            .stageCount = static_cast<u32>(stages.size()),
            .pStages = stages.data(),
            .pVertexInputState = &vertex_input_state,
            .pInputAssemblyState = &input_assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &rasterization,
            .pMultisampleState = &multisample,
            .pColorBlendState = &blend,
            .pDynamicState = &dynamic,
            .layout = *pipeline_layout,
        };
        auto [result, created] = device.createGraphicsPipelineUnique({}, pipeline_ci);
        pipeline = std::move(created);
        return result;
    }

    // Memory of the type the requirements allow with the properties.
    vk::UniqueDeviceMemory Allocate(vk::MemoryRequirements requirements,
                                    vk::MemoryPropertyFlags flags) {
        const auto properties = instance->GetPhysicalDevice().getMemoryProperties();
        for (u32 type = 0; type < properties.memoryTypeCount; type++) {
            if ((requirements.memoryTypeBits & (1u << type)) != 0 &&
                (properties.memoryTypes[type].propertyFlags & flags) == flags) {
                auto [result, memory] = instance->GetDevice().allocateMemoryUnique(
                    {.allocationSize = requirements.size, .memoryTypeIndex = type});
                return result == vk::Result::eSuccess ? std::move(memory)
                                                      : vk::UniqueDeviceMemory{};
            }
        }
        return {};
    }

    // Draws the stages' triangle on a pixel of 32-bit uints, with every storage buffer the
    // pixel shader's flattened user data, and reads the pixel back.
    std::optional<std::array<u32, 4>> Render() {
        if (CreatePipeline(vk::Format::eR32G32B32A32Uint, false) != vk::Result::eSuccess) {
            return std::nullopt;
        }
        const auto device = instance->GetDevice();
        constexpr auto HostFlags =
            vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;

        // The pixel, and a buffer to read it back into.
        auto [image_result, image] = device.createImageUnique({
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR32G32B32A32Uint,
            .extent = {1, 1, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage =
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
        });
        if (image_result != vk::Result::eSuccess) {
            return std::nullopt;
        }
        auto image_memory = Allocate(device.getImageMemoryRequirements(*image), {});
        if (!image_memory ||
            device.bindImageMemory(*image, *image_memory, 0) != vk::Result::eSuccess) {
            return std::nullopt;
        }
        const vk::ImageSubresourceRange range = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        auto [view_result, view] =
            device.createImageViewUnique({.image = *image,
                                          .viewType = vk::ImageViewType::e2D,
                                          .format = vk::Format::eR32G32B32A32Uint,
                                          .subresourceRange = range});
        if (view_result != vk::Result::eSuccess) {
            return std::nullopt;
        }
        const auto make_buffer = [&](vk::DeviceSize size, vk::BufferUsageFlags usage) {
            auto [result, buffer] = device.createBufferUnique({.size = size, .usage = usage});
            EXPECT_EQ(result, vk::Result::eSuccess);
            auto memory = Allocate(device.getBufferMemoryRequirements(*buffer), HostFlags);
            EXPECT_EQ(device.bindBufferMemory(*buffer, *memory, 0), vk::Result::eSuccess);
            return std::pair{std::move(buffer), std::move(memory)};
        };
        auto [readback, readback_memory] = make_buffer(16, vk::BufferUsageFlagBits::eTransferDst);
        auto [flat, flat_memory] = make_buffer(4096, vk::BufferUsageFlagBits::eStorageBuffer);
        {
            const auto* ps = StageInfo(Shader::SwStage::Fragment);
            auto [map_result, data] = device.mapMemory(*flat_memory, 0, 4096);
            EXPECT_EQ(map_result, vk::Result::eSuccess);
            std::memset(data, 0, 4096);
            std::memcpy(data, ps->flattened_ud_buf.data(),
                        ps->flattened_ud_buf.size() * sizeof(u32));
            device.unmapMemory(*flat_memory);
        }

        // One draw, as the presenter records its frames.
        auto [pool_result, pool] = device.createCommandPoolUnique(
            {.queueFamilyIndex = instance->GetGraphicsQueueFamilyIndex()});
        auto [cmdbufs_result, cmdbufs] =
            device.allocateCommandBuffersUnique({.commandPool = *pool,
                                                 .level = vk::CommandBufferLevel::ePrimary,
                                                 .commandBufferCount = 1});
        if (pool_result != vk::Result::eSuccess || cmdbufs_result != vk::Result::eSuccess) {
            return std::nullopt;
        }
        const auto cmdbuf = *cmdbufs[0];
        EXPECT_EQ(cmdbuf.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}),
                  vk::Result::eSuccess);
        const vk::ImageMemoryBarrier2 to_attachment = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe,
            .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .image = *image,
            .subresourceRange = range,
        };
        cmdbuf.pipelineBarrier2(
            {.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_attachment});
        const vk::RenderingAttachmentInfo attachment = {
            .imageView = *view,
            .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue =
                vk::ClearValue{vk::ClearColorValue{}.setUint32({0xDEAD, 0xDEAD, 0xDEAD, 0xDEAD})},
        };
        cmdbuf.beginRendering({.renderArea = {{0, 0}, {1, 1}},
                               .layerCount = 1,
                               .colorAttachmentCount = 1,
                               .pColorAttachments = &attachment});
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
        const vk::DescriptorBufferInfo flat_info = {*flat, 0, vk::WholeSize};
        std::vector<vk::WriteDescriptorSet> writes;
        for (const auto& binding : set_bindings) {
            writes.push_back({.dstBinding = binding.binding,
                              .descriptorCount = 1,
                              .descriptorType = vk::DescriptorType::eStorageBuffer,
                              .pBufferInfo = &flat_info});
        }
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, *pipeline_layout, 0, writes);
        Shader::PushData push_data{
            .xoffset = 0.0f, .yoffset = 0.0f, .xscale = 1.0f, .yscale = 1.0f};
        cmdbuf.pushConstants(*pipeline_layout, vk::ShaderStageFlagBits::eAllGraphics, 0,
                             sizeof(push_data), &push_data);
        cmdbuf.setViewport(0, vk::Viewport{0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f});
        cmdbuf.setScissor(0, vk::Rect2D{{0, 0}, {1, 1}});
        cmdbuf.draw(3, 1, 0, 0);
        cmdbuf.endRendering();
        const vk::ImageMemoryBarrier2 to_transfer = {
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .image = *image,
            .subresourceRange = range,
        };
        cmdbuf.pipelineBarrier2(
            {.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_transfer});
        cmdbuf.copyImageToBuffer(
            *image, vk::ImageLayout::eTransferSrcOptimal, *readback,
            vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                .imageExtent = {1, 1, 1}});
        EXPECT_EQ(cmdbuf.end(), vk::Result::eSuccess);
        auto [fence_result, fence] = device.createFenceUnique({});
        const vk::SubmitInfo submit = {.commandBufferCount = 1, .pCommandBuffers = &cmdbuf};
        if (fence_result != vk::Result::eSuccess ||
            instance->GetGraphicsQueue().submit(submit, *fence) != vk::Result::eSuccess ||
            device.waitForFences(*fence, true, 10'000'000'000ULL) != vk::Result::eSuccess) {
            return std::nullopt;
        }
        std::array<u32, 4> pixel{};
        auto [map_result, data] = device.mapMemory(*readback_memory, 0, 16);
        EXPECT_EQ(map_result, vk::Result::eSuccess);
        std::memcpy(pixel.data(), data, sizeof(pixel));
        device.unmapMemory(*readback_memory);
        return pixel;
    }

    // A pixel shader exporting four uints to a 32_32_32_32 uint color buffer, with the user
    // data, and the triangle's vertex shader.
    void SetRenderShaders(std::span<const u32> ps, std::span<const u32> user_data) {
        SetPixelShader(ps, static_cast<u32>(user_data.size()),
                       u32(AmdGpu::ShaderExportFormat::ABGR_32));
        auto& regs = Regs();
        regs.num_interp = 0;
        regs.color_buffers[0].info.format = u32(DataFormat::Format32_32_32_32);
        regs.color_buffers[0].info.number_type = u32(NumberFormat::Uint);
        std::ranges::copy(user_data, regs.ps_program.user_data.begin());
        SetVertexShader(VsTriangle, false);
        regs.gs_program.settings.num_user_regs = 0;
    }

    std::unique_ptr<Frontend::WindowSDL> window;
    std::unique_ptr<Vulkan::Instance> instance;
    std::unique_ptr<AmdGpu::Oberon> gpu;
    std::unique_ptr<Vulkan::Scheduler> scheduler;
    std::unique_ptr<Vulkan::Runtime> runtime;
    std::unique_ptr<Vulkan::PipelineCache> cache;
    u64 errors{};
    std::vector<vk::DescriptorSetLayoutBinding> set_bindings;
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniquePipeline pipeline;

    // Semantic 0, in hardware slot 9, 3 components.
    std::array<u32, 1> semantics = {0 | (9u << 8) | (3u << 16)};
    std::array<u32, 4> attrib_table{};
    alignas(16) std::array<u32, 16> buffer_table{};
    alignas(16) std::array<float, 16> constants{};
    alignas(16) std::array<float, 9> vertices{};
    alignas(256) std::array<u32, 64> texels{};
};

TEST_F(ShaderCompileTest, ConstantPixelShader) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    const auto* ps = StageInfo(Shader::SwStage::Fragment);
    ASSERT_NE(ps, nullptr);
    EXPECT_EQ(ps->mrt_mask, 1u);
    EXPECT_TRUE(ps->images.empty());
    EXPECT_NE(StageModule(Shader::SwStage::Fragment), vk::ShaderModule{});
    EXPECT_EQ(cache->NumModules(), 2u);
    EXPECT_TRUE(NoValidationErrors());
    EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
    EXPECT_TRUE(NoValidationErrors());
}

// What the recompiler dumps goes to the game's folder, or to the dumps folder without a game.
TEST_F(ShaderCompileTest, DumpsToTheGamesFolder) {
    namespace fs = std::filesystem;
    using Common::FS::PathType;
    const auto saved_dir = Common::FS::GetUserPath(PathType::ShaderDir);
    const auto shader_dir = fs::temp_directory_path() / "shadps5_recompiler_dump_test";
    fs::remove_all(shader_dir);
    fs::create_directories(shader_dir);
    Common::FS::SetUserPath(PathType::ShaderDir, shader_dir);
    EmulatorSettings.SetDumpShaders(true);

    // It reads its color through a pointer, which takes an SRT program.
    alignas(256) static constexpr std::array<u32, 7> PsPointer = {
        0xF4000080, 0xFA000000, // s_load_dword s2, s[0:1], 0x0
        0xBF8C0000,             // s_waitcnt 0
        0x7E000202,             // v_mov_b32 v0, s2
        0xF8001801, 0x00000000, // exp mrt0 v0, off, off, off done vm
        0xBF810000,             // s_endpgm
    };
    const auto color = std::bit_cast<std::array<u32, 2>>(constants.data());
    const auto compile = [&] {
        SetRenderShaders(PsPointer, color);
        EXPECT_TRUE(Compile());
    };
    // The files in a folder, by what follows their hash, and its folders.
    const auto list = [](const fs::path& dir) {
        std::set<std::string> out;
        for (const auto& entry : fs::directory_iterator(dir)) {
            const auto name = entry.path().filename().string();
            out.insert(entry.is_directory() ? name : name.substr(0, 2) + name.substr(21));
        }
        return out;
    };
    std::set<std::string> game_files;
    {
        const RunningGame game{"PPSA01234"};
        compile();
        EXPECT_EQ(list(shader_dir / "dumps"), std::set<std::string>{"PPSA01234"});
        game_files = list(shader_dir / "dumps" / "PPSA01234");
    }
    for (const char* file : {"fs_0.bin", "fs_0.spv", "vs_0.bin", "vs_0.spv", "fs.srtprogram.txt"}) {
        EXPECT_TRUE(game_files.contains(file)) << file;
    }
    EXPECT_TRUE(std::ranges::any_of(
        game_files, [](const auto& file) { return file.ends_with("irprogram.txt"); }));
    EXPECT_TRUE(std::ranges::any_of(game_files,
                                    [](const auto& file) { return file.ends_with("asl.txt"); }));

    fs::remove_all(shader_dir / "dumps");
    cache = std::make_unique<Vulkan::PipelineCache>(*instance, *scheduler, gpu.get(), 31);
    compile();
    EXPECT_EQ(list(shader_dir / "dumps"), game_files);

    EmulatorSettings.SetDumpShaders(false);
    Common::FS::SetUserPath(PathType::ShaderDir, saved_dir);
    fs::remove_all(shader_dir);
}

TEST_F(ShaderCompileTest, TexturedPixelShader) {
    SetPixelShader(PsTexture, 16, u32(AmdGpu::ShaderExportFormat::ABGR_FP16));
    SetTextureUserData();
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    const auto* ps = StageInfo(Shader::SwStage::Fragment);
    ASSERT_NE(ps, nullptr);
    ASSERT_EQ(ps->images.size(), 1u);
    EXPECT_EQ(ps->images[0].GetSharp(*ps).GetDataFmt(), DataFormat::Format8_8_8_8);
    EXPECT_EQ(ps->samplers.size(), 1u);
    EXPECT_EQ(ps->buffers.size(), 1u);
    EXPECT_TRUE(ps->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_TRUE(NoValidationErrors());
    EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
    EXPECT_TRUE(NoValidationErrors());
}

// image_sample_a, whose sampler has a mask of the wave's quads in its last dword: it's the user
// data's sampler without it.
TEST_F(ShaderCompileTest, SamplesWithQuadsInTheSampler) {
    alignas(256) static constexpr auto Code = [] {
        std::array<u32, PsTexture.size() + 3> code{};
        constexpr size_t Sample = 9;
        std::copy_n(PsTexture.begin(), Sample, code.begin());
        code[Sample] = 0xBE982D6A;     // s_quadmask_b64 s[24:25], vcc
        code[Sample + 1] = 0x8F188C18; // s_lshl_b32 s24, s24, 12
        code[Sample + 2] = 0x880B180B; // s_or_b32 s11, s11, s24
        std::copy(PsTexture.begin() + Sample, PsTexture.end(), code.begin() + Sample + 3);
        code[Sample + 3] |= 1; // the opcode's eighth bit
        return code;
    }();
    static_assert(Code[12] == 0xF0800F09);
    SetPixelShader(Code, 16, u32(AmdGpu::ShaderExportFormat::ABGR_FP16));
    SetTextureUserData();
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    const auto* ps = StageInfo(Shader::SwStage::Fragment);
    ASSERT_NE(ps, nullptr);
    EXPECT_EQ(ps->images.size(), 1u);
    ASSERT_EQ(ps->samplers.size(), 1u);
    const auto sampler = ps->samplers[0].GetSharp(*ps);
    EXPECT_EQ(std::memcmp(&sampler, ps->user_data.data() + 8, sizeof(sampler)), 0);
    EXPECT_TRUE(NoValidationErrors());
    EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, Ps5AluInstructions) {
    SetPixelShader(PsAlu, 6, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    EXPECT_NE(StageModule(Shader::SwStage::Fragment), vk::ShaderModule{});
    EXPECT_TRUE(NoValidationErrors());
    EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
    EXPECT_TRUE(NoValidationErrors());
}

// The fetch is on one side of an if, and the other has overwritten the tables' addresses.
TEST_F(ShaderCompileTest, VertexShaderFetchesOnOneSide) {
    alignas(256) static const auto Code = [] {
        std::array<u32, VsFetch.size() + 4> code{
            0xBF068002,                                        // s_cmp_eq_u32 s2, 0
            0xBF840002,                                        // s_cbranch_scc0 2
            0xBE8E0480,                                        // s_mov_b64 s[14:15], 0
            0xBF820000 | static_cast<u32>(VsFetch.size() - 1), // s_branch to s_endpgm
        };
        std::ranges::copy(VsFetch, code.begin() + 4);
        return code;
    }();
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(Code, true);
    ASSERT_TRUE(Compile());
    const auto* vs = StageInfo(Shader::SwStage::Vertex);
    ASSERT_NE(vs, nullptr);
    EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_FALSE(LoadsFormatted(*vs));
    EXPECT_EQ(GuestBuffers(*vs), 1u);
    EXPECT_FALSE(vs->has_flatbuf);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, VertexShaderFetchesFromItsTables) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    const auto* vs = StageInfo(Shader::SwStage::Vertex);
    ASSERT_NE(vs, nullptr);
    EXPECT_TRUE(vs->vertex_fetch.Valid());
    // The attribute is a vertex input: the fetch's buffer isn't a buffer of the shader's, only
    // the constant buffer is, and the shader reads nothing from the tables itself.
    EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_FALSE(LoadsFormatted(*vs));
    ASSERT_EQ(GuestBuffers(*vs), 1u);
    EXPECT_EQ(vs->buffers[0].GetSharp(*vs).base_address, reinterpret_cast<VAddr>(constants.data()));
    EXPECT_FALSE(vs->has_flatbuf);
    // The position and the parameter are exported, and the primitive isn't.
    EXPECT_TRUE(vs->stores.GetAny(Shader::IR::Attribute::Position0));
    EXPECT_TRUE(vs->stores.GetAny(Shader::IR::Attribute::Param0));

    Shader::Gcn::FetchShaderData fetch;
    ASSERT_TRUE(Shader::Gcn::ParseFetchShader(*vs, fetch));
    ASSERT_EQ(fetch.attributes.size(), 1u);
    const auto& attrib = fetch.attributes[0];
    EXPECT_EQ(attrib.num_elements, 3u);
    EXPECT_EQ(attrib.GetStepRate(), Shader::Gcn::VertexAttribute::InstanceIdType::None);
    const auto sharp = attrib.GetSharp(*vs);
    EXPECT_EQ(sharp.base_address, reinterpret_cast<VAddr>(vertices.data()));
    EXPECT_EQ(sharp.GetStride(), 12u);
    // The attribute's format, and not the V#'s.
    EXPECT_EQ(sharp.GetDataFmt(), DataFormat::Format32_32_32);
    EXPECT_EQ(sharp.GetNumberFmt(), NumberFormat::Float);
    EXPECT_EQ(sharp.DstSelect().a, AmdGpu::CompSwizzle::One);
    EXPECT_TRUE(NoValidationErrors());
    EXPECT_EQ(BuildPipeline(), vk::Result::eSuccess);
    EXPECT_TRUE(NoValidationErrors());
}

// A lane mask of 32 lanes in front of the attribute's word doesn't hide the fetch.
TEST_F(ShaderCompileTest, VertexFetchInWavesOf32Lanes) {
    alignas(256) static std::array<u32, VsFetch.size() + 2> code;
    constexpr u32 AfterLoad = 3;
    std::ranges::copy_n(VsFetch.begin(), AfterLoad, code.begin());
    code[AfterLoad] = 0xD70F060E; // v_add_co_u32 v14, s6, 0, v8
    code[AfterLoad + 1] = 0x00021080;
    std::ranges::copy(VsFetch.begin() + AfterLoad, VsFetch.end(), code.begin() + AfterLoad + 2);
    SetVertexTables();
    SetVertexShader(code, true);
    Regs().stage_enable.gs_w32_en = 1;
    ASSERT_TRUE(Compile());
    const auto* vs = StageInfo(Shader::SwStage::Vertex);
    EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_FALSE(LoadsFormatted(*vs));
    EXPECT_TRUE(NoValidationErrors());
}

// A shader that runs out of SGPRs puts the attribute's word away in a VGPR's lane.
TEST_F(ShaderCompileTest, VertexFetchThroughAVectorsLanes) {
    constexpr u32 AfterLoad = 3;
    constexpr u32 Added = 10;
    struct alignas(256) Code {
        std::array<u32, VsFetch.size() + Added> words;
    };
    std::array<Code, 3> programs;
    const std::array<u32, 3> lanes = {0, 1, 7};
    for (size_t i = 0; i < lanes.size(); i++) {
        SCOPED_TRACE(lanes[i]);
        auto& code = programs[i].words;
        const u32 lane = lanes[i] << 9;
        const u32 other_lane = (lanes[i] ^ 1) << 9;
        const std::array<u32, Added> added = {
            0xD7610026, 0x00010007 | lane,       // v_writelane_b32 v38, s7, lane
            0xD7610026, 0x00010006 | other_lane, // v_writelane_b32 v38, s6, other_lane
            0xD7610027, 0x00010006 | lane,       // v_writelane_b32 v39, s6, lane
            0xBE870380,                          // s_mov_b32 s7, 0
            0xD7600068, 0x00010126 | lane,       // v_readlane_b32 s104, v38, lane
            0xBE870368,                          // s_mov_b32 s7, s104
        };
        std::ranges::copy_n(VsFetch.begin(), AfterLoad, code.begin());
        std::ranges::copy(added, code.begin() + AfterLoad);
        std::ranges::copy(VsFetch.begin() + AfterLoad, VsFetch.end(),
                          code.begin() + AfterLoad + Added);
        AmdGpu::ShaderMapReset();
        SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
        SetVertexTables();
        SetVertexShader(code, true);
        ASSERT_TRUE(Compile());
        const auto* vs = StageInfo(Shader::SwStage::Vertex);
        ASSERT_NE(vs, nullptr);
        EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
        EXPECT_FALSE(LoadsFormatted(*vs));
        EXPECT_EQ(GuestBuffers(*vs), 1u);
        EXPECT_FALSE(vs->has_flatbuf);
    }
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, AttributeOffsetAndInstanceRate) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    // Buffer 1, 16 bytes in, per instance, with the V#'s own format.
    attrib_table[0] = 1 | (16u << 14) | (1u << 26);
    const auto buffer = MakeBuffer(vertices.data(), 12, 3, Format32_32_32Float);
    std::memcpy(buffer_table.data() + 4, &buffer, sizeof(buffer));
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    const auto* vs = StageInfo(Shader::SwStage::Vertex);
    ASSERT_NE(vs, nullptr);
    Shader::Gcn::FetchShaderData fetch;
    ASSERT_TRUE(Shader::Gcn::ParseFetchShader(*vs, fetch));
    ASSERT_EQ(fetch.attributes.size(), 1u);
    const auto& attrib = fetch.attributes[0];
    EXPECT_EQ(attrib.GetStepRate(), Shader::Gcn::VertexAttribute::InstanceIdType::Plain);
    const auto sharp = attrib.GetSharp(*vs);
    EXPECT_EQ(sharp.base_address, reinterpret_cast<VAddr>(vertices.data()) + 16);
    EXPECT_EQ(sharp.DstSelect().a, AmdGpu::CompSwizzle::Alpha);
    EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, VertexFetchOfAnotherSemantic) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    // The shader loads semantic 2's dword of the attribute table, its only input.
    alignas(256) static std::array<u32, VsFetch.size()> vs = VsFetch;
    vs[1] = 0xFA000008; // s_load_dword s7, s[14:15], 0x8
    semantics[0] = 2 | (9u << 8) | (3u << 16);
    SetVertexTables();
    attrib_table[2] = attrib_table[0];
    attrib_table[0] = 0;
    SetVertexShader(vs, true);
    ASSERT_TRUE(Compile());
    const auto* vs_info = StageInfo(Shader::SwStage::Vertex);
    ASSERT_NE(vs_info, nullptr);
    EXPECT_TRUE(vs_info->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_FALSE(LoadsFormatted(*vs_info));
    Shader::Gcn::FetchShaderData fetch;
    ASSERT_TRUE(Shader::Gcn::ParseFetchShader(*vs_info, fetch));
    ASSERT_EQ(fetch.attributes.size(), 1u);
    EXPECT_EQ(fetch.attributes[0].semantic, 2u);
    EXPECT_EQ(fetch.attributes[0].GetSharp(*vs_info).GetDataFmt(), DataFormat::Format32_32_32);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, VertexShaderWithoutTablesLoadsItsBuffer) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexShader(VsNoFetch, false);
    // The vertices' V#, with a stride, which the load indexes.
    Put(std::span<u32>{Regs().gs_program.user_data}, 0,
        MakeBuffer(vertices.data(), 12, 3, Format32_32_32Float));
    ASSERT_TRUE(Compile());
    const auto* vs = StageInfo(Shader::SwStage::Vertex);
    ASSERT_NE(vs, nullptr);
    EXPECT_FALSE(vs->vertex_fetch.Valid());
    EXPECT_FALSE(vs->loads.Get(Shader::IR::Attribute::Param0));
    EXPECT_TRUE(LoadsFormatted(*vs));
    EXPECT_FALSE(vs->has_flatbuf);
    // The load's index, v5, is the vertex's.
    EXPECT_TRUE(vs->loads.Get(Shader::IR::Attribute::VertexId));
    EXPECT_FALSE(vs->loads.Get(Shader::IR::Attribute::InstanceId));
    EXPECT_TRUE(NoValidationErrors());
}

// The shaders run on the device: the PS5's instructions compute what the hardware would.
TEST_F(ShaderCompileTest, RunsScalarInstructions) {
    const std::array<u32, 4> user_data = {0x01234567, 0x00000100, 0x89ABCDEF, 0x00FEDCBA};
    SetRenderShaders(PsScalarAlu, user_data);
    ASSERT_TRUE(Compile());
    const auto pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    // (s0 << 4) + s1.
    EXPECT_EQ((*pixel)[0], (user_data[0] << 4) + user_data[1]);
    // 40 bits of s[2:3] from bit 8.
    const u64 s23 = user_data[2] | (u64{user_data[3]} << 32);
    const u64 field = (s23 >> 8) & ((u64{1} << 40) - 1);
    EXPECT_EQ((*pixel)[1], static_cast<u32>(field));
    EXPECT_EQ((*pixel)[2], static_cast<u32>(field >> 32));
    // ~0 & EXEC leaves the lanes on: SCC is set.
    EXPECT_EQ((*pixel)[3], 7u);
    EXPECT_TRUE(NoValidationErrors());
}

// The PS5's shifts by 1 to 4 with an add, whose SCC is the carry of either, into s104. It and s105
// are SGPRs of their own.
TEST_F(ShaderCompileTest, RunsShiftsWithAnAdd) {
    struct alignas(256) Code {
        std::array<u32, 9> words;
    };
    std::vector<Code> programs;
    for (u32 shift = 1; shift <= 4; shift++) {
        programs.push_back({{
            0xBEE70385,                            // s_mov_b32 s103, 5
            0x97680100 + ((shift - 1) * 0x800000), // s_lshl<shift>_add_u32 s104, s0, s1
            0x85698987,                            // s_cselect_b32 s105, 7, 9
            0x7E000268,                            // v_mov_b32 v0, s104
            0x7E020269,                            // v_mov_b32 v1, s105
            0x7E040267,                            // v_mov_b32 v2, s103
            0xF8001807,
            0x00020100, // exp mrt0 v0, v1, v2, off done vm
            0xBF810000, // s_endpgm
        }});
    }
    for (u32 shift = 1; shift <= 4; shift++) {
        const std::vector<std::array<u32, 2>> cases = {
            {0x01234567, 0x100},
            {1u << (31 - shift), 0},                   // the top bit
            {1u << (32 - shift), 0},                   // and out of it
            {0xFFFFFFFFu >> shift, (1u << shift) - 1}, // all bits
            {0xFFFFFFFFu >> shift, 1u << shift},       // and one more
        };
        for (const auto& user_data : cases) {
            SCOPED_TRACE(testing::Message() << shift << ": " << user_data[0]);
            const auto& words = programs[shift - 1].words;
            AmdGpu::ShaderMapReset();
            SetRenderShaders(words, user_data);
            AmdGpu::ShaderMapAdd(reinterpret_cast<VAddr>(words.data()),
                                 {.code_size_bytes = sizeof(words), .hash = 0x9100 + shift});
            ASSERT_TRUE(Compile());
            const auto pixel = Render();
            ASSERT_TRUE(pixel.has_value());
            const u64 sum = (u64{user_data[0]} << shift) + user_data[1];
            EXPECT_EQ((*pixel)[0], static_cast<u32>(sum));
            EXPECT_EQ((*pixel)[1], (sum >> 32) != 0 ? 7u : 9u);
            EXPECT_EQ((*pixel)[2], 5u);
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A load's address may be in VCC, which s_getpc_b64 may write too.
TEST_F(ShaderCompileTest, RunsLoadsThroughVcc) {
    alignas(256) static constexpr std::array<u32, 10> program = {
        0xBEEA1F00,             // s_getpc_b64 vcc
        0xBEEA0400,             // s_mov_b64 vcc, s[0:1]
        0xF4040135, 0xFA000004, // s_load_dwordx2 s[4:5], vcc, 4
        0x7E000205,             // v_mov_b32 v0, s5
        0x7E02026B,             // v_mov_b32 v1, vcc_hi
        0x7E040204,             // v_mov_b32 v2, s4
        0xF8001807, 0x00020100, // exp mrt0 v0, v1, v2, off done vm
        0xBF810000,             // s_endpgm
    };
    alignas(256) static constexpr std::array<u32, 4> table = {1, 2, 3, 4};
    const auto address = reinterpret_cast<u64>(table.data());
    const std::array<u32, 2> user_data = {static_cast<u32>(address),
                                          static_cast<u32>(address >> 32)};
    SetRenderShaders(program, user_data);
    AmdGpu::ShaderMapAdd(reinterpret_cast<VAddr>(program.data()),
                         {.code_size_bytes = sizeof(program), .hash = 0x9200});
    ASSERT_TRUE(Compile());
    const auto pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    EXPECT_EQ((*pixel)[0], 3u);
    EXPECT_EQ((*pixel)[1], user_data[1]);
    EXPECT_EQ((*pixel)[2], 2u);
    EXPECT_TRUE(NoValidationErrors());
}

// The high halves of the 64-bit products, unsigned and signed. SCC stays the compare's.
TEST_F(ShaderCompileTest, RunsHighMultiplies) {
    alignas(256) constexpr std::array<u32, 10> Code = {
        0xBF0A0100,             // s_cmp_lt_u32 s0, s1
        0x9AE80100,             // s_mul_hi_u32 s104, s0, s1
        0x9B690100,             // s_mul_hi_i32 s105, s0, s1
        0x85678987,             // s_cselect_b32 s103, 7, 9
        0x7E000268,             // v_mov_b32 v0, s104
        0x7E020269,             // v_mov_b32 v1, s105
        0x7E040267,             // v_mov_b32 v2, s103
        0xF8001807, 0x00020100, // exp mrt0 v0, v1, v2, off done vm
        0xBF810000,             // s_endpgm
    };
    constexpr std::array<std::array<u32, 2>, 6> Cases = {{
        {3, 5},
        {0x12345678, 0x9ABCDEF0},
        {0xFFFFFFFF, 0xFFFFFFFF},
        {0x80000000, 0x80000000},
        {0xFFFFFFFF, 2},
        {0xAAAAAAAB, 100}, // a divide by 3
    }};
    for (const auto& user_data : Cases) {
        SCOPED_TRACE(testing::Message() << user_data[0] << " * " << user_data[1]);
        AmdGpu::ShaderMapReset();
        SetRenderShaders(Code, user_data);
        AmdGpu::ShaderMapAdd(reinterpret_cast<VAddr>(Code.data()),
                             {.code_size_bytes = sizeof(Code), .hash = 0x9200});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        const u64 product = u64{user_data[0]} * user_data[1];
        const s64 signed_product =
            s64{static_cast<s32>(user_data[0])} * static_cast<s32>(user_data[1]);
        EXPECT_EQ((*pixel)[0], static_cast<u32>(product >> 32));
        EXPECT_EQ((*pixel)[1], static_cast<u32>(static_cast<u64>(signed_product) >> 32));
        EXPECT_EQ((*pixel)[2], user_data[0] < user_data[1] ? 7u : 9u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A constant whose place is in memory itself, behind another pointer. The index of nothing gives
// zero, as does a null pointer, and neither keeps the next draw from what it has there.
TEST_F(ShaderCompileTest, ReadsConstantsAtOffsetsInMemory) {
    alignas(256) constexpr std::array<u32, 10> Code = {
        0xF4000181, 0xFA000004, // s_load_dword s6, s[2:3], 0x4
        0xBF8C0000, // s_waitcnt 0
        0xF40001C0, 0x0C000000, // s_load_dword s7, s[0:1], s6
        0xBF8C0000, // s_waitcnt 0
        0x7E000207, // v_mov_b32 v0, s7
        0xF8001801, 0x00000000, // exp mrt0 v0, off, off, off done vm
        0xBF810000, // s_endpgm
    };
    alignas(16) static constexpr std::array<u32, 4> Table = {11, 22, 33, 44};
    alignas(16) std::array<u32, 2> place{};
    const auto run = [&](const u32* table, u32 offset) -> u32 {
        place[1] = offset;
        std::array<u32, 4> user_data{};
        const std::array<u64, 2> pointers{reinterpret_cast<u64>(table),
                                          reinterpret_cast<u64>(place.data())};
        std::memcpy(user_data.data(), pointers.data(), sizeof(pointers));
        SetRenderShaders(Code, user_data);
        EXPECT_TRUE(Compile());
        const auto pixel = Render();
        return pixel ? (*pixel)[0] : ~0u;
    };
    EXPECT_EQ(run(Table.data(), static_cast<u32>(-4)), 0u);
    EXPECT_EQ(run(Table.data(), 8), 33u);
    EXPECT_EQ(run(nullptr, 8), 0u);
    EXPECT_EQ(run(Table.data(), 12), 44u);
    // Memory that isn't there.
    EXPECT_EQ(run(reinterpret_cast<const u32*>(0x700000000000), 4), 0u);
    EXPECT_EQ(run(Table.data(), 4), 22u);
    EXPECT_TRUE(NoValidationErrors());
}

// The index of a buffer in a table, that the lanes load and one of them gives: the buffer is found
// when the draw's bound.
TEST_F(ShaderCompileTest, FindsBuffersByALanesIndex) {
    alignas(256) constexpr std::array<u32, 16> Code = {
        0x7E020284, // v_mov_b32 v1, 4
        0xE0301000, 0x80000201, // buffer_load_dword v2, v1, s[0:3], 0 offen
        0xBF8C0000, // s_waitcnt 0
        0x7E0C0502, // v_readfirstlane_b32 s6, v2
        0x8F068406, // s_lshl_b32 s6, s6, 4
        0xF4080202, 0x0C000000, // s_load_dwordx4 s[8:11], s[4:5], s6
        0xBF8C0000, // s_waitcnt 0
        0xF42001C4, 0xFA000004, // s_buffer_load_dword s7, s[8:11], 0x4
        0xBF8C0000, // s_waitcnt 0
        0x7E000207, // v_mov_b32 v0, s7
        0xF8001801, 0x00000000, // exp mrt0 v0, off, off, off done vm
        0xBF810000, // s_endpgm
    };
    alignas(16) static constexpr std::array<u32, 4> First = {1, 2, 3, 4};
    alignas(16) static constexpr std::array<u32, 4> Second = {5, 6, 7, 8};
    alignas(16) std::array<u32, 4> index{};
    alignas(16) const std::array table = {MakeBuffer(First.data(), 0, 16, Format32Float),
                                          MakeBuffer(Second.data(), 0, 16, Format32Float)};
    std::array<u32, 6> user_data{};
    const auto index_buffer = MakeBuffer(index.data(), 0, 16, Format32Float);
    const u64 table_address = reinterpret_cast<u64>(table.data());
    std::memcpy(user_data.data(), &index_buffer, sizeof(index_buffer));
    std::memcpy(user_data.data() + 4, &table_address, sizeof(table_address));
    for (const u32 i : {0u, 1u, 0u}) {
        index[1] = i;
        SetRenderShaders(Code, user_data);
        ASSERT_TRUE(Compile());
        const auto* ps = StageInfo(Shader::SwStage::Fragment);
        ASSERT_NE(ps, nullptr);
        EXPECT_TRUE(std::ranges::any_of(ps->buffers, [&](const auto& buffer) {
            return !buffer.IsSpecial() && buffer.GetSharp(*ps) == table[i];
        })) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A bit for each four of the source, and SCC if there is any.
TEST_F(ShaderCompileTest, RunsQuadMasks) {
    alignas(256) constexpr std::array<u32, 10> Code = {
        0xBE842C01,             // s_quadmask_b32 s4, s1
        0x85058081,             // s_cselect_b32 s5, 1, 0
        0xBE862D00,             // s_quadmask_b64 s[6:7], s[0:1]
        0x7E000204,             // v_mov_b32 v0, s4
        0x7E020205,             // v_mov_b32 v1, s5
        0x7E040206,             // v_mov_b32 v2, s6
        0x7E060207,             // v_mov_b32 v3, s7
        0xF800180F, 0x03020100, // exp mrt0 v0, v1, v2, v3 done vm
        0xBF810000,             // s_endpgm
    };
    constexpr std::array<std::array<u32, 2>, 5> Cases = {{
        {0, 0},
        {0x80000012, 0x300},
        {0xFFFFFFFF, 0xFFFFFFFF},
        {0x84210000, 0x00001248},
        {0x10101010, 0},
    }};
    for (const auto& user_data : Cases) {
        SCOPED_TRACE(testing::Message() << std::hex << user_data[1] << " " << user_data[0]);
        AmdGpu::ShaderMapReset();
        SetRenderShaders(Code, user_data);
        AmdGpu::ShaderMapAdd(reinterpret_cast<VAddr>(Code.data()),
                             {.code_size_bytes = sizeof(Code), .hash = 0x9280});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        u32 low = 0;
        u32 high = 0;
        for (u32 i = 0; i < 8; ++i) {
            low |= ((user_data[0] >> (i * 4)) & 0xF) != 0 ? 1u << i : 0u;
            high |= ((user_data[1] >> (i * 4)) & 0xF) != 0 ? 1u << i : 0u;
        }
        EXPECT_EQ((*pixel)[0], high);
        EXPECT_EQ((*pixel)[1], high != 0 ? 1u : 0u);
        EXPECT_EQ((*pixel)[2], low | (high << 8));
        EXPECT_EQ((*pixel)[3], 0u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// S_BITCMP1_B64 and S_BITCMP0_B64, with bits 4 and 63. Only the low 6 bits of a position count.
TEST_F(ShaderCompileTest, RunsBitCompares) {
    for (const u32 bit : {0u, 4u, 5u, 31u, 32u, 36u, 62u, 63u, 64u, 68u}) {
        SCOPED_TRACE(bit);
        const u32 is_set = (bit & 63) == 4 || (bit & 63) == 63;
        const std::array<u32, 3> user_data = {1u << 4, 1u << 31, bit};
        SetRenderShaders(PsBitcmp64, user_data);
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        EXPECT_EQ((*pixel)[0], is_set);
        EXPECT_EQ((*pixel)[1], 1 - is_set);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// The hints and debugger branches compile, and run as if they weren't there. The program
// doesn't start with the PS4's s_mov_b32 vcc_hi, which is logged at Debug: the PS5's don't.
TEST_F(ShaderCompileTest, RunsPastHintsAndDebuggerBranches) {
    const std::array<u32, 2> user_data = {0x11111111, 0x22222222};
    SetRenderShaders(PsHints, user_data);
    const auto saved_log_dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
    const auto log_dir = std::filesystem::temp_directory_path() / "shadps5_shader_hints";
    // A run that crashed may have left its log, which would be appended to.
    std::filesystem::remove_all(log_dir);
    std::filesystem::create_directories(log_dir);
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, log_dir);
    Common::Log::Setup("shader.txt");
    const bool compiled = Compile();
    Common::Log::Shutdown();
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log_dir);
    std::ifstream log_file(log_dir / "shader.txt");
    const std::string log{std::istreambuf_iterator<char>{log_file}, {}};
    log_file.close();
    std::filesystem::remove_all(log_dir);
    ASSERT_TRUE(compiled);
    const auto first = log.find("First instruction is not");
    ASSERT_NE(first, std::string::npos) << log;
    const auto newline = log.rfind('\n', first);
    const auto line_start = newline == std::string::npos ? 0 : newline;
    const auto line = log.substr(line_start, first - line_start);
    EXPECT_NE(line.find("<Debug>"), std::string::npos) << line;
    const auto pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    for (u32 i = 0; i < 4; i++) {
        EXPECT_EQ((*pixel)[i], user_data[1]) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, RunsVectorInstructions) {
    const std::array<u32, 3> user_data = {0x01234567, 0x00000100, 0x89ABCDEF};
    SetRenderShaders(PsVectorAlu, user_data);
    ASSERT_TRUE(Compile());
    const auto pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    const u32 xad = (user_data[0] ^ user_data[1]) + user_data[2];
    const u32 sub = user_data[1] - user_data[0];
    const u32 subrev = user_data[0] - user_data[1];
    EXPECT_EQ((*pixel)[0], xad);
    EXPECT_EQ((*pixel)[1], user_data[0] + user_data[1]);
    EXPECT_EQ((*pixel)[2], sub);
    EXPECT_EQ((*pixel)[3], subrev ^ sub ^ xad);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, RunsDot2AndCompareToExec) {
    // Pairs of 16-bit floats: (2, 3) and (4, 0.5).
    const std::array<u32, 2> user_data = {0x42004000, 0x38004400};
    SetRenderShaders(PsDot, user_data);
    ASSERT_TRUE(Compile());
    const auto pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    // 1 + 2 * 4 + 3 * 0.5.
    EXPECT_EQ(std::bit_cast<float>((*pixel)[0]), 10.5f);
    // V_CMPX left VCC 0: V_CNDMASK picks 1.0.
    EXPECT_EQ(std::bit_cast<float>((*pixel)[1]), 1.0f);
    EXPECT_EQ((*pixel)[2], user_data[1]);
    EXPECT_EQ((*pixel)[3], user_data[0]);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCompileTest, EndsLoopsThatDoNotEnd) {
    // A loop that ends by itself has all its iterations.
    SetRenderShaders(PsLoop, std::array<u32, 1>{8000});
    ASSERT_TRUE(Compile());
    auto pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    EXPECT_EQ((*pixel)[0], 8000u);

    // This one would take 2^32.
    SetRenderShaders(PsLoop, std::array<u32, 1>{0});
    ASSERT_TRUE(Compile());
    pixel = Render();
    ASSERT_TRUE(pixel.has_value());
    EXPECT_EQ((*pixel)[0], 0x2000u);
    EXPECT_TRUE(NoValidationErrors());
}

// The compares of 16-bit integers that write EXEC.
TEST_F(ShaderCompileTest, Runs16BitComparesToExec) {
    // v_cmpx_{lt,eq,le,gt,ne,ge}_{i,u}16 v4, v5, and whether each lets the lanes go on.
    struct Case {
        u32 opcode;
        std::array<bool, 3> passes; // less, equal and greater
        bool is_signed;
    };
    std::vector<Case> cases;
    for (const bool is_signed : {true, false}) {
        const u32 first = is_signed ? 0x99 : 0xB9;
        cases.push_back({first, {true, false, false}, is_signed});
        cases.push_back({first + 1, {false, true, false}, is_signed});
        cases.push_back({first + 2, {true, true, false}, is_signed});
        cases.push_back({first + 3, {false, false, true}, is_signed});
        cases.push_back({first + 4, {true, false, true}, is_signed});
        cases.push_back({first + 5, {false, true, true}, is_signed});
    }
    // The high halves don't count. The first and the last are the other way around unsigned.
    constexpr std::array<std::array<u32, 2>, 3> Values = {{
        {0x5FFFF, 0x10001},
        {0x1FFFF, 0x2FFFF},
        {0x10001, 0x5FFFF},
    }};
    struct alignas(256) Code {
        std::array<u32, 9> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        programs.push_back({{
            0x7E080200,                       // v_mov_b32 v4, s0
            0x7E0A0201,                       // v_mov_b32 v5, s1
            0x7E0C0281,                       // v_mov_b32 v6, 1
            0x7C000B04 | (test.opcode << 17), // v_cmpx v4, v5
            0x7E0C0282,                       // v_mov_b32 v6, 2
            0xBEFE04C1,                       // s_mov_b64 exec, -1
            0xF800180F,
            0x06060606, // exp mrt0 v6, v6, v6, v6 done vm
            0xBF810000, // s_endpgm
        }});
    }
    for (size_t i = 0; i < cases.size(); i++) {
        for (size_t j = 0; j < Values.size(); j++) {
            SCOPED_TRACE(i * 10 + j);
            AmdGpu::ShaderMapReset();
            SetRenderShaders(programs[i].words, Values[j]);
            const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
            AmdGpu::ShaderMapAdd(
                address, {.code_size_bytes = sizeof(programs[i].words), .hash = 0xC000 + i});
            ASSERT_TRUE(Compile());
            const auto pixel = Render();
            ASSERT_TRUE(pixel.has_value());
            const size_t order = cases[i].is_signed ? j : 2 - j;
            EXPECT_EQ((*pixel)[0], cases[i].passes[order] ? 2u : 1u);
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// V_CMP_CLASS_F16 and V_CMPX_CLASS_F16: each of the ten classes is its bit of the mask alone.
TEST_F(ShaderCompileTest, RunsClassesOf16BitFloats) {
    // Bit 0 is a signaling NaN, then a quiet one, the negatives from infinity to zero and the
    // positives from zero to infinity.
    constexpr std::array<u32, 10> Values = {0x7C01, 0x7E00, 0xFC00, 0xBC00, 0x8001,
                                            0x8000, 0x0000, 0x0001, 0x3C00, 0x7C00};
    struct alignas(256) Code {
        std::array<u32, 10> words;
    };
    const std::array<Code, 2> programs = {{
        {{
            0x7E080200, // v_mov_b32 v4, s0
            0x7E0A0201, // v_mov_b32 v5, s1
            0x7D1E0B04, // v_cmp_class_f16 vcc, v4, v5
            0xD5010006,
            0x01A90481, // v_cndmask_b32_e64 v6, 1, 2, vcc
            0xBF800000, // s_nop
            0xBF800000, // s_nop
            0xF800180F,
            0x06060606, // exp mrt0 v6, v6, v6, v6 done vm
            0xBF810000, // s_endpgm
        }},
        {{
            0x7E080200, // v_mov_b32 v4, s0
            0x7E0A0201, // v_mov_b32 v5, s1
            0x7E0C0281, // v_mov_b32 v6, 1
            0x7D3E0B04, // v_cmpx_class_f16 v4, v5
            0x7E0C0282, // v_mov_b32 v6, 2
            0xBEFE04C1, // s_mov_b64 exec, -1
            0xBF800000, // s_nop
            0xF800180F,
            0x06060606, // exp mrt0 v6, v6, v6, v6 done vm
            0xBF810000, // s_endpgm
        }},
    }};
    for (size_t i = 0; i < programs.size(); i++) {
        for (u32 j = 0; j < Values.size(); j++) {
            for (const bool is_it : {false, true}) {
                SCOPED_TRACE(i * 100 + j * 10 + is_it);
                const u32 mask = is_it ? 1u << j : 0x3FFu & ~(1u << j);
                AmdGpu::ShaderMapReset();
                // The high half doesn't count.
                SetRenderShaders(programs[i].words,
                                 std::array<u32, 2>{0x3C000000 | Values[j], mask});
                const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
                AmdGpu::ShaderMapAdd(
                    address, {.code_size_bytes = sizeof(programs[i].words), .hash = 0xE000 + i});
                ASSERT_TRUE(Compile());
                const auto pixel = Render();
                ASSERT_TRUE(pixel.has_value());
                EXPECT_EQ((*pixel)[0], is_it ? 2u : 1u);
            }
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// V_MAD_MIX_F32 of VCC_HI and M0, as a float and as either half's 16-bit one.
TEST_F(ShaderCompileTest, RunsMixedPrecisionOfSpecialRegisters) {
    struct Case {
        u32 source;    // 107 VCC_HI, 124 M0
        u32 op_sel;    // the high half
        u32 op_sel_hi; // 16 bits
        u32 value;
        float expected;
    };
    const std::vector<Case> cases = {
        {107, 0, 0, std::bit_cast<u32>(2.5f), 2.5f},
        {107, 0, 1, 0x42004000, 2.0f},
        {107, 1, 1, 0x42004000, 3.0f},
        {124, 0, 0, std::bit_cast<u32>(2.5f), 2.5f},
        {124, 0, 1, 0x42004000, 2.0f},
        {124, 1, 1, 0x42004000, 3.0f},
    };
    struct alignas(256) Code {
        std::array<u32, 6> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        programs.push_back({{
            0xBE800300 | (test.source << 16), // s_mov_b32 vcc_hi or m0, s0
            // v_mad_mix_f32 v6, source, 1.0, 0
            0xCC200006 | (test.op_sel << 11),
            test.source | (242 << 9) | (128 << 18) | (test.op_sel_hi << 27),
            0xF800180F,
            0x06060606, // exp mrt0 v6, v6, v6, v6 done vm
            0xBF810000, // s_endpgm
        }});
    }
    for (size_t i = 0; i < cases.size(); i++) {
        SCOPED_TRACE(i);
        AmdGpu::ShaderMapReset();
        SetRenderShaders(programs[i].words, std::array<u32, 1>{cases[i].value});
        const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
        AmdGpu::ShaderMapAdd(address,
                             {.code_size_bytes = sizeof(programs[i].words), .hash = 0xD000 + i});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        EXPECT_EQ(std::bit_cast<float>((*pixel)[0]), cases[i].expected);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// The compares of signed 64-bit integers that write EXEC.
TEST_F(ShaderCompileTest, Runs64BitComparesToExec) {
    // v_cmpx_{lt,eq,le,gt,ne,ge}_i64 s[0:1], v[4:5], and whether each lets the lanes go on.
    struct Case {
        u32 instruction;
        std::array<bool, 3> passes; // less, equal and greater
    };
    const std::vector<Case> cases = {
        {0x7D620800, {true, false, false}}, // lt
        {0x7D640800, {false, true, false}}, // eq
        {0x7D660800, {true, true, false}},  // le
        {0x7D680800, {false, false, true}}, // gt
        {0x7D6A0800, {true, false, true}},  // ne
        {0x7D6C0800, {false, true, true}},  // ge
    };
    // The pairs differ in the high dword alone, and by its sign.
    constexpr std::array<std::array<u32, 4>, 3> Values = {{
        {7, 0xFFFFFFFF, 7, 1},
        {7, 0xFFFFFFFF, 7, 0xFFFFFFFF},
        {7, 1, 7, 0xFFFFFFFF},
    }};
    struct alignas(256) Code {
        std::array<u32, 10> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        programs.push_back({{
            0x7E080202, // v_mov_b32 v4, s2
            0x7E0A0203, // v_mov_b32 v5, s3
            0x7E0C0281, // v_mov_b32 v6, 1
            0xBE84047E, // s_mov_b64 s[4:5], exec
            test.instruction,
            0x7E0C0282, // v_mov_b32 v6, 2
            0xBEFE0404, // s_mov_b64 exec, s[4:5]
            0xF800180F, // exp mrt0 v6, v6, v6, v6 done vm
            0x06060606,
            0xBF810000, // s_endpgm
        }});
    }
    for (size_t i = 0; i < cases.size(); i++) {
        for (size_t j = 0; j < Values.size(); j++) {
            SCOPED_TRACE(i * 10 + j);
            AmdGpu::ShaderMapReset();
            SetRenderShaders(programs[i].words, Values[j]);
            const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
            AmdGpu::ShaderMapAdd(
                address, {.code_size_bytes = sizeof(programs[i].words), .hash = 0xA000 + i});
            ASSERT_TRUE(Compile());
            const auto pixel = Render();
            ASSERT_TRUE(pixel.has_value());
            EXPECT_EQ((*pixel)[0], cases[i].passes[j] ? 2u : 1u);
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// More of the instructions Unreal Engine's shaders have, on v4 and v5, from s0 and s1. They leave
// v6.
TEST_F(ShaderCompileTest, RunsMoreInstructions) {
    struct Case {
        const char* name;
        std::vector<u32> instructions;
        u32 s0;
        u32 s1;
        u32 expected;
    };
    const std::vector<Case> cases = {
        {"v_cmp_lt_f16", {0x7D920B04, 0xD5010006, 0x01A90280}, 0x3C00, 0x4000, 1},
        {"v_cmp_gt_f16", {0x7D980B04, 0xD5010006, 0x01A90280}, 0x3C00, 0x4000, 0},
        {"v_cmp_neq_f16 of a NaN", {0x7DDA0B04, 0xD5010006, 0x01A90280}, 0x7E00, 0x4000, 1},
        {"v_rcp_f16", {0x7E0C0280, 0x7E0CA904}, 0x4000, 0, 0x3800},
        {"v_floor_f16", {0x7E0C0280, 0x7E0CB704}, 0xBE00, 0, 0xC000},
        {"v_ceil_f16", {0x7E0C0280, 0x7E0CB904}, 0x3E00, 0, 0x4000},
        {"v_add_nc_i16", {0x7E0C0280, 0xD70D0006, 0x00020B04}, 0xFFFF, 3, 2},
        {"s_bitreplicate_b64_b32, low", {0xBE843B00, 0x7E0C0204}, 0x81C2F3A4, 0, 0xFF0FCC30},
        {"s_bitreplicate_b64_b32, high", {0xBE843B00, 0x7E0C0205}, 0x81C2F3A4, 0, 0xC003F00C},
        {"SCC as a float", {0xBF060100, 0x200C08FD}, 1, 1, 1},
        {"v_mov_b32 dpp8",
         {0xD7650004, 0x000100C1, 0xD7660004, 0x000208C1, 0x7E0C02E9, 0xDE54C104, 0x3A0C0906},
         0,
         0,
         1},
    };
    struct alignas(256) Code {
        std::array<u32, 16> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        std::vector<u32> words{0x7E080200, 0x7E0A0201}; // v_mov_b32 v4, s0; v5, s1
        words.insert(words.end(), test.instructions.begin(), test.instructions.end());
        // exp mrt0 v6, v6, v6, v6 done vm; s_endpgm
        words.insert(words.end(), {0xF800180F, 0x06060606, 0xBF810000});
        Code code;
        ASSERT_LE(words.size(), code.words.size());
        code.words.fill(0xBF9F0000); // s_code_end
        std::ranges::copy(words, code.words.begin());
        programs.push_back(code);
    }
    for (size_t i = 0; i < cases.size(); i++) {
        SCOPED_TRACE(cases[i].name);
        const std::array<u32, 2> user_data = {cases[i].s0, cases[i].s1};
        AmdGpu::ShaderMapReset();
        SetRenderShaders(programs[i].words, user_data);
        const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
        AmdGpu::ShaderMapAdd(address,
                             {.code_size_bytes = sizeof(programs[i].words), .hash = 0xD000 + i});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        EXPECT_EQ((*pixel)[0], cases[i].expected) << std::hex << (*pixel)[0];
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A V# of an address with an offset, a stride and a count that the shader puts together itself.
TEST_F(ShaderCompileTest, FindsSharpsThatShadersMake) {
    alignas(256) static constexpr std::array<u32, 13> program = {
        0x80040200,             // s_add_u32 s4, s0, s2
        0x82058001,             // s_addc_u32 s5, s1, 0
        0xBE851D93,             // s_bitset1_b32 s5, 19
        0x90068203,             // s_lshr_b32 s6, s3, 2
        0xBE8703FF, 0x00016204, // s_mov_b32 s7, 0x16204
        0x7E0A0281,             // v_mov_b32 v5, 1
        0xE0302000, 0x80010605, // buffer_load_dword v6, v5, s[4:7], 0 idxen
        0xF800180F, 0x06060606, // exp mrt0 v6, v6, v6, v6 done vm
        0xBF810000,             // s_endpgm
        0xBF9F0000,             // s_code_end
    };
    // The offset carries into the address's high dword.
    const std::array<u32, 4> user_data = {0xFFFFFF00, 0x12, 0x200, 400};
    SetRenderShaders(program, user_data);
    AmdGpu::ShaderMapAdd(reinterpret_cast<VAddr>(program.data()),
                         {.code_size_bytes = sizeof(program), .hash = 0xD100});
    ASSERT_TRUE(Compile());
    const auto* info = StageInfo(Shader::SwStage::Fragment);
    ASSERT_NE(info, nullptr);
    ASSERT_FALSE(info->buffers.empty());
    const auto sharp = info->buffers[0].GetSharp(*info);
    EXPECT_EQ(u64{sharp.base_address}, 0x1300000100u);
    EXPECT_EQ(u64{sharp.stride}, 8u);
    EXPECT_EQ(u64{sharp.num_records}, 100u);
}

TEST(ShaderTranslateTest, FindsWhatIsUnsupported) {
    // image_bvh_intersect_ray v[4:7], v[8:18], s[4:7], whose rays hit nothing
    EXPECT_EQ(Shader::FindUnsupported(std::array{0xF1989F01u, 0x00010408u, 0xBF810000u}), "");
    // and one with a call, for a hit or a miss
    constexpr std::array RaysAndCall = {0xF1989F01u, 0x00010408u, 0xBE8E210Eu, 0xBF810000u};
    EXPECT_EQ(Shader::FindUnsupported(RaysAndCall), "it traces rays and calls other shaders");
    EXPECT_EQ(Shader::FindUnsupported(RaysAndCall, 0x78CEC558CB42EB67), "");
    // s_swappc_b64 s[14:15], s[14:15]
    EXPECT_EQ(Shader::FindUnsupported(std::array{0xBE8E210Eu, 0xBF810000u}),
              "it calls other shaders");
    EXPECT_EQ(Shader::FindUnsupported(std::array{0xBF810000u}), "");
}

// SDWA: the byte or half of a register an instruction reads, and the one it writes, with zeros, its
// sign or what was there in the rest of it.
TEST_F(ShaderCompileTest, RunsSubDwordInstructions) {
    constexpr u32 Bits = 0x81C2F3A4;
    constexpr u32 Floats = 0x42003C00; // 3 and 1, as 16-bit floats
    constexpr u32 Before = 0x11223344;
    // The instruction on v4 and v5, from s0 and s1, and what it leaves in v6.
    struct Case {
        const char* name;
        std::array<u32, 2> instruction;
        u32 s0;
        u32 s1;
        u32 expected;
    };
    const auto float_bits = [](float value) { return std::bit_cast<u32>(value); };
    const std::vector<Case> cases = {
        {"v_mov_b32 v6, v4 BYTE_0", {0x7E0C02F9, 0x00001604}, Bits, 0, 0xA4},
        {"v_mov_b32 v6, v4 BYTE_3", {0x7E0C02F9, 0x00031604}, Bits, 0, 0x81},
        {"v_mov_b32 v6, v4 WORD_1", {0x7E0C02F9, 0x00051604}, Bits, 0, 0x81C2},
        {"v_mov_b32 v6, sext(v4) BYTE_1", {0x7E0C02F9, 0x00091604}, Bits, 0, 0xFFFFFFF3},
        {"v_mov_b32 v6, s0 BYTE_2", {0x7E0C02F9, 0x00821600}, Bits, 0, 0xC2},
        {"v_lshlrev_b32 v6, v5, v4 BYTE_2", {0x340C08F9, 0x02061605}, Bits, 5, 0xC2 << 5},
        {"v_cvt_f32_u32 v6, v4 BYTE_3", {0x7E0C0CF9, 0x00031604}, Bits, 0, float_bits(129)},
        {"v_cvt_u32_f32 v6, v4 WORD_0", {0x7E0C0EF9, 0x00041604}, Floats, 0, 0},
        {"v_mov_b32 v6 BYTE_1 pad, v4", {0x7E0C02F9, 0x00060104}, Bits, 0, 0xA400},
        {"v_mov_b32 v6 BYTE_2 sext, v4", {0x7E0C02F9, 0x00060A04}, Bits, 0, 0xFFA40000},
        {"v_mov_b32 v6 WORD_1 preserve, v4", {0x7E0C02F9, 0x00061504}, Bits, 0, 0xF3A43344},
        {"v_mul_f32 v6 WORD_0 preserve, v4, v5",
         {0x100C0AF9, 0x06061404},
         float_bits(1.0f + 0x1p-20f),
         float_bits(1.0f),
         0x11220008},
        {"v_add_f16 v6, v4 WORD_1, v5 WORD_0", {0x640C0AF9, 0x04050604}, Floats, 0x4400, 0x4700},
        {"v_add_f16 v6 WORD_1 preserve, v4 WORD_0, v5 WORD_1",
         {0x640C0AF9, 0x05041504},
         Floats,
         0x44000000,
         0x45003344},
        {"v_add_f16 v6, s0 WORD_1, v5 WORD_0", {0x640C0AF9, 0x04850600}, Floats, 0x4400, 0x4700},
        {"v_cvt_f32_f16 v6, -v4 WORD_1", {0x7E0C16F9, 0x00151604}, Floats, 0, float_bits(-3)},
        {"v_cvt_f32_f16 v6, |v4| WORD_1", {0x7E0C16F9, 0x00251604}, 0xC2000000, 0, float_bits(3)},
    };
    struct alignas(256) Code {
        std::array<u32, 8> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        programs.push_back({{
            0x7E080200, // v_mov_b32 v4, s0
            0x7E0A0201, // v_mov_b32 v5, s1
            0x7E0C0202, // v_mov_b32 v6, s2
            test.instruction[0],
            test.instruction[1],
            0xF800180F, // exp mrt0 v6, v6, v6, v6 done vm
            0x06060606,
            0xBF810000, // s_endpgm
        }});
    }
    for (size_t i = 0; i < cases.size(); i++) {
        SCOPED_TRACE(cases[i].name);
        const std::array<u32, 3> user_data = {cases[i].s0, cases[i].s1, Before};
        AmdGpu::ShaderMapReset();
        SetRenderShaders(programs[i].words, user_data);
        // The programs' addresses may end alike, and the cache goes by their hashes.
        const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
        AmdGpu::ShaderMapAdd(address,
                             {.code_size_bytes = sizeof(programs[i].words), .hash = 0x9000 + i});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        EXPECT_EQ((*pixel)[0], cases[i].expected) << std::hex << (*pixel)[0];
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A wave of 32 lanes has its masks in one SGPR: writing one leaves the next as it was.
TEST_F(ShaderCompileTest, RunsWavesOf32Lanes) {
    for (const bool is_five : {true, false}) {
        SCOPED_TRACE(is_five);
        const std::array<u32, 3> user_data = {is_five ? 5u : 6u, 0x11112222, 0x33334444};
        SetRenderShaders(PsWave32, user_data);
        Regs().ps_w32_en = 1;
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        // The selects, the scope of the mask that's on, the branch, and the carry.
        EXPECT_EQ((*pixel)[0],
                  is_five ? 2u | 16u | 0x200u | 0x1000u : 1u | 32u | 0x100u | 0x400u | 0x1000u);
        EXPECT_EQ((*pixel)[1], user_data[1]);
        EXPECT_EQ((*pixel)[2], user_data[2]);
        EXPECT_EQ((*pixel)[3], 0x44442222u);
        // Each lane only needs its own bit of the masks, so none are gathered.
        EXPECT_FALSE(StageInfo(Shader::SwStage::Fragment)->uses_group_ballot);
        EXPECT_TRUE(NoValidationErrors());
    }
}

TEST_F(ShaderCompileTest, RunsMaskLogicIn32Lanes) {
    for (const bool is_five : {true, false}) {
        SCOPED_TRACE(is_five);
        const std::array<u32, 1> user_data = {is_five ? 5u : 6u};
        SetRenderShaders(PsMaskLogic, user_data);
        Regs().ps_w32_en = 1;
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        // The or's; or the not's, the or's and the xor's. Past the scope the lane's on again.
        EXPECT_EQ((*pixel)[0], is_five ? 4u | 0x200u : 1u | 4u | 8u | 0x200u);
        EXPECT_TRUE(NoValidationErrors());
    }
}

// The stages' wave sizes are a part of what a module is compiled for.
TEST_F(ShaderCompileTest, WaveSizesArePermutations) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(cache->NumModules(), 2u);
    Regs().stage_enable.gs_w32_en = 1;
    EXPECT_EQ(static_cast<u32>(Regs().stage_enable.raw), 0x02402000u);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(cache->NumModules(), 3u);
    Regs().ps_w32_en = 1;
    EXPECT_EQ(Regs().reg_array[0xA1B6], 0x8001u);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(cache->NumModules(), 4u);
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader can't run as a vertex shader: its draws are skipped, each time.
TEST_F(ShaderCompileTest, GeometryProgramsAreSkipped) {
    EXPECT_TRUE(Shader::UsesSharedMemory(GsSharedMemory));
    EXPECT_FALSE(Shader::UsesSharedMemory(VsTriangle));
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexShader(GsSharedMemory, false);
    Regs().stage_enable.gs_en = 1;
    for (u32 i = 0; i < 2; i++) {
        EXPECT_FALSE(Compile());
        EXPECT_EQ(StageInfo(Shader::SwStage::Vertex), nullptr);
        EXPECT_EQ(cache->NumModules(), 1u);
    }
    Regs().stage_enable.gs_en = 0;
    SetVertexShader(VsTriangle, false);
    EXPECT_TRUE(Compile());
    EXPECT_TRUE(NoValidationErrors());
}

// The PS5's fused multiply-adds, of 32 and 16 bits.
TEST_F(ShaderCompileTest, RunsFusedMultiplyAdds) {
    constexpr u32 Nop = 0xBF800000;
    // The instruction on v4 and v5, from s0 and s1, and what it leaves in v6, which has s2.
    struct Case {
        const char* name;
        std::array<u32, 2> instruction;
        std::array<u32, 3> user_data;
        u32 expected;
        u32 literal = 0xBF800000; // or an s_nop
    };
    const auto f = [](float value) { return std::bit_cast<u32>(value); };
    // 16-bit floats.
    constexpr u32 Two = 0x4000;
    constexpr u32 Three = 0x4200;
    constexpr u32 Half = 0x3800;
    const std::vector<Case> cases = {
        {"v_fmac_f32 v6, v4, v5", {0x560C0B04, Nop}, {f(2), f(3), f(0.5f)}, f(6.5f)},
        {"v_fmac_f32 v6, -v4, v5 (VOP3)",
         {0xD52B0006, 0x20020B04},
         {f(2), f(3), f(0.5f)},
         f(-5.5f)},
        {"v_fmamk_f32 v6, v4, 10.0, v5", {0x580C0B04, f(10)}, {f(2), f(3), 0}, f(23)},
        {"v_fmaak_f32 v6, v4, v5, 10.0", {0x5A0C0B04, f(10)}, {f(2), f(3), 0}, f(16)},
        {"v_fmac_f16 v6, v4, v5", {0x6C0C0B04, Nop}, {Two, Three, Half}, 0x4680},
        {"v_fmamk_f16 v6, v4, 10.0, v5", {0x6E0C0B04, 0x4900}, {Two, Three, 0}, 0x4DC0},
        {"v_fmaak_f16 v6, v4, v5, 10.0", {0x700C0B04, 0x4900}, {Two, Three, 0}, 0x4C00},
        {"v_fma_f16 v6, v4, v5, v6", {0xD74B0006, 0x041A0B04}, {Two, Three, Half}, 0x4680},
        // The two halves by themselves, with an inline constant in the low one alone.
        {"v_pk_fmac_f16 v6, v4, v5",
         {0x780C0B04, Nop},
         {0x42004000, 0x38004200, 0x40003800},
         0x43004680},
        {"v_pk_fmac_f16 v6, 1.0, v5", {0x780C0AF2, Nop}, {0, 0x42004200, 0x40003800}, 0x40004300},
        {"v_sub_nc_i16 v6, v4, v5", {0xD70E0006, 0x00020B04}, {3, 5, 0x70000}, 0x7FFFE},
        {"v_sub_nc_u16 v6, v4, v5 op_sel:[1,0,1]",
         {0xD7044806, 0x00020B04},
         {0x90001, 5, 0x7},
         0x40007},
        {"v_mul_lo_u16 v6, v4, v5", {0xD7050006, 0x00020B04}, {0x1234, 0x5678, 0}, 0x0060},
        {"v_mad_i16 v6, v4, v5, v6", {0xD75E0006, 0x041A0B04}, {0xFFFE, 3, 1}, 0xFFFB},
        {"v_mad_u16 v6, v4, v5, v6", {0xD7400006, 0x041A0B04}, {7, 3, 1}, 22},
        {"v_max_i16 v6, v4, v5", {0xD70A0006, 0x00020B04}, {0xFFFF, 1, 0}, 1},
        {"v_max_u16 v6, v4, v5", {0xD7090006, 0x00020B04}, {0xFFFF, 1, 0}, 0xFFFF},
        {"v_min_i16 v6, v4, v5", {0xD70C0006, 0x00020B04}, {0xFFFF, 1, 0}, 0xFFFF},
        {"v_min_u16 v6, v4, v5", {0xD70B0006, 0x00020B04}, {0xFFFF, 1, 0}, 1},
        {"v_med3_i16 v6, v4, v5, v6", {0xD7580006, 0x041A0B04}, {0xFFFF, 9, 2}, 2},
        {"v_max3_u16 v6, v4, v5, v6", {0xD7560006, 0x041A0B04}, {0xFFFF, 9, 2}, 0xFFFF},
        {"v_min3_i16 v6, v4, v5, v6", {0xD7520006, 0x041A0B04}, {0xFFFF, 9, 2}, 0xFFFF},
        {"v_subrev_f16 v6, v4, v5", {0x680C0B04, Nop}, {Two, Three, 0}, 0x3C00},
        {"v_rsq_f16 v6, v4", {0x7E0CAD04, Nop}, {0x4400, 0, 0}, Half},
        {"v_sqrt_f16 v6, v4", {0x7E0CAB04, Nop}, {0x4400, 0, 0}, Two},
        {"v_log_f16 v6, v4", {0x7E0CAF04, Nop}, {0x4400, 0, 0}, Two},
        {"v_exp_f16 v6, v4", {0x7E0CB104, Nop}, {Two, 0, 0}, 0x4400},
        {"v_fract_f16 v6, v4", {0x7E0CBF04, Nop}, {0x4100, 0, 0}, Half},
        {"v_trunc_f16 v6, v4", {0x7E0CBB04, Nop}, {0xC100, 0, 0}, 0xC000},
        {"v_rndne_f16 v6, v4", {0x7E0CBD04, Nop}, {0x4300, 0, 0}, 0x4400},
        {"v_sin_f16 v6, v4", {0x7E0CC104, Nop}, {0, 0, 0}, 0},
        {"v_cos_f16 v6, v4", {0x7E0CC304, Nop}, {0, 0, 0}, 0x3C00},
        {"v_cvt_f16_i16 v6, v4", {0x7E0CA304, Nop}, {0xFFFE, 0, 0}, 0xC000},
        {"v_cvt_f16_u16 v6, v4", {0x7E0CA104, Nop}, {3, 0, 0}, Three},
        {"v_cvt_i16_f16 v6, v4", {0x7E0CA704, Nop}, {0xC100, 0, 0}, 0xFFFE},
        {"v_cvt_u16_f16 v6, v4", {0x7E0CA504, Nop}, {0x4100, 0, 0}, 2},
        {"v_pack_b32_f16 v6, v4, v5",
         {0xD7110006, 0x00020B04},
         {0x11117E01, 0x22220001, 0},
         0x00017E01},
        {"v_pack_b32_f16 v6, -v4, v5 op_sel:[1,0,0]",
         {0xD7110806, 0x20020B04},
         {0x3C000000, 0x4000, 0},
         0x4000BC00},
        {"v_perm_b32 v6, v4, v5, v6",
         {0xD7440006, 0x041A0B04},
         {0x88776655, 0x44332211, 0x0C070200},
         0x00883311},
        {"v_perm_b32 v6, v4, v5, v6, the signs",
         {0xD7440006, 0x041A0B04},
         {0x80000000, 0x00008000, 0x0B0A0908},
         0xFF0000FF},
        {"v_perm_b32 v6, v4, v5, v6, the constants",
         {0xD7440006, 0x041A0B04},
         {0x88776655, 0x44332211, 0xFF0D0504},
         0xFFFF6655},
        {"v_xnor_b32 v6, v4, v5", {0x3C0C0B04, Nop}, {0xFF00FF00, 0x0F0F0F0F, 0}, 0x0FF00FF0},
        // The scalar ones, and v_mov_b32 v6, s6.
        {"s_orn2_b32 s6, s0, s1", {0x8B060100, 0x7E0C0206}, {1, 0xFFFFFFF0, 0}, 0xF},
        {"s_xnor_b32 s6, s0, s1", {0x8E060100, 0x7E0C0206}, {1, 3, 0}, 0xFFFFFFFD},
        {"s_sext_i32_i8 s6, s0", {0xBE861900, 0x7E0C0206}, {0x180, 0, 0}, 0xFFFFFF80},
        {"s_sext_i32_i16 s6, s0", {0xBE861A00, 0x7E0C0206}, {0x18000, 0, 0}, 0xFFFF8000},
        {"s_bcnt0_i32_b32 s6, s0", {0xBE860D00, 0x7E0C0206}, {0xFFFFFF0F, 0, 0}, 4},
        {"s_ff0_i32_b32 s6, s0", {0xBE861100, 0x7E0C0206}, {0xF, 0, 0}, 4},
        // A literal has both halves, wherever it is.
        {"v_pk_fma_f16 v6, 0x40004200, v4, v5",
         {0xCC0E4006, 0x1C1608FF},
         {0x3C003C00, 0x3C003C00, 0},
         0x42004400,
         0x40004200},
        {"v_pk_fma_f16 v6, 0x40004200, v4, 0x40004200",
         {0xCC0E4006, 0x1BFE08FF},
         {0x3C003C00, 0, 0},
         0x44004600,
         0x40004200},
        {"v_pk_add_u16 v6, v4, 0x20001",
         {0xCC0A4006, 0x1801FF04},
         {0x00050005, 0, 0},
         0x00070006,
         0x00020001},
        {"v_pk_add_i16 v6, v4, -1", {0xCC024006, 0x18018304}, {0x00050005, 0, 0}, 0x00040004},
        {"v_fma_mix_f32 v6, 0x4200, v4, v5",
         {0xCC200006, 0x0C1608FF},
         {f(2), f(1), 0},
         f(7),
         0x4200},
    };
    struct alignas(256) Code {
        std::array<u32, 9> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        programs.push_back({{
            0x7E080200, // v_mov_b32 v4, s0
            0x7E0A0201, // v_mov_b32 v5, s1
            0x7E0C0202, // v_mov_b32 v6, s2
            test.instruction[0],
            test.instruction[1],
            test.literal,
            0xF800180F, // exp mrt0 v6, v6, v6, v6 done vm
            0x06060606,
            0xBF810000, // s_endpgm
        }});
    }
    for (size_t i = 0; i < cases.size(); i++) {
        SCOPED_TRACE(cases[i].name);
        AmdGpu::ShaderMapReset();
        SetRenderShaders(programs[i].words, cases[i].user_data);
        const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
        AmdGpu::ShaderMapAdd(address,
                             {.code_size_bytes = sizeof(programs[i].words), .hash = 0xA000 + i});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        EXPECT_EQ((*pixel)[0], cases[i].expected) << std::hex << (*pixel)[0];
    }
    EXPECT_TRUE(NoValidationErrors());
}

// Instructions on v4 and v5, from s0 and s1, that leave their result in v6 or a lane's bit in VCC.
TEST_F(ShaderCompileTest, RunsClassesShiftsAndShortCompares) {
    struct Case {
        const char* name;
        std::array<u32, 2> instruction;
        std::array<u32, 3> user_data;
        u32 expected;
        bool is_compare;
    };
    const auto f = [](float value) { return std::bit_cast<u32>(value); };
    constexpr u32 Nan = 0x7FC00001;
    constexpr u32 SignalingNan = 0x7F800001;
    std::vector<Case> cases = {
        // v[4:5], as 64 bits, by s2 in v6: a shift comes first.
        {"v_lshlrev_b64 v[6:7], v6, v[4:5]", {0xD6FF0006, 0x00020906}, {0x80000001, 5, 4}, 0x10},
        {"v_lshlrev_b64 v[6:7], v6, v[4:5] past 32",
         {0xD6FF0006, 0x00020906},
         {0x80000001, 5, 33},
         0},
        {"v_lshrrev_b64 v[6:7], v6, v[4:5]",
         {0xD7000006, 0x00020906},
         {0x80000000, 5, 4},
         0x58000000},
        {"v_ashrrev_i64 v[6:7], v6, v[4:5]",
         {0xD7010006, 0x00020906},
         {0, 0x80000000, 63},
         0xFFFFFFFF},
        {"v_add_nc_u16 v6, v4, v5", {0xD7030006, 0x00020B04}, {0xFFFF, 3, 0}, 2},
        // Only the low halves are compared.
        {"v_cmp_eq_u16 vcc, v4, v5", {0x7D540B04, 0xBF800000}, {0x10007, 0x20007, 0}, 1, true},
        {"v_cmp_ne_u16 vcc, v4, v5", {0x7D5A0B04, 0xBF800000}, {0x10007, 0x20007, 0}, 0, true},
        {"v_cmp_lt_i16 vcc, v4, v5", {0x7D120B04, 0xBF800000}, {0xFFFF, 1, 0}, 1, true},
        {"v_cmp_lt_u16 vcc, v4, v5", {0x7D520B04, 0xBF800000}, {0xFFFF, 1, 0}, 0, true},
        {"v_cmp_le_u64 vcc, v[4:5], v[4:5]", {0x7DC60904, 0xBF800000}, {1, 2, 0}, 1, true},
    };
    // v_cmp_class_f32 vcc, v4, mask: a float of each class, against each mask of one, and two more.
    const std::array<u32, 11> floats = {SignalingNan, Nan,         f(-INFINITY), f(-2),
                                        0x80000005,   f(-0.0f),    f(0),         0x5,
                                        f(2),         f(INFINITY), 0xFFC00000};
    for (u32 i = 0; i < floats.size(); i++) {
        const u32 bit = i == 10 ? 2 : 1u << i;
        for (const u32 mask : {0x4u, 0x38u, 0x204u, 0x1F8u, 0x3u, 0x1C4u, 0x202u}) {
            cases.push_back({"v_cmp_class_f32 vcc, v4, mask",
                             {},
                             {floats[i], mask, 0},
                             (mask & bit) != 0 ? 1u : 0u,
                             true});
            // The mask is in VOP3's second source, a literal.
            cases.back().instruction = {0xD488006A, 0x0001FF04 | 0x100};
        }
    }
    struct alignas(256) Code {
        std::array<u32, 12> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        Code code{};
        size_t size = 0;
        const auto put = [&](std::initializer_list<u32> words) {
            for (const u32 word : words) {
                code.words[size++] = word;
            }
        };
        put({0x7E080200, 0x7E0A0201, 0x7E0C0202}); // v_mov_b32 v4, s0; v5, s1; v6, s2
        put({test.instruction[0], test.instruction[1]});
        if (test.instruction[0] == 0xD488006A) {
            put({test.user_data[1]});
        }
        if (test.is_compare) {
            put({0xD5010006, 0x01A90280}); // v_cndmask_b32 v6, 0, 1, vcc
        }
        put({0xF800180F, 0x06060606, 0xBF810000}); // exp mrt0 v6, v6, v6, v6 done vm; s_endpgm
        while (size < code.words.size()) {
            put({0xBF9F0000}); // s_code_end
        }
        programs.push_back(code);
    }
    for (size_t i = 0; i < cases.size(); i++) {
        SCOPED_TRACE(testing::Message() << cases[i].name << ", " << std::hex
                                        << cases[i].user_data[0] << ", " << cases[i].user_data[1]);
        AmdGpu::ShaderMapReset();
        SetRenderShaders(programs[i].words, cases[i].user_data);
        const auto address = reinterpret_cast<VAddr>(programs[i].words.data());
        AmdGpu::ShaderMapAdd(address,
                             {.code_size_bytes = sizeof(programs[i].words), .hash = 0xB000 + i});
        ASSERT_TRUE(Compile());
        const auto pixel = Render();
        ASSERT_TRUE(pixel.has_value());
        EXPECT_EQ((*pixel)[0], cases[i].expected) << std::hex << (*pixel)[0];
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A shader that's called for a ray's hit is a program of its own: its registers come from the one
// that calls it and go back there, and it needs no resources but memory by address. What's after
// its return isn't code.
TEST(ShaderTranslateTest, HitShaderIsCallable) {
    static constexpr std::array<u32, 11> Program = {
        0xF4080508, 0xFA000040, // s_load_dwordx4 s[20:23], s[16:17], 0x40
        0xBF8C0000,             // s_waitcnt 0
        0xE0042000, 0x8005100C, // buffer_load_format_xy v[16:17], v12, s[20:23], 0 idxen
        0x7C081F0E,             // v_cmp_gt_f32 vcc_lo, v14, v15
        0xBE90036A,             // s_mov_b32 s16, vcc_lo
        0xBE80200E,             // s_setpc_b64 s[14:15]
        0x00000000, 0xFFFFFFFF, 0x00000000,
    };
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(true);
    const std::array<u32, 32> user_data{};
    Shader::Info info{Shader::HwStage::Compute, Shader::SwStage::Compute,
                      Shader::ShaderParams{.user_data = user_data, .code = Program}};
    Shader::RuntimeInfo runtime_info{};
    runtime_info.Initialize(Shader::HwStage::Compute, Shader::SwStage::Compute);
    runtime_info.props.wave32 = 1;
    runtime_info.props.callable = 1;
    Shader::Profile profile{.supported_spirv = 0x00010600, .subgroup_size = 32};
    profile.support_int8 = true;
    profile.support_int16 = true;
    profile.support_int64 = true;
    profile.support_float16 = true;
    profile.support_bda = true;
    profile.sparse_page_shift = 16;
    Shader::Pools pools;
    const auto program = Shader::TranslateProgram(Program, pools, info, runtime_info, profile);
    u32 num_given_back = 0;
    for (const auto* block : program.blocks) {
        for (const auto& inst : block->Instructions()) {
            const auto opcode = inst.GetOpcode();
            num_given_back += opcode == Shader::IR::Opcode::SetPayloadU32;
            EXPECT_NE(opcode, Shader::IR::Opcode::InverseBallot);
            EXPECT_NE(opcode, Shader::IR::Opcode::LoadBufferFormatF32);
        }
    }
    EXPECT_EQ(num_given_back, Shader::Gcn::HitPayloadVgprs + 1);
    EXPECT_TRUE(info.buffers.empty() || info.buffers[0].IsSpecial());
    EXPECT_TRUE(info.images.empty());

    Shader::Backend::Bindings binding{};
    const auto spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, program, binding);
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    std::optional<u32> execution_model;
    for (size_t at = 5; at < spv.size() && (spv[at] >> 16) != 0; at += spv[at] >> 16) {
        constexpr u32 OpEntryPoint = 15;
        if ((spv[at] & 0xFFFF) == OpEntryPoint) {
            execution_model = spv[at + 1];
        }
    }
    constexpr u32 CallableKHR = 5318;
    EXPECT_EQ(execution_model, CallableKHR);
}

// A dword of shared memory for each lane, which a shader puts registers away in.
TEST(ShaderTranslateTest, SharedMemoryByLane) {
    static constexpr std::array<u32, 7> Program = {
        0xBEFC03FF, 0x00010040, // s_mov_b32 m0, 0x10040: only the low half counts
        0xDAC00108, 0x00000400, // ds_write_addtid_b32 v4 offset:0x108
        0xDAC40010, 0x05000000, // ds_read_addtid_b32 v5 offset:0x10
        0xBF810000,             // s_endpgm
    };
    const std::array<u32, 32> user_data{};
    Shader::Info info{Shader::HwStage::Compute, Shader::SwStage::Compute,
                      Shader::ShaderParams{.user_data = user_data, .code = Program}};
    Shader::RuntimeInfo runtime_info{};
    runtime_info.Initialize(Shader::HwStage::Compute, Shader::SwStage::Compute);
    runtime_info.props.num_allocated_vgprs = 8;
    runtime_info.props.wave32 = 1;
    runtime_info.hw.cs.workgroup_size = {32, 1, 1};
    runtime_info.hw.cs.shared_memory_size = 1024;
    const Shader::Profile profile{.max_shared_memory_size = 32768, .subgroup_size = 32};
    Shader::Pools pools;
    const auto program = Shader::TranslateProgram(Program, pools, info, runtime_info, profile);
    bool found = false;
    for (const auto* block : program.blocks) {
        for (const auto& inst : block->Instructions()) {
            if (inst.GetOpcode() != Shader::IR::Opcode::WriteSharedU32) {
                continue;
            }
            found = true;
            // The offsets, and four times the lane, in whatever order the passes leave them.
            u32 sum = 0;
            u32 lanes = 0;
            const auto add = [&](auto&& self, const Shader::IR::Value& value) -> void {
                if (value.IsImmediate()) {
                    sum += value.U32();
                    return;
                }
                const auto* op = value.Inst();
                if (op->GetOpcode() == Shader::IR::Opcode::IAdd32) {
                    self(self, op->Arg(0));
                    self(self, op->Arg(1));
                } else if (op->GetOpcode() == Shader::IR::Opcode::ShiftLeftLogical32) {
                    EXPECT_EQ(op->Arg(0).Inst()->GetOpcode(), Shader::IR::Opcode::LaneId);
                    EXPECT_EQ(op->Arg(1).U32(), 2u);
                    lanes++;
                } else {
                    ADD_FAILURE() << "an unexpected part of the address";
                }
            };
            add(add, inst.Arg(0));
            EXPECT_EQ(sum, 0x148u);
            EXPECT_EQ(lanes, 1u);
        }
    }
    EXPECT_TRUE(found);
}

// Three and four dwords at once of the memory a workgroup shares.
TEST(ShaderTranslateTest, WideSharedMemory) {
    const std::array<u32, 32> user_data{};
    Shader::Info info{Shader::HwStage::Compute, Shader::SwStage::Compute,
                      Shader::ShaderParams{.user_data = user_data, .code = GsSharedMemory}};
    Shader::RuntimeInfo runtime_info{};
    runtime_info.Initialize(Shader::HwStage::Compute, Shader::SwStage::Compute);
    runtime_info.props.num_allocated_vgprs = 8;
    runtime_info.props.wave32 = 1;
    runtime_info.hw.cs.workgroup_size = {32, 1, 1};
    runtime_info.hw.cs.shared_memory_size = 1024;
    const Shader::Profile profile{.max_shared_memory_size = 32768, .subgroup_size = 32};
    Shader::Pools pools;
    const auto program =
        Shader::TranslateProgram(GsSharedMemory, pools, info, runtime_info, profile);
    // Where each dword goes, and where it's from, or the constant.
    std::vector<std::pair<u32, u32>> copies;
    for (const auto* block : program.blocks) {
        for (const auto& inst : block->Instructions()) {
            if (inst.GetOpcode() == Shader::IR::Opcode::WriteSharedU32) {
                if (inst.Arg(1).IsImmediate()) {
                    copies.emplace_back(inst.Arg(0).U32(), inst.Arg(1).U32());
                    continue;
                }
                const auto* load = inst.Arg(1).Inst();
                ASSERT_EQ(load->GetOpcode(), Shader::IR::Opcode::LoadSharedU32);
                copies.emplace_back(inst.Arg(0).U32(), load->Arg(0).U32());
            }
        }
    }
    const std::vector<std::pair<u32, u32>> expected = {{16, 32}, {20, 36}, {24, 40}, {28, 44},
                                                       {80, 64}, {84, 68}, {88, 72}, {96, 7}};
    EXPECT_EQ(copies, expected);
}

TEST_F(ShaderCompileTest, ProgramsAndPermutationsAreCached) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(cache->NumModules(), 2u);
    const auto ps_module = StageModule(Shader::SwStage::Fragment);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(cache->NumModules(), 2u);
    EXPECT_EQ(StageModule(Shader::SwStage::Fragment), ps_module);
    // Another export format is another permutation of the pixel shader.
    Regs().color_export_format.raw = u32(AmdGpu::ShaderExportFormat::AR_32);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(cache->NumModules(), 3u);
    EXPECT_NE(StageModule(Shader::SwStage::Fragment), ps_module);
    EXPECT_TRUE(NoValidationErrors());
}

// What a game left in the place of a texture and a sampler is a null one, which doesn't make a
// permutation of the shader.
TEST(ShaderResources, GarbageIsNull) {
    struct {
        std::array<u32, 12> flattened_ud_buf{};
    } info;
    Shader::SamplerResource sampler{};
    sampler.sharp_fetch.summary = Shader::SharpFetch<AmdGpu::Sampler>::Summary::SingleLoad;
    sampler.sharp_fetch.offsets[0] = 0;
    // Trilinear, 16 times anisotropic, to a mip of 15.99, with a custom border at 0xFFF.
    const std::array<u32, 4> good{0x00000892, 0x00FFF000, 0x09500000, 0xC0000FFF};
    std::ranges::copy(good, info.flattened_ud_buf.begin());
    auto sharp = sampler.GetSharp(info);
    EXPECT_EQ(std::memcmp(&sharp, good.data(), sizeof(sharp)), 0);
    for (const auto& bad : {
             std::array<u32, 4>{0x60000000, 0, 0, 0},                   // a filter mode of 3
             std::array<u32, 4>{0x00118C00, 0, 0, 0},                   // an anisotropy of 6
             std::array<u32, 4>{0, 0, 0x0C000000, 0},                   // a mip filter of 3
             std::array<u32, 4>{0x3F800000, 0x3F800000, 0, 0x3F800000}, // floats
         }) {
        std::ranges::copy(bad, info.flattened_ud_buf.begin());
        EXPECT_FALSE(sampler.GetSharp(info)) << std::hex << bad[0];
    }

    Shader::ImageResource image{};
    image.sharp_fetch.summary = Shader::SharpFetch<AmdGpu::Image>::Summary::SingleLoad;
    image.sharp_fetch.offsets[0] = 0;
    AmdGpu::Image texture = AmdGpu::Image::Null(false);
    texture.base_address = 0x1234;
    std::memcpy(info.flattened_ud_buf.data(), &texture, sizeof(texture));
    EXPECT_TRUE(image.GetSharp(info));
    texture.format = 0;
    std::memcpy(info.flattened_ud_buf.data(), &texture, sizeof(texture));
    EXPECT_FALSE(image.GetSharp(info));
}

TEST_F(ShaderCompileTest, UnknownProgramIsNotCompiled) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    // A vertex shader the game didn't make.
    Regs().es_program_address = reinterpret_cast<VAddr>(VsNoFetch.data()) >> 8;
    EXPECT_FALSE(Compile());
    EXPECT_EQ(StageInfo(Shader::SwStage::Vertex), nullptr);
    EXPECT_NE(StageInfo(Shader::SwStage::Fragment), nullptr);
    EXPECT_EQ(cache->NumModules(), 1u);
}

TEST_F(ShaderCompileTest, OnlyNggVertexStages) {
    SetPixelShader(PsConstant, 0, u32(AmdGpu::ShaderExportFormat::ABGR_32));
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    // The hull stage too: tessellation, which isn't done yet.
    Regs().stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x02002004);
    EXPECT_FALSE(Compile());
    EXPECT_EQ(StageInfo(Shader::SwStage::Vertex), nullptr);
    // No primitive generation: the PS4's vertex stage.
    Regs().stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0);
    EXPECT_FALSE(Compile());
}

TEST_F(ShaderCompileTest, NoPixelShader) {
    SetVertexTables();
    SetVertexShader(VsFetch, true);
    ASSERT_TRUE(Compile());
    EXPECT_EQ(StageInfo(Shader::SwStage::Fragment), nullptr);
    EXPECT_NE(StageInfo(Shader::SwStage::Vertex), nullptr);
    EXPECT_EQ(cache->NumModules(), 1u);
}

} // namespace
