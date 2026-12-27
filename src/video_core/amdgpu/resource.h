// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-18  The PS5's V# and T#, gfx10's, as the PS5 lays them out, with shadPS4's names and
//               methods: one format field that Gfx10Format splits, a 48-bit buffer address, a T#
//               width over two dwords and no PS4 tiling. The S# is the PS4's.

#pragma once

#include <cstring>
#include "common/alignment.h"
#include "common/assert.h"
#include "common/bit_field.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/swizzle.h"
#include "video_core/amdgpu/tiling.h"

namespace AmdGpu {

// The PS5's buffer resource descriptor, gfx10's: the address takes 48 bits, and the data and
// number formats are one 7-bit format. The PS5's bits.
struct Buffer {
    u64 base_address : 48;
    u64 stride : 14;
    u64 cache_swizzle : 1;
    u64 swizzle_enable : 1;
    u32 num_records;
    u32 dst_sel_x : 3;
    u32 dst_sel_y : 3;
    u32 dst_sel_z : 3;
    u32 dst_sel_w : 3;
    u32 format : 7;
    u32 _padding1 : 2;
    u32 index_stride : 2;
    u32 add_tid_enable : 1;
    u32 resource_level : 1;
    u32 _padding2 : 3;
    u32 oob_select : 2;
    u32 type : 2; // overlaps with T# type, so should be 0 for buffer

    // gfx10 dropped the PS4's element size, swizzled buffers using 4-byte elements, and its
    // memory type.
    static constexpr u32 element_size = 1;
    static constexpr u32 mtype = 0;

    static constexpr Buffer Null() {
        Buffer buffer{};
        buffer.base_address = 1;
        return buffer;
    }

    static constexpr Buffer Placeholder(u32 size) {
        Buffer buffer{};
        buffer.base_address = 1;
        buffer.num_records = size;
        return buffer;
    }

    bool Valid() const {
        return type == 0u;
    }

    operator bool() const noexcept {
        return num_records != 0;
    }

    bool operator==(const Buffer& other) const noexcept {
        return std::memcmp(this, &other, sizeof(Buffer)) == 0;
    }

    CompMapping DstSelect() const {
        return CompMapping{
            .r = CompSwizzle(dst_sel_x),
            .g = CompSwizzle(dst_sel_y),
            .b = CompSwizzle(dst_sel_z),
            .a = CompSwizzle(dst_sel_w),
        };
    }

    CompMapping LoadSwizzle() const {
        const auto dfmt = RawDataFmt();
        return RemapLoadSwizzle(dfmt, DstSelLoad(DstSelect(), NumComponents(dfmt)));
    }

    CompMapping StoreSwizzle(bool is_format_x_op = false) const {
        const auto dfmt = RawDataFmt();
        return RemapStoreSwizzle(dfmt,
                                 DstSelStore(DstSelect(), NumComponents(dfmt), is_format_x_op));
    }

    DataFormat RawDataFmt() const noexcept {
        return Gfx10Format(format).data_format;
    }

    NumberFormat RawNumberFmt() const noexcept {
        return Gfx10Format(format).num_format;
    }

    NumberFormat GetNumberFmt() const noexcept {
        return RemapNumberFormat(RawNumberFmt(), RawDataFmt());
    }

    DataFormat GetDataFmt() const noexcept {
        return RemapDataFormat(RawDataFmt());
    }

    NumberConversion GetNumberConversion() const noexcept {
        return MapNumberConversion(RawNumberFmt(), RawDataFmt());
    }

    u32 GetStride() const noexcept {
        return stride;
    }

    u32 NumDwords() const noexcept {
        return Common::AlignUp(GetSize(), sizeof(u32)) >> 2;
    }

    u32 GetSize() const noexcept {
        return stride == 0 ? num_records : (stride * num_records);
    }

    u32 GetIndexStride() const noexcept {
        // Index stride is 2 bits, meaning 8, 16, 32, or 64.
        return 8 << index_stride;
    }

