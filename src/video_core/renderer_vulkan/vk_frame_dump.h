// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// DEBUG ONLY, not to be merged. F9 writes one frame to user/frame_dump: passes.txt, with each
// pass's shaders, targets, their lowest, highest and mean values and small buffers, and a picture
// of each target.

#pragma once

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <vector>
#include <fmt/format.h>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::FrameDump {

inline std::atomic<bool> requested{};
inline std::atomic<u64> flips{};

inline float Half(u16 value) {
    const u32 sign = (value & 0x8000u) << 16;
    const u32 exponent = (value >> 10) & 31;
    const u32 mantissa = value & 1023;
    if (exponent == 0) {
        const float f = static_cast<float>(mantissa) / 16777216.0f;
        return sign ? -f : f;
    }
    const u32 bits =
        sign | (exponent == 31 ? 0x7F800000u : (exponent + 112) << 23) | (mantissa << 13);
    return std::bit_cast<float>(bits);
}

inline float SmallFloat(u32 value, u32 mantissa_bits) {
    const u32 exponent = value >> mantissa_bits;
    const u32 mantissa = value & ((1u << mantissa_bits) - 1);
    return Half(static_cast<u16>((exponent << 10) | (mantissa << (10 - mantissa_bits))));
}

// How many channels a texel has, or none for a format that isn't read.
inline u32 Decode(vk::Format format, const u8* p, std::array<float, 4>& out) {
    const auto get = [&]<typename T>(u32 i, T) {
        T value;
        std::memcpy(&value, p + i * sizeof(T), sizeof(T));
        return value;
    };
    const auto floats = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) {
            out[i] = get(i, 0.0f);
        }
        return n;
    };
    const auto halves = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) {
            out[i] = Half(get(i, u16{}));
        }
        return n;
    };
    const auto unorm8 = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) {
            out[i] = p[i] / 255.0f;
        }
        return n;
    };
    const auto unorm16 = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) {
            out[i] = get(i, u16{}) / 65535.0f;
        }
        return n;
    };
    const auto uint32 = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) {
            out[i] = static_cast<float>(get(i, u32{}));
        }
        return n;
    };
    switch (format) {
    case vk::Format::eR32G32B32A32Sfloat:
        return floats(4);
    case vk::Format::eR32G32Sfloat:
        return floats(2);
    case vk::Format::eR32Sfloat:
    case vk::Format::eD32Sfloat:
    case vk::Format::eD32SfloatS8Uint:
        return floats(1);
    case vk::Format::eR16G16B16A16Sfloat:
        return halves(4);
    case vk::Format::eR16G16Sfloat:
        return halves(2);
    case vk::Format::eR16Sfloat:
        return halves(1);
    case vk::Format::eR16G16B16A16Unorm:
        return unorm16(4);
    case vk::Format::eR16G16Unorm:
        return unorm16(2);
    case vk::Format::eR16Unorm:
    case vk::Format::eD16Unorm:
        return unorm16(1);
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        return unorm8(4);
    case vk::Format::eR8G8Unorm:
        return unorm8(2);
    case vk::Format::eR8Unorm:
    case vk::Format::eR8Uint:
        return unorm8(1);
    case vk::Format::eR32Uint:
    case vk::Format::eR32Sint:
        return uint32(1);
    case vk::Format::eR32G32Uint:
        return uint32(2);
    case vk::Format::eR32G32B32A32Uint:
        return uint32(4);
    case vk::Format::eB10G11R11UfloatPack32: {
        const u32 v = get(0, u32{});
        out = {SmallFloat(v & 0x7FF, 6), SmallFloat((v >> 11) & 0x7FF, 6), SmallFloat(v >> 22, 5),
               1};
        return 3;
    }
    case vk::Format::eA2B10G10R10UnormPack32:
    case vk::Format::eA2R10G10B10UnormPack32: {
        const u32 v = get(0, u32{});
        out = {(v & 1023) / 1023.0f, ((v >> 10) & 1023) / 1023.0f, ((v >> 20) & 1023) / 1023.0f,
               (v >> 30) / 3.0f};
        return 4;
    }
    default:
        return 0;
    }
}

// An image's texels, packed, its layers or slices one after another.
struct Texels {
    vk::Format format;
    u32 width;
    u32 height;
    u32 layers;
    u32 texel_size;
    std::span<const u8> data;
};

// Writes a picture, up to 8 layers side by side, and returns the values' line.
inline std::string Describe(const Texels& image, const std::filesystem::path& path) {
    std::array<float, 4> low, high, texel{};
    low.fill(std::numeric_limits<float>::infinity());
    high.fill(-std::numeric_limits<float>::infinity());
    std::array<double, 4> sum{};
    u64 bad = 0, count = 0;
    u32 channels = 0;
    const u32 step = std::max(1u, (std::max(image.width, image.height) + 639) / 640);
    const u32 w = std::max(1u, image.width / step), h = std::max(1u, image.height / step);
    const u32 shown = std::min(image.layers, 8u);
    std::vector<u8> pixels(size_t{w} * shown * h * 3);
    for (u32 layer = 0; layer < image.layers; ++layer) {
        for (u32 y = 0; y < image.height; ++y) {
            for (u32 x = 0; x < image.width; ++x) {
                const size_t at = (size_t{layer} * image.height + y) * image.width + x;
                channels = Decode(image.format, image.data.data() + at * image.texel_size, texel);
                if (channels == 0) {
                    return "  a format that isn't read";
                }
                bool is_bad = false;
                for (u32 c = 0; c < channels; ++c) {
                    if (!std::isfinite(texel[c])) {
                        is_bad = true;
                        continue;
                    }
                    low[c] = std::min(low[c], texel[c]);
                    high[c] = std::max(high[c], texel[c]);
                    sum[c] += texel[c];
                }
                bad += is_bad;
                ++count;
                if (layer < shown && x % step == 0 && y % step == 0 && x / step < w &&
                    y / step < h) {
                    u8* pixel = &pixels[(size_t{y / step} * w * shown + layer * w + x / step) * 3];
                    for (u32 c = 0; c < 3; ++c) {
                        const float v = std::max(texel[channels == 1 ? 0 : c], 0.0f);
                        const float shown_value = c >= channels && channels != 1 ? 0.0f
                                                  : v > 1.0f                     ? 1.0f
                                                                                 : v;
                        pixel[c] = is_bad ? (c == 1 ? 0 : 255)
                                          : static_cast<u8>(std::sqrt(shown_value) * 255.0f);
                    }
                }
            }
        }
    }
    std::ofstream file{path, std::ios::binary};
    file << "P6\n" << w * shown << " " << h << "\n255\n";
    file.write(reinterpret_cast<const char*>(pixels.data()),
               static_cast<std::streamsize>(pixels.size()));
    std::string line;
    for (u32 c = 0; c < channels; ++c) {
        line += fmt::format("  {}: {:.5g}..{:.5g} mean {:.5g}", "rgba"[c], low[c], high[c],
                            sum[c] / static_cast<double>(std::max<u64>(count, 1)));
    }
    if (bad != 0) {
        line += fmt::format("  NOT FINITE: {} of {}", bad, count);
    }
    return line;
}

} // namespace Vulkan::FrameDump
