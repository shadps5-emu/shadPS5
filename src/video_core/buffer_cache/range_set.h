// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's range_set.h: RangeSet, on a map of the ranges' ends by their starts
//               instead of a Boost interval set. Not its RangeMap and SplitRangeMap, which nothing
//               uses.

#pragma once

#include <algorithm>
#include <iterator>
#include <map>

#include "common/types.h"

namespace VideoCore {

// A set of address ranges, the ranges that touch merged. shadPS4's is a Boost interval set; this
// one keeps each range's end by its start in a map.
struct RangeSet {
    explicit RangeSet() = default;
    ~RangeSet() = default;

    void Add(VAddr base_address, size_t size) {
        VAddr start = base_address;
        VAddr end = base_address + size;
        if (start >= end) {
            return;
        }
        // The first range that ends at or after start: it and the ones after it that start at
        // or before end are merged.
        auto it = m_ranges.lower_bound(start);
        if (it != m_ranges.begin() && std::prev(it)->second >= start) {
            --it;
        }
        while (it != m_ranges.end() && it->first <= end) {
            start = std::min(start, it->first);
            end = std::max(end, it->second);
            it = m_ranges.erase(it);
        }
        m_ranges.emplace(start, end);
    }

    void Subtract(VAddr base_address, size_t size) {
        const VAddr start = base_address;
        const VAddr end = base_address + size;
        if (start >= end) {
            return;
        }
        auto it = m_ranges.lower_bound(start);
        if (it != m_ranges.begin() && std::prev(it)->second > start) {
            --it;
        }
        while (it != m_ranges.end() && it->first < end) {
            const VAddr range_start = it->first;
            const VAddr range_end = it->second;
            it = m_ranges.erase(it);
            if (range_start < start) {
                m_ranges.emplace(range_start, start);
            }
            if (range_end > end) {
                m_ranges.emplace(end, range_end);
                break;
            }
        }
    }

    void Clear() {
        m_ranges.clear();
    }

    bool Contains(VAddr base_address, size_t size) const {
        const VAddr end_address = base_address + size;
        auto it = m_ranges.upper_bound(base_address);
        if (it == m_ranges.begin()) {
            return false;
        }
        --it;
        return it->first <= base_address && it->second >= end_address;
    }

    bool Intersects(VAddr base_address, size_t size) const {
        bool intersects = false;
        ForEachInRange(base_address, size, [&](VAddr, VAddr) { intersects = true; });
        return intersects;
    }

    template <typename Func>
    void ForEach(Func&& func) const {
        for (const auto& [start, end] : m_ranges) {
            func(start, end);
        }
    }

    template <typename Func>
    void ForEachInRange(VAddr base_addr, size_t size, Func&& func) const {
        if (m_ranges.empty() || size == 0) {
            return;
        }
        const VAddr start_address = base_addr;
        const VAddr end_address = start_address + size;
        auto it = m_ranges.upper_bound(start_address);
        if (it != m_ranges.begin() && std::prev(it)->second > start_address) {
            --it;
        }
        for (; it != m_ranges.end() && it->first < end_address; ++it) {
            VAddr inter_addr_end = it->second;
            VAddr inter_addr = it->first;
            if (inter_addr_end > end_address) {
                inter_addr_end = end_address;
            }
            if (inter_addr < start_address) {
                inter_addr = start_address;
            }
            func(inter_addr, inter_addr_end);
        }
    }

    template <typename Func>
    void ForEachNotInRange(VAddr base_addr, size_t size, Func&& func) const {
        const VAddr end_addr = base_addr + size;
        ForEachInRange(base_addr, size, [&](VAddr range_addr, VAddr range_end) {
            if (size_t gap_size = range_addr - base_addr; gap_size != 0) {
                func(base_addr, gap_size);
            }
            base_addr = range_end;
        });
        if (base_addr != end_addr) {
            func(base_addr, end_addr - base_addr);
        }
    }

    std::map<VAddr, VAddr> m_ranges;
};

} // namespace VideoCore
