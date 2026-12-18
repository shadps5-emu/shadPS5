// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The memory viewer's search; see memory_search.h.

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <functional>

#include "core/devtools/widget/memory_search.h"

namespace Core::Devtools::Widget {

namespace {

constexpr std::uint64_t PageSize = 4096;
// Read at most this much at once.
constexpr std::uint64_t SliceSize = 1ull << 20;

int HexDigit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

bool ParseInteger(const std::string& text, std::uint64_t max, std::uint64_t* out,
                  std::string* error) {
    std::string s;
    for (const char c : text) {
        if (c != ' ' && c != '\'' && c != '_') {
            s += c;
        }
    }
    if (s.empty() || s[0] == '-' || s[0] == '+') {
        *error = "not an unsigned integer";
        return false;
    }
    const bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(s.c_str(), &end, hex ? 16 : 10);
    if (end == s.c_str() || *end != '\0') {
        *error = "not an unsigned integer";
        return false;
    }
    if (errno == ERANGE || value > max) {
        *error = "too large";
        return false;
    }
    *out = value;
    return true;
}

} // namespace

bool MemorySearch::ParsePattern(Kind kind, const std::string& text, std::vector<std::uint8_t>* out,
                                std::string* error) {
    out->clear();
    switch (kind) {
    case Kind::Hex: {
        int high = -1;
        for (const char c : text) {
            if (c == ' ' || c == ',') {
                continue;
            }
            const int digit = HexDigit(c);
            if (digit < 0) {
                *error = std::string("not a hex digit: ") + c;
                return false;
            }
            if (high < 0) {
                high = digit;
            } else {
                out->push_back(static_cast<std::uint8_t>(high << 4 | digit));
                high = -1;
            }
        }
        if (high >= 0) {
            *error = "an odd number of hex digits";
            return false;
        }
        break;
    }
    case Kind::Text:
        out->assign(text.begin(), text.end());
        break;
    case Kind::U32:
    case Kind::U64: {
        const bool wide = kind == Kind::U64;
        std::uint64_t value = 0;
        if (!ParseInteger(text, wide ? UINT64_MAX : UINT32_MAX, &value, error)) {
            return false;
        }
        for (int i = 0; i < (wide ? 8 : 4); i++) {
            out->push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }
        break;
    }
    }
    if (out->empty()) {
        *error = "nothing to find";
        return false;
    }
    return true;
}

void MemorySearch::Start(std::vector<std::uint8_t> new_pattern, std::vector<Range> new_ranges,
                         ReadFunc new_read, std::size_t new_max_hits) {
    pattern = std::move(new_pattern);
    ranges = std::move(new_ranges);
    read = std::move(new_read);
    max_hits = new_max_hits;
    range_index = 0;
    position = ranges.empty() ? 0 : ranges.front().first;
    carry.clear();
    hits.clear();
    searched = 0;
    total = 0;
    for (const auto& [start, end] : ranges) {
        total += end > start ? end - start : 0;
    }
    hit_limit = false;
    cancelled = false;
    running = !pattern.empty() && !ranges.empty() && read;
}

void MemorySearch::Cancel() {
    if (running) {
        running = false;
        cancelled = true;
    }
}

// `data` is the carry followed by newly read bytes, starting at `base`.
void MemorySearch::Scan(std::uint64_t base, const std::uint8_t* data, std::size_t size) {
    const std::boyer_moore_horspool_searcher searcher(pattern.begin(), pattern.end());
    const auto* end = data + size;
    for (auto* at = data;;) {
        const auto found = std::search(at, end, searcher);
        if (found == end) {
            return;
        }
        hits.push_back(base + static_cast<std::uint64_t>(found - data));
        if (hits.size() >= max_hits) {
            hit_limit = true;
            running = false;
            return;
        }
        at = found + 1;
    }
}

bool MemorySearch::Step(std::uint64_t budget) {
    std::uint64_t done = 0;
    while (running && done < budget) {
        if (range_index >= ranges.size()) {
            running = false;
            break;
        }
        const auto [start, end] = ranges[range_index];
        if (position < start) {
            position = start;
        }
        if (position >= end) {
            range_index++;
            carry.clear();
            if (range_index < ranges.size()) {
                position = ranges[range_index].first;
            }
            continue;
        }

        const std::uint64_t want = std::min({end - position, SliceSize, budget - done});
        buffer.resize(carry.size() + want);
        std::copy(carry.begin(), carry.end(), buffer.begin());
        const std::size_t got = read(position, buffer.data() + carry.size(), want);
        const std::uint64_t base = carry.empty() ? position : carry_address;

        if (got != 0) {
            Scan(base, buffer.data(), carry.size() + got);
            // Keep the tail a match may still start in.
            const std::size_t keep = std::min<std::size_t>(pattern.size() - 1, carry.size() + got);
            const std::size_t from = carry.size() + got - keep;
            carry.assign(buffer.begin() + from, buffer.begin() + from + keep);
            carry_address = base + from;
        }
        position += got;
        searched += got;
        done += got;
        if (got < want) {
            // An unreadable page: skip it. A match cannot span it.
            const std::uint64_t next = std::min(end, (position & ~(PageSize - 1)) + PageSize);
            searched += next - position;
            done += next - position;
            position = next;
            carry.clear();
        }
    }
    return running;
}

} // namespace Core::Devtools::Widget
