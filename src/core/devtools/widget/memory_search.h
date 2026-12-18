// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The memory viewer's search. It reads with the function it's given, the memory
//               manager's in the viewer.

// Finds a byte pattern in guest memory a slice at a time, so the window stays responsive: each
// Step() reads up to a budget of bytes, skipping pages that aren't readable, and finds matches
// that cross page and slice boundaries.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Core::Devtools::Widget {

class MemorySearch {
public:
    enum class Kind { Hex, Text, U32, U64 };

    // A [start, end) range of guest addresses.
    using Range = std::pair<std::uint64_t, std::uint64_t>;

    // Copies up to size bytes at address to dst, stopping at the first byte that can't be read;
    // returns how many.
    using ReadFunc = std::function<std::size_t(std::uint64_t address, void* dst, std::size_t size)>;

    static constexpr std::size_t DefaultMaxHits = 1000;
    static constexpr std::uint64_t DefaultBudget = 32ull << 20;

    // `text` as `kind`: hex bytes ("48 8b 05", spaces optional), text (its
    // bytes, no terminator), or a u32 / u64 in decimal or 0x hex, little
    // endian. False, with a reason, when it is not one.
    static bool ParsePattern(Kind kind, const std::string& text, std::vector<std::uint8_t>* out,
                             std::string* error);

    // Starts a search over `ranges`, in order, read with `read`, dropping any earlier one.
    void Start(std::vector<std::uint8_t> pattern, std::vector<Range> ranges, ReadFunc read,
               std::size_t max_hits = DefaultMaxHits);
    // Searches up to `budget` more bytes. False once finished.
    bool Step(std::uint64_t budget = DefaultBudget);
    void Cancel();

    [[nodiscard]] bool Running() const {
        return running;
    }
    [[nodiscard]] const std::vector<std::uint64_t>& Hits() const {
        return hits;
    }
    [[nodiscard]] std::size_t PatternSize() const {
        return pattern.size();
    }
    // Bytes searched (or skipped as unreadable) so far, and in all.
    [[nodiscard]] std::uint64_t Searched() const {
        return searched;
    }
    [[nodiscard]] std::uint64_t Total() const {
        return total;
    }
    // Stopped at max_hits; there may be more.
    [[nodiscard]] bool HitLimit() const {
        return hit_limit;
    }
    [[nodiscard]] bool Cancelled() const {
        return cancelled;
    }

private:
    void Scan(std::uint64_t base, const std::uint8_t* data, std::size_t size);

    std::vector<std::uint8_t> pattern;
    std::vector<Range> ranges;
    ReadFunc read;
    std::size_t max_hits = DefaultMaxHits;
    std::size_t range_index = 0;
    std::uint64_t position = 0;
    // The last PatternSize()-1 bytes read, which a match may start in, and
    // where they are.
    std::vector<std::uint8_t> carry;
    std::uint64_t carry_address = 0;
    std::vector<std::uint8_t> buffer;
    std::vector<std::uint64_t> hits;
    std::uint64_t searched = 0;
    std::uint64_t total = 0;
    bool running = false;
    bool hit_limit = false;
    bool cancelled = false;
};

} // namespace Core::Devtools::Widget
