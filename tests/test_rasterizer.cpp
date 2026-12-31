// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include <SDL3/SDL_hints.h>

#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "core/kernel/address_space.h"
#include "core/kernel/kernel.h"
#include "core/libraries/agc/agc.h"
#include "core/signals.h"
#include "sdl_window.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/shader_map.h"
#include "video_core/amdgpu/tiling_ps5.h"
#include "video_core/renderer_vulkan/vk_hit_shaders.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

#include "running_game.h"
#include "test_programs.h"
#include "vulkan_window.h"

using AmdGpu::DataFormat;
using AmdGpu::NumberFormat;
using namespace TestPrograms;

namespace {

constexpr u32 Width = 64;
constexpr u32 Height = 64;
constexpr u64 GuestSize = 4_MB;
// Where the guest memory's parts are: the render target, the texture, the vertices, the
// constants and the tables.
constexpr u64 TargetOffset = 0;
constexpr u64 TextureOffset = 1_MB;
constexpr u64 VerticesOffset = 2_MB;
constexpr u64 ConstantsOffset = 2_MB + 0x1000;
constexpr u64 TablesOffset = 2_MB + 0x2000;
// The target's color before the draws.
constexpr u32 Cleared = 0x11223344;

std::array<u32, 3> DrawAuto(u32 count = 3) {
    return {Libraries::Agc::Pm4Header(3, 0x2D, 0), count, 2};
}

// The GPU drawing into the game's memory with the rasterizer bound to it, on a Vulkan device
// with the validation layer: lavapipe, say. The tests are skipped without one. The rasterizer
// is made before the memory's mapped, so the GPU's mappings are its, and linear targets are
// read back to the memory once the GPU's submits are done.
class RasterizerTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        if (!CanMakeVulkanWindows()) {
            GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
        }
        window = Frontend::WindowSDL::Create(64, 64, "shadPS5 rasterizer test");
        ASSERT_NE(window, nullptr);
        instance = Vulkan::Instance::Create(-1, true);
        if (instance == nullptr) {
            GTEST_SKIP() << "no Vulkan device";
        }
        memory = Core::Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        null_gpu = EmulatorSettings.IsNullGPU();
        readback_linear = EmulatorSettings.IsReadbackLinearImagesEnabled();
        EmulatorSettings.SetNullGPU(false);
        EmulatorSettings.SetReadbackLinearImagesEnabled(true);
        AmdGpu::ShaderMapReset();
        errors = Vulkan::ValidationErrorCount();

        // As in the emulator, the lazy PLT handler is there before the rasterizer: the GPU's
        // page tracking is still called.
        Core::Signals::Instance()->RegisterAccessViolationHandler(
            +[](void*, void*) { return false; }, 0);
        gpu = std::make_unique<AmdGpu::Oberon>();
        scheduler = std::make_unique<Vulkan::Scheduler>(*instance);
        runtime = std::make_unique<Vulkan::Runtime>(*instance, *scheduler);
        rasterizer =
            std::make_unique<Vulkan::Rasterizer>(*instance, *scheduler, *runtime, gpu.get());

        PAddr allocated = 0;
        ASSERT_EQ(memory->GetDmemManager().Allocate(0, memory->GetTotalDirectSize(), GuestSize, 0,
                                                    3, &allocated),
                  Core::KernelError::Ok);
        phys = allocated;
        VAddr addr = 0;
        ASSERT_EQ(memory->MapDirectMemory(&addr, GuestSize, Core::DmemMemoryType::WcGarlic,
                                          guest_prot, Core::MemoryMapFlags::NoFlags, phys, 0),
                  Core::KernelError::Ok);
        guest = addr;
        ASSERT_TRUE(rasterizer->IsMapped(guest, GuestSize)) << "mapped for the GPU";
        std::fill_n(Target(), Width * Height, Cleared);
    }

    void TearDown() override {
        if (guest != 0) {
            EXPECT_EQ(memory->UnmapMemory(guest, GuestSize), Core::KernelError::Ok);
            EXPECT_FALSE(rasterizer->IsMapped(guest, GuestSize)) << "unmapped for the GPU";
        }
        if (phys != PAddr(-1)) {
            EXPECT_EQ(memory->GetDmemManager().Free(phys, GuestSize, false), Core::KernelError::Ok);
        }
        rasterizer.reset();
        runtime.reset();
        scheduler.reset();
        gpu.reset();
        const u64 before_device = Vulkan::ValidationErrorCount();
        instance.reset();
        EXPECT_EQ(Vulkan::ValidationErrorCount(), before_device)
            << "everything made on the device is gone with it";
        window.reset();
        if (memory != nullptr) {
            EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
            EmulatorSettings.SetNullGPU(null_gpu);
            EmulatorSettings.SetReadbackLinearImagesEnabled(readback_linear);
        }
        AmdGpu::ShaderMapReset();
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    }

    template <typename T = u8>
    T* At(u64 offset) {
        return reinterpret_cast<T*>(guest + offset);
    }

    u32* Target() {
        return At<u32>(TargetOffset);
    }

    u32 Pixel(u32 x, u32 y) {
        return Target()[y * Width + x];
    }

    AmdGpu::Regs& Regs() {
        return gpu->regs;
    }

    // Color buffer 0: the target, 64x64 of 8_8_8_8 unorm in the swizzle mode, and the
    // viewport over it.
    void SetTarget(u32 swizzle_mode = 0) {
        auto& regs = Regs();
        const VAddr address = guest + TargetOffset;
        regs.color_buffers[0].base_address = static_cast<u32>(address >> 8);
        regs.color_base_address_ext[0] = static_cast<u32>(address >> 40);
        regs.color_buffers[0].info.format = u32(DataFormat::Format8_8_8_8);
        regs.color_buffers[0].info.number_type = u32(NumberFormat::Unorm);
        regs.color_attrib2[0].mip0_width = Width - 1;
        regs.color_attrib2[0].mip0_height = Height - 1;
        regs.color_attrib3[0].color_sw_mode = swizzle_mode;
        regs.color_target_mask.raw = 0xF;
        regs.color_shader_mask.raw = 0xF;
        regs.viewports[0].xscale = Width / 2.0f;
        regs.viewports[0].xoffset = Width / 2.0f;
        regs.viewports[0].yscale = Height / 2.0f;
        regs.viewports[0].yoffset = Height / 2.0f;
        regs.primitive_type = AmdGpu::PrimitiveType::TriangleList;
    }

    // A pixel shader writing color buffer 0, with one interpolated input.
    void SetPixelShader(std::span<const u32> code, u32 num_user_regs,
                        AmdGpu::ShaderExportFormat export_format) {
        const auto address = reinterpret_cast<VAddr>(code.data());
        AmdGpu::ShaderMapAdd(address, {.code_size_bytes = static_cast<u32>(code.size_bytes()),
                                       .hash = 0x5000000 + address % 0x1000000});
        auto& regs = Regs();
        regs.ps_program.address = address >> 8;
        regs.ps_program.settings.num_vgprs = 1;
        regs.ps_program.settings.num_user_regs = num_user_regs;
        regs.ps_input_ena.persp_center_ena = 1;
        regs.ps_input_addr.persp_center_ena = 1;
        regs.num_interp = 1;
        regs.color_export_format.raw = u32(export_format);
    }

    // An NGG vertex shader; when it fetches, its tables are in user data 4 and 6, and the
    // vertices' V# in the buffer table: three positions in the guest's memory.
    void SetVertexShader(std::span<const u32> code, bool fetches,
                         const std::array<float, 9>& positions = {}) {
        const auto address = reinterpret_cast<VAddr>(code.data());
        AmdGpu::ShaderMapEntry entry{.code_size_bytes = static_cast<u32>(code.size_bytes()),
                                     .hash = 0x6000000 + address % 0x1000000};
        auto& regs = Regs();
        regs.stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x02002000);
        regs.es_program_address = address >> 8;
        regs.gs_program.settings.num_vgprs = 3;
        if (fetches) {
            entry.attrib_table_ud = 6;
            entry.buffer_table_ud = 4;
            entry.input_semantics = semantics;
            float* vertices = At<float>(VerticesOffset);
            std::ranges::copy(positions, vertices);
            std::fill_n(At<float>(ConstantsOffset), 16, 0.0f);
            u32* attrib_table = At<u32>(TablesOffset);
            u32* buffer_table = At<u32>(TablesOffset + 0x100);
            constexpr u32 AttribFormat = (Format32_32_32Float << 2) | 2;
            attrib_table[0] = 0 | (AttribFormat << 5);
            const auto buffer = MakeBuffer(vertices, 12, 3, Format32Float);
            std::memcpy(buffer_table, &buffer, sizeof(buffer));
            regs.gs_program.settings.num_user_regs = 8;
            std::span<u32> ud{regs.gs_program.user_data};
            Put(ud, 0, MakeBuffer(At(ConstantsOffset), 0, 64, Format32Float));
            Put(ud, 4, buffer_table);
            Put(ud, 6, attrib_table);
        } else {
            regs.gs_program.settings.num_user_regs = 0;
        }
        AmdGpu::ShaderMapAdd(address, entry);
    }

    // The geometry shader of squares, its groups of 16 points, and the points and the colors of
    // the instances it fetches: its registers are the game's, but for the size of its groups.
    void SetGeometryShader(std::span<const std::array<float, 3>> points,
                           std::span<const u32> colors, std::span<const u32> code = GsSquares) {
        SetVertexShader(code, true);
        const auto address = reinterpret_cast<VAddr>(code.data());
        AmdGpu::ShaderMapAdd(address, {
                                          .code_size_bytes = static_cast<u32>(code.size_bytes()),
                                          .hash = 0x6000000 + address % 0x1000000,
                                          .attrib_table_ud = 6,
                                          .buffer_table_ud = 4,
                                          .input_semantics = square_semantics,
                                      });
        std::ranges::copy(points, At<std::array<float, 3>>(VerticesOffset));
        u32* color_data = At<u32>(VerticesOffset + 0xC00);
        // Its attribute starts at the buffer's second dword.
        std::ranges::copy(colors, color_data + 1);
        const std::array buffers{
            MakeBuffer(At(VerticesOffset), 12, static_cast<u32>(points.size()), Format32Float),
            MakeBuffer(color_data, 4, static_cast<u32>(colors.size()) + 1, Format32Float)};
        std::memcpy(At(TablesOffset + 0x100), buffers.data(), sizeof(buffers));
        u32* attrib_table = At<u32>(TablesOffset);
        attrib_table[0] = 0 | (((Format32_32_32Float << 2) | 2) << 5);
        attrib_table[1] = 1 | (((Format8_8_8_8Unorm << 2) | 3) << 5) | (4u << 14) | (1u << 26);

        auto& regs = Regs();
        regs.stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x00402020);
        regs.gs_program.settings.num_vgprs = 7;
        regs.gs_program.settings.gs_lds_size = 1;
        regs.ge_cntl.primitive_group_size = 32;
        regs.ge_cntl.vertex_group_size = 32;
        regs.ge_max_output_per_subgroup = 64;
        regs.vgt_gs_max_vert_out = 4;
        regs.ge_ngg_subgrp_cntl.primitive_amplification = 2;
        regs.vgt_gs_out_prim_type = AmdGpu::GsOutputPrimitiveType::TriangleStrip;
        regs.vgt_esgs_ring_itemsize = 4;
        regs.primitive_type = AmdGpu::PrimitiveType::PointList;
        SetPixelShader(PsParameter, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    }

    // A geometry shader of two halves, with a group's size and shared memory for 64 vertices.
    void SetHalves(std::span<const u32> front, std::span<const u32> back) {
        const auto front_address = reinterpret_cast<VAddr>(front.data());
        const auto back_address = reinterpret_cast<VAddr>(back.data());
        AmdGpu::ShaderMapAdd(front_address,
                             {.code_size_bytes = static_cast<u32>(front.size_bytes()),
                              .hash = 0x8000000 + front_address % 0x1000000,
                              .is_front_half = true});
        AmdGpu::ShaderMapAdd(back_address, {.code_size_bytes = static_cast<u32>(back.size_bytes()),
                                            .hash = 0x9000000 + back_address % 0x1000000});
        auto& regs = Regs();
        regs.stage_enable.raw = static_cast<AmdGpu::ShaderStageEnable::VgtStages>(0x00002030);
        regs.es_program_address = front_address >> 8;
        regs.gs_program.address = back_address >> 8;
        regs.gs_program.settings.num_vgprs = 8;
        regs.gs_program.settings.num_user_regs = 0;
        regs.gs_program.settings.gs_lds_size = 8;
        regs.ge_cntl.primitive_group_size = 64;
        regs.ge_cntl.vertex_group_size = 64;
        regs.ge_max_output_per_subgroup = 192;
        regs.vgt_gs_max_vert_out = 3;
        regs.ge_ngg_subgrp_cntl.primitive_amplification = 1;
        regs.vgt_gs_out_prim_type = AmdGpu::GsOutputPrimitiveType::TriangleStrip;
        regs.vgt_esgs_ring_itemsize = 4;
        regs.vs_output_control.vs_out_misc_enable = 1;
        regs.vs_output_control.use_vtx_render_target_idx = 1;
        SetPixelShader(PsParameter, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    }

    // A row of 8 squares of 4 pixels, 8 apart, for each 8 points, from the target's corner.
    static std::vector<std::array<float, 3>> SquareGrid(u32 count) {
        std::vector<std::array<float, 3>> points;
        for (u32 i = 0; i < count; i++) {
            points.push_back({(static_cast<float>(i % 8) * 8 + 4) / 32 - 1,
                              (static_cast<float>(i / 8) * 8 + 4) / 32 - 1, 2.0f / 32});
        }
        return points;
    }

    // The color in the middle of a square of the grid.
    u32 Square(u32 index) {
        return Pixel(index % 8 * 8 + 4, index / 8 * 8 + 4);
    }

    // The textured pixel shader's 8x8 8_8_8_8 unorm texture of one color, in the swizzle mode,
    // its sampler, and the constant buffer that scales its sample by one. The PS5's linear rows
    // are 256 bytes apart; a tiled texture fills its 64 KB block.
    void SetTexture(u32 color, u32 swizzle_mode = 0) {
        u32* texels = At<u32>(TextureOffset);
        std::fill_n(texels, swizzle_mode != 0 ? 64_KB / 4 : 8 * 64, color);
        float* constants = At<float>(ConstantsOffset + 0x100);
        std::fill_n(constants, 4, 1.0f);
        std::fill_n(constants + 4, 4, 0.0f);
        std::span<u32> ud{Regs().ps_program.user_data};
        std::array<u32, 8> tsharp{};
        const VAddr address = reinterpret_cast<VAddr>(texels);
        tsharp[0] = static_cast<u32>(address >> 8);
        tsharp[1] = static_cast<u32>(address >> 40) | (Format8_8_8_8Unorm << 20) | (3u << 30);
        tsharp[2] = 1u | (7u << 14) | (1u << 31);
        tsharp[3] = 0xFAC | (swizzle_mode << 20) | (9u << 28);
        Put(ud, 0, tsharp);
        Put(ud, 8, std::array<u32, 4>{});
        Put(ud, 12, MakeBuffer(constants, 0, 32, Format32Float));
    }

    // The same, of the memory at the address, whatever is in it: a 64x64 texture of 32 bits a
    // texel. Its T# is of levels from 0 to last_level.
    void SetTextureAt(VAddr address, u32 format, u32 swizzle_mode, u32 last_level = 0) {
        SetTexture(0);
        std::span<u32> ud{Regs().ps_program.user_data};
        std::array<u32, 8> tsharp{};
        tsharp[0] = static_cast<u32>(address >> 8);
        tsharp[1] = static_cast<u32>(address >> 40) | (format << 20) | (3u << 30);
        tsharp[2] = 15u | (63u << 14) | (1u << 31);
        tsharp[3] = 0xFAC | (last_level << 16) | (swizzle_mode << 20) | (9u << 28);
        Put(ud, 0, tsharp);
    }

    // Dispatches CsFill over the buffer, from the value first on, or another program like it.
    void Fill(const AmdGpu::Buffer& buffer, u32 first, u32 size, u32 modifier,
              std::span<const u32> code = CsFill, u32 shared_memory = 0, u64 hash = 0) {
        std::array<u32, 5> ud{};
        Put(ud, 0, buffer);
        ud[4] = first;
        Dispatch(code, ud, size, modifier, shared_memory, hash);
        rasterizer->ReadMemory(buffer.base_address, buffer.GetSize());
    }

    // Dispatches a compute shader of groups of 64 threads, with its user data.
    void Dispatch(std::span<const u32> code, std::span<const u32> ud, u32 size, u32 modifier,
                  u32 shared_memory = 0, u64 hash = 0) {
        const auto address = reinterpret_cast<VAddr>(code.data());
        AmdGpu::ShaderMapAdd(address, {.code_size_bytes = static_cast<u32>(code.size_bytes()),
                                       .hash = hash != 0 ? hash : 0x7000000 + address % 0x1000000});
        using namespace Libraries::Agc;
        const u32 num_user_regs = static_cast<u32>(ud.size());
        std::vector<ShaderRegister> regs{
            {0x20C, static_cast<u32>(address >> 8)},
            {0x20D, static_cast<u32>(address >> 40)},
            {0x212, 0x002C0040},
            // The user data, the group's x and its size, and
            // its shared memory, in 128 dwords.
            {0x213, (num_user_regs << 1) | (1u << 7) | (1u << 10) | (shared_memory << 15)},
            {0x207, 64},
            {0x208, 1},
            {0x209, 1}};
        for (u32 i = 0; i < num_user_regs; ++i) {
            regs.push_back({0x240 + i, ud[i]});
        }
        std::array<u32, 96> dcb{};
        CommandBuffer cb{};
        cb.bottom = cb.cursor_up = dcb.data();
        cb.top = cb.cursor_down = dcb.data() + dcb.size();
        ASSERT_NE(sceAgcCbSetShRegistersDirect(&cb, regs.data(), num_user_regs + 7), nullptr);
        ASSERT_NE(sceAgcCbDispatch(&cb, size, 1, 1, modifier), nullptr);
        Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
    }

    void Submit(std::span<const u32> dcb) {
        gpu->SubmitGfx(dcb);
        Sync();
    }

    // Waits for the GPU's submits, and for their work's read back to the memory: on the
    // GPU's thread, as the rasterizer does it there once the submits are done.
    void Sync() {
        gpu->WaitGpuIdle();
        gpu->SendCommand<true>([this] { rasterizer->OnSubmit(); });
    }

    bool NoValidationErrors() const {
        return Vulkan::ValidationErrorCount() == errors;
    }

    // Draws from the game's vertices, then has the game write new ones and draws again.
    void DrawThenWriteTheVertices();

    Core::MemoryManager* memory{};
    PAddr phys = PAddr(-1);
    VAddr guest{};
    Core::MemoryProt guest_prot = Core::MemoryProt::CpuReadWrite | Core::MemoryProt::GpuReadWrite;
    bool null_gpu{};
    bool readback_linear{};
    u64 errors{};
    std::unique_ptr<Frontend::WindowSDL> window;
    std::unique_ptr<Vulkan::Instance> instance;
    std::unique_ptr<AmdGpu::Oberon> gpu;
    std::unique_ptr<Vulkan::Scheduler> scheduler;
    std::unique_ptr<Vulkan::Runtime> runtime;
    std::unique_ptr<Vulkan::Rasterizer> rasterizer;
    // Semantic 0, in hardware slot 9, 3 components.
    std::array<u32, 1> semantics = {0 | (9u << 8) | (3u << 16)};
    // The squares' 0 and 1, of 3 and 4.
    std::array<u32, 2> square_semantics = {0 | (9u << 8) | (3u << 16), 1 | (13u << 8) | (4u << 16)};
};

