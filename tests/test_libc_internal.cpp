// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <memory>

#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"
#include "core/loader/symbols_resolver.h"

using namespace Libraries::LibcInternal;

namespace {

using HeapGetTraceInfoFn = void(PS5_SYSV_ABI*)(HeapTraceInfo*);

// sceLibcHeapGetTraceInfo, as libc.prx imports it.
HeapGetTraceInfoFn Imported() {
    Core::Loader::SymbolsResolver sym;
    RegisterLib(&sym);
    Core::Loader::SymbolResolver wanted{};
    wanted.name = "NWtTN10cJzE";
    wanted.library = "libSceLibcInternalExt";
    wanted.module = "libSceLibcInternal";
    wanted.library_version = 1;
    const auto* record = sym.FindSymbol(wanted);
    EXPECT_NE(record, nullptr);
    return record ? reinterpret_cast<HeapGetTraceInfoFn>(record->virtual_address) : nullptr;
}

} // namespace

// libc.prx writes through the tables it gets: they're the emulator's, the same each time.
TEST(LibcInternalTest, HeapTraceInfoGivesTables) {
    const auto get = Imported();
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
