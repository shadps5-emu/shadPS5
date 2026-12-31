// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  From shadPS4's vk_rasterizer.h: the rasterizer, bound to the GPU unless null_gpu is
//               on, with its pipeline cache, which only it includes. A draw compiles its shader
//               stages, as shadPS4's Draw does when it gets its pipeline. No scheduler, buffer or
//               texture caches, pipelines or rendering yet.
//   2026-12-18  All of shadPS4's vk_rasterizer.h, without the compute dispatches and their image
//               copy, clear and metadata clear detection, as the PS5's compute queues aren't run
//               yet. The mapped ranges are a RangeSet, without Boost.
//   2026-12-18  Boost's interval set for the mapped ranges and static vectors, as in shadPS4.
//   2026-12-23  shadPS4's DispatchDirect and IsComputeMetaClear.
//   2026-12-25  shadPS4's DispatchIndirect.
//   2026-12-24  DrawMesh, for the PS5's geometry shaders, and their index buffer.

#pragma once

#include "common/recursive_lock.h"
#include "common/sx_lock.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_hit_shaders.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace AmdGpu {
struct Oberon;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {

class GraphicsPipeline;
class Runtime;

class Rasterizer {
public:
    explicit Rasterizer(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                        AmdGpu::Oberon* oberon);
    ~Rasterizer();

    [[nodiscard]] Scheduler& GetScheduler() noexcept {
        return scheduler;
    }

    [[nodiscard]] Runtime& GetRuntime() noexcept {
        return runtime;
    }

    [[nodiscard]] VideoCore::BufferCache& GetBufferCache() noexcept {
        return buffer_cache;
    }

    [[nodiscard]] VideoCore::TextureCache& GetTextureCache() noexcept {
        return texture_cache;
    }

    void Draw(bool is_indexed, u32 index_offset = 0);

    /// Runs the thread groups in the compute program's registers.
    void DispatchDirect();
    /// Runs as many thread groups as the three dwords at the address say.
    void DispatchIndirect(VAddr address);
    void DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 size, u32 max_count,
                      VAddr count_address, u16 vertex_sgpr_offset, u16 instance_sgpr_offset);

    void ScopeMarker(fmt::string_view fmt, fmt::format_args args, auto&& func) {
        if (host_markers_enabled) {
            ScopeMarkerBegin(fmt::vformat(fmt, args));
            func();
            ScopeMarkerEnd();
        } else {
            func();
        }
    }

    void ScopeMarkerBegin(const std::string_view& str, bool from_guest = false);
    void ScopeMarkerEnd(bool from_guest = false);
    void ScopedMarkerInsert(const std::string_view& str, bool from_guest = false);
    void ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                 bool from_guest = false);

    void FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds);
    void CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds);
    u32 ReadDataFromGds(u32 gsd_offset);
    bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool ReadMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool IsMapped(VAddr addr, u64 size);
    u64 MappedSize(VAddr addr, u64 size);
    void MapMemory(VAddr addr, u64 size);
    void RegisterMemory(VAddr addr, u64 size);
    void UnmapMemory(VAddr addr, u64 size);

    u64 Flush();
    void Finish();
    void OnSubmit();
    void OnFence();
    void DownloadCopies();

    PipelineCache& GetPipelineCache() {
        return pipeline_cache;
    }

    template <typename Func>
    void ForEachMappedRangeInRange(VAddr addr, u64 size, Func&& func) {
        const auto range = decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
        Common::RecursiveSharedLock lock{mapped_ranges_mutex};
        const auto [begin, end] = mapped_ranges.equal_range(range);
        for (auto it = begin; it != end; ++it) {
            func(*it & range);
        }
    }

    std::thread::id GetGpuCommandProcessorThread();
#ifdef __linux__
    u32 GetGpuCommandProcessorThreadId();
#endif