// R, G, B and A of a pixel, as bytes.
std::array<u32, 4> Rgba(u32 pixel) {
    return {pixel & 0xFF, (pixel >> 8) & 0xFF, (pixel >> 16) & 0xFF, pixel >> 24};
}

} // namespace

// The triangle over the target is drawn into the game's memory: (1, 0.5, 0, 1) everywhere.
TEST_F(RasterizerTest, DrawsIntoTheGamesMemory) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());
    for (const auto& [x, y] : {std::pair{0u, 0u},
                               {Width - 1, 0u},
                               {0u, Height - 1},
                               {Width - 1, Height - 1},
                               {30u, 20u}}) {
        SCOPED_TRACE(testing::Message() << x << ", " << y);
        const auto rgba = Rgba(Pixel(x, y));
        EXPECT_EQ(rgba[0], 0xFFu);
        EXPECT_NEAR(rgba[1], 0x80u, 1u);
        EXPECT_EQ(rgba[2], 0u);
        EXPECT_EQ(rgba[3], 0xFFu);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// DPP's row shifts: each pixel's lane reads its row's lane before it, and the second one after it.
TEST_F(RasterizerTest, ShiftsLanes) {
    SetTarget();
    SetPixelShader(PsRowShifts, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    Regs().ps_w32_en = 1;
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());
    const u32 num_lanes = instance->SubgroupSize();
    u32 num_shifted = 0;
    // Away from the target's edges, where every lane is on.
    for (u32 y = 16; y < 48; y++) {
        for (u32 x = 16; x < 48; x++) {
            SCOPED_TRACE(testing::Message() << x << ", " << y);
            const auto [lane, before, after, alpha] = Rgba(Pixel(x, y));
            ASSERT_LT(lane, num_lanes);
            ASSERT_EQ(before, lane % 16 == 0 ? 0 : 100 + lane - 1);
            const bool has_after = lane % 16 < 14 && lane + 2 < num_lanes;
            ASSERT_EQ(after, has_after ? 100 + lane + 2 : 0);
            num_shifted += before != 0 && after != 0;
        }
    }
    EXPECT_GT(num_shifted, 0u);
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader's draw changes nothing, and the next one is drawn.
TEST_F(RasterizerTest, SkipsGeometryShaders) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(GsSharedMemory, false);
    Regs().stage_enable.gs_en = 1;
    const u32 pixel = Pixel(30, 20);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(30, 20), pixel);
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());
    EXPECT_NE(Pixel(30, 20), pixel);
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader in two halves that draws a triangle to each of the target's layers, or of a
// volume's slices.
TEST_F(RasterizerTest, DrawsGeometryShadersInTwoHalves) {
    if (!instance->IsMeshShaderSupported()) {
        GTEST_SKIP() << "no mesh shaders";
    }
    constexpr u32 NumLayers = 4;
    for (const bool is_volume : {false, true}) {
        for (const auto primitive :
             {AmdGpu::PrimitiveType::TriangleList, AmdGpu::PrimitiveType::TriangleStrip}) {
            SCOPED_TRACE(testing::Message() << (is_volume ? "volume" : "layers") << ", primitive "
                                            << static_cast<u32>(primitive));
            SetTarget();
            SetHalves(GsFrontHalf, GsBackHalf);
            auto& regs = Regs();
            regs.primitive_type = primitive;
            regs.num_instances.num_instances = NumLayers;
            regs.color_buffers[0].view.slice_max = NumLayers - 1;
            regs.color_attrib3[0].mip0_depth = NumLayers - 1;
            regs.color_attrib3[0].resource_type = is_volume ? 2 : 1;
            std::fill_n(Target(), Width * Height * NumLayers, 0u);
            Submit(DrawAuto());
            for (u32 layer = 0; layer < NumLayers; layer++) {
                const auto rgba = Rgba(Target()[Width * (Height * layer + 20) + 30]);
                EXPECT_EQ(rgba[0], 35u) << "layer " << layer;
                EXPECT_EQ(rgba[1], layer);
                EXPECT_EQ(rgba[3], 0xFFu);
            }
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A vertex shader that culls its primitives draws them, by an indirect draw too.
TEST_F(RasterizerTest, DrawsCullingVertexShaders) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsCulls, false);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu);
    EXPECT_EQ(Rgba(Pixel(Width - 1, Height - 1))[0], 0xFFu);

    std::fill_n(Target(), Width * Height, 0u);
    constexpr std::array<u32, 4> Arguments = {3, 1, 0, 0};
    std::ranges::copy(Arguments, At<u32>(VerticesOffset + 0x800));
    gpu->SendCommand<true>([this] {
        rasterizer->DrawIndirect(false, guest + VerticesOffset + 0x800, 0, 16, 1, 0, 0, 0);
    });
    Sync();
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// A jump to a draw that depends on a value a compute shader has just written.
TEST_F(RasterizerTest, JumpsByWhatTheGpuWrote) {
    using namespace Libraries::Agc;
    u32* commands = At<u32>(VerticesOffset + 0x2000);
    u32* predicate = At<u32>(VerticesOffset + 0x3000);
    const auto draw = DrawAuto();
    std::ranges::copy(draw, commands);
    // CsFill writes the value plus the thread's index.
    for (const u32 first : {0u, 1u}) {
        SCOPED_TRACE(first);
        SetTarget();
        SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
        Regs().num_interp = 0;
        SetVertexShader(VsTriangle, false);
        std::fill_n(Target(), Width * Height, 0u);
        std::fill_n(predicate, 64, 0u);
        std::array<u32, 5> ud{};
        Put(ud, 0, MakeBuffer(predicate, 4, 1, Format32Float));
        ud[4] = first;
        Dispatch(CsFill, ud, 1, 0);
        std::array<u32, 32> dcb{};
        CommandBuffer cb{};
        cb.bottom = cb.cursor_up = dcb.data();
        cb.top = cb.cursor_down = dcb.data() + dcb.size();
        sceAgcDcbSetPredication(&cb, 1, 3, 0, predicate, 0);
        sceAgcSetPacketPredication(
            sceAgcDcbJump(&cb, 0, 0, commands, static_cast<u32>(draw.size())), 1);
        sceAgcDcbSetPredication(&cb, 0, 0, 0, nullptr, 0);
        Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
        EXPECT_EQ(Rgba(Pixel(30, 20))[0], first != 0 ? 0xFFu : 0u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// Jumps to memory the GPU doesn't have, or to what isn't packets, are left out.
TEST_F(RasterizerTest, LeavesBrokenJumpsOut) {
    using namespace Libraries::Agc;
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    u32* zeros = At<u32>(VerticesOffset + 0x2000);
    std::fill_n(zeros, 8, 0u);
    u32* cut = At<u32>(VerticesOffset + 0x2100);
    const auto draw = DrawAuto();
    std::ranges::copy(draw, cut);
    const std::array<std::pair<const u32*, u32>, 4> targets = {{
        {reinterpret_cast<const u32*>(0x7'0000'0000), 8},
        {nullptr, 8},
        {zeros, 8},
        {cut, static_cast<u32>(draw.size()) - 1},
    }};
    std::array<u32, 32> dcb{};
    CommandBuffer cb{};
    cb.bottom = cb.cursor_up = dcb.data();
    cb.top = cb.cursor_down = dcb.data() + dcb.size();
    for (const auto& [target, size] : targets) {
        ASSERT_NE(sceAgcDcbJump(&cb, 0, 0, target, size), nullptr);
    }
    Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
    EXPECT_EQ(Pixel(30, 20), Cleared);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu) << "the next is drawn";
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader's squares: 20 points, a whole group and a part of one, for two instances. A
// square of null triangles isn't drawn, nor is anything between them.
TEST_F(RasterizerTest, DrawsGeometryShaders) {
    if (!instance->IsMeshShaderSupported()) {
        GTEST_SKIP() << "no mesh shaders";
    }
    SetTarget();
    auto points = SquareGrid(20);
    points[5][2] = -points[5][2];
    constexpr std::array<u32, 2> Colors = {0xFF0000FF, 0xFF00FF00};
    SetGeometryShader(points, Colors);
    Regs().num_instances.num_instances = 2;
    Submit(DrawAuto(20));
    for (u32 instance = 0; instance < 2; instance++) {
        for (u32 i = 0; i < 32; i++) {
            SCOPED_TRACE(testing::Message() << "instance " << instance << ", square " << i);
            EXPECT_EQ(Square(instance * 32 + i), i < 20 && i != 5 ? Colors[instance] : Cleared);
        }
    }
    // The first square's edges.
    EXPECT_EQ(Pixel(1, 1), Cleared);
    EXPECT_EQ(Pixel(2, 2), Colors[0]);
    EXPECT_EQ(Pixel(5, 5), Colors[0]);
    EXPECT_EQ(Pixel(6, 6), Cleared);

    // The next draw, with a vertex shader, is as ever.
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Regs().primitive_type = AmdGpu::PrimitiveType::TriangleList;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Square(5))[0], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader's points by their indices, of 2 bytes, starting in the middle of a dword, and
// of 4, with an offset added to them.
TEST_F(RasterizerTest, DrawsIndexedGeometryShaders) {
    if (!instance->IsMeshShaderSupported()) {
        GTEST_SKIP() << "no mesh shaders";
    }
    SetTarget();
    constexpr std::array<u32, 1> Colors = {0xFF0000FF};
    SetGeometryShader(SquareGrid(64), Colors);
    const std::set<u32> drawn = {3, 8, 21, 34, 63};
    const auto draw = [&](VAddr address, u32 index_type) {
        using Libraries::Agc::Pm4Header;
        const std::array<u32, 10> packets = {
            Pm4Header(3, 0x26, 0),
            static_cast<u32>(address),
            static_cast<u32>(address >> 32),
            Pm4Header(2, 0x13, 0),
            5,
            Pm4Header(5, 0x35, 0),
            5,
            0,
            5,
            0,
        };
        std::fill_n(Target(), Width * Height, Cleared);
        Regs().index_buffer_type.index_type = static_cast<AmdGpu::IndexType>(index_type);
        Submit(packets);
        for (u32 i = 0; i < 64; i++) {
            SCOPED_TRACE(testing::Message() << "square " << i);
            EXPECT_EQ(Square(i), drawn.contains(i) ? Colors[0] : Cleared);
        }
    };
    std::ranges::copy(drawn, At<u16>(VerticesOffset + 0x802));
    draw(guest + VerticesOffset + 0x802, 0);
    std::ranges::transform(drawn, At<u32>(VerticesOffset + 0x844), [](u32 i) { return i - 2; });
    Regs().index_offset = 2;
    draw(guest + VerticesOffset + 0x844, 1);
    EXPECT_TRUE(NoValidationErrors());
}

// A shader that traces rays runs, though they hit nothing: no child of a node is left to go to. Its
// stack's end in scratch memory is empty.
TEST_F(RasterizerTest, RunsShadersThatTraceRays) {
    alignas(256) static constexpr std::array<u32, 11> Code = {
        0xB9E0F814,             // s_setreg_b32 hwreg(flat_scratch_lo), s96
        0xF1989F01, 0x00010408, // image_bvh_intersect_ray v[4:7], v[8:18], s[4:7]
        0x7E020280,             // v_mov_b32 v1, 0
        0xDC704004, 0x007D0100, // scratch_store_dword v0, v1, off offset:4
        0xDC304004, 0x067D0001, // scratch_load_dword v6, v1, off offset:4
        0xE0782000, 0x80000400, // buffer_store_dwordx4 v[4:7], v0, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    u32* output = At<u32>(TextureOffset);
    std::fill_n(output, 64 * 4, 7u);
    std::array<u32, 8> ud{};
    Put(ud, 0, MakeBuffer(output, 16, 64, Format32Float));
    Dispatch(Code, ud, 1, 0x1);
    rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 16);
    for (u32 i = 0; i < 64 * 4; i++) {
        ASSERT_EQ(output[i], i % 4 == 2 ? 0u : 0xFFFFFFFFu) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A lane is written and read by a number that's only known when the shader runs.
TEST_F(RasterizerTest, WritesALaneByNumber) {
    alignas(256) static constexpr std::array<u32, 9> Code = {
        0x7E020287,             // v_mov_b32 v1, 7
        0xD7610001, 0x00000A04, // v_writelane_b32 v1, s4, s5
        0xD7600006, 0x00000B01, // v_readlane_b32 s6, v1, s5
        0x7E040206,             // v_mov_b32 v2, s6
        0xE0742000, 0x80000100, // buffer_store_dwordx2 v[1:2], v0, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    const u32 num_lanes = instance->SubgroupSize();
    for (const u32 lane : {0u, 3u, num_lanes - 1}) {
        SCOPED_TRACE(lane);
        u32* output = At<u32>(TextureOffset);
        std::fill_n(output, 64 * 2, 1u);
        std::array<u32, 6> ud{};
        Put(ud, 0, MakeBuffer(output, 8, 64, Format32Float));
        ud[4] = 99;
        ud[5] = lane;
        Dispatch(Code, ud, 1, 0x8001);
        rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 8);
        for (u32 i = 0; i < 64; i++) {
            ASSERT_EQ(output[i * 2], i % num_lanes == lane ? 99u : 7u) << i;
            ASSERT_EQ(output[i * 2 + 1], 99u) << i;
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// The lanes of a wave run in step, so a group of one wave shares memory without barriers. The
// device's subgroups can have fewer lanes.
TEST_F(RasterizerTest, SharesMemoryInAWaveWithoutBarriers) {
    alignas(256) static constexpr std::array<u32, 14> Code = {
        0x34020082,             // v_lshlrev_b32 v1, 2, v0
        0x4A0400FF, 100,        // v_add_nc_u32 v2, 100, v0
        0xD8340000, 0x00000201, // ds_write_b32 v1, v2
        0xBF8C0000,             // s_waitcnt 0
        0x3A0600BF,             // v_xor_b32 v3, 63, v0
        0x34060682,             // v_lshlrev_b32 v3, 2, v3
        0xD8D80000, 0x04000003, // ds_read_b32 v4, v3
        0xBF8C0000,             // s_waitcnt 0
        0xE0706000, 0x80000400, // buffer_store_dword v4, v0, s[0:3], 0 idxen glc
        0xBF810000,             // s_endpgm
    };
    u32* output = At<u32>(TextureOffset);
    std::fill_n(output, 64, 0u);
    std::array<u32, 4> ud{};
    Put(ud, 0, MakeBuffer(output, 4, 64, Format32Float));
    Dispatch(Code, ud, 1, 1, 1);
    rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 4);
    for (u32 i = 0; i < 64; i++) {
        ASSERT_EQ(output[i], 100 + 63 - i) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A buffer whose descriptor is found by an index that the GPU has, and memory at an address from it,
// are read where they are once the GPU has the pages, which the first reads tell are missing.
TEST_F(RasterizerTest, ReadsBuffersFoundByTheGpu) {
    if (!instance->IsBufferDeviceAddressSupported()) {
        GTEST_SKIP() << "no buffer device addresses";
    }
    alignas(256) static constexpr std::array<u32, 23> Code = {
        0xE0302000, 0x80010100, // buffer_load_dword v1, v0, s[4:7], 0 idxen
        0xBF8C0000,             // s_waitcnt 0
        0x7E140501,             // v_readfirstlane_b32 s10, v1
        0x8F0A840A,             // s_lshl_b32 s10, s10, 4
        0xF4080304, 0x14000000, // s_load_dwordx4 s[12:15], s[8:9], s10
        0xBF8C0000,             // s_waitcnt 0
        0xE0302000, 0x80030200, // buffer_load_dword v2, v0, s[12:15], 0 idxen
        0x7E06020C,             // v_mov_b32 v3, s12
        0x7E0802FF, 0x0000FFFF, // v_mov_b32 v4, 0xffff
        0x3608080D,             // v_and_b32 v4, s13, v4
        0xDC208005, 0x067D0003, // global_load_ubyte v6, v[3:4], off offset:5
        0x4A0E00C0,             // v_add_nc_u32 v7, 64, v0
        0xBF8C0000,             // s_waitcnt 0
        0xE0702000, 0x80000200, // buffer_store_dword v2, v0, s[0:3], 0 idxen
        0xE0702000, 0x80000607, // buffer_store_dword v6, v7, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(true);
    constexpr u32 NumRecords = 48;
    u32* output = At<u32>(TextureOffset);
    u32* indices = At<u32>(TextureOffset + 0x40000);
    auto* table = At<AmdGpu::Buffer>(TextureOffset + 0x80000);
    const std::array<u32*, 2> data = {At<u32>(VerticesOffset + 0x40000),
                                      At<u32>(VerticesOffset + 0x90100)};
    for (u32 i = 0; i < 2; i++) {
        table[i] = MakeBuffer(data[i], 4, NumRecords, Format32Float);
        for (u32 j = 0; j < 64; j++) {
            data[i][j] = (i + 1) * 0x01020304 + j;
        }
    }
    std::array<u32, 10> ud{};
    Put(ud, 0, MakeBuffer(output, 4, 128, Format32Float));
    Put(ud, 4, MakeBuffer(indices, 4, 64, Format32Float));
    const u64 table_address = reinterpret_cast<u64>(table);
    std::memcpy(&ud[8], &table_address, sizeof(table_address));
    const auto run = [&](u32 index) {
        std::fill_n(indices, 64, index);
        std::fill_n(output, 128, 7u);
        Dispatch(Code, ud, 1, 0x1);
        rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 128 * 4);
    };
    run(0);
    EXPECT_EQ(output[0], 0u) << "the GPU doesn't have the table yet";
    run(0);
    run(0);
    for (const u32 index : {0u, 1u, 1u, 0u}) {
        SCOPED_TRACE(index);
        run(index);
        if (index == 1) {
            // Its page may have been missed.
            run(index);
        }
        for (u32 i = 0; i < 64; i++) {
            ASSERT_EQ(output[i], i < NumRecords ? data[index][i] : 0u) << i;
            ASSERT_EQ(output[64 + i], (data[index][1] >> 8) & 0xFF) << i;
        }
        // What the game writes is read next.
        for (u32 j = 0; j < 64; j++) {
            data[index][j] += 0x10100;
        }
    }
    // No memory at all is no reason to stop.
    table[0] = MakeBuffer(reinterpret_cast<void*>(0x7000000000), 4, 32, Format32Float);
    run(0);
    run(0);
    EXPECT_EQ(output[0], 0u);
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    EXPECT_TRUE(NoValidationErrors());
}

// Rays against the nodes of a tree: boxes in either format, sorted, and each of the four triangles.
TEST_F(RasterizerTest, TestsRaysAgainstNodes) {
    if (!instance->IsBufferDeviceAddressSupported()) {
        GTEST_SKIP() << "no buffer device addresses";
    }
    alignas(256) static constexpr std::array<u32, 13> Code = {
        0xE0382000, 0x80000400, // buffer_load_dwordx4 v[4:7], v0, s[0:3], 0 idxen
        0xE0382010, 0x80000800, // buffer_load_dwordx4 v[8:11], v0, s[0:3], 0 offset:16 idxen
        0xE03C2020, 0x80000C00, // buffer_load_dwordx3 v[12:14], v0, s[0:3], 0 offset:32 idxen
        0xBF8C0000,             // s_waitcnt 0
        0xF1989F01, 0x00021004, // image_bvh_intersect_ray v[16:19], v[4:14], s[8:11]
        0xBF8C0000,             // s_waitcnt 0
        0xE0782000, 0x80011000, // buffer_store_dwordx4 v[16:19], v0, s[4:7], 0 idxen
        0xBF810000,             // s_endpgm
    };
    constexpr u32 NumRays = 64;
    constexpr u32 NumRounds = 12;
    constexpr u32 Missing = 0xFFFFFFFF;
    using Vec = std::array<float, 3>;
    struct Ray {
        u32 node;
        float extent;
        Vec origin;
        Vec direction;
        Vec inv_direction;
        u32 padding;
    };
    struct Boxes {
        std::array<u32, 4> children;
        std::array<std::array<Vec, 2>, 4> bounds;
        std::array<u32, 4> padding;
    };
    struct HalfBoxes {
        std::array<u32, 4> children;
        std::array<std::array<std::array<u16, 3>, 2>, 4> bounds;
    };
    struct Triangles {
        std::array<Vec, 5> vertices;
        u32 id;
    };
    static_assert(sizeof(Ray) == 48 && sizeof(Boxes) == 128 && sizeof(HalfBoxes) == 64 &&
                  sizeof(Triangles) == 64);
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    const bool ray_tracing = EmulatorSettings.IsRayTracingEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(true);
    EmulatorSettings.SetRayTracingEnabled(true);

    Ray* rays = At<Ray>(TextureOffset);
    u32* output = At<u32>(TextureOffset + 0x10000);
    // The first boxes are in two pages, for the nodes' second halves.
    u8* tree = At<u8>(TextureOffset + 0x40000 - 0x400);
    const auto node_address = [&](u32 offset) { return offset / 64 * 8; };
    constexpr u32 BoxesOffset = 0x3C0;
    constexpr u32 HalfBoxesOffset = 0x500;
    constexpr u32 TrianglesOffset = 0x600;
    std::array<u32, 12> ud{};
    Put(ud, 0, MakeBuffer(rays, sizeof(Ray), NumRays, Format32Float));
    Put(ud, 4, MakeBuffer(output, 16, NumRays, Format32Float));
    const u64 base = reinterpret_cast<u64>(tree) >> 8;
    ud[8] = static_cast<u32>(base);
    ud[9] = static_cast<u32>(base >> 32) | 0x80000000; // sorted
    ud[10] = 0xFFFFFFFF;
    ud[11] = 0x810003FF;

    std::mt19937 random{1};
    const auto number = [&](float low, float high) {
        return low + (high - low) * static_cast<float>(random() % 4096) / 4096.0f;
    };
    // For whole numbers up to 1024.
    const auto to_half = [](float value) {
        const u32 bits = std::bit_cast<u32>(value);
        return static_cast<u16>(
            value == 0.0f ? 0 : (bits >> 16 & 0x8000) | (((bits >> 13) & 0x3FFFF) - (112 << 10)));
    };
    u32 num_box_hits = 0;
    u32 num_triangle_hits = 0;
    for (u32 round = 0; round < NumRounds; round++) {
        SCOPED_TRACE(round);
        auto* boxes = reinterpret_cast<Boxes*>(tree + BoxesOffset);
        auto* half_boxes = reinterpret_cast<HalfBoxes*>(tree + HalfBoxesOffset);
        auto* triangles = reinterpret_cast<Triangles*>(tree + TrianglesOffset);
        for (u32 i = 0; i < 4; i++) {
            // One without a child has bounds that a ray would hit.
            const bool has_child = i != 3 || round % 2 == 0;
            boxes->children[i] = has_child ? 0x100 + i : Missing;
            half_boxes->children[i] = boxes->children[i];
            for (u32 axis = 0; axis < 3; axis++) {
                const float low = std::floor(number(-8, 6));
                const float high = low + std::floor(number(1, 7));
                boxes->bounds[i][0][axis] = low;
                boxes->bounds[i][1][axis] = high;
                half_boxes->bounds[i][0][axis] = to_half(low);
                half_boxes->bounds[i][1][axis] = to_half(high);
            }
        }
        for (auto& vertex : triangles->vertices) {
            vertex = {number(-8, 8), number(-8, 8), number(-8, 8)};
        }
        // The coordinates are of the second vertex and the third, or the first and the second.
        const bool is_other_order = round % 3 == 0;
        triangles->id = is_other_order ? 0x04040404 : 0x09090909;
        for (u32 i = 0; i < NumRays; i++) {
            auto& ray = rays[i];
            const u32 type = i % 6;
            ray.node = type == 5   ? node_address(BoxesOffset) | 5
                       : type == 4 ? node_address(HalfBoxesOffset) | 4
                                   : node_address(TrianglesOffset) | type;
            ray.extent = i % 7 == 0 ? 6.0f : 1000.0f;
            for (u32 axis = 0; axis < 3; axis++) {
                ray.origin[axis] = number(-12, 12) + 0.013f;
                ray.direction[axis] = number(-4, 4) + 0.0137f - ray.origin[axis];
                ray.inv_direction[axis] = 1.0f / ray.direction[axis];
            }
        }
        const auto run = [&] {
            Dispatch(Code, ud, 1, 0x1);
            rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), NumRays * 16);
        };
        run();
        if (round == 0) {
            EXPECT_EQ(output[0], Missing) << "the GPU doesn't have the tree yet";
            run();
            run();
        }
        for (u32 i = 0; i < NumRays; i++) {
            SCOPED_TRACE(i);
            const auto& ray = rays[i];
            const u32 type = i % 6;
            const u32* result = &output[i * 4];
            if (type >= 4) {
                std::vector<std::pair<double, u32>> hits;
                for (u32 j = 0; j < 4; j++) {
                    double enter = 0;
                    double leave = ray.extent;
                    for (u32 axis = 0; axis < 3; axis++) {
                        const double low = (double(boxes->bounds[j][0][axis]) - ray.origin[axis]) /
                                           ray.direction[axis];
                        const double high = (double(boxes->bounds[j][1][axis]) - ray.origin[axis]) /
                                            ray.direction[axis];
                        enter = std::max(enter, std::min(low, high));
                        leave = std::min(leave, std::max(low, high));
                    }
                    if (enter <= leave && boxes->children[j] != Missing) {
                        hits.emplace_back(enter, boxes->children[j]);
                    }
                }
                std::ranges::stable_sort(hits, {}, &std::pair<double, u32>::first);
                num_box_hits += static_cast<u32>(hits.size());
                std::vector<u32> children;
                for (u32 j = 0; j < 4; j++) {
                    children.push_back(result[j]);
                    EXPECT_EQ(result[j] == Missing, j >= hits.size()) << j;
                }
                for (u32 j = 0; j < hits.size(); j++) {
                    // Those that the ray starts in are as near as each other.
                    if (j == 0 || hits[j].first != hits[j - 1].first) {
                        const auto same = std::ranges::count(hits, hits[j].first,
                                                             &std::pair<double, u32>::first);
                        if (same == 1) {
                            EXPECT_EQ(result[j], hits[j].second) << j;
                        }
                    }
                    EXPECT_EQ(std::ranges::count(children, hits[j].second), 1);
                }
                continue;
            }
            constexpr std::array<std::array<u32, 3>, 4> Indices = {
                {{0, 1, 2}, {1, 3, 2}, {2, 3, 4}, {2, 4, 0}}};
            std::array<std::array<double, 3>, 3> edges;
            const auto& first = triangles->vertices[Indices[type][0]];
            for (u32 axis = 0; axis < 3; axis++) {
                edges[0][axis] = double(triangles->vertices[Indices[type][1]][axis]) - first[axis];
                edges[1][axis] = double(triangles->vertices[Indices[type][2]][axis]) - first[axis];
                edges[2][axis] = double(ray.origin[axis]) - first[axis];
            }
            const auto cross = [](const auto& a, const auto& b) {
                return std::array<double, 3>{double(a[1]) * b[2] - double(a[2]) * b[1],
                                             double(a[2]) * b[0] - double(a[0]) * b[2],
                                             double(a[0]) * b[1] - double(a[1]) * b[0]};
            };
            const auto dot = [](const auto& a, const auto& b) {
                return double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2];
            };
            const auto p = cross(ray.direction, edges[1]);
            const auto q = cross(edges[2], edges[0]);
            const double determinant = dot(edges[0], p);
            const double u = dot(edges[2], p) / determinant;
            const double v = dot(ray.direction, q) / determinant;
            const double distance = dot(edges[1], q) / determinant;
            const double margin =
                std::min({std::abs(u), std::abs(v), std::abs(1 - u - v), std::abs(distance)});
            if (margin < 1e-4 || std::abs(determinant) < 1e-3) {
                continue;
            }
            const float numerator = std::bit_cast<float>(result[0]);
            const float divisor = std::bit_cast<float>(result[1]);
            const bool is_hit = u > 0 && v > 0 && u + v < 1 && distance > 0;
            ASSERT_EQ(std::isinf(numerator), !is_hit);
            if (is_hit) {
                num_triangle_hits++;
                EXPECT_NEAR(numerator / divisor, distance, 1e-2 * std::abs(distance));
                const double w = 1 - u - v;
                EXPECT_NEAR(std::bit_cast<float>(result[2]) / divisor, is_other_order ? w : u,
                            1e-3);
                EXPECT_NEAR(std::bit_cast<float>(result[3]) / divisor, is_other_order ? u : v,
                            1e-3);
            }
        }
    }
    EXPECT_GT(num_box_hits, 50u);
    EXPECT_GT(num_triangle_hits, 10u);
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    EmulatorSettings.SetRayTracingEnabled(ray_tracing);
    EXPECT_TRUE(NoValidationErrors());
}

// What the GPU has written isn't lost when the game writes next to it, though shaders that read by
// address get everything that the game writes, a page at a time.
TEST_F(RasterizerTest, KeepsWhatTheGpuWroteNextToTheGamesData) {
    if (!instance->IsBufferDeviceAddressSupported()) {
        GTEST_SKIP() << "no buffer device addresses";
    }
    alignas(256) static constexpr std::array<u32, 11> Code = {
        0xE0342000, 0x80010300, // buffer_load_dwordx2 v[3:4], v0, s[4:7], 0 idxen
        0xBF8C0000,             // s_waitcnt 0
        0xDC308000, 0x057D0003, // global_load_dword v5, v[3:4], off
        0xDC308700, 0x067D0003, // global_load_dword v6, v[3:4], off offset:0x700
        0xBF8C0000,             // s_waitcnt 0
        0xE0742000, 0x80000500, // buffer_store_dwordx2 v[5:6], v0, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(true);
    constexpr u64 PageOffset = TextureOffset + 0x80000;
    constexpr u32 NumGpuDwords = 64;
    u32* output = At<u32>(TextureOffset);
    u64* addresses = At<u64>(TextureOffset + 0x40000);
    u32* page = At<u32>(PageOffset);
    u32* game_data = page + 0x700 / 4;
    std::fill_n(addresses, 64, reinterpret_cast<u64>(page));
    std::array<u32, 8> ud{};
    Put(ud, 0, MakeBuffer(output, 8, 64, Format32Float));
    Put(ud, 4, MakeBuffer(addresses, 8, 64, Format32Float));
    const auto run = [&] {
        Dispatch(Code, ud, 1, 0x1);
        rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 8);
    };
    const auto write_by_gpu = [&](u32 value) {
        u32* constant = At<u32>(ConstantsOffset);
        *constant = value;
        std::array<u32, 8> clear_ud{};
        Put(clear_ud, 0, MakeBuffer(page, 4, NumGpuDwords, Format32Float));
        Put(clear_ud, 4, MakeBuffer(constant, 0, 16, Format32Float));
        Dispatch(CsClear, clear_ud, 1, 0x1);
    };
    page[0] = 1;
    *game_data = 2;
    run();
    run();
    run();
    EXPECT_EQ(output[0], 1u);
    EXPECT_EQ(output[1], 2u);

    write_by_gpu(0x1234);
    for (u32 i = 0; i < 3; i++) {
        SCOPED_TRACE(i);
        *game_data = 100 + i;
        run();
        EXPECT_EQ(output[0], 0x1234u);
        EXPECT_EQ(output[1], 100 + i);
    }
    write_by_gpu(0x5678);
    *game_data = 200;
    run();
    EXPECT_EQ(output[0], 0x5678u);
    EXPECT_EQ(output[1], 200u);
    // The game's again.
    std::fill_n(page, NumGpuDwords, 9u);
    run();
    EXPECT_EQ(output[0], 9u);
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader's triangles are culled, though its draw's points wouldn't be.
TEST_F(RasterizerTest, CullsGeometryShadersTriangles) {
    if (!instance->IsMeshShaderSupported()) {
        GTEST_SKIP() << "no mesh shaders";
    }
    SetTarget();
    constexpr std::array<u32, 1> Colors = {0xFF0000FF};
    SetGeometryShader(SquareGrid(1), Colors);
    u32 num_drawn = 0;
    for (const u32 cull : {1u, 2u}) {
        std::fill_n(Target(), Width * Height, Cleared);
        Regs().polygon_control.cull_front = cull == 1;
        Regs().polygon_control.cull_back = cull == 2;
        Submit(DrawAuto(1));
        num_drawn += Square(0) == Colors[0];
    }
    EXPECT_EQ(num_drawn, 1u);
    EXPECT_TRUE(NoValidationErrors());
}

// What a mesh shader can't do is skipped: each register is as in DrawsGeometryShaders but one.
TEST_F(RasterizerTest, SkipsGeometryShadersTheDeviceCantRun) {
    SetTarget();
    constexpr std::array<u32, 1> Colors = {0xFF0000FF};
    const std::vector<std::pair<const char*, void (*)(AmdGpu::Regs&)>> changes = {
        {"other primitives in",
         [](auto& regs) { regs.primitive_type = AmdGpu::PrimitiveType::TriangleList; }},
        {"other primitives out",
         [](auto& regs) { regs.vgt_gs_out_prim_type = AmdGpu::GsOutputPrimitiveType::LineStrip; }},
        {"fast launch", [](auto& regs) { regs.stage_enable.gs_fast_launch = 1; }},
        {"no vertices", [](auto& regs) { regs.vgt_gs_max_vert_out = 0; }},
        {"no primitives", [](auto& regs) { regs.ge_ngg_subgrp_cntl.raw = 0; }},
        {"too many threads", [](auto& regs) { regs.ge_max_output_per_subgroup = 32 * 16; }},
        {"too much shared memory", [](auto& regs) { regs.gs_program.settings.gs_lds_size = 255; }},
    };
    for (const auto& [name, change] : changes) {
        SCOPED_TRACE(name);
        SetGeometryShader(SquareGrid(3), Colors);
        change(Regs());
        Submit(DrawAuto());
        EXPECT_EQ(Square(0), Cleared);
    }
    SetGeometryShader(SquareGrid(3), Colors);
    if (instance->IsMeshShaderSupported()) {
        // An indirect draw's counts aren't known.
        gpu->SendCommand<true>([this] {
            rasterizer->DrawIndirect(false, guest + VerticesOffset + 0x800, 0, 16, 1, 0, 0, 0);
        });
        Sync();
        EXPECT_EQ(Square(0), Cleared);
        Submit(DrawAuto());
        EXPECT_EQ(Square(0), Colors[0]) << "drawn again";
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A geometry shader that asks for its threads' lanes, whatever the device's waves are.
TEST_F(RasterizerTest, DrawsGeometryShadersWithLanes) {
    // GsSquares, with a thread's place in its wave from v_mbcnt_lo_u32_b32 v21, -1, 0 and not
    // v_and_b32 v21, 31, v20.
    alignas(256) static const auto Code = [] {
        std::array<u32, GsSquares.size() + 1> code{GsSquares[0], 0xD7650015, 0x000100C1};
        std::copy(GsSquares.begin() + 2, GsSquares.end(), code.begin() + 3);
        return code;
    }();
    SetTarget();
    constexpr std::array<u32, 1> Colors = {0xFF0000FF};
    SetGeometryShader(SquareGrid(20), Colors, Code);
    const bool can_draw = instance->IsMeshShaderSupported();
    for (u32 i = 0; i < 2; i++) {
        Submit(DrawAuto(20));
        EXPECT_EQ(Square(0), can_draw ? Colors[0] : Cleared);
        EXPECT_EQ(Square(19), can_draw ? Colors[0] : Cleared);
        EXPECT_EQ(Square(20), Cleared);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// An indexed draw of the same triangle, its 16-bit indices in the game's memory.
TEST_F(RasterizerTest, DrawsIndexedFromTheGamesMemory) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    u16* indices = At<u16>(VerticesOffset + 0x800);
    indices[0] = 0;
    indices[1] = 1;
    indices[2] = 2;
    const VAddr address = guest + VerticesOffset + 0x800;
    using Libraries::Agc::Pm4Header;
    const std::array<u32, 10> draw = {
        Pm4Header(3, 0x26, 0),
        static_cast<u32>(address),
        static_cast<u32>(address >> 32),
        Pm4Header(2, 0x13, 0),
        3,
        Pm4Header(5, 0x35, 0),
        3,
        0,
        3,
        0,
    };
    Submit(draw);
    const auto rgba = Rgba(Pixel(30, 20));
    EXPECT_EQ(rgba[0], 0xFFu);
    EXPECT_NEAR(rgba[1], 0x80u, 1u);
    EXPECT_EQ(rgba[3], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// The vertex shader fetches its triangle from the game's memory: the target's top left half,
// and what the draw didn't cover is as the game left it.
TEST_F(RasterizerTest, FetchesVerticesFromTheGamesMemory) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                             0.0f,  -1.0f, 1.0f, 0.0f};
    SetVertexShader(VsFetch, true, Corner);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(2, 2))[0], 0xFFu) << "drawn";
    EXPECT_EQ(Rgba(Pixel(2, 2))[3], 0xFFu) << "drawn";
    EXPECT_EQ(Pixel(Width - 3, Height - 3), Cleared) << "not drawn, uploaded from the memory";
    EXPECT_TRUE(NoValidationErrors());
}

// The pixel shader samples a texture in the game's memory.
TEST_F(RasterizerTest, SamplesTexturesFromTheGamesMemory) {
    SetTarget();
    SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0x40302010);
    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    SetVertexShader(VsFetch, true, Screen);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(5, 5), 0x40302010u);
    EXPECT_EQ(Pixel(Width - 1, Height - 1), 0x40302010u);
    EXPECT_TRUE(NoValidationErrors());
}

// A broken descriptor's texture is left out: Vulkan doesn't have the format.
TEST_F(RasterizerTest, LeavesTexturesOfUnknownFormatsOut) {
    SetTarget();
    SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0x40302010);
    // 10_11_11_UNORM, in the second word.
    u32& word = Regs().ps_program.user_data[1];
    word = (word & ~(0x1FFu << 20)) | 30u << 20;
    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    SetVertexShader(VsFetch, true, Screen);
    Submit(DrawAuto());
    EXPECT_NE(Pixel(5, 5), 0x40302010u);
    EXPECT_TRUE(NoValidationErrors());
}

// The game's writes to the target between draws are seen: the second draw, over the top left
// half, leaves the game's zeros in the rest.
void RasterizerTest::DrawThenWriteTheVertices() {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());
    ASSERT_EQ(Rgba(Pixel(Width - 3, Height - 3))[0], 0xFFu);
    std::fill_n(Target(), Width * Height, 0u);
    Regs().num_interp = 1;
    constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                             0.0f,  -1.0f, 1.0f, 0.0f};
    SetVertexShader(VsFetch, true, Corner);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(2, 2))[0], 0xFFu);
    EXPECT_EQ(Pixel(Width - 3, Height - 3), 0u);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(RasterizerTest, SeesTheGamesWritesBetweenDraws) {
    DrawThenWriteTheVertices();
}

// Games map memory the GPU reads without the GPU bits, and write to it after a draw: the write
// faults on the page the GPU's copy watches, which the rasterizer must take.
class RasterizerCpuMappedTest : public RasterizerTest {
public:
    RasterizerCpuMappedTest() {
        guest_prot = Core::MemoryProt::CpuReadWrite;
    }
};

TEST_F(RasterizerCpuMappedTest, SeesTheGamesWritesBetweenDraws) {
    DrawThenWriteTheVertices();
}

// Flexible memory is the GPU's whatever its protection, and stays so when it changes, but a
// reservation is not.
TEST_F(RasterizerCpuMappedTest, MappingsAreTheGpusWhateverTheirProtection) {
    using Core::MemoryMapFlags;
    using Core::MemoryProt;
    constexpr u64 Size = 64_KB;
    VAddr flexible = 0;
    ASSERT_EQ(memory->MapMemory(&flexible, Size, MemoryProt::CpuReadWrite, MemoryMapFlags::Anon, -1,
                                0, ""),
              Core::KernelError::Ok);
    EXPECT_TRUE(rasterizer->IsMapped(flexible, Size));
    EXPECT_EQ(memory->Protect(flexible, Size, MemoryProt::CpuRead), Core::KernelError::Ok);
    EXPECT_TRUE(rasterizer->IsMapped(flexible, Size));
    EXPECT_EQ(memory->UnmapMemory(flexible, Size), Core::KernelError::Ok);
    EXPECT_FALSE(rasterizer->IsMapped(flexible, Size));

    VAddr reserved = 0;
    ASSERT_EQ(memory->MapMemory(&reserved, Size, MemoryProt::NoAccess,
                                MemoryMapFlags::Shared | MemoryMapFlags::Void, -1, 0, ""),
              Core::KernelError::Ok);
    EXPECT_FALSE(rasterizer->IsMapped(reserved, Size));
    EXPECT_EQ(memory->UnmapMemory(reserved, Size), Core::KernelError::Ok);
}

// A rect list's three corners make the whole rectangle, as the 2D games' draws do: drawn with
// the tessellation stages it adds.
TEST_F(RasterizerTest, DrawsRectLists) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                             0.0f,  -1.0f, 1.0f, 0.0f};
    SetVertexShader(VsFetch, true, Corner);
    Regs().primitive_type = AmdGpu::PrimitiveType::RectList;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(2, 2))[0], 0xFFu);
    EXPECT_EQ(Rgba(Pixel(Width - 3, Height - 3))[0], 0xFFu) << "past the triangle";
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(RasterizerTest, DrawsPs5RectLists) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                             0.0f,  -1.0f, 1.0f, 0.0f};
    SetVertexShader(VsFetch, true, Corner);
    Regs().primitive_type = AmdGpu::PrimitiveType::RectList2D;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(2, 2))[0], 0xFFu);
    EXPECT_EQ(Rgba(Pixel(Width - 3, Height - 3))[0], 0xFFu) << "past the triangle";
    EXPECT_TRUE(NoValidationErrors());
}