    u32 GetElementSize() const noexcept {
        // Element size is 2 bits, meaning 2, 4, 8, or 16.
        return 2 << element_size;
    }
};
static_assert(sizeof(Buffer) == 16); // 128bits

enum class ImageType : u64 {
    Invalid = 0,
    Color1D = 8,
    Color2D = 9,
    Color3D = 10,
    Cube = 11,
    Color1DArray = 12,
    Color2DArray = 13,
    Color2DMsaa = 14,
    Color2DMsaaArray = 15,
};

constexpr std::string_view NameOf(ImageType type) {
    switch (type) {
    case ImageType::Invalid:
        return "Invalid";
    case ImageType::Color1D:
        return "Color1D";
    case ImageType::Color2D:
        return "Color2D";
    case ImageType::Color3D:
        return "Color3D";
    case ImageType::Cube:
        return "Cube";
    case ImageType::Color1DArray:
        return "Color1DArray";
    case ImageType::Color2DArray:
        return "Color2DArray";
    case ImageType::Color2DMsaa:
        return "Color2DMsaa";
    case ImageType::Color2DMsaaArray:
        return "Color2DMsaaArray";
    default:
        return "Unknown";
    }
}

// The PS5's image resource descriptor, gfx10's: one 9-bit format, a swizzle mode for the
// tiling, the width split over two dwords, and no pitch. The PS5's
// bits; where a field has the PS4's meaning it has shadPS4's name.
struct Image {
    u64 base_address : 40;
    u64 min_lod : 12;
    u64 format : 9;
    u64 : 1;
    u64 width_lo : 2;

    u64 width_hi : 12;
    u64 : 2;
    u64 height : 14;
    u64 : 3;
    u64 resource_level : 1;
    u64 dst_sel_x : 3;
    u64 dst_sel_y : 3;
    u64 dst_sel_z : 3;
    u64 dst_sel_w : 3;
    u64 base_level : 4;
    u64 last_level : 4;
    u64 tiling_index : 5; // gfx10's swizzle mode
    u64 bc_swizzle : 3;
    u64 type : 4; // overlaps with V# type, so shouldn't be 0 for buffer

    u64 depth : 13; // the depth minus one, or the last layer of an array
    u64 : 3;
    u64 base_array : 13;
    u64 : 3;
    u64 array_pitch : 4;
    u64 max_mip : 4;
    u64 min_lod_warn : 12;
    u64 perf_modulation : 3;
    u64 corner_samples : 1;
    u64 : 1;
    u64 lod_hw_cnt_en : 1;
    u64 prt_default : 1;
    u64 : 5;

    u64 counter_bank_id : 8;
    u64 : 2;
    u64 msaa_depth : 1;
    u64 : 4;
    u64 max_uncompressed_block_size : 2;
    u64 max_compressed_block_size : 2;
    u64 meta_pipe_aligned : 1;
    u64 write_compress_enable : 1;
    u64 compression_en : 1;
    u64 alpha_is_on_msb : 1;
    u64 color_transform : 1;
    u64 meta_address : 40;

    // gfx10 has no pow2 padding of the layers, and its last layer is the depth field.
    static constexpr u32 pow2pad = 0;

    // The width minus one, as the PS4's width field held it.
    u32 Width() const noexcept {
        return static_cast<u32>(width_lo | (width_hi << 2));
    }

    u32 LastArray() const noexcept {
        return static_cast<u32>(depth);
    }

    static constexpr Image Null(bool is_depth) {
        Image image{};
        // 32_FLOAT, or 8_8_8_8_UNORM.
        image.format = is_depth ? 22 : 56;
        image.dst_sel_x = u64(CompSwizzle::Red);
        image.dst_sel_y = u64(CompSwizzle::Green);
        image.dst_sel_z = u64(CompSwizzle::Blue);
        image.dst_sel_w = u64(CompSwizzle::Alpha);
        image.type = u64(ImageType::Color2D);
        return image;
    }

    bool Valid() const {
        return (type & 0x8u) != 0;
    }

    VAddr Address() const {
        return base_address << 8;
    }

    operator bool() const noexcept {
        return base_address != 0;
    }

    CompMapping DstSelect() const {
        return CompMapping{
            .r = CompSwizzle(dst_sel_x),
            .g = CompSwizzle(dst_sel_y),
            .b = CompSwizzle(dst_sel_z),
            .a = CompSwizzle(dst_sel_w),
        };
    }

    CompMapping LoadSwizzle() const {
        const auto dfmt = RawDataFmt();
        return RemapLoadSwizzle(dfmt, DstSelLoad(DstSelect(), NumComponents(dfmt)));
    }

    CompMapping StoreSwizzle(bool is_format_x_op = false) const {
        const auto dfmt = RawDataFmt();
        return RemapStoreSwizzle(dfmt,
                                 DstSelStore(DstSelect(), NumComponents(dfmt), is_format_x_op));
    }

    u32 Pitch() const {
        return Width() + 1;
    }

    [[nodiscard]] u32 NumLayers() const noexcept {
        // Depth is the number of layers for Array images.
        u32 slices = depth + 1;
        const auto image_type = GetType();
        if (image_type == ImageType::Color3D) {
            // Depth is the actual texture depth for 3D images.
            slices = 1;
        } else if (image_type == ImageType::Cube) {
            // Depth is the number of full cubes for Cube images.
            slices *= 6;
        }
        if (pow2pad) {
            slices = std::bit_ceil(slices);
        }
        return slices;
    }

