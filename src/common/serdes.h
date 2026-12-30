// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  An archive of bytes, for the shader cache, with the names shadPS4's serdes.h has.
//               Reading past its end fails instead of stopping the emulator.

#pragma once

#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/types.h"

namespace Serialization {

struct Archive {
    Archive() = default;
    explicit Archive(std::vector<u8>&& data_) : data{std::move(data_)} {}

    // Any object's bytes, for those that can be copied so whatever their type says.
    void WriteBytes(const void* src, size_t size) {
        const auto* bytes = static_cast<const u8*>(src);
        data.insert(data.end(), bytes, bytes + size);
    }
    // Once a read fails, so do all that follow it, and what they read is left as it is.
    bool ReadBytes(void* dst, size_t size) {
        if (failed || size > data.size() - offset) {
            failed = true;
            return false;
        }
        std::memcpy(dst, data.data() + offset, size);
        offset += size;
        return true;
    }

    template <typename T>
    void Write(const T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        WriteBytes(&value, sizeof(T));
    }
    template <typename T>
    bool Read(T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        return ReadBytes(&value, sizeof(T));
    }

    // A container of such values that has them next to each other.
    template <typename T>
    void WriteList(const T& list) {
        static_assert(std::is_trivially_copyable_v<typename T::value_type>);
        Write(static_cast<u32>(list.size()));
        WriteBytes(list.data(), list.size() * sizeof(typename T::value_type));
    }
    template <typename T>
    bool ReadList(T& list) {
        static_assert(std::is_trivially_copyable_v<typename T::value_type>);
        u32 count = 0;
        if (!Read(count) || count > (data.size() - offset) / sizeof(typename T::value_type)) {
            failed = true;
            return false;
        }
        list.resize(count);
        return ReadBytes(list.data(), count * sizeof(typename T::value_type));
    }

    // Whether everything could be read, and nothing is left.
    [[nodiscard]] bool IsDone() const {
        return !failed && offset == data.size();
    }
    [[nodiscard]] std::span<const u8> Data() const {
        return data;
    }

private:
    std::vector<u8> data;
    size_t offset = 0;
    bool failed = false;
};

} // namespace Serialization