// A compute shader writes the game's memory. The PS5's dispatches are sized in thread groups, or
// in threads.
TEST_F(RasterizerTest, DispatchesIntoTheGamesMemory) {
    constexpr u32 Count = 128;
    u32* data = At<u32>(VerticesOffset);
    std::fill_n(data, Count + 64, 7u);
    Fill(MakeBuffer(data, 4, Count, Format32Float), 1000, 1, 0x1);
    for (u32 i = 0; i < Count + 64; ++i) {
        ASSERT_EQ(data[i], i < 64 ? 1000 + i : 7u) << i << ", one group";
    }
    // 100 threads take two groups; the buffer ends with them.
    Fill(MakeBuffer(data, 4, 100, Format32Float), 2000, 100, 0x21);
    for (u32 i = 0; i < Count + 64; ++i) {
        ASSERT_EQ(data[i], i < 100 ? 2000 + i : 7u) << i << ", 100 threads";
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A pixel shader that reads a parameter the draw doesn't set up reads zeros.
TEST_F(RasterizerTest, ParametersWithoutInputsAreZero) {
    SetTarget();
    SetVertexShader(VsTriangle, false);
    SetPixelShader(PsParameter, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0u);
    EXPECT_NE(Pixel(30, 20), Cleared) << "it's drawn";
    EXPECT_TRUE(NoValidationErrors());
}

// A draw that only decompresses the depth surface has nothing to do here. The pixel shader is the
// last draw's.
TEST_F(RasterizerTest, SkipsDepthDecompressions) {
    SetTarget();
    SetVertexShader(VsTriangle, false);
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    const auto color_mask = Regs().color_target_mask;
    Regs().color_target_mask.raw = 0;
    Regs().depth_render_control.depth_compress_disable = 1;
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(30, 20), Cleared);

    // A rectangle that would write depth is one too.
    const auto primitive_type = Regs().primitive_type;
    Regs().primitive_type = AmdGpu::PrimitiveType::RectList2D;
    Regs().depth_control.depth_enable = 1;
    Regs().depth_control.depth_write_enable = 1;
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(30, 20), Cleared);
    Regs().primitive_type = primitive_type;
    Regs().depth_control = {};

    // One that writes colors is drawn.
    Regs().color_target_mask = color_mask;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// Nothing traces rays, so the trees for them aren't built.
TEST_F(RasterizerTest, SkipsTheBuildersOfRayTrees) {
    u32* data = At<u32>(VerticesOffset);
    std::fill_n(data, 64, 7u);
    Fill(MakeBuffer(data, 4, 64, Format32Float), 1000, 1, 0x1, CsFill, 0, 0x61DA896389C8F65F);
    for (u32 i = 0; i < 64; ++i) {
        ASSERT_EQ(data[i], 7u) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A dispatch of more threads than 16 bits hold runs them all, as a game clears a whole target.
TEST_F(RasterizerTest, DispatchesManyThreads) {
    constexpr u32 Count = 200000;
    u32* data = At<u32>(TextureOffset);
    std::fill_n(data, Count + 64, 7u);
    Fill(MakeBuffer(data, 4, Count, Format32Float), 1000, Count, 0x21);
    for (u32 i = 0; i < Count + 64; ++i) {
        ASSERT_EQ(data[i], i < Count ? 1000 + i : 7u) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// What a DMA packet copies of the GPU's results is in memory once the next fence is signalled, as
// a game reads it then. What the CPU wrote next to it in its page stays.
TEST_F(RasterizerTest, WritesCopiesToMemoryAtFences) {
    using namespace Libraries::Agc;
    constexpr u32 Count = 3000;
    constexpr u32 Start = 100;
    u32* data = At<u32>(VerticesOffset);
    u32* copy = At<u32>(TextureOffset);
    alignas(8) u64 label = 0;
    const auto buffer = MakeBuffer(data, 4, Count, Format32Float);
    const auto run = [&](u32 first, bool fence) {
        std::array<u32, 5> ud{};
        Put(ud, 0, buffer);
        ud[4] = first;
        Dispatch(CsFill, ud, Count, 0x21);
        std::array<u32, 32> dcb{};
        CommandBuffer cb{};
        cb.bottom = cb.cursor_up = dcb.data();
        cb.top = cb.cursor_down = dcb.data() + dcb.size();
        ASSERT_NE(sceAgcDcbDmaData(&cb, 0, 0, 0, reinterpret_cast<u64>(copy + Start), 0, 0,
                                   reinterpret_cast<u64>(data), Count * 4, 0, 0, 1),
                  nullptr);
        if (fence) {
            ASSERT_NE(sceAgcCbReleaseMem(&cb, 0x28, 0, 0, 0, &label, 2, first, 0, 0, 0, 0),
                      nullptr);
        }
        Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
    };
    std::fill_n(copy, Count + 2 * Start, 7u);
    // Without a fence nothing waits for the GPU.
    run(1000, false);
    EXPECT_EQ(copy[Start], 7u);
    copy[0] = 8;
    copy[Count + 2 * Start - 1] = 9;
    for (const u32 first : {2000u, 3000u}) {
        SCOPED_TRACE(first);
        run(first, true);
        EXPECT_EQ(label, first);
        EXPECT_EQ(copy[0], 8u);
        EXPECT_EQ(copy[Start - 1], 7u);
        for (u32 i = 0; i < Count; ++i) {
            ASSERT_EQ(copy[Start + i], first + i) << i;
        }
        EXPECT_EQ(copy[Start + Count], 7u);
        EXPECT_EQ(copy[Count + 2 * Start - 1], 9u);
        // The game takes the results, as the CPU can write there again.
        std::fill_n(copy + Start, Count, 0u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// The game writes its own data where the GPU wrote before, without having read that. A read of what
// the GPU wrote next to it leaves the game's alone, but still gets the GPU's, also where the two
// share a page.
TEST_F(RasterizerTest, DownloadsKeepWhatTheGameWroteLater) {
    constexpr u32 PageDwords = 4_KB / sizeof(u32);
    // The last page is the GPU's only up to here.
    constexpr u32 Shared = 100;
    constexpr u32 Count = 3 * PageDwords + Shared;
    u32* data = At<u32>(Common::AlignUp(VerticesOffset, 4_KB));
    const auto buffer = MakeBuffer(data, 4, Count, Format32Float);
    for (const u32 first : {1000u, 9000u}) {
        SCOPED_TRACE(first);
        std::fill_n(data, 4 * PageDwords, 7u);
        std::array<u32, 5> ud{};
        Put(ud, 0, buffer);
        ud[4] = first;
        Dispatch(CsFill, ud, Count, 0x21);
        std::fill_n(data + PageDwords, PageDwords, 5u);
        data[Count] = 6;
        rasterizer->ReadMemory(reinterpret_cast<VAddr>(data), 16);
        for (u32 i = 0; i < Count; ++i) {
            ASSERT_EQ(data[i], i / PageDwords == 1 ? 5u : first + i) << i;
        }
        EXPECT_EQ(data[Count], 6u);
        EXPECT_EQ(data[Count + 1], 7u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// The game reuses a part of a page that the GPU has written, as for a texture's descriptor. A read
// of what the GPU wrote elsewhere on the page leaves that alone.
TEST_F(RasterizerTest, DownloadsKeepTheGamesPartsOfAPage) {
    u32* page = At<u32>(Common::AlignUp(VerticesOffset, 4_KB));
    std::fill_n(page, 1024, 7u);
    const auto fill = [&](u32 at, u32 count, u32 first) {
        std::array<u32, 5> ud{};
        Put(ud, 0, MakeBuffer(page + at, 4, count, Format32Float));
        ud[4] = first;
        Dispatch(CsFill, ud, count, 0x21);
    };
    const auto check = [&](u32 at, u32 count, u32 first, u32 step) {
        for (u32 i = 0; i < count; ++i) {
            ASSERT_EQ(page[at + i], first + i * step) << at + i;
        }
    };
    fill(64, 64, 1000);
    fill(256, 64, 2000);
    fill(512, 64, 3000);
    std::fill_n(page + 256, 64, 5u);
    rasterizer->ReadMemory(reinterpret_cast<VAddr>(page + 64), 16);
    check(0, 64, 7, 0);
    check(64, 64, 1000, 1);
    check(256, 64, 5, 0);
    check(512, 64, 3000, 1);
    // The GPU writes after the game again.
    fill(256, 64, 4000);
    page[0] = 8;
    rasterizer->ReadMemory(reinterpret_cast<VAddr>(page + 256), 16);
    check(256, 64, 4000, 1);
    EXPECT_EQ(page[0], 8u);
    EXPECT_TRUE(NoValidationErrors());
}

// A thread group's waves have 64 lanes or 32, as the dispatch says.
TEST_F(RasterizerTest, DispatchesWavesOf32Lanes) {
    constexpr u32 Count = 64;
    u32* data = At<u32>(VerticesOffset);
    for (const u32 wave_size : {64u, 32u}) {
        SCOPED_TRACE(wave_size);
        std::fill_n(data, Count, 0u);
        Fill(MakeBuffer(data, 4, Count, Format32Float), 0, 1, wave_size == 32 ? 0x8001 : 0x1,
             CsWaves);
        for (u32 i = 0; i < Count; ++i) {
            ASSERT_EQ(data[i] >> 8, Count / wave_size) << i;
        }
        if (wave_size == 32) {
            // The lanes are the device's own, and aren't put together to waves of 64.
            for (u32 i = 0; i < Count; ++i) {
                ASSERT_LT(data[i] & 0xFF, instance->SubgroupSize()) << i;
            }
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// What a lane reads of another with DPP or V_PERMLANE16, and whether it writes the result. Each
// has 100 and its lane in v1, and 7 in v3, which the instruction writes.
TEST_F(RasterizerTest, DispatchesLanesThatReadOthers) {
    constexpr u32 Count = 64;
    constexpr u32 Old = 7;
    // The lanes that the first eight of a row read, in s4.
    constexpr u32 Lanes = 0x45670123;
    const u32 num_lanes = std::min(instance->SubgroupSize(), 32u);
    const auto dpp = [](u32 ctrl, bool bc, u32 row_mask, u32 bank_mask) {
        return std::array<u32, 2>{0x7E0602FA, // v_mov_b32_dpp v3, v1
                                  (row_mask << 28) | (bank_mask << 24) | (u32{bc} << 19) |
                                      (ctrl << 8) | 1};
    };
    // A lane's value, or what's read or left when the lane isn't there.
    const auto read = [&](u32 lane, u32 otherwise) {
        return lane < num_lanes ? 100 + lane : otherwise;
    };
    struct Case {
        const char* name;
        std::array<u32, 2> instruction;
        std::function<u32(u32)> expected;
    };
    const std::vector<Case> cases = {
        {"row_shr:1", dpp(0x111, false, 0xF, 0xF),
         [&](u32 i) { return i % 16 >= 1 ? 100 + i - 1 : Old; }},
        {"row_shr:4 bound_ctrl", dpp(0x114, true, 0xF, 0xF),
         [&](u32 i) { return i % 16 >= 4 ? 100 + i - 4 : 0; }},
        {"row_shl:2", dpp(0x102, false, 0xF, 0xF),
         [&](u32 i) { return i % 16 < 14 ? read(i + 2, Old) : Old; }},
        {"row_ror:3", dpp(0x123, true, 0xF, 0xF),
         [&](u32 i) { return read((i & ~15u) | ((i - 3) & 15), 0); }},
        {"quad_perm:[3,2,1,0]", dpp(0x1B, false, 0xF, 0xF), [&](u32 i) { return 100 + (i ^ 3); }},
        {"quad_perm:[0,1,2,3] row_mask:0xa", dpp(0xE4, false, 0xA, 0xF),
         [&](u32 i) { return (i / 16) & 1 ? 100 + i : Old; }},
        {"quad_perm:[0,0,0,0] bank_mask:0x6", dpp(0x00, false, 0xF, 0x6),
         [&](u32 i) { return i % 4 == 1 || i % 4 == 2 ? 100 + (i & ~3u) : Old; }},
        {"row_mirror", dpp(0x140, false, 0xF, 0xF), [&](u32 i) { return read(i ^ 15, Old); }},
        {"row_half_mirror", dpp(0x141, false, 0xF, 0xF), [&](u32 i) { return read(i ^ 7, Old); }},
        {"row_share:2", dpp(0x152, false, 0xF, 0xF),
         [&](u32 i) { return read((i & ~15u) | 2, Old); }},
        {"row_xmask:5", dpp(0x165, false, 0xF, 0xF), [&](u32 i) { return read(i ^ 5, Old); }},
        {"v_permlane16_b32 v3, v1, s4, -1",
         {0xD7770003, 0x03040901},
         [&](u32 i) { return read((i & ~15u) | (i & 8 ? 15 : (Lanes >> (i % 8 * 4)) & 15), Old); }},
        {"v_permlanex16_b32 v3, v1, s4, -1",
         {0xD7780003, 0x03040901},
         [&](u32 i) {
             return read(((i & ~15u) ^ 16) | (i & 8 ? 15 : (Lanes >> (i % 8 * 4)) & 15), Old);
         }},
        {"v_permlanex16_b32 v3, v1, s4, -1 op_sel:[0,1]",
         {0xD7781003, 0x03040901},
         [&](u32 i) {
             return read(((i & ~15u) ^ 16) | (i & 8 ? 15 : (Lanes >> (i % 8 * 4)) & 15), 0);
         }},
    };
    struct alignas(256) Code {
        std::array<u32, 14> words;
    };
    std::vector<Code> programs;
    for (const auto& test : cases) {
        programs.push_back({{
            0xD7650002,
            0x000100C1, // v_mbcnt_lo_u32_b32 v2, -1, 0
            0x4A0204FF,
            0x00000064, // v_add_nc_u32 v1, 100, v2
            0x7E060287, // v_mov_b32 v3, 7
            test.instruction[0],
            test.instruction[1],
            0xD76F0002,
            0x04091103, // v_lshl_or_b32 v2, v3, 8, v2
            0xE0702000,
            0x80000200, // buffer_store_dword v2, v0, s[0:3], 0 idxen
            0xBF810000, // s_endpgm
        }});
    }
    u32* data = At<u32>(VerticesOffset);
    for (size_t i = 0; i < cases.size(); ++i) {
        SCOPED_TRACE(cases[i].name);
        AmdGpu::ShaderMapReset();
        std::fill_n(data, Count, ~0u);
        // The programs' addresses may end alike, and the cache goes by their hashes.
        Fill(MakeBuffer(data, 4, Count, Format32Float), Lanes, 1, 0x8001,
             std::span{programs[i].words}.first(12), 0, 0x9100 + static_cast<u32>(i));
        for (u32 thread = 0; thread < Count; ++thread) {
            const u32 lane = data[thread] & 0xFF;
            ASSERT_LT(lane, num_lanes);
            EXPECT_EQ(data[thread] >> 8, cases[i].expected(lane)) << "lane " << lane;
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// Dispatches with their size in memory, which another dispatch may have written: the graphics
// queue's, at an offset from an address set before, and the compute queues', at an address.
TEST_F(RasterizerTest, DispatchesIndirectly) {
    using namespace Libraries::Agc;
    constexpr u32 Count = 256;
    u32* data = At<u32>(VerticesOffset);
    u32* args = At<u32>(VerticesOffset + 0x1000);
    const auto buffer = MakeBuffer(data, 4, Count, Format32Float);
    // The program's registers.
    std::fill_n(data, Count, 0u);
    Fill(buffer, 1000, 1, 0x1);
    std::array<u32, 32> dcb{};
    const auto run = [&](u32 modifier, bool is_compute) {
        std::fill_n(data, Count, 7u);
        CommandBuffer cb{};
        cb.bottom = cb.cursor_up = dcb.data();
        cb.top = cb.cursor_down = dcb.data() + dcb.size();
        if (is_compute) {
            ASSERT_NE(sceAgcAcbDispatchIndirect(&cb, args + 2, modifier), nullptr);
        } else {
            ASSERT_NE(sceAgcDcbSetBaseIndirectArgs(&cb, 0, data), nullptr);
            ASSERT_NE(sceAgcDcbSetBaseIndirectArgs(&cb, 1, args), nullptr);
            ASSERT_NE(sceAgcDcbDispatchIndirect(&cb, 8, modifier), nullptr);
        }
        Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
        rasterizer->ReadMemory(buffer.base_address, buffer.GetSize());
    };
    std::ranges::copy(std::array<u32, 5>{9, 9, 2, 1, 1}, args);
    for (const bool is_compute : {false, true}) {
        SCOPED_TRACE(is_compute);
        run(0x1, is_compute);
        for (u32 i = 0; i < Count; ++i) {
            ASSERT_EQ(data[i], i < 128 ? 1000 + i : 7u) << i;
        }
    }
    // 130 threads are three groups.
    args[2] = 130;
    run(0x20, false);
    for (u32 i = 0; i < Count; ++i) {
        ASSERT_EQ(data[i], i < 192 ? 1000 + i : 7u) << i;
    }
    // No groups.
    args[2] = 0;
    run(0x1, false);
    EXPECT_EQ(data[0], 7u);
    EXPECT_TRUE(NoValidationErrors());
}

// The draw's first vertex and instance are in user data, and the vertex shader adds them to its
// indices before it fetches: the triangle is the memory's second.
TEST_F(RasterizerTest, FetchesFromTheUserDatasFirstVertex) {
    // VsFetch after the adds, moved to the right if its indices are past 5 and 2.
    static constexpr std::array<u32, 11> Prefix = {
        0xD55D0005, 0x04150010, // v_sad_u32 v5, s16, 0, v5
        0xD55D0008, 0x04210011, // v_sad_u32 v8, s17, 0, v8
        0x280C0A85,             // v_max_u32 v6, 5, v5
        0x280E1082,             // v_max_u32 v7, 2, v8
        0x4A0C0F06,             // v_add_nc_u32 v6, v6, v7
        0x4A0C0CC7,             // v_add_nc_u32 v6, -7, v6
        0x7E0C0D06,             // v_cvt_f32_u32 v6, v6
        0xBF800000, 0xBF800000, // s_nop 0
    };
    static constexpr u32 Move = 0x06141506; // v_add_f32 v10, v6, v10
    alignas(256) static const auto Program = [] {
        std::array<u32, Prefix.size() + VsFetch.size() + 1> code{};
        const auto exports = std::ranges::find(VsFetch, 0x7E1A02F2u);
        auto out = std::ranges::copy(Prefix, code.begin()).out;
        out = std::copy(VsFetch.begin(), exports, out);
        *out++ = Move;
        std::copy(exports, VsFetch.end(), out);
        return code;
    }();
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    SetVertexShader(Program, true);
    constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                             0.0f,  -1.0f, 1.0f, 0.0f};
    float* vertices = At<float>(VerticesOffset);
    std::ranges::copy(Corner, vertices + 9);
    const auto buffer = MakeBuffer(vertices, 12, 6, Format32Float);
    std::memcpy(At(TablesOffset + 0x100), &buffer, sizeof(buffer));
    Regs().gs_program.settings.num_user_regs = 10;
    Regs().gs_program.user_data[8] = 3;
    Regs().gs_program.user_data[9] = 2;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(2, 2))[0], 0xFFu) << "drawn";
    EXPECT_EQ(Pixel(Width - 3, Height - 3), Cleared) << "not drawn";
    // The same shader from the first vertex: all of it is in one point.
    std::fill_n(Target(), Width * Height, Cleared);
    Regs().gs_program.user_data[8] = 0;
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(2, 2), Cleared) << "not drawn";
    EXPECT_TRUE(NoValidationErrors());
}

// Draws with their arguments in memory. The vertex shader gets the vertex without the first one,
// which goes to the user data the game says.
TEST_F(RasterizerTest, DrawsIndirectly) {
    using namespace Libraries::Agc;
    // VsTriangle, from the vertex plus user data 3, less 101, and the instance plus user data 4,
    // less 50.
    alignas(256) static constexpr std::array<u32, 21> Program = {
        0x4A0A0A0B,             // v_add_nc_u32 v5, s11, v5
        0x4A0A0AFF, 0xFFFFFF9B, // v_add_nc_u32 v5, -101, v5
        0x4A10100C,             // v_add_nc_u32 v8, s12, v8
        0x4A0A0B08,             // v_add_nc_u32 v5, v8, v5
        0x4A0A0AFF, 0xFFFFFFCE, // v_add_nc_u32 v5, -50, v5
        0x34020A81,             // v_lshlrev_b32 v1, 1, v5
        0x36020282,             // v_and_b32 v1, 2, v1
        0x36040A82,             // v_and_b32 v2, 2, v5
        0x7E020D01,             // v_cvt_f32_u32 v1, v1
        0x7E040D02,             // v_cvt_f32_u32 v2, v2
        0xD5410001, 0x03CDE901, // v_mad_f32 v1, v1, 2.0, -1.0
        0xD5410002, 0x03CDE902, // v_mad_f32 v2, v2, 2.0, -1.0
        0x7E060280,             // v_mov_b32 v3, 0
        0x7E0802F2,             // v_mov_b32 v4, 1.0
        0xF80008CF, 0x04030201, // exp pos0 v1, v2, v3, v4 done
        0xBF810000,             // s_endpgm
    };
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(Program, false);
    Regs().gs_program.settings.num_user_regs = 8;
    u32* args = At<u32>(VerticesOffset + 0x1000);
    u16* indices = At<u16>(VerticesOffset + 0x1800);
    std::ranges::copy(std::array<u32, 6>{9, 9, 3, 1, 101, 50}, args);
    // Three indices from the second on, and 91 added to them.
    std::ranges::copy(std::array<u32, 7>{9, 9, 3, 1, 1, 91, 50}, args + 6);
    std::ranges::copy(std::array<u16, 5>{77, 10, 11, 12, 77}, indices);
    const auto index_address = reinterpret_cast<u64>(indices);
    const u64 modifier = 0x1 | (3u << 9) | 0x4 | (4u << 19);
    for (const bool is_indexed : {false, true}) {
        SCOPED_TRACE(is_indexed);
        std::fill_n(Target(), Width * Height, Cleared);
        std::array<u32, 32> dcb = {
            Pm4Header(3, 0x26, 0),
            static_cast<u32>(index_address),
            static_cast<u32>(index_address >> 32),
            Pm4Header(2, 0x13, 0),
            5,
        };
        CommandBuffer cb{};
        cb.bottom = dcb.data();
        cb.cursor_up = dcb.data() + 5;
        cb.top = cb.cursor_down = dcb.data() + dcb.size();
        ASSERT_NE(sceAgcDcbSetBaseIndirectArgs(&cb, 0, args), nullptr);
        ASSERT_NE(is_indexed ? sceAgcDcbDrawIndexIndirect(&cb, 32, modifier)
                             : sceAgcDcbDrawIndirect(&cb, 8, modifier),
                  nullptr);
        Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
        EXPECT_NE(Pixel(0, 0), Cleared);
        EXPECT_NE(Pixel(Width - 1, 0), Cleared);
        EXPECT_NE(Pixel(0, Height - 1), Cleared);
        EXPECT_NE(Pixel(Width - 1, Height - 1), Cleared);
    }
    // Two draws, 32 bytes apart: the first has no vertices. A count in memory may leave the second
    // one out.
    u32* multi_args = At<u32>(VerticesOffset + 0x1400);
    u32* count = At<u32>(VerticesOffset + 0x1600);
    for (const bool is_indexed : {false, true}) {
        SCOPED_TRACE(is_indexed);
        if (is_indexed) {
            std::ranges::copy(std::array<u32, 13>{0, 1, 0, 0, 0, 9, 9, 9, 3, 1, 1, 91, 50},
                              multi_args);
        } else {
            std::ranges::copy(std::array<u32, 12>{0, 1, 0, 0, 9, 9, 9, 9, 3, 1, 101, 50},
                              multi_args);
        }
        struct Case {
            u32 count;
            u32 count_in_memory; // 0 without one
            bool is_drawn;
        };
        for (const Case& test : {Case{2, 0, true}, Case{1, 0, false}, Case{2, 1, false},
                                 Case{2, 2, true}, Case{1, 2, false}}) {
            SCOPED_TRACE(testing::Message() << test.count << " " << test.count_in_memory);
            std::fill_n(Target(), Width * Height, Cleared);
            *count = test.count_in_memory;
            std::array<u32, 24> dcb = {
                Pm4Header(3, 0x26, 0),
                static_cast<u32>(index_address),
                static_cast<u32>(index_address >> 32),
                Pm4Header(2, 0x13, 0),
                5,
            };
            CommandBuffer cb{};
            cb.bottom = dcb.data();
            cb.cursor_up = dcb.data() + 5;
            cb.top = cb.cursor_down = dcb.data() + dcb.size();
            ASSERT_NE(sceAgcDcbSetBaseIndirectArgs(&cb, 0, multi_args), nullptr);
            const auto* draw = (is_indexed ? sceAgcDcbDrawIndexIndirectMulti
                                           : sceAgcDcbDrawIndirectMulti)(
                &cb, 0, test.count_in_memory != 0, test.count, count, 32, modifier);
            ASSERT_NE(draw, nullptr);
            Submit({dcb.data(), static_cast<size_t>(cb.cursor_up - cb.bottom)});
            EXPECT_EQ(Pixel(0, 0) != Cleared, test.is_drawn);
            EXPECT_EQ(Pixel(Width - 1, Height - 1) != Cleared, test.is_drawn);
        }
    }
    // No vertices.
    std::fill_n(Target(), Width * Height, Cleared);
    args[2] = 0;
    std::array<u32, 5> draw{};
    CommandBuffer cb{};
    cb.bottom = cb.cursor_up = draw.data();
    cb.top = cb.cursor_down = draw.data() + draw.size();
    ASSERT_NE(sceAgcDcbDrawIndirect(&cb, 8, modifier), nullptr);
    Submit(draw);
    EXPECT_EQ(Pixel(0, 0), Cleared);
    EXPECT_TRUE(NoValidationErrors());
}

// The PS5's scalar loads may add an immediate to an SGPR's offset.
TEST_F(RasterizerTest, LoadsAtTwoOffsets) {
    constexpr u32 Count = 128;
    u32* data = At<u32>(VerticesOffset);
    for (const u32 offset : {0u, 4u, 40u}) {
        SCOPED_TRACE(offset);
        for (u32 i = 0; i < Count; ++i) {
            data[i] = 500 + i;
        }
        Fill(MakeBuffer(data, 4, Count, Format32Float), offset, 1, 0x1, CsLoadAtOffsets);
        for (u32 i = 0; i < Count; ++i) {
            ASSERT_EQ(data[i], i < 64 ? 500 + i : 500 + offset / 4 + 2) << i;
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// Buffers of 10_11_11: x in the low 11 bits, y in the next 11 and z in the top 10, as the number
// format has them. Stored again, they're the same but for the lowest of Snorm, which is -1 too.
TEST_F(RasterizerTest, ConvertsPackedBuffers) {
    constexpr u32 Unorm = 30, Snorm = 31, Uscaled = 32, Sscaled = 33, Uint = 34, Sint = 35;
    constexpr std::array<u32, 3> Bits = {11, 11, 10};
    u32* data = At<u32>(VerticesOffset);
    for (const u32 format : {Unorm, Snorm, Uscaled, Sscaled, Uint, Sint}) {
        SCOPED_TRACE(format);
        const bool is_signed = format == Snorm || format == Sscaled || format == Sint;
        std::fill_n(data, 320, 0u);
        std::array<std::array<u32, 3>, 64> fields;
        for (u32 i = 0; i < 64; ++i) {
            // 0, 1, the lowest, the highest and all bits, then others.
            const auto field = [&](u32 c) {
                const u32 k = (i + c) % 5, bits = Bits[c], top = 1u << (bits - 1);
                const u32 value = i >= 10  ? i * 0x9E3779B1u >> (7 + c)
                                  : k == 0 ? 0
                                  : k == 1 ? 1
                                  : k == 2 ? top
                                  : k == 3 ? top - 1
                                           : ~0u;
                return value & ((1u << bits) - 1);
            };
            fields[i] = {field(0), field(1), field(2)};
            data[i] = fields[i][0] | fields[i][1] << 11 | fields[i][2] << 22;
        }
        Fill(MakeBuffer(data, 4, 320, format), 0, 1, 0x1, CsCopyFormatted);
        for (u32 i = 0; i < 64; ++i) {
            u32 stored = 0;
            for (u32 c = 0; c < 3; ++c) {
                const u32 raw = fields[i][c], bits = Bits[c];
                const s32 value = is_signed ? static_cast<s32>(raw << (32 - bits)) >> (32 - bits)
                                            : static_cast<s32>(raw);
                const u32 loaded = data[128 + 64 * c + i];
                const u32 max = (1u << (is_signed ? bits - 1 : bits)) - 1;
                if (format == Uint || format == Sint) {
                    ASSERT_EQ(loaded, static_cast<u32>(value)) << i << ", " << c;
                } else if (format == Uscaled || format == Sscaled) {
                    ASSERT_EQ(std::bit_cast<float>(loaded), static_cast<float>(value));
                } else {
                    const float expected = static_cast<float>(value) / static_cast<float>(max);
                    ASSERT_NEAR(std::bit_cast<float>(loaded), std::max(expected, -1.0f), 1e-6f)
                        << i << ", " << c;
                }
                const bool is_lowest = format == Snorm && raw == max + 1;
                stored |= (is_lowest ? raw + 1 : raw) << (c * 11);
            }
            ASSERT_EQ(data[64 + i], stored) << i;
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A typed buffer instruction has the PS5's formats, of 7 bits: 22 is 32_FLOAT, and 77 is
// 32_32_32_32_FLOAT.
TEST_F(RasterizerTest, CopiesByTheInstructionsFormat) {
    using Element = std::array<float, 4>;
    Element* data = At<Element>(VerticesOffset);
    for (u32 i = 0; i < 192; ++i) {
        const float x = static_cast<float>(i);
        data[i] = i < 64 ? Element{x + 1.0f, -x, x * 0.5f, 1e6f - x} : Element{7, 7, 7, 7};
    }
    Fill(MakeBuffer(data, 16, 192, Format8_8_8_8Unorm), 0, 1, 0x1, CsCopyTyped);
    for (u32 i = 0; i < 64; ++i) {
        ASSERT_EQ(data[64 + i], data[i]) << i;
        ASSERT_EQ(data[128 + i], (Element{data[i][0], 7, 7, 7})) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A thread group's least and greatest floats, by the atomics on the memory it shares.
TEST_F(RasterizerTest, SharesFloatsInAThreadGroup) {
    constexpr u32 Count = 128;
    float* data = At<float>(VerticesOffset);
    std::fill_n(data, Count, 7.0f);
    Fill(MakeBuffer(data, 4, Count, Format32Float), 0, 1, 0x1, CsSharedFloats, 1);
    for (u32 i = 0; i < Count; ++i) {
        ASSERT_EQ(data[i], i < 64 ? -20.0f : 43.0f) << i;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// 64-bit atomics on the memory a thread group shares.
TEST_F(RasterizerTest, Shares64BitsInAThreadGroup) {
    alignas(256) static constexpr std::array<u32, 25> Code = {
        0x7E080280, // v_mov_b32 v4, 0
        0x7E0A0280, // v_mov_b32 v5, 0
        0x7E040300, // v_mov_b32 v2, v0
        0x2C060085, // v_lshrrev_b32 v3, 5, v0
        0xD9340000, 0x00000404, // ds_write_b64 v4, v[4:5]
        0xD9340008, 0x00000404, // ds_write_b64 v4, v[4:5] offset:8
        0xBF8A0000, // s_barrier
        0xD9A00000, 0x06000204, // ds_max_rtn_u64 v[6:7], v4, v[2:3]
        0xD9280008, 0x00000204, // ds_or_b64 v4, v[2:3] offset:8
        0xBF8A0000, // s_barrier
        0xD9D80000, 0x08000004, // ds_read_b64 v[8:9], v4
        0xD9D80008, 0x0A000004, // ds_read_b64 v[10:11], v4 offset:8
        0xBF8C0000, // s_waitcnt 0
        0x34020085, // v_lshlrev_b32 v1, 5, v0
        0xE0781000, 0x80000801, // buffer_store_dwordx4 v[8:11], v1, s[0:3], 0 offen
        0xE0741010, 0x80000601, // buffer_store_dwordx2 v[6:7], v1, s[0:3], 0 offen offset:16
        0xBF810000, // s_endpgm
    };
    u32* out = At<u32>(VerticesOffset);
    std::fill_n(out, 64 * 8, 0x33333333u);
    Fill(MakeBuffer(out, 0, 64 * 32, Format32Float), 0, 1, 0x1, Code, 1);
    for (u32 i = 0; i < 64; ++i) {
        const u64* values = reinterpret_cast<const u64*>(out + i * 8);
        ASSERT_EQ(values[0], 0x10000003Fu) << i << ": the greatest";
        ASSERT_EQ(values[1], 0x10000003Fu) << i << ": every bit";
        ASSERT_LE(values[2], 0x10000003Fu) << i << ": what was there";
    }
    EXPECT_TRUE(NoValidationErrors());
}

// Every sample of a multisampled image, and of an array of two, written by one dispatch and read
// by another, which has the image's size too. The cache keeps the image in between.
TEST_F(RasterizerTest, WritesMultisampledImages) {
    constexpr u32 Samples = 4;
    constexpr u32 Count = 64 * Samples;
    constexpr u32 Format32Uint = 20;
    struct alignas(256) Code {
        void Add(std::initializer_list<u32> more) {
            size =
                static_cast<u32>(std::ranges::copy(more, words.begin() + size).out - words.begin());
        }
        std::array<u32, 63> words{};
        u32 size{};
    };
    static std::array<std::array<Code, 2>, 2> programs{};
    for (const bool is_array : {false, true}) {
        SCOPED_TRACE(is_array);
        const u32 dim = is_array ? 0x38 : 0x30; // SQ_RSRC_IMG_2D_MSAA, and its _ARRAY
        for (const bool is_read : {false, true}) {
            Code& code = programs[is_array][is_read];
            code = {};
            code.Add({0x36080087, 0x34060082}); // v_and_b32 v4, 7, v0; v_lshlrev_b32 v3, 2, v0
            if (is_array) {
                code.Add({0xD5480005, 0x02090700}); // v_bfe_u32 v5, v0, 3, 2
                code.Add({0x2C0C0085});             // v_lshrrev_b32 v6, 5, v0
            } else {
                code.Add({0x2C0A0083}); // v_lshrrev_b32 v5, 3, v0
            }
            if (!is_read) {
                code.Add({0x4A06060C}); // v_add_nc_u32 v3, s12, v3
            }
            for (u32 sample = 0; sample < Samples; ++sample) {
                // v_mov_b32 v7, its number: one too high wraps, so sample 4 is sample 0.
                const u32 number = is_read ? Samples + sample : sample;
                code.Add({(is_array ? 0x7E0E0280 : 0x7E0C0280) + number});
                if (is_read) {
                    // image_load v8, v[4:7], s[0:7] dmask:0x1
                    code.Add({0xF0001100 | dim, 0x00000804});
                    code.Add({0xBF8C0000});             // s_waitcnt 0
                    code.Add({0xE0702000, 0x80020803}); // buffer_store_dword v8, v3, s[8:11], idxen
                } else {
                    // image_store v3, v[4:7], s[0:7] dmask:0x1 glc
                    code.Add({0xF0203100 | dim, 0x00000304});
                }
                code.Add({0x4A060681}); // v_add_nc_u32 v3, 1, v3
            }
            if (is_read) {
                // image_get_resinfo v[8:10], v7, s[0:7] dmask:0x7
                code.Add({0x7E0E0280, 0xF0381700 | dim, 0x00000807});
                code.Add({0xBF8C0000});
                for (u32 i = 0; i < 3; ++i) {
                    code.Add({0x7E0602FF, Count + i}); // v_mov_b32 v3, Count + i
                    // buffer_store_dword v[8 + i], v3, s[8:11], idxen
                    code.Add({0xE0702000, 0x80020803 + (i << 8)});
                }
            }
            code.Add({0xBF810000}); // s_endpgm
        }

        u32* data = At<u32>(VerticesOffset);
        std::fill_n(data, Count + 3, 0xFFu);
        const VAddr address = reinterpret_cast<VAddr>(At(TextureOffset));
        std::array<u32, 13> ud{};
        // An 8x8 image of 4 samples, in the swizzle mode 27.
        ud[0] = static_cast<u32>(address >> 8);
        ud[1] = static_cast<u32>(address >> 40) | (Format32Uint << 20) | (3u << 30);
        ud[2] = 1u | (7u << 14) | (1u << 31);
        ud[3] = 0xFAC | (2u << 16) | (27u << 20) | ((is_array ? 15u : 14u) << 28);
        ud[4] = is_array ? 1 : 0;
        const auto buffer = MakeBuffer(data, 4, Count + 3, Format32Float);
        Put(ud, 8, buffer);
        const auto run = [&](const Code& code, std::span<const u32> user_data) {
            Dispatch({code.words.data(), code.size}, user_data, 1, 0x1);
        };
        run(programs[is_array][0], ud);
        // Another image, of other values: it gets the first's memory if the cache has dropped that.
        auto other = ud;
        other[0] += 0x400;
        other[12] = 0x1000;
        run(programs[is_array][0], other);
        run(programs[is_array][1], ud);
        rasterizer->ReadMemory(buffer.base_address, buffer.GetSize());
        for (u32 i = 0; i < Count; ++i) {
            ASSERT_EQ(data[i], i) << "sample " << i % Samples;
        }
        EXPECT_EQ(data[Count], 8u);
        EXPECT_EQ(data[Count + 1], 8u);
        EXPECT_EQ(data[Count + 2], is_array ? 2u : 0u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A game clears a target by filling its compression data (DCC): each byte says what 256 bytes of
// the target are. The draw after it writes red and green only.
TEST_F(RasterizerTest, ClearsTargetsByTheirCompressionData) {
    constexpr u64 DccOffset = 3_MB;
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    const VAddr dcc = guest + DccOffset;
    Regs().color_buffers[0].info.dcc_enable = 1;
    Regs().color_buffers[0].dcc_base_address = static_cast<u32>(dcc >> 8);
    Regs().color_dcc_base_address_ext[0] = static_cast<u32>(dcc >> 40);
    Regs().color_target_mask.raw = 0x3;
    bool stores_twice = false;
    const auto fill = [&](u32 value) {
        u32* constant = At<u32>(ConstantsOffset);
        *constant = value;
        std::array<u32, 8> ud{};
        Put(ud, 0, MakeBuffer(At(DccOffset), 4, 64, Format32Float));
        if (stores_twice) {
            Put(ud, 4, constant);
            Dispatch(CsClearTwice, ud, 1, 0x1);
            return;
        }
        Put(ud, 4, MakeBuffer(constant, 0, 16, Format32Float));
        Dispatch(CsClear, ud, 1, 0x1);
    };
    const std::pair<u32, std::array<u32, 2>> cases[] = {{0xC0C0C0C0, {0xFF, 0xFF}},
                                                        {0x40404040, {0, 0xFF}},
                                                        {0x80808080, {0xFF, 0}},
                                                        {0x00000000, {0, 0}}};
    for (const bool twice : {false, true}) {
        SCOPED_TRACE(twice);
        stores_twice = twice;
        for (const auto& [value, blue_alpha] : cases) {
            SCOPED_TRACE(testing::Message() << std::hex << value);
            fill(value);
            Submit(DrawAuto());
            const auto rgba = Rgba(Pixel(30, 20));
            EXPECT_EQ(rgba[0], 0xFFu) << "drawn after the clear";
            EXPECT_EQ(rgba[2], blue_alpha[0]);
            EXPECT_EQ(rgba[3], blue_alpha[1]);
        }
    }

    // A clear is for one use: what's drawn after it stays.
    fill(0xC0C0C0C0);
    Submit(DrawAuto());
    Regs().color_target_mask.raw = 0x4;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu);
    EXPECT_EQ(Rgba(Pixel(30, 20))[2], 0u);
    EXPECT_EQ(Rgba(Pixel(30, 20))[3], 0xFFu);

    // Filled with "not compressed" after a clear, the target keeps its texels.
    fill(0x00000000);
    fill(0xFFFFFFFF);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[3], 0xFFu);
    // And without compression, the clear isn't the target's.
    fill(0x00000000);
    Regs().color_buffers[0].info.dcc_enable = 0;
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[3], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// The other way to clear a target by its DCC, to any color: the first texel of each 256 bytes gets
// the color, and the DCC says that the others are the same.
TEST_F(RasterizerTest, ClearsTargetsToTheirFirstTexels) {
    constexpr u64 DccOffset = 3_MB;
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    const VAddr dcc = guest + DccOffset;
    Regs().color_buffers[0].info.dcc_enable = 1;
    Regs().color_buffers[0].dcc_base_address = static_cast<u32>(dcc >> 8);
    Regs().color_dcc_base_address_ext[0] = static_cast<u32>(dcc >> 40);
    // The draw writes red only.
    Regs().color_target_mask.raw = 0x1;
    const auto store = [&](u64 offset, u32 stride, u32 value) {
        u32* constant = At<u32>(ConstantsOffset);
        *constant = value;
        std::array<u32, 8> ud{};
        Put(ud, 0, MakeBuffer(At(offset), stride, 64, Format32Float));
        Put(ud, 4, MakeBuffer(constant, 0, 16, Format32Float));
        Dispatch(CsClear, ud, 1, 0x1);
    };
    // The target has something else first, that the GPU has drawn.
    Submit(DrawAuto());
    for (const u32 color : {0x80402010u, 0x11335577u}) {
        SCOPED_TRACE(testing::Message() << std::hex << color);
        store(TargetOffset, 256, color);
        store(DccOffset, 4, 0x10101010);
        Submit(DrawAuto());
        const auto expected = Rgba(color);
        for (const auto& [x, y] : {std::pair{30u, 20u}, {1u, 0u}, {0u, 1u}, {63u, 47u}}) {
            SCOPED_TRACE(testing::Message() << x << " " << y);
            const auto rgba = Rgba(Pixel(x, y));
            EXPECT_EQ(rgba[1], expected[1]);
            EXPECT_EQ(rgba[2], expected[2]);
            EXPECT_EQ(rgba[3], expected[3]);
        }
        EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu) << "drawn after the clear";
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A game decompresses a target with a draw whose pixel shader's color isn't written.
TEST_F(RasterizerTest, DccDecompressionsKeepTheTarget) {
    constexpr u64 DccOffset = 3_MB;
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    const VAddr dcc = guest + DccOffset;
    Regs().color_buffers[0].info.dcc_enable = 1;
    Regs().color_buffers[0].dcc_base_address = static_cast<u32>(dcc >> 8);
    Regs().color_dcc_base_address_ext[0] = static_cast<u32>(dcc >> 40);
    const auto draw = [&](AmdGpu::ColorControl::OperationMode mode) {
        Regs().color_control.mode = mode;
        Submit(DrawAuto());
        Regs().color_control.mode = AmdGpu::ColorControl::OperationMode::Normal;
    };
    draw(AmdGpu::ColorControl::OperationMode::DccDecompress);
    EXPECT_EQ(Pixel(30, 20), Cleared);

    // One after a clear leaves the target cleared.
    draw(AmdGpu::ColorControl::OperationMode::Normal);
    EXPECT_NE(Pixel(30, 20), Cleared);
    rasterizer->FillBuffer(dcc, 256, 0x40404040, false);
    draw(AmdGpu::ColorControl::OperationMode::DccDecompress);
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0u);
    EXPECT_EQ(Rgba(Pixel(30, 20))[3], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// A texture cleared by its compression data is sampled cleared, with no draw to it between.
TEST_F(RasterizerTest, SamplesTexturesClearedByTheirCompressionData) {
    constexpr u64 DccOffset = 3_MB;
    SetTarget();
    SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0x40302010);
    const VAddr dcc = guest + DccOffset;
    auto& ud = Regs().ps_program.user_data;
    // The texture's compression, and the address of its data.
    ud[6] = (1u << 21) | static_cast<u32>(dcc >> 8 << 24);
    ud[7] = static_cast<u32>(dcc >> 16);
    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    SetVertexShader(VsFetch, true, Screen);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(5, 5), 0x40302010u);
    rasterizer->FillBuffer(dcc, 256, 0x40404040, false);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(5, 5), 0xFF000000u);
    EXPECT_TRUE(NoValidationErrors());
}

// Depth is read back as a texture whose width isn't of whole blocks: 64, and a block's is 128.
TEST_F(RasterizerTest, SamplesDepthTargets) {
    constexpr std::array<float, 9> Near = {-1.0f, -1.0f, 0.75f, 3.0f, -1.0f,
                                           0.75f, -1.0f, 3.0f,  0.75f};
    constexpr std::array<float, 9> Far = {-1.0f, -1.0f, 0.25f, 3.0f, -1.0f,
                                          0.25f, -1.0f, 3.0f,  0.25f};
    constexpr u32 Depth64KB = 24;
    const VAddr address = guest + 3_MB;
    std::memset(At(3_MB), 0, 64_KB);
    auto& regs = Regs();
    for (const auto& [positions, expected] : {std::pair{Near, 0xBFu}, std::pair{Far, 0x40u}}) {
        SetTarget();
        SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
        regs.num_interp = 0;
        SetVertexShader(VsFetch, true, positions);
        regs.color_target_mask.raw = 0;
        regs.depth_buffer.z_info.format = AmdGpu::DepthBuffer::ZFormat::Z32Float;
        regs.depth_buffer.z_info.sw_mode = Depth64KB;
        regs.depth_buffer.z_read_base = static_cast<u32>(address >> 8);
        regs.depth_buffer.z_read_base_hi = static_cast<u32>(address >> 40);
        regs.depth_buffer.z_write_base = regs.depth_buffer.z_read_base;
        regs.depth_buffer.z_write_base_hi = regs.depth_buffer.z_read_base_hi;
        regs.depth_size_xy.x_max = Width - 1;
        regs.depth_size_xy.y_max = Height - 1;
        regs.depth_control.depth_enable = 1;
        regs.depth_control.depth_write_enable = 1;
        regs.depth_control.depth_func = AmdGpu::CompareFunc::Always;
        Submit(DrawAuto());

        regs.depth_control = {};
        SetTarget();
        SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
        SetTextureAt(address, Format32Float, Depth64KB);
        SetVertexShader(VsFetch, true, Near);
        Submit(DrawAuto());
        EXPECT_NEAR(Rgba(Pixel(30, 20))[0], expected, 1u);
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A game clears the stencil by filling its memory, and the next draws' stencil tests see it.
TEST_F(RasterizerTest, ClearsStencilByFillingIt) {
    constexpr u32 Depth64KB = 24;
    const VAddr depth = guest + 3_MB;
    const VAddr stencil = depth + 64_KB;
    std::memset(At(3_MB), 0, 128_KB);
    auto& regs = Regs();
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    regs.num_interp = 0;
    SetVertexShader(VsTriangle, false);
    regs.depth_buffer.z_info.format = AmdGpu::DepthBuffer::ZFormat::Z32Float;
    regs.depth_buffer.z_info.sw_mode = Depth64KB;
    regs.depth_buffer.stencil_info.format = AmdGpu::DepthBuffer::StencilFormat::Stencil8;
    regs.depth_buffer.stencil_info.sw_mode = Depth64KB;
    regs.depth_buffer.z_read_base = static_cast<u32>(depth >> 8);
    regs.depth_buffer.z_read_base_hi = static_cast<u32>(depth >> 40);
    regs.depth_buffer.z_write_base = regs.depth_buffer.z_read_base;
    regs.depth_buffer.z_write_base_hi = regs.depth_buffer.z_read_base_hi;
    regs.depth_buffer.stencil_read_base = static_cast<u32>(stencil >> 8);
    regs.depth_buffer.stencil_read_base_hi = static_cast<u32>(stencil >> 40);
    regs.depth_buffer.stencil_write_base = regs.depth_buffer.stencil_read_base;
    regs.depth_buffer.stencil_write_base_hi = regs.depth_buffer.stencil_read_base_hi;
    regs.depth_size_xy.x_max = Width - 1;
    regs.depth_size_xy.y_max = Height - 1;
    regs.depth_control.stencil_enable = 1;
    regs.stencil_ref_front.stencil_mask = 0xFF;
    regs.stencil_ref_front.stencil_write_mask = 0xFF;

    // The first draw writes 5 to the stencil, and no color.
    regs.color_target_mask.raw = 0;
    regs.stencil_ref_front.stencil_test_val = 5;
    regs.depth_control.stencil_ref_func = AmdGpu::CompareFunc::Always;
    regs.stencil_control.stencil_zpass_front = AmdGpu::StencilFunc::ReplaceTest;
    Submit(DrawAuto());

    // The others are drawn where it's 0xA5.
    regs.color_target_mask.raw = 0xF;
    regs.stencil_ref_front.stencil_test_val = 0xA5;
    regs.depth_control.stencil_ref_func = AmdGpu::CompareFunc::Equal;
    regs.stencil_control.stencil_zpass_front = AmdGpu::StencilFunc::Keep;
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(30, 20), Cleared);
    rasterizer->FillBuffer(stencil, 64_KB, 0xA5A5A5A5, false);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu);
    EXPECT_TRUE(NoValidationErrors());
}

// A V# with no stride and one record gives every vertex the same value, all of it.
TEST_F(RasterizerTest, FetchesValuesWithoutAStride) {
    if (!instance->IsMeshShaderSupported()) {
        GTEST_SKIP() << "no mesh shaders";
    }
    SetTarget();
    constexpr std::array<u32, 1> Colors = {0xFF40FF00};
    SetGeometryShader(SquareGrid(1), Colors);
    const auto colors = MakeBuffer(At(VerticesOffset + 0xC00), 0, 1, Format32Float);
    std::memcpy(At(TablesOffset + 0x110), &colors, sizeof(colors));
    Submit(DrawAuto(1));
    EXPECT_EQ(Square(0), Colors[0]);
    EXPECT_TRUE(NoValidationErrors());
}

// A target that's then sampled as a texture with more levels keeps what was drawn.
TEST_F(RasterizerTest, KeepsTargetsWithMoreLevels) {
    constexpr u32 RenderTarget64KB = 27;
    const VAddr address = guest + 3_MB;
    std::memset(At(3_MB), 0, 64_KB);
    auto& regs = Regs();
    SetTarget(RenderTarget64KB);
    regs.color_buffers[0].base_address = static_cast<u32>(address >> 8);
    regs.color_base_address_ext[0] = static_cast<u32>(address >> 40);
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    regs.num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());

    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    for (const u32 last_level : {1u, 2u}) {
        SetTarget();
        SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
        SetTextureAt(address, Format8_8_8_8Unorm, RenderTarget64KB, last_level);
        SetVertexShader(VsFetch, true, Screen);
        Submit(DrawAuto());
        EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu) << last_level;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A dispatch over a drawn target, as a game clears one, is what the target then holds.
TEST_F(RasterizerTest, DispatchesOverATarget) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());
    EXPECT_EQ(Rgba(Pixel(5, 5))[0], 0xFFu);
    Fill(MakeBuffer(Target(), 4, Width * Height, Format32Float), 0x10000, Width * Height, 0x21);
    EXPECT_EQ(Pixel(0, 0), 0x10000u);
    EXPECT_EQ(Pixel(Width - 1, Height - 1), 0x10000u + Width * Height - 1);
    EXPECT_TRUE(NoValidationErrors());
}

// The GPU's draws compile their shaders on the rasterizer bound to it, as the game's do.
// Loads by address: a table a shader carries after its code, and one a pointer in user data 0 and
// 1 leads to, with the row in user data 2. The address is a pair of SGPRs with an offset in a VGPR,
// or a pair of VGPRs with their own sum.
TEST_F(RasterizerTest, LoadsByAddress) {
    constexpr u32 TABLE_DW = 64;
    // To the table, from after s_getpc_b64.
    constexpr u32 TO_TABLE = TABLE_DW * 4 - 4;
    const std::vector<u32> getpc = {
        0xBEEA1F00, // s_getpc_b64 vcc
        0x806AFF6A,
        TO_TABLE,
        0x826B806B, // s_add_u32 vcc_lo, vcc_lo, ...; s_addc_u32 vcc_hi, .., 0
    };
    struct Case {
        const char* name;
        bool in_program;
        std::vector<u32> code;
        u32 offset; // in the pointer's memory
    };
    const Case cases[] = {
        {"program, SGPRs",
         true,
         {0xD51A0003, 0x00000484,  // v_lshlrev_b32 v3, 4, s2
          0xDC388000, 0x006A0003}, // global_load_dwordx4 v[0:3], v3, vcc
         0},
        {"program, VGPRs",
         true,
         {0xD51A0003, 0x00000484,  // v_lshlrev_b32 v3, 4, s2
          0x7E0A026B,              // v_mov_b32 v5, vcc_hi
          0xD70F0804, 0x0002066A,  // v_add_co_u32 v4, s[8:9], vcc_lo, v3
          0xD5280805, 0x00220A80,  // v_add_co_ci_u32 v5, s[8:9], 0, v5, s[8:9]
          0xDC388000, 0x007D0004}, // global_load_dwordx4 v[0:3], v[4:5]
         0},
        {"program, a 64-bit multiply and add",
         true,
         {0x7E060202,              // v_mov_b32 v3, s2
          0xD5760804, 0x01A92103,  // v_mad_u64_u32 v[4:5], s[8:9], v3, 16, vcc
          0xDC380000, 0x007D0004}, // flat_load_dwordx4 v[0:3], v[4:5]
         0},
        {"pointer, SGPRs",
         false,
         {0xD51A0003, 0x00000484,  // v_lshlrev_b32 v3, 4, s2
          0xDC388010, 0x00000003}, // global_load_dwordx4 v[0:3], v3, s[0:1] offset:16
         16},
        {"pointer, VGPRs",
         false,
         {0xD51A0003, 0x00000484,  // v_lshlrev_b32 v3, 4, s2
          0x7E0A0201,              // v_mov_b32 v5, s1
          0xD70F6A04, 0x00020600,  // v_add_co_u32 v4, vcc, s0, v3
          0x500A0A80,              // v_add_co_ci_u32 v5, vcc, 0, v5, vcc
          0xDC388010, 0x007D0004}, // global_load_dwordx4 v[0:3], v[4:5] offset:16
         16},
        {"pointer, an offset back",
         false,
         {0xD51A0003, 0x00000484,  // v_lshlrev_b32 v3, 4, s2
          0x4A0606A0,              // v_add_nc_u32 v3, 32, v3
          0xDC388FF0, 0x00000003}, // global_load_dwordx4 v[0:3], v3, s[0:1] offset:-16
         16},
    };
    constexpr float TABLE[4][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 0, 0}};
    constexpr u32 COLORS[4] = {0xFF0000FF, 0xFF00FF00, 0xFFFF0000, 0x0000FFFF};
    SetTarget();
    SetVertexShader(VsTriangle, false);
    // In the game's memory: the GPU reads the table there.
    const u64 program_offset = VerticesOffset + 0x1000;
    const u64 table_offset = VerticesOffset + 0x2000;
    std::memset(At(table_offset), 0, 0x100);
    u32 count = 0;
    for (const auto& test : cases) {
        SCOPED_TRACE(test.name);
        const u64 at = program_offset + count++ * 0x200;
        auto* program = At<u32>(at);
        std::memset(program, 0, 0x200);
        u32 size = 0;
        const auto add = [&](std::span<const u32> code) {
            std::ranges::copy(code, program + size);
            size += static_cast<u32>(code.size());
        };
        if (test.in_program) {
            add(getpc);
            std::memcpy(program + TABLE_DW, TABLE, sizeof(TABLE));
        } else {
            std::memcpy(At(table_offset + test.offset), TABLE, sizeof(TABLE));
        }
        add(test.code);
        constexpr u32 END[] = {0xF800180F, 0x03020100, 0xBF810000}; // exp mrt0 v0-v3; s_endpgm
        add(END);
        SetPixelShader({program, size}, 3, AmdGpu::ShaderExportFormat::ABGR_32);
        Regs().num_interp = 0;
        auto& user_data = Regs().ps_program.user_data;
        user_data[0] = static_cast<u32>(guest + table_offset);
        user_data[1] = static_cast<u32>((guest + table_offset) >> 32);
        for (u32 row = 0; row < 4; row++) {
            user_data[2] = row;
            Submit(DrawAuto());
            EXPECT_EQ(Pixel(30, 20), COLORS[row]) << "row " << row;
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(RasterizerTest, GpuDrawsCompileShaders) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    SetVertexShader(VsFetch, true, std::array<float, 9>{});
    // Twice: the second draw finds the modules.
    const auto draw = DrawAuto();
    std::array<u32, 6> dcb{};
    std::ranges::copy(draw, dcb.begin());
    std::ranges::copy(draw, dcb.begin() + 3);
    Submit(dcb);
    EXPECT_EQ(rasterizer->GetPipelineCache().NumModules(), 2u);
    EXPECT_TRUE(NoValidationErrors());
}

// Without a primitive type, or with the color buffers off and no depth copy, nothing's drawn.
TEST_F(RasterizerTest, FilteredDrawsAreSkipped) {
    SetTarget();
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Regs().primitive_type = AmdGpu::PrimitiveType::None;
    Submit(DrawAuto());
    EXPECT_EQ(rasterizer->GetPipelineCache().NumModules(), 0u);
    EXPECT_EQ(Pixel(0, 0), Cleared);
}

// A tiled target as big as this one isn't read back: the game's memory stays as it was.
TEST_F(RasterizerTest, BigTiledTargetsAreNotReadBack) {
    SetTarget(27);
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    Regs().num_interp = 0;
    SetVertexShader(VsTriangle, false);
    Submit(DrawAuto());
    EXPECT_EQ(rasterizer->GetPipelineCache().NumModules(), 2u) << "drawn";
    EXPECT_EQ(Pixel(0, 0), Cleared);
    EXPECT_EQ(Pixel(Width - 1, Height - 1), Cleared);
    EXPECT_TRUE(NoValidationErrors());
}

// The PS5's NSA image addresses, each in its VGPR: the sample's y is v9's, not v5's, which is
// next to the x. The texture's rows are each a color, repeated over the screen.
TEST_F(RasterizerTest, SamplesWithNsaAddresses) {
    SetTarget();
    SetPixelShader(PsTextureNsa, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0);
    u32* texels = At<u32>(TextureOffset);
    constexpr std::array<u32, 8> Rows = {0xFF000000, 0xFF000020, 0xFF002000, 0xFF200000,
                                         0xFF002020, 0xFF200020, 0xFF202000, 0xFF202020};
    for (u32 row = 0; row < 8; row++) {
        std::fill_n(texels + row * 64, 64, Rows[row]);
    }
    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    SetVertexShader(VsFetch, true, Screen);
    Submit(DrawAuto());
    std::set<u32> colors;
    for (u32 y = 0; y < Height; y++) {
        const u32 color = Pixel(5, y);
        EXPECT_NE(std::ranges::find(Rows, color), Rows.end())
            << "row " << y << ": " << std::hex << color;
        EXPECT_EQ(Pixel(Width - 5, y), color) << "row " << y << ": a texture row is one color";
        colors.insert(color);
    }
    EXPECT_EQ(colors.size(), Rows.size()) << "every texture row, down the screen";
    EXPECT_TRUE(NoValidationErrors());
}

// Texels are copied by loads and stores with 16-bit addresses and 16-bit floats, two in a VGPR.
TEST_F(RasterizerTest, CopiesTexelsIn16Bits) {
    struct alignas(256) Code {
        std::array<u32, 16> words;
    };
    static constexpr std::array<Code, 2> Programs = {{
        // Both in 16 bits.
        {{
            0x34060090, // v_lshlrev_b32 v3, 16, v0
            0x4A020681, // v_add_nc_u32 v1, 1, v3: (1, x)
            0x4A080682, // v_add_nc_u32 v4, 2, v3: (2, x)
            0xF0001F08,
            0xC0000201, // image_load v[2:3], v1, s[0:7] dmask:0xf 2D unorm a16 d16
            0xBF8C0000, // s_waitcnt 0
            0xF0203F08,
            0xC0000204, // image_store v[2:3], v4, s[0:7] dmask:0xf 2D unorm glc a16 d16
            0xBF810000, // s_endpgm
        }},
        // Three components in 16 bits, which leave the high half of the last VGPR.
        {{
            0x7E080281, // v_mov_b32 v4, 1
            0x7E0A0300, // v_mov_b32 v5, v0
            0x7E0602FF,
            0x3C000000, // v_mov_b32 v3, 1 in the high half
            0xF0001708,
            0x80000204, // image_load v[2:3], v[4:5], s[0:7] dmask:0x7 2D unorm d16
            0xBF8C0000, // s_waitcnt 0
            0x7E080283, // v_mov_b32 v4, 3
            0xF0203F08,
            0x80000204, // image_store v[2:3], v[4:5], s[0:7] dmask:0xf 2D unorm glc d16
            0xBF810000, // s_endpgm
        }},
    }};
    const VAddr address = reinterpret_cast<VAddr>(At(TextureOffset));
    u32* texels = At<u32>(TextureOffset);
    for (u32 y = 0; y < 64; ++y) {
        for (u32 x = 0; x < 64; ++x) {
            texels[y * 64 + x] = 0x80400000 | (y << 8) | x;
        }
    }
    std::array<u32, 8> ud{};
    ud[0] = static_cast<u32>(address >> 8);
    ud[1] = static_cast<u32>(address >> 40) | (Format8_8_8_8Unorm << 20) | (3u << 30);
    ud[2] = 15u | (63u << 14) | (1u << 31);
    ud[3] = 0xFAC | (9u << 28);
    for (const Code& code : Programs) {
        const auto end = std::ranges::find(code.words, 0xBF810000u);
        Dispatch({code.words.begin(), end + 1}, ud, 1, 0x1);
    }
    rasterizer->ReadMemory(address, 64 * 64 * sizeof(u32));
    for (u32 y = 0; y < 64; ++y) {
        ASSERT_EQ(texels[y * 64 + 1], 0x80400001 | (y << 8)) << y;
        ASSERT_EQ(texels[y * 64 + 2], 0x80400001 | (y << 8)) << y;
        ASSERT_EQ(texels[y * 64 + 3], 0xFF400001 | (y << 8)) << y;
        ASSERT_EQ(texels[y * 64 + 4], 0x80400004 | (y << 8)) << y;
    }
    EXPECT_TRUE(NoValidationErrors());
}

// Loads and stores of the halves of registers, in the memory a group shares and in buffers: the
// other half stays.
TEST_F(RasterizerTest, LoadsAndStoresHalves) {
    alignas(256) static constexpr std::array<u32, 66> Code = {
        0x34020083, // v_lshlrev_b32 v1, 3, v0
        0x34040086, // v_lshlrev_b32 v2, 6, v0
        0x34080090, // v_lshlrev_b32 v4, 16, v0
        0x4A0808FF, 0x000180F5, // v_add_nc_u32 v4, 0x180f5, v4
        0x7E0A02FF, 0x11112222, // v_mov_b32 v5, 0x11112222
        0x7E0C0305, // v_mov_b32 v6, v5
        0x7E0E0305, // v_mov_b32 v7, v5
        0x7E100305, // v_mov_b32 v8, v5
        0x7E160305, // v_mov_b32 v11, v5
        0x7E180305, // v_mov_b32 v12, v5
        0x7E1C0305, // v_mov_b32 v14, v5
        0xDA840000, 0x00000401, // ds_write_b16_d16_hi v1, v4
        0xD87C0002, 0x00000401, // ds_write_b16 v1, v4 offset:2
        0xDA800004, 0x00000401, // ds_write_b8_d16_hi v1, v4 offset:4
        0xD8780005, 0x00000401, // ds_write_b8 v1, v4 offset:5
        0xBF8A0000, // s_barrier
        0xDA980000, 0x05000001, // ds_read_u16_d16 v5, v1
        0xDA9C0000, 0x06000001, // ds_read_u16_d16_hi v6, v1
        0xDA940005, 0x07000001, // ds_read_i8_d16_hi v7, v1 offset:5
        0xDA880004, 0x08000001, // ds_read_u8_d16 v8, v1 offset:4
        0xD8EC0002, 0x09000001, // ds_read_i16 v9, v1 offset:2
        0xBF8C0000, // s_waitcnt 0
        0xE0701000, 0x80000502, // buffer_store_dword v5, v2, s[0:3], 0 offen
        0xE0701004, 0x80000602, // buffer_store_dword v6, v2, s[0:3], 0 offen offset:4
        0xE0701008, 0x80000702, // buffer_store_dword v7, v2, s[0:3], 0 offen offset:8
        0xE070100C, 0x80000802, // buffer_store_dword v8, v2, s[0:3], 0 offen offset:12
        0xE0701010, 0x80000902, // buffer_store_dword v9, v2, s[0:3], 0 offen offset:16
        0xE06C1014, 0x80000402, // buffer_store_short_d16_hi v4, v2, s[0:3], 0 offen offset:20
        0xE0641016, 0x80000402, // buffer_store_byte_d16_hi v4, v2, s[0:3], 0 offen offset:22
        0xE0901000, 0x80000B02, // buffer_load_short_d16 v11, v2, s[0:3], 0 offen
        0xE08C100B, 0x80000C02, // buffer_load_sbyte_d16_hi v12, v2, s[0:3], 0 offen offset:11
        0xE2082000, 0x80010D00, // buffer_load_format_d16_xyz v[13:14], v0, s[4:7], 0 idxen
        0xBF8C0000, // s_waitcnt 0
        0xE0701018, 0x80000B02, // buffer_store_dword v11, v2, s[0:3], 0 offen offset:24
        0xE070101C, 0x80000C02, // buffer_store_dword v12, v2, s[0:3], 0 offen offset:28
        0xE0701020, 0x80000D02, // buffer_store_dword v13, v2, s[0:3], 0 offen offset:32
        0xE0701024, 0x80000E02, // buffer_store_dword v14, v2, s[0:3], 0 offen offset:36
        0x4A0000C0, // v_add_nc_u32 v0, 64, v0
        0xE21C2000, 0x80010D00, // buffer_store_format_d16_xyzw v[13:14], v0, s[4:7], 0 idxen
        0xBF810000, // s_endpgm
    };
    constexpr u32 Threads = 64;
    u32* out = At<u32>(VerticesOffset);
    std::fill_n(out, Threads * 16, 0x33333333u);
    float* floats = At<float>(VerticesOffset + 0x2000);
    for (u32 i = 0; i < Threads * 4; ++i) {
        floats[i] = i < 4 ? std::array{1.0f, -2.0f, 0.5f, 9.0f}[i] : 0.0f;
    }
    constexpr u32 Format32_32_32_32Float = 77;
    std::array<u32, 8> ud{};
    Put(std::span<u32>{ud}, 0, MakeBuffer(out, 0, Threads * 64, Format32Float));
    Put(std::span<u32>{ud}, 4, MakeBuffer(floats, 16, Threads * 2, Format32_32_32_32Float));
    Dispatch(Code, ud, 1, 0x1, 1);
    rasterizer->ReadMemory(reinterpret_cast<VAddr>(out), 0x3000);
    for (u32 i = 0; i < Threads; ++i) {
        const u32* dwords = out + i * 16;
        const u32 high = i + 1;
        ASSERT_EQ(dwords[0], 0x11110000u | high) << i;
        ASSERT_EQ(dwords[1], (high << 16) | 0x2222u) << i;
        ASSERT_EQ(dwords[2], 0xFFF52222u) << i;
        ASSERT_EQ(dwords[3], 0x11110000u | high) << i;
        ASSERT_EQ(dwords[4], 0xFFFF80F5u) << i;
        ASSERT_EQ(dwords[5], 0x33000000u | (high << 16) | high) << i;
        ASSERT_EQ(dwords[6], 0x11110000u | high) << i;
        ASSERT_EQ(dwords[7], 0xFFFF2222u) << i;
        ASSERT_EQ(dwords[8], i == 0 ? 0xC0003C00u : 0u) << i;
        ASSERT_EQ(dwords[9], 0x11110000u | (i == 0 ? 0x3800u : 0u)) << i;
        ASSERT_EQ(dwords[10], 0x33333333u) << i;
    }
    const float* copy = floats + Threads * 4;
    EXPECT_EQ(copy[0], 1.0f);
    EXPECT_EQ(copy[1], -2.0f);
    EXPECT_EQ(copy[2], 0.5f);
    EXPECT_NEAR(copy[3], 0.000618f, 1e-6f) << "0x1111, as it was";
    EXPECT_TRUE(NoValidationErrors());
}

// An NSA texel load: its y is v9's.
TEST_F(RasterizerTest, LoadsWithNsaAddresses) {
    SetTarget();
    SetPixelShader(PsLoadNsa, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0xFF000000);
    u32* texels = At<u32>(TextureOffset);
    std::fill_n(texels + 3 * 64, 64, 0xFF200020u);
    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    SetVertexShader(VsFetch, true, Screen);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(5, 5), 0xFF200020u);
    EXPECT_EQ(Pixel(Width - 1, Height - 1), 0xFF200020u);
    EXPECT_TRUE(NoValidationErrors());
}

// The halves that V_MAD_MIXLO_F16 and V_MAD_MIXHI_F16 write are clamped when they say so.
TEST_F(RasterizerTest, ClampsMixedHalves) {
    alignas(256) static constexpr std::array<u32, 15> Code = {
        0x7E0202FF, 0x40A00000, // v_mov_b32 v1, 5.0
        0x7E0402FF, 0xC0400000, // v_mov_b32 v2, -3.0
        0xCC218003, 0x0201E501, // v_mad_mixlo_f16 v3, v1, 1.0, 0 clamp
        0xCC228003, 0x0201E502, // v_mad_mixhi_f16 v3, v2, 1.0, 0 clamp
        0xCC210004, 0x0201E501, // v_mad_mixlo_f16 v4, v1, 1.0, 0
        0xCC220004, 0x0201E502, // v_mad_mixhi_f16 v4, v2, 1.0, 0
        0xE0742000, 0x80000300, // buffer_store_dwordx2 v[3:4], v0, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    u32* output = At<u32>(TextureOffset);
    std::array<u32, 4> ud{};
    Put(ud, 0, MakeBuffer(output, 8, 64, Format32Float));
    Dispatch(Code, ud, 1, 0x1);
    rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 8);
    EXPECT_EQ(output[0], 0x00003C00u); // 1 and 0
    EXPECT_EQ(output[1], 0xC2004500u); // 5 and -3
    EXPECT_TRUE(NoValidationErrors());
}

// A tiled 8x8 target the game filled is detiled into the image, drawn over in its top left
// half, and tiled back into the game's memory, as targets this small are read back: drawn
// pixels and the game's, each at its tiled place.
TEST_F(RasterizerTest, SmallTiledTargetsGoThroughTheTileManager) {
    SetTarget(27);
    auto& regs = Regs();
    regs.color_attrib2[0].mip0_width = 7;
    regs.color_attrib2[0].mip0_height = 7;
    regs.viewports[0].xscale = 4.0f;
    regs.viewports[0].xoffset = 4.0f;
    regs.viewports[0].yscale = 4.0f;
    regs.viewports[0].yoffset = 4.0f;
    AmdGpu::TileBlockLayout block{};
    ASSERT_TRUE(AmdGpu::GetBlockLayout(AmdGpu::TileBlockFamily::RenderTarget64KB, 4, block));
    const auto tiled = [&](u32 x, u32 y) {
        u32 offset = 0;
        EXPECT_TRUE(AmdGpu::GetBlockOffset(block, x, y, 0, offset));
        return At<u32>(TargetOffset + offset);
    };
    std::fill_n(Target(), 64_KB / 4, 0u);
    for (u32 y = 0; y < 8; y++) {
        for (u32 x = 0; x < 8; x++) {
            *tiled(x, y) = 0x0A000000u | (y << 8) | x;
        }
    }
    SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
    constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                             0.0f,  -1.0f, 1.0f, 0.0f};
    SetVertexShader(VsFetch, true, Corner);
    Submit(DrawAuto());
    for (u32 y = 0; y < 8; y++) {
        for (u32 x = 0; x < 8; x++) {
            SCOPED_TRACE(testing::Message() << x << ", " << y);
            if (x + y < 6) {
                EXPECT_EQ(Rgba(*tiled(x, y))[0], 0xFFu) << "drawn";
                EXPECT_EQ(Rgba(*tiled(x, y))[3], 0xFFu) << "drawn";
            } else if (x + y > 8) {
                EXPECT_EQ(*tiled(x, y), 0x0A000000u | (y << 8) | x) << "the game's";
            }
        }
    }
    EXPECT_TRUE(NoValidationErrors());
}

// A tiled texture is detiled from the game's memory: its color is sampled, not the cleared
// image's.
TEST_F(RasterizerTest, SamplesTiledTexturesFromTheGamesMemory) {
    SetTarget();
    SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0x40302010, 9);
    constexpr std::array<float, 9> Screen = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f,
                                             0.0f,  -1.0f, 3.0f, 0.0f};
    SetVertexShader(VsFetch, true, Screen);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(5, 5), 0x40302010u);
    EXPECT_EQ(Pixel(Width - 1, Height - 1), 0x40302010u);
    EXPECT_TRUE(NoValidationErrors());
}

// A game's second start, with the shader cache of its first.
class ShaderCacheTest : public RasterizerTest {
protected:
    void SetUp() override {
        std::filesystem::remove_all(cache_dir);
        std::filesystem::create_directories(cache_dir);
        Common::FS::SetUserPath(Common::FS::PathType::CacheDir, cache_dir);
        RasterizerTest::SetUp();
    }
    void TearDown() override {
        RasterizerTest::TearDown();
        Common::FS::SetUserPath(Common::FS::PathType::CacheDir, saved_cache_dir);
        std::filesystem::remove_all(cache_dir);
    }

    // The emulator ends and starts again.
    void Restart() {
        RasterizerTest::TearDown();
        guest = 0;
        phys = PAddr(-1);
        RasterizerTest::SetUp();
    }
    u32 NumCompiled() {
        return rasterizer->GetPipelineCache().NumModules();
    }
    // Two pipelines of two vertex shaders and a pixel shader.
    void Draw() {
        SetTarget();
        SetPixelShader(PsConstant, 0, AmdGpu::ShaderExportFormat::ABGR_32);
        Regs().num_interp = 0;
        SetVertexShader(VsTriangle, false);
        Submit(DrawAuto());
        EXPECT_EQ(Rgba(Pixel(30, 20))[0], 0xFFu);
        std::fill_n(Target(), Width * Height, Cleared);
        constexpr std::array<float, 9> Corner = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f,
                                                 0.0f,  -1.0f, 1.0f, 0.0f};
        SetVertexShader(VsFetch, true, Corner);
        Submit(DrawAuto());
        EXPECT_EQ(Rgba(Pixel(2, 2))[0], 0xFFu);
        EXPECT_EQ(Pixel(Width - 3, Height - 3), Cleared);
        EXPECT_TRUE(NoValidationErrors());
    }

    const RunningGame game{"PPSA01234"};
    const std::filesystem::path saved_cache_dir =
        Common::FS::GetUserPath(Common::FS::PathType::CacheDir);
    const std::filesystem::path cache_dir =
        std::filesystem::path{testing::TempDir()} / "shadps5_shader_cache";
    const std::filesystem::path file = cache_dir / "PPSA01234" / "shaders.bin";
    const std::filesystem::path mark = cache_dir / "PPSA01234" / "shaders.loading";
};

TEST_F(ShaderCacheTest, CompilesNothingTheSecondTime) {
    Draw();
    EXPECT_EQ(NumCompiled(), 3u);
    EXPECT_FALSE(std::filesystem::exists(mark));
    Restart();
    Draw();
    EXPECT_EQ(NumCompiled(), 0u);

    // A new shader is added to it, and the vertex shader with the bindings that come after its.
    SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0x40302010);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(2, 2), 0x40302010u);
    EXPECT_EQ(NumCompiled(), 2u);
    Restart();
    Draw();
    SetPixelShader(PsTexture, 16, AmdGpu::ShaderExportFormat::ABGR_FP16);
    SetTexture(0x40302010);
    Submit(DrawAuto());
    EXPECT_EQ(Pixel(2, 2), 0x40302010u);
    EXPECT_EQ(NumCompiled(), 0u);
    EXPECT_TRUE(NoValidationErrors());
}

TEST_F(ShaderCacheTest, KeepsWhatsBeforeABrokenRecord) {
    Draw();
    Restart();
    const auto size = std::filesystem::file_size(file);
    // The emulator ended while it wrote the last pipeline.
    std::filesystem::resize_file(file, size - 1);
    Restart();
    Draw();
    EXPECT_EQ(NumCompiled(), 0u);
    EXPECT_EQ(std::filesystem::file_size(file), size);

    // A byte in the middle changed: it isn't used from there on.
    {
        std::fstream stream{file, std::ios::in | std::ios::out | std::ios::binary};
        stream.seekg(size / 2);
        const char byte = static_cast<char>(stream.get() ^ 1);
        stream.seekp(size / 2);
        stream.put(byte);
    }
    Restart();
    Draw();
    EXPECT_GT(NumCompiled(), 0u);
    Restart();
    Draw();
    EXPECT_EQ(NumCompiled(), 0u);
}

TEST_F(ShaderCacheTest, StartsAnew) {
    Draw();
    // The last run ended while it loaded the cache.
    std::ofstream{mark} << 1;
    Restart();
    EXPECT_FALSE(std::filesystem::exists(mark));
    Draw();
    EXPECT_EQ(NumCompiled(), 3u);

    // The file is from another computer.
    std::filesystem::remove(cache_dir / "shader_cache.key");
    Restart();
    Draw();
    EXPECT_EQ(NumCompiled(), 3u);

    // Another setting that shaders are translated by.
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(!direct_memory);
    Restart();
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    Draw();
    EXPECT_EQ(NumCompiled(), 3u);

    // It's off.
    std::filesystem::remove(file);
    EmulatorSettings.SetPipelineCacheEnabled(false);
    Restart();
    Draw();
    EmulatorSettings.SetPipelineCacheEnabled(true);
    EXPECT_EQ(NumCompiled(), 3u);
    EXPECT_FALSE(std::filesystem::exists(file));
}

// With a null GPU, the rasterizer isn't bound: nothing's compiled or drawn.
TEST(RasterizerNullGpuTest, CompilesNothing) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!CanMakeVulkanWindows()) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
    }
    auto window = Frontend::WindowSDL::Create(64, 64, "shadPS5 rasterizer test");
    ASSERT_NE(window, nullptr);
    auto instance = Vulkan::Instance::Create(-1, true);
    if (instance == nullptr) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        GTEST_SKIP() << "no Vulkan device";
    }
    const bool null_gpu = EmulatorSettings.IsNullGPU();
    EmulatorSettings.SetNullGPU(true);
    {
        AmdGpu::Oberon gpu;
        Vulkan::Scheduler scheduler{*instance};
        Vulkan::Runtime runtime{*instance, scheduler};
        Vulkan::Rasterizer rasterizer{*instance, scheduler, runtime, &gpu};
        gpu.regs.primitive_type = AmdGpu::PrimitiveType::TriangleList;
        gpu.SubmitGfx(DrawAuto());
        gpu.WaitGpuIdle();
        EXPECT_EQ(rasterizer.GetPipelineCache().NumModules(), 0u);
    }
    EmulatorSettings.SetNullGPU(null_gpu);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
}

// A ray's shader goes through a list in memory up to an entry that says it's the last one. Without
// the memory it's there at once, rather than after all the zeros it could read.
TEST_F(RasterizerTest, EndsListsOfNodesInMissingMemory) {
    if (!instance->IsBufferDeviceAddressSupported()) {
        GTEST_SKIP() << "no buffer device addresses";
    }
    alignas(256) static constexpr std::array<u32, 18> Code = {
        0xE0342000, 0x80010300, // buffer_load_dwordx2 v[3:4], v0, s[4:7], 0 idxen
        0x7E280280,             // v_mov_b32 v20, 0
        0xBF8C0000,             // s_waitcnt 0
        0xDC308000, 0x057D0003, // loop: global_load_dword v5, v[3:4], off
        0x4A282881,             // v_add_nc_u32 v20, 1, v20
        0x4A060684,             // v_add_nc_u32 v3, 4, v3
        0xBF8C0000,             // s_waitcnt 0
        0x7D260A80,             // v_cmpx_le_i32 0, v5
        0xBF89FFF9,             // s_cbranch_execnz loop
        0xBEFE04C1,             // s_mov_b64 exec, -1
        0xF1989F01, 0x00031508, // image_bvh_intersect_ray v[21:24], v[8:18], s[12:15]
        0xBF8C0000,             // s_waitcnt 0
        0xE0742000, 0x80001400, // buffer_store_dwordx2 v[20:21], v0, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    const bool ray_tracing = EmulatorSettings.IsRayTracingEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(true);
    EmulatorSettings.SetRayTracingEnabled(true);
    u32* output = At<u32>(TextureOffset);
    u64* addresses = At<u64>(TextureOffset + 0x40000);
    u32* list = At<u32>(TextureOffset + 0x80000);
    std::fill_n(list, 64, 0u);
    list[9] = 0x80000000;
    std::fill_n(addresses, 64, reinterpret_cast<u64>(list));
    std::array<u32, 16> ud{};
    Put(ud, 0, MakeBuffer(output, 8, 64, Format32Float));
    Put(ud, 4, MakeBuffer(addresses, 8, 64, Format32Float));
    const auto run = [&] {
        Dispatch(Code, ud, 1, 0x1);
        rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 8);
    };
    run();
    EXPECT_EQ(output[0], 1u) << "the GPU doesn't have the list yet";
    run();
    run();
    for (u32 i = 0; i < 64; i++) {
        ASSERT_EQ(output[i * 2], 10u) << i;
    }
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    EmulatorSettings.SetRayTracingEnabled(ray_tracing);
    EXPECT_TRUE(NoValidationErrors());
}

// What's past the end of a buffer whose descriptor the GPU finds is zeros, also for a shader that
// traces rays, which reads ones where there's no memory.
TEST_F(RasterizerTest, ReadsZerosPastTheEndOfARayShadersBuffer) {
    if (!instance->IsBufferDeviceAddressSupported()) {
        GTEST_SKIP() << "no buffer device addresses";
    }
    alignas(256) static constexpr std::array<u32, 16> Code = {
        0xE0302000, 0x80010100, // buffer_load_dword v1, v0, s[4:7], 0 idxen
        0xBF8C0000,             // s_waitcnt 0
        0x7E140501,             // v_readfirstlane_b32 s10, v1
        0x8F0A840A,             // s_lshl_b32 s10, s10, 4
        0xF4080304, 0x14000000, // s_load_dwordx4 s[12:15], s[8:9], s10
        0xBF8C0000,             // s_waitcnt 0
        0xE0302000, 0x80030200, // buffer_load_dword v2, v0, s[12:15], 0 idxen
        0xF1989F01, 0x00040308, // image_bvh_intersect_ray v[3:6], v[8:18], s[16:19]
        0xBF8C0000,             // s_waitcnt 0
        0xE0742000, 0x80000200, // buffer_store_dwordx2 v[2:3], v0, s[0:3], 0 idxen
        0xBF810000,             // s_endpgm
    };
    const bool direct_memory = EmulatorSettings.IsDirectMemoryAccessEnabled();
    const bool ray_tracing = EmulatorSettings.IsRayTracingEnabled();
    EmulatorSettings.SetDirectMemoryAccessEnabled(true);
    EmulatorSettings.SetRayTracingEnabled(true);
    constexpr u32 NumRecords = 48;
    u32* output = At<u32>(TextureOffset);
    u32* data = At<u32>(TextureOffset + 0x40000);
    auto* table = At<AmdGpu::Buffer>(TextureOffset + 0x80000);
    std::fill_n(data, 64, 77u);
    *table = MakeBuffer(data, 4, NumRecords, Format32Float);
    std::fill_n(At<u32>(TextureOffset + 0xC0000), 64, 0u);
    std::array<u32, 16> ud{};
    Put(ud, 0, MakeBuffer(output, 8, 64, Format32Float));
    Put(ud, 4, MakeBuffer(At<u32>(TextureOffset + 0xC0000), 4, 64, Format32Float));
    const u64 table_address = reinterpret_cast<u64>(table);
    std::memcpy(&ud[8], &table_address, sizeof(table_address));
    for (u32 i = 0; i < 3; i++) {
        Dispatch(Code, ud, 1, 0x1);
        rasterizer->ReadMemory(reinterpret_cast<VAddr>(output), 64 * 8);
    }
    for (u32 i = 0; i < 64; i++) {
        ASSERT_EQ(output[i * 2], i < NumRecords ? 77u : 0u) << i;
    }
    EmulatorSettings.SetDirectMemoryAccessEnabled(direct_memory);
    EmulatorSettings.SetRayTracingEnabled(ray_tracing);
    EXPECT_TRUE(NoValidationErrors());
}

// What a shader for a ray's hit reads from its parameters, and what a table of them has.
TEST(HitShaderTest, ReadsATableOfHitShaders) {
    static constexpr std::array<u32, 36> Code = {
        0xF40C0508, 0xFA000020, // s_load_dwordx8 s[20:27], s[16:17], 0x20
        0xF4080708, 0xFA000010, // s_load_dwordx4 s[28:31], s[16:17], 0x10
        0xF4080808, 0xFA000000, // s_load_dwordx4 s[32:35], s[16:17], 0
        0xF4080A08, 0xFA000440, // s_load_dwordx4 s[40:43], s[16:17], 0x440
        0x8823FF23, 0x30000000, // s_or_b32 s35, s35, 0x30000000
        0x99218021,             // s_pack_ll_b32_b16 s33, s33, 0
        0x8F228422,             // s_lshl_b32 s34, s34, 4
        0xF4280910, 0xFA000000, // s_buffer_load_dwordx4 s[36:39], s[32:35], 0
        0xD7610009, 0x00010028, // v_writelane_b32 v9, s40, 0
        0xBEA80380,             // s_mov_b32 s40, 0
        0xD7600028, 0x00010109, // v_readlane_b32 s40, v9, 0
        0xE0301000, 0x80090102, // buffer_load_dword v1, v2, s[36:39], 0 offen
        0xE0042000, 0x800A0302, // buffer_load_format_xy v[3:4], v2, s[40:43], 0 idxen
        0xF09C0F08, 0x00E50503, // image_sample_lz v[5:8], v[3:4], s[20:27], s[28:31]
        0xBF880001,             // s_cbranch_execz skip
        0xBE80200E,             // s_setpc_b64 s[14:15]
        0xF09C0F08, 0x00EB0503, // skip: image_sample_lz v[5:8], v[3:4], s[44:51], s[28:31]
        0xBE80200E,             // s_setpc_b64 s[14:15]
        0xBE80200E, 0xBE80200E, 0xBE80200E, 0xBE80200E,
    };
    using Shader::Gcn::HitDescriptor;
    using Kind = HitDescriptor::Kind;
    const auto info = Shader::Gcn::ScanHitShader(Code);
    const std::vector<HitDescriptor> descriptors = {
        {Kind::Buffer, true, 0x440},
        {Kind::ConstantBuffer, false, 0},
        {Kind::Image, false, 0x20},
        {Kind::Sampler, false, 0x10},
    };
    EXPECT_EQ(info.descriptors, descriptors);
    EXPECT_EQ(info.num_instructions, 18u);
    EXPECT_EQ(info.num_params_bytes, 0x450u);
    EXPECT_EQ(info.num_samples, 2u);
    EXPECT_EQ(info.num_loaded, 1u);
    EXPECT_EQ(info.num_unknown, 1u);

    alignas(16) std::array<std::array<u32, 0x450 / 4>, 2> params{};
    for (u32 i = 0; i < params.size(); i++) {
        const auto image = i == 0 ? AmdGpu::Image::Null(false) : [] {
            auto texture = AmdGpu::Image::Null(false);
            texture.base_address = 0x1000;
            return texture;
        }();
        const auto buffer = MakeBuffer(params.data(), 8, 4, Format32Float);
        std::memcpy(&params[i][0x20 / 4], &image, sizeof(image));
        std::memcpy(&params[i][0x440 / 4], &buffer, sizeof(buffer));
    }
    const auto code = reinterpret_cast<VAddr>(Code.data());
    AmdGpu::ShaderMapReset();
    AmdGpu::ShaderMapAdd(code, {.code_size_bytes = sizeof(Code), .hash = 0x417});
    const auto address = [](const auto& data) { return reinterpret_cast<VAddr>(data.data()); };
    const std::array<Vulkan::HitRecord, 3> materials = {{
        {code, address(params[0])},
        {code, address(params[1])},
        {0x1234500, 0},
    }};
    const std::array<Vulkan::HitRecord, 2> misses = {{{}, {code, 0x10}}};
    const std::array tables = {
        MakeBuffer(materials.data(), 16, materials.size(), Format32Float),
        MakeBuffer(nullptr, 0, 0, Format32Float),
        MakeBuffer(misses.data(), 0, sizeof(misses), Format32Float),
    };
    const auto read = Vulkan::ReadHitTables(address(tables),
                                            [](VAddr at, u64) { return at != 0x10; });
    AmdGpu::ShaderMapReset();
    using Vulkan::HitTables;
    EXPECT_EQ(read.num_records, (std::array<u32, HitTables::Count>{3, 0, 2}));
    ASSERT_EQ(read.programs.size(), 1u);
    EXPECT_EQ(read.programs.at(0x417).num_records, (std::array<u32, HitTables::Count>{2, 0, 1}));
    EXPECT_EQ(read.unknown_programs, (std::map<VAddr, u32>{{0x1234500, 1}}));
    EXPECT_EQ(read.num_empty, 1u);
    EXPECT_EQ(read.num_unreadable, 1u);
    EXPECT_EQ(read.num_images, 2u);
    EXPECT_EQ(read.num_null_images, 1u);
    EXPECT_EQ(read.images.size(), 1u);
    EXPECT_EQ(read.samplers.size(), 1u);
    ASSERT_EQ(read.buffer_formats.size(), 1u);
    EXPECT_EQ(read.buffer_formats.begin()->first[0], u32{Format32Float});
    EXPECT_EQ(read.buffer_formats.begin()->first[2], 8u);
}