    u32 NumLevels() const {
        if (GetType() == ImageType::Color2DMsaa || GetType() == ImageType::Color2DMsaaArray) {
            return 1;
        }
        // Guests may declare more levels than the extent's full mip chain has (the extra ones
        // would be 1x1), which Vulkan does not allow and makes uploads run past the image.
        const u32 mip_width = Width() + 1;
        const u32 mip_height = height + 1;
        const u32 mip_depth = GetType() == ImageType::Color3D ? depth + 1 : 1;
        const u32 max_levels = std::bit_width(std::max(std::max(mip_width, mip_height), mip_depth));
        return std::min<u32>(last_level + 1, max_levels);
    }

    // The levels of the whole texture, when the T# is of its first ones.
    u32 NumResourceLevels() const {
        const u32 levels = NumLevels();
        if (GetType() == ImageType::Color2DMsaa || GetType() == ImageType::Color2DMsaaArray) {
            return levels;
        }
        const u32 mip_depth = GetType() == ImageType::Color3D ? depth + 1 : 1;
        const u32 max_levels =
            std::bit_width(std::max(std::max(Width() + 1, u32(height) + 1), mip_depth));
        return std::max(levels, std::min<u32>(max_mip + 1, max_levels));
    }

    u32 NumSamples() const {
        if (GetType() == ImageType::Color2DMsaa || GetType() == ImageType::Color2DMsaaArray) {
            return 1u << last_level;
        }
        return 1;
    }

    ImageType GetType() const noexcept {
        return static_cast<ImageType>(type);
    }

    DataFormat RawDataFmt() const noexcept {
        return Gfx10Format(static_cast<u32>(format)).data_format;
    }

    NumberFormat RawNumberFmt() const noexcept {
        return Gfx10Format(static_cast<u32>(format)).num_format;
    }

    DataFormat GetDataFmt() const noexcept {
        return RemapDataFormat(RawDataFmt());
    }

    NumberFormat GetNumberFmt() const noexcept {
        return RemapNumberFormat(RawNumberFmt(), RawDataFmt());
    }

    NumberConversion GetNumberConversion() const noexcept {
        return MapNumberConversion(RawNumberFmt(), RawDataFmt());
    }

    // gfx10's swizzle mode 0 is linear.
    bool IsTiled() const {
        return tiling_index != 0;
    }

    ImageType GetBaseType() const noexcept {
        const auto base_type = GetType();
        if (base_type == ImageType::Color1DArray) {
            return ImageType::Color1D;
        }
        if (base_type == ImageType::Color2DArray || base_type == ImageType::Color2DMsaa ||
            base_type == ImageType::Color2DMsaaArray || base_type == ImageType::Cube) {
            return ImageType::Color2D;
        }
        return base_type;
    }

    ImageType GetViewType(const bool is_array) const noexcept {
        const auto base_type = GetType();
        if (base_type == ImageType::Color1DArray && !is_array) {
            return ImageType::Color1D;
        }
        if (base_type == ImageType::Color2DArray && !is_array) {
            return ImageType::Color2D;
        }
        if (base_type == ImageType::Color2DMsaaArray && !is_array) {
            return ImageType::Color2DMsaa;
        }
        return base_type;
    }

    [[nodiscard]] u32 NumViewLevels(const bool is_array) const noexcept {
        switch (GetViewType(is_array)) {
        case ImageType::Color2DMsaa:
        case ImageType::Color2DMsaaArray:
            return 1;
        default:
            // Constrain to actual number of available levels.
            const auto max_level = std::min<u32>(last_level + 1, NumLevels());
            return max_level > base_level ? max_level - base_level : 1;
        }
    }

