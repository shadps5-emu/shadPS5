// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-29  From shadPS4's memory_patcher.cpp: see memory_patcher.h.

#include <algorithm>
#include <charconv>
#include <cstring>
#include <iterator>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/cpu_patches.h"
#include "core/memory_patcher.h"

namespace Core::MemoryPatcher {

namespace {

// Where the PS4 loads an eboot, which the patches' addresses count from.
constexpr u64 PatchImageBase = 0x400000;
// A jump to a 32-bit offset.
constexpr u64 JumpSize = 5;
constexpr u64 MaxJumpArea = 256;

// Why a patch can't be applied.
struct PatchError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Write {
    VAddr address;
    std::vector<u8> bytes;
};

struct Image {
    VAddr base;
    std::vector<Segment> segments;
};

std::mutex mutex;
std::optional<Image> image;
std::vector<MemoryPatch> pending;

template <typename T>
T ParseNumber(std::string_view text, int base, const char* what) {
    std::string_view digits = text;
    if (base == 16 && (digits.starts_with("0x") || digits.starts_with("0X"))) {
        digits.remove_prefix(2);
    }
    T value{};
    const auto* const end = digits.data() + digits.size();
    const auto [ptr, error] = std::from_chars(digits.data(), end, value, base);
    if (digits.empty() || error != std::errc{} || ptr != end) {
        throw PatchError(fmt::format("its {} \"{}\" isn't a number", what, text));
    }
    return value;
}

std::vector<u8> ParseBytes(std::string_view text) {
    std::string digits;
    std::ranges::copy_if(text, std::back_inserter(digits), [](char c) { return c != ' '; });
    if (digits.empty() || digits.size() % 2 != 0) {
        throw PatchError(fmt::format("its value \"{}\" isn't whole bytes", text));
    }
    std::vector<u8> bytes;
    bytes.reserve(digits.size() / 2);
    for (size_t i = 0; i < digits.size(); i += 2) {
        u8 byte{};
        const auto [ptr, error] =
            std::from_chars(digits.data() + i, digits.data() + i + 2, byte, 16);
        if (error != std::errc{} || ptr != digits.data() + i + 2) {
            throw PatchError(fmt::format("its value \"{}\" isn't hexadecimal", text));
        }
        bytes.push_back(byte);
    }
    return bytes;
}

// -1 for any byte.
std::vector<s16> ParsePattern(std::string_view text) {
    std::vector<s16> pattern;
    for (size_t at = text.find_first_not_of(' '); at != std::string_view::npos;
         at = text.find_first_not_of(' ', at)) {
        const auto word = text.substr(at, text.find(' ', at) - at);
        at += word.size();
        if (word == "?" || word == "??") {
            pattern.push_back(-1);
        } else {
            pattern.push_back(ParseNumber<u8>(word, 16, "pattern's byte"));
        }
    }
    if (std::ranges::all_of(pattern, [](s16 byte) { return byte < 0; })) {
        throw PatchError("it has an empty pattern");
    }
    return pattern;
}

// The first place in the eboot that has the pattern.
VAddr FindPattern(std::string_view text) {
    const auto pattern = ParsePattern(text);
    // Its first byte that isn't any.
    const size_t first =
        std::ranges::find_if(pattern, [](s16 byte) { return byte >= 0; }) - pattern.begin();
    for (const auto& segment : image->segments) {
        if (segment.file_size < pattern.size()) {
            continue;
        }
        const u8* const data = reinterpret_cast<const u8*>(segment.address);
        const u8* at = data + first;
        const u8* const end = data + segment.file_size - pattern.size() + first + 1;
        while (at < end && (at = static_cast<const u8*>(
                                std::memchr(at, pattern[first], end - at))) != nullptr) {
            const u8* const start = at - first;
            if (std::equal(pattern.begin(), pattern.end(), start,
                           [](s16 byte, u8 in_memory) { return byte < 0 || byte == in_memory; })) {
                return reinterpret_cast<VAddr>(start);
            }
            ++at;
        }
    }
    throw PatchError(fmt::format("nothing in the eboot matches \"{}\"", text));
}

// The segment that all of it is in.
const Segment& FindSegment(VAddr address, u64 size) {
    for (const auto& segment : image->segments) {
        if (address >= segment.address && address - segment.address < segment.size &&
            size <= segment.size - (address - segment.address)) {
            return segment;
        }
    }
    throw PatchError(fmt::format("{} bytes at {:#x} aren't in the eboot, which is at {:#x}", size,
                                 address, image->base));
}

std::vector<u8> Jump(VAddr from, VAddr to) {
    std::vector<u8> jump(JumpSize);
    jump[0] = 0xE9;
    const auto offset = static_cast<s64>(to - (from + JumpSize));
    if (offset != static_cast<s32>(offset)) {
        throw PatchError("its two patterns are too far from each other for a jump");
    }
    const auto offset32 = static_cast<s32>(offset);
    std::memcpy(jump.data() + 1, &offset32, sizeof(offset32));
    return jump;
}

// What a patch writes, in order.
std::vector<Write> Plan(const MemoryPatch& patch) {
    auto bytes = ParseBytes(patch.value);
    if (patch.little_endian) {
        std::ranges::reverse(bytes);
    }

    switch (patch.mask) {
    case MemoryPatch::Mask::None: {
        u64 offset = ParseNumber<u64>(patch.address, 16, "address");
        if (!patch.is_offset) {
            // Below it, it's in no segment.
            offset -= PatchImageBase;
        }
        return {{image->base + offset, std::move(bytes)}};
    }
    case MemoryPatch::Mask::Pattern:
        return {{FindPattern(patch.address) + patch.mask_offset, std::move(bytes)}};
    case MemoryPatch::Mask::PatternJump: {
        const u64 size = ParseNumber<u32>(patch.size, 10, "size");
        if (size < JumpSize || size > MaxJumpArea) {
            throw PatchError(fmt::format("its jump replaces {} bytes, not {} to {}", size, JumpSize,
                                         MaxJumpArea));
        }
        const VAddr from = FindPattern(patch.address) + patch.mask_offset;
        const VAddr to = FindPattern(patch.target);
        const u64 to_size = bytes.size() + JumpSize;
        if (!FindSegment(from, size).is_executable || !FindSegment(to, to_size).is_executable) {
            throw PatchError("one of its patterns isn't in the code");
        }
        if (from < to + to_size && to < from + size) {
            throw PatchError("its two patterns are in the same place");
        }
        auto jump = Jump(from, to);
        jump.resize(size, 0x90);
        const auto jump_back = Jump(to + bytes.size(), from + size);
        bytes.insert(bytes.end(), jump_back.begin(), jump_back.end());
        // The jump last, once there's something to jump to.
        return {{to, std::move(bytes)}, {from, std::move(jump)}};
    }
    }
    throw PatchError("its kind is unknown");
}

// is_loading: nothing runs yet, and the code and the RELRO are still writable.
void Apply(const MemoryPatch& patch, bool is_loading) {
    try {
        const auto writes = Plan(patch);
        for (const auto& [address, bytes] : writes) {
            FindSegment(address, bytes.size());
        }
        for (const auto& [address, bytes] : writes) {
            const auto& segment = FindSegment(address, bytes.size());
            auto* const memory = reinterpret_cast<u8*>(address);
            const bool is_writable =
                segment.is_executable || segment.is_relro ? is_loading : segment.is_writable;
            if (is_writable) {
                std::memcpy(memory, bytes.data(), bytes.size());
            } else if (!(segment.is_executable ? WriteCode(memory, bytes)
                                               : WriteReadOnly(memory, bytes))) {
                throw PatchError(fmt::format("can't write to {:#x}", address));
            }
            LOG_INFO(Loader, "Applied patch \"{}\": {} bytes at {:#x}, the eboot's {:#x}",
                     patch.name, bytes.size(), address, address - image->base);
        }
    } catch (const PatchError& error) {
        LOG_ERROR(Loader, "Patch \"{}\" isn't applied: {}", patch.name, error.what());
    }
}

} // namespace

void Add(MemoryPatch patch) {
    std::scoped_lock lock{mutex};
    if (image) {
        Apply(patch, false);
    } else {
        pending.push_back(std::move(patch));
    }
}

void SetMainImage(VAddr image_base, std::span<const Segment> segments) {
    std::scoped_lock lock{mutex};
    image = Image{image_base, {segments.begin(), segments.end()}};
    for (const auto& patch : std::exchange(pending, {})) {
        Apply(patch, true);
    }
}

void ForgetImage(VAddr image_base) {
    std::scoped_lock lock{mutex};
    if (image && image->base == image_base) {
        image.reset();
    }
}

} // namespace Core::MemoryPatcher
