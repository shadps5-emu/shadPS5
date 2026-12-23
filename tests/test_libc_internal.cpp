// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstring>
#include <string_view>
#include <gtest/gtest.h>

#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

using namespace Libraries::LibcInternal;

namespace {

// The function with this NID, as the module gives it to those that import it.
template <typename F>
F Imported(std::string_view library, std::string_view nid) {
    Libraries::HleModuleRegistry modules;
    Libraries::InitHLELibs(modules);
    const auto* module = modules.FindModule("libSceLibcInternal.sprx");
    EXPECT_NE(module, nullptr);
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == library && entry.nid == nid) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in " << library;
    return nullptr;
}

using HeapGetTraceInfoFn = void(PS5_SYSV_ABI*)(HeapTraceInfo*);
using CopyFn = void*(PS5_SYSV_ABI*)(void*, const void*, size_t);
using SetFn = void*(PS5_SYSV_ABI*)(void*, int, size_t);
using StrlenFn = size_t(PS5_SYSV_ABI*)(const char*);

} // namespace

// libc.prx writes through the tables it gets: they're the emulator's, the same each time.
TEST(LibcInternalTest, HeapTraceInfoGivesTables) {
    const auto get = Imported<HeapGetTraceInfoFn>("libSceLibcInternalExt", "NWtTN10cJzE");
    ASSERT_NE(get, nullptr);
    HeapTraceInfo info{};
    info.size = sizeof(HeapTraceInfo);
    get(&info);
    ASSERT_NE(info.mspace_atomic_id_mask, nullptr);
    ASSERT_NE(info.mstate_table, nullptr);
    *info.mspace_atomic_id_mask = 0x5;
    info.mstate_table[0] = 0x1234;
    info.mstate_table[MstateTableSize - 1] = 0x5678;

    HeapTraceInfo again{};
    again.size = sizeof(HeapTraceInfo);
    get(&again);
    EXPECT_EQ(again.mspace_atomic_id_mask, info.mspace_atomic_id_mask);
    EXPECT_EQ(again.mstate_table, info.mstate_table);
    EXPECT_EQ(again.mstate_table[0], 0x1234u);

    // A game's release clears them.
    Reset();
    EXPECT_EQ(*info.mspace_atomic_id_mask, 0u);
    EXPECT_EQ(info.mstate_table[0], 0u);
    EXPECT_EQ(info.mstate_table[MstateTableSize - 1], 0u);
}

// As the sprx does: the size isn't read, the fields before the flag stay, tracing is off.
TEST(LibcInternalTest, HeapTraceInfoIgnoresTheSize) {
    HeapTraceInfo info{};
    info.unknown1 = 0xabcd;
    info.trace_enabled = 7;
    sceLibcHeapGetTraceInfo(&info);
    EXPECT_EQ(info.size, 0u);
    EXPECT_EQ(info.unknown1, 0xabcdu);
    EXPECT_EQ(info.trace_enabled, 0u);
    EXPECT_NE(info.mspace_atomic_id_mask, nullptr);
    EXPECT_NE(info.mstate_table, nullptr);
    sceLibcHeapGetTraceInfo(nullptr);
}

TEST(LibcInternalTest, MemoryAndStrings) {
    const auto copy = Imported<CopyFn>("libSceLibcInternal", "Q3VBxCXhUHs");
    const auto move = Imported<CopyFn>("libSceLibcInternal", "+P6FRGH4LfA");
    const auto set = Imported<SetFn>("libSceLibcInternal", "8zTFvBIAIN8");
    const auto length = Imported<StrlenFn>("libSceLibcInternal", "j4ViWNHEgww");
    ASSERT_TRUE(copy && move && set && length);

    // Each returns where it wrote, and writes nothing past the size.
    std::array<char, 8> buf{};
    EXPECT_EQ(set(buf.data(), 0x178, 7), buf.data());
    EXPECT_EQ(std::string_view(buf.data(), 8), std::string_view("xxxxxxx\0", 8));
    EXPECT_EQ(copy(buf.data(), "abcdef", 6), buf.data());
    EXPECT_STREQ(buf.data(), "abcdefx");
    // The ranges overlap.
    EXPECT_EQ(move(buf.data() + 1, buf.data(), 6), buf.data() + 1);
    EXPECT_STREQ(buf.data(), "aabcdef");
    EXPECT_EQ(length(buf.data()), 7u);
    EXPECT_EQ(length(""), 0u);
}
