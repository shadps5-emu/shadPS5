// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  The PS5 kernel's (13.60) address randomization, off unless asked for: where a
//               process's images go, its heaps' default addresses and its stack's top.

#pragma once

#include <random>

#include "common/types.h"
#include "core/kernel/address_space.h"

namespace Core {

// The top of the main thread's stack, when addresses aren't randomized.
constexpr VAddr DEFAULT_USER_STACK_TOP = 0x7EEFFC000ULL;

/// A process's address randomization. One seed gives the same addresses each time, if the game
/// loads the same modules in the same order. The PS5 hashes a seed of the system's and a counter
/// for its numbers; these come from a generator instead.
class Aslr {
public:
    /// For the next process: before anything of it is mapped. Off gives every default address.
    void SetUp(bool enabled, u32 seed) {
        m_enabled = enabled;
        m_random.seed(seed);
        m_heap_start = HEAP_AREA.start + NextOffset();
        m_system_heap_start = SYSTEM_HEAP_AREA.start + NextOffset();
        m_stack_top = DEFAULT_USER_STACK_TOP + NextOffset();
    }

    [[nodiscard]] bool IsEnabled() const {
        return m_enabled;
    }
    /// Where a mapping with no address of its own is looked for from.
    [[nodiscard]] VAddr HeapStart() const {
        return m_heap_start;
    }
    /// The same for the system's, which ask for SYSTEM_HEAP_AREA.start.
    [[nodiscard]] VAddr SystemHeapStart() const {
        return m_system_heap_start;
    }
    [[nodiscard]] VAddr StackTop() const {
        return m_stack_top;
    }

    /// A page of the area that `size` bytes fit after, or the area's start when it's off.
    VAddr PickAddress(GuestArea area, u64 size) {
        if (!m_enabled || size >= area.end - area.start) {
            return area.start;
        }
        const u64 pages = (area.end - area.start - size) / PageSize;
        return area.start + (pages != 0 ? m_random() % pages : 0) * PageSize;
    }

private:
    static constexpr u64 PageSize = 0x4000;

    // A page below 16 MiB.
    u64 NextOffset() {
        return m_enabled ? m_random() & 0xFFC000 : 0;
    }

    bool m_enabled{};
    std::mt19937 m_random;
    VAddr m_heap_start{HEAP_AREA.start};
    VAddr m_system_heap_start{SYSTEM_HEAP_AREA.start};
    VAddr m_stack_top{DEFAULT_USER_STACK_TOP};
};

} // namespace Core