    [[nodiscard]] u32 NumViewLayers(const bool is_array) const noexcept {
        switch (GetViewType(is_array)) {
        case ImageType::Color1D:
        case ImageType::Color2D:
        case ImageType::Color2DMsaa:
        case ImageType::Color3D:
            return 1;
        default:
            // Constrain to actual number of available layers.
            const auto max_array = std::min<u32>(LastArray() + 1, NumLayers());
            return max_array > base_array ? max_array - base_array : 1;
        }
    }
};
static_assert(sizeof(Image) == 32); // 256bits

enum class ClampMode : u64 {
    Wrap = 0,
    Mirror = 1,
    ClampLastTexel = 2,
    MirrorOnceLastTexel = 3,
    ClampHalfBorder = 4,
    MirrorOnceHalfBorder = 5,
    ClampBorder = 6,
    MirrorOnceBorder = 7,
};

enum class AnisoRatio : u64 {
    One,
    Two,
    Four,
    Eight,
    Sixteen,
};

enum class DepthCompare : u64 {
    Never = 0,
    Less = 1,
    Equal = 2,
    LessEqual = 3,
    Greater = 4,
    NotEqual = 5,
    GreaterEqual = 6,
    Always = 7,
};

enum class FilterMode : u64 {
    Blend = 0,
    Min = 1,
    Max = 2,
};

enum class Filter : u64 {
    Point = 0,
    Bilinear = 1,
    AnisoPoint = 2,
    AnisoLinear = 3,
};

constexpr bool IsAnisoFilter(const Filter filter) {
    return filter == Filter::AnisoPoint || filter == Filter::AnisoLinear;
}

enum class MipFilter : u64 {
    None = 0,
    Point = 1,
    Linear = 2,
};

enum class BorderColor : u64 {
    TransparentBlack = 0,
    OpaqueBlack = 1,
    White = 2,
    Custom = 3,
};

// Table 8.12 Sampler Resource Definition
struct Sampler {
    union {
        u64 raw0;
        BitField<0, 3, ClampMode> clamp_x;
        BitField<3, 3, ClampMode> clamp_y;
        BitField<6, 3, ClampMode> clamp_z;
        BitField<9, 3, AnisoRatio> max_aniso;
        BitField<12, 3, DepthCompare> depth_compare_func;
        BitField<15, 1, u64> force_unnormalized;
        BitField<16, 3, u64> aniso_threshold;
        BitField<19, 1, u64> mc_coord_trunc;
        BitField<20, 1, u64> force_degamma;
        BitField<21, 6, u64> aniso_bias;
        BitField<27, 1, u64> trunc_coord;
        BitField<28, 1, u64> disable_cube_wrap;
        BitField<29, 2, FilterMode> filter_mode;
        BitField<32, 12, u64> min_lod;
        BitField<44, 12, u64> max_lod;
        BitField<56, 4, u64> perf_mip;
        BitField<60, 4, u64> perf_z;
    };
    union {
        u64 raw1;
        BitField<0, 14, u64> lod_bias;
        BitField<14, 6, u64> lod_bias_sec;
        BitField<20, 2, Filter> xy_mag_filter;
        BitField<22, 2, Filter> xy_min_filter;
        BitField<24, 2, u64> z_filter;
        BitField<26, 2, MipFilter> mip_filter;
        BitField<28, 1, u64> mip_point_preclamp;
        BitField<29, 1, u64> disable_lsb_ceil;
        BitField<30, 2, u64> unused0;
        BitField<32, 12, u64> border_color_ptr;
        BitField<42, 18, u64> unused1;
        BitField<62, 2, BorderColor> border_color_type;
    };

    operator bool() const noexcept {
        return raw0 != 0 || raw1 != 0;
    }

    bool Valid() const {
        // Between the border color's pointer and type, gfx10 has nothing.
        constexpr u64 RESERVED = 0x3FFFFULL << 44;
        return max_aniso.Value() <= AnisoRatio::Sixteen && filter_mode.Value() <= FilterMode::Max &&
               mip_filter.Value() <= MipFilter::Linear && (raw1 & RESERVED) == 0;
    }

    bool operator==(const Sampler& other) const noexcept {
        return std::memcmp(this, &other, sizeof(Sampler)) == 0;
    }

    float LodBias() const noexcept {
        return static_cast<float>(static_cast<s16>((lod_bias.Value() ^ 0x2000u) - 0x2000u)) /
               256.0f;
    }

    float MinLod() const noexcept {
        return static_cast<float>(min_lod.Value()) / 256.0f;
    }

    float MaxLod() const noexcept {
        return static_cast<float>(max_lod.Value()) / 256.0f;
    }

    float MaxAniso() const {
        switch (max_aniso.Value()) {
        case AnisoRatio::One:
            return 1.0f;
        case AnisoRatio::Two:
            return 2.0f;
        case AnisoRatio::Four:
            return 4.0f;
        case AnisoRatio::Eight:
            return 8.0f;
        case AnisoRatio::Sixteen:
            return 16.0f;
        default:
            UNREACHABLE();
        }
    }
};

} // namespace AmdGpu

template <>
struct fmt::formatter<AmdGpu::ImageType> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.begin();
    }
    auto format(AmdGpu::ImageType type, format_context& ctx) const {
        return fmt::format_to(ctx.out(), "{}", AmdGpu::NameOf(type));
    }
};