private:
    void PrepareRenderState(const GraphicsPipeline* pipeline);
    RenderState BeginRendering(const GraphicsPipeline* pipeline);
    void Resolve();
    void DepthStencilCopy(bool is_depth, bool is_stencil);
    void EliminateFastClear();
    void DecompressDcc();

    /// Remembers a fill of memory that can be a color image's compression data (DCC), or the
    /// stencil of a depth image.
    void RecordFill(VAddr address, u64 size, u32 value);
    void RecordFill(const Pipeline* pipeline, const std::array<u32, 3>& groups);

    /// Clears an image that's about to be used if its compression data was filled with a clear.
    void ApplyDccClear(VideoCore::ImageId image_id, const VideoCore::TextureCache::ImageDesc& desc);

    /// Clears the stencil of a depth image that's about to be used if its memory was filled.
    void ApplyStencilFill(VideoCore::ImageId image_id);

    void UpdateDynamicState(const GraphicsPipeline* pipeline, bool is_indexed) const;
    void UpdateViewportScissorState() const;
    void UpdateDepthStencilState() const;
    void UpdatePrimitiveState(const GraphicsPipeline* pipeline, bool is_indexed) const;
    void UpdateRasterizationState() const;
    void UpdateColorBlendingState(const GraphicsPipeline* pipeline) const;

    bool FilterDraw();

    void BindBuffers(const Shader::Info& stage, Shader::Backend::Bindings& binding,
                     Shader::PushData& push_data);
    void PrepareTextures(const Shader::Info& stage, Shader::Backend::Bindings& binding,
                         u32& num_images);
    void BindTextures(u32 num_images);
    bool BindResources(const Pipeline* pipeline);
    bool IsComputeMetaClear(const Pipeline* pipeline);
    void LogHitTables(const Shader::Info& info);

    void BindVertexBuffers(const GraphicsPipeline* pipeline);
    void BindIndexBuffer(u32 index_offset = 0, bool is_indirect = false);

    /// Binds the draw's indices as a storage buffer, for a mesh shader to read.
    void BindMeshIndexBuffer(Shader::PushData& push_data);
    void DrawMesh(const GraphicsPipeline* pipeline);

    void ResetBindings(bool is_compute);

    void FlushPeriodically();

private:
    friend class VideoCore::BufferCache;

    const Instance& instance;
    Scheduler& scheduler;
    Runtime& runtime;
    VideoCore::PageManager page_manager;
    VideoCore::BufferCache buffer_cache;
    VideoCore::TextureCache texture_cache;
    AmdGpu::Oberon* oberon;
    Core::MemoryManager* memory;
    boost::icl::interval_set<VAddr> mapped_ranges;
    Common::SxLock mapped_ranges_mutex;
    PipelineCache pipeline_cache;
    HitTableLog hit_table_log;
    u32 last_gpu_written_tables{};
    const bool host_markers_enabled;
    const bool guest_markers_enabled;
    const u32 submit_draw_interval;
    u64 last_submit_tick{};
    u32 draws_since_submit{};

    struct ImageBinding {
        VideoCore::ImageId image_id;
        VideoCore::TextureCache::ImageDesc desc;
    };
    std::array<ImageBinding, Shader::NUM_IMAGES> image_bindings;

    struct StageImageWrites {
        u32 first_image_binding;
        u32 first_set_write;
        u32 num_set_writes;
    };
    boost::container::static_vector<StageImageWrites, Shader::MaxStageTypes> stage_image_writes;

    struct Fill {
        u64 size;
        u8 value; // of each byte
    };
    tsl::robin_map<VAddr, Fill> fills;

    std::array<ImageBinding, AmdGpu::NUM_COLOR_BUFFERS> cb_descs;
    ImageBinding db_desc;

    boost::container::static_vector<vk::DescriptorImageInfo, Shader::NUM_IMAGES> image_infos;
    boost::container::static_vector<vk::DescriptorBufferInfo, Shader::NUM_BUFFERS> buffer_infos;

    struct BoundBuffer {
        const VideoCore::Buffer* buffer;
        u64 offset;
        u32 size;
        vk::AccessFlags2 src_access;
    };
    std::vector<BoundBuffer> bound_buffers;
    std::vector<VideoCore::ImageId> bound_images;

    // Keeps what a draw or dispatch has, for the log of a lost device.
    void SetCheckpointResources(const Pipeline* pipeline);

    u32 set_write_index{};
    Pipeline::DescriptorWrites set_writes;
    Shader::PushData push_data;

    bool attachment_feedback_loop{};
    bool needs_barrier{};

    /// The first of the draw's indices, for a mesh shader; none without them.
    std::optional<u32> mesh_first_index;
};

} // namespace Vulkan
