// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include <gtest/gtest.h>

#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"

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

// The results below are those of the PS5's libSceLibcInternal, which ran the same calls.
TEST(LibcInternalTest, Strings) {
    constexpr auto lib = "libSceLibcInternal";
    using Compare = s32(PS5_SYSV_ABI*)(const char*, const char*, size_t);
    const auto ncmp = Imported<Compare>(lib, "aesyjrHVWy4");
    EXPECT_EQ(ncmp("abc", "abd", 2), 0);
    EXPECT_EQ(ncmp("abc", "abd", 3), -1);
    EXPECT_EQ(ncmp("\xe9", "a", 1), 0xe9 - 'a');
    EXPECT_EQ(ncmp("ab", "ab", 64), 0);
    const auto ncasecmp = Imported<Compare>(lib, "pXvbDfchu6k");
    EXPECT_EQ(ncasecmp("Content-Type", "content-TYPE", 64), 0);
    EXPECT_EQ(ncasecmp("a", "Z", 1), -1);
    EXPECT_EQ(ncasecmp("Z", "a", 1), 1);
    EXPECT_EQ(Imported<Compare>(lib, "5TjaJwkLWxE")("ab", "az", 2), 1);

    using Find = const char*(PS5_SYSV_ABI*)(const char*, const char*, size_t);
    const auto strnstr = Imported<Find>(lib, "Xnrfb2-WhVw");
    const char* const text = "a: b\r\n\r\nbody";
    EXPECT_EQ(strnstr(text, "\r\n\r\n", 64), text + 4);
    EXPECT_EQ(strnstr(text, "\r\n\r\n", 7), nullptr);
    EXPECT_EQ(strnstr(text, "", 0), text);
    using FindChar = const char*(PS5_SYSV_ABI*)(const char*, int);
    EXPECT_EQ(Imported<FindChar>(lib, "ob5xAW4ln-0")(text, 'b'), text + 3);
    EXPECT_EQ(Imported<FindChar>(lib, "9yDWMxEFdJU")(text, 'b'), text + 8);

    using Copy = char*(PS5_SYSV_ABI*)(char*, const char*, size_t);
    std::array<char, 8> buffer;
    buffer.fill('#');
    Imported<Copy>(lib, "6sJWiWSRuqk")(buffer.data(), "ab", 4);
    EXPECT_EQ(std::string_view(buffer.data(), 8), std::string_view("ab\0\0####", 8));
    Imported<Copy>(lib, "kHg45qPC6f0")(buffer.data(), "cdef", 2);
    EXPECT_STREQ(buffer.data(), "abcd");
    using CopySize = size_t(PS5_SYSV_ABI*)(char*, const char*, size_t);
    const auto strlcpy = Imported<CopySize>(lib, "SfQIZcqvvms");
    const auto strlcat = Imported<CopySize>(lib, "ByfjUZsWiyg");
    EXPECT_EQ(strlcpy(buffer.data(), "0123456789", 5), 10u);
    EXPECT_STREQ(buffer.data(), "0123");
    EXPECT_EQ(strlcat(buffer.data(), "abcdef", 8), 10u);
    EXPECT_STREQ(buffer.data(), "0123abc");
    EXPECT_EQ(strlcat(buffer.data(), "x", 2), 3u);
    EXPECT_EQ(Imported<size_t(PS5_SYSV_ABI*)(const char*, size_t)>(lib, "5jNubw4vlAA")("abc", 2),
              2u);
}

TEST(LibcInternalTest, Strtoll) {
    const auto strtoll = Imported<s64(PS5_SYSV_ABI*)(const char*, const char**, s32)>(
        "libSceLibcInternal", "VOBg+iNwB-4");
    struct Case {
        const char* text;
        s32 base;
        s64 value;
        s64 length;
        s32 error;
    };
    constexpr s64 max = 0x7fffffffffffffff;
    for (const auto& [text, base, value, length, error] : std::vector<Case>{
             {" \t\n42abc", 10, 42, 5, 0},
             {"-0x10", 0, -16, 5, 0},
             {"017", 0, 15, 3, 0},
             {"0b101", 0, 0, 1, 0},
             {"0xg", 16, 0, 0, 0},
             {"+-5", 10, 0, 0, 0},
             {"zZ", 36, 1295, 2, 0},
             {"9223372036854775807", 10, max, 19, 0},
             {"9223372036854775808", 10, max, 19, POSIX_ERANGE},
             {"-9223372036854775808", 10, -max - 1, 20, 0},
             {"-9223372036854775809", 10, -max - 1, 20, POSIX_ERANGE},
             {"5", 37, 0, 0, POSIX_EINVAL},
         }) {
        const char* end = nullptr;
        *Libraries::Kernel::__Error() = 0;
        EXPECT_EQ(strtoll(text, &end, base), value) << text;
        EXPECT_EQ(end - text, length) << text;
        EXPECT_EQ(*Libraries::Kernel::__Error(), error) << text;
    }
}

TEST(LibcInternalTest, Snprintf) {
    const auto snprintf = Imported<s32(PS5_SYSV_ABI*)(char*, u64, const char*, ...)>(
        "libSceLibcInternal", "eLdDw6l0-bU");
    std::array<char, 256> buffer;
    const auto format = [&](const char* spec, auto... args) {
        buffer.fill('#');
        const s32 length = snprintf(buffer.data(), buffer.size(), spec, args...);
        EXPECT_EQ(length, static_cast<s32>(std::strlen(buffer.data()))) << spec;
        return std::string{buffer.data()};
    };
    EXPECT_EQ(format("%s %s HTTP/1.%d\r\n", "GET", "/", 1), "GET / HTTP/1.1\r\n");
    EXPECT_EQ(format("%5d|%-5d|%05d|%+d|%.3d|%hhd|%lld", 42, 42, 42, 42, 42, 300, -1LL),
              "   42|42   |00042|+42|042|44|-1");
    EXPECT_EQ(format("%08x %#X %lx", 255, 255, 0x123456789abcULL), "000000ff 0XFF 123456789abc");
    EXPECT_EQ(format("%-6s|%6.2s|%.*s|%c", "abc", "abc", 1, "xyz", 'c'), "abc   |    ab|x|c");
    EXPECT_EQ(format("%.3s|%5%|%y", static_cast<const char*>(nullptr)), "(null)|    %|%y");
    EXPECT_EQ(format("%.2f %e %g", 2.71828, 12345.678, 1e-10), "2.72 1.234568e+04 1e-10");
    // More than the registers hold, of both kinds.
    EXPECT_EQ(format("%d%d%d%d%d%s%d", 1, 2, 3, 4, 5, "six", 7), "12345six7");
    EXPECT_EQ(format("%g %g %g %g %g %g %g %g %g %d %d %d %d %g", 1., 2., 3., 4., 5., 6., 7., 8.,
                     9., 1, 2, 3, 4, 10.5),
              "1 2 3 4 5 6 7 8 9 1 2 3 4 10.5");

    buffer.fill('#');
    EXPECT_EQ(snprintf(buffer.data(), 3, "%s", "hello"), 5);
    EXPECT_EQ(std::string_view(buffer.data(), 4), std::string_view("he\0#", 4));
    EXPECT_EQ(snprintf(nullptr, 0, "%d", 12345), 5);
}

TEST(LibcInternalTest, CharacterTables) {
    const auto types = Imported<const s16*(PS5_SYSV_ABI*)()>("libSceLibcInternal", "sUP1hBaouOw")();
    const auto lower = Imported<const s16*(PS5_SYSV_ABI*)()>("libSceLibcInternal", "1uJgoVq3bQU")();
    EXPECT_EQ(types[-1], 0);
    EXPECT_EQ(types['\t'], 0x4c0);
    EXPECT_EQ(types['7'], 0x21);
    EXPECT_EQ(types['A'], 0x3);
    EXPECT_EQ(types[0xe9], 0);
    EXPECT_EQ(lower[-1], -1);
    EXPECT_EQ(lower['Q'], 'q');
    EXPECT_EQ(lower[0xc9], 0xc9);
}

TEST(LibcInternalTest, Mspace) {
    constexpr auto lib = "libSceLibcInternal";
    const auto create =
        Imported<void*(PS5_SYSV_ABI*)(const char*, void*, size_t, u32)>(lib, "-hn1tcVHq5Q");
    const auto destroy = Imported<s32(PS5_SYSV_ABI*)(void*)>(lib, "W6SiVSiCDtI");
    const auto allocate = Imported<void*(PS5_SYSV_ABI*)(void*, size_t)>(lib, "OJjm-QOIHlI");
    const auto release = Imported<s32(PS5_SYSV_ABI*)(void*, void*)>(lib, "Vla-Z+eXlxo");
    const auto resize = Imported<void*(PS5_SYSV_ABI*)(void*, void*, size_t)>(lib, "gigoVHZvVPE");
    const auto is_empty = Imported<s32(PS5_SYSV_ABI*)(void*)>(lib, "pzUa7KEoydw");
    const auto usable_size = Imported<size_t(PS5_SYSV_ABI*)(void*)>(lib, "fEoW6BJsPt4");
    const auto stats = Imported<s32(PS5_SYSV_ABI*)(void*, MallocManagedSize*)>(lib, "mfHdJTIvhuo");

    alignas(32) static std::array<u8, 0x10000> memory;
    EXPECT_EQ(create("a", memory.data(), 0x5a0, 0), nullptr);
    EXPECT_EQ(create("a", memory.data() + 4, 0x1000, 0), nullptr);
    EXPECT_EQ(create("a", memory.data(), 0x1004, 0), nullptr);
    EXPECT_EQ(create("a", memory.data(), 0x1000, 0x10), nullptr);
    EXPECT_EQ(create("a", nullptr, 0x10000, 0), nullptr);
    void* mspace = create("a", memory.data(), memory.size(), 0);
    ASSERT_NE(mspace, nullptr);
    EXPECT_EQ(is_empty(mspace), 1);

    auto* block = static_cast<u8*>(allocate(mspace, 100));
    ASSERT_NE(block, nullptr);
    EXPECT_EQ(reinterpret_cast<u64>(block) % 32, 0u);
    EXPECT_GE(block, memory.data());
    EXPECT_LE(block + 100, memory.data() + memory.size());
    EXPECT_EQ(usable_size(block), 100u);
    EXPECT_EQ(is_empty(mspace), 0);
    void* const second = allocate(mspace, 0);
    EXPECT_NE(second, nullptr);
    std::memset(block, 7, 100);
    block = static_cast<u8*>(resize(mspace, block, 5000));
    ASSERT_NE(block, nullptr);
    EXPECT_EQ(block[0], 7);
    EXPECT_EQ(block[99], 7);
    EXPECT_EQ(allocate(mspace, memory.size()), nullptr);

    MallocManagedSize sizes{.size = sizeof(MallocManagedSize), .version = 1};
    EXPECT_EQ(stats(mspace, &sizes), 0);
    EXPECT_EQ(sizes.current_system_size, memory.size());
    EXPECT_GE(sizes.current_inuse_size, 5000u);
    sizes.version = 2;
    EXPECT_EQ(stats(mspace, &sizes), 1);

    // The free blocks join again.
    release(mspace, second);
    release(mspace, block);
    release(mspace, nullptr);
    EXPECT_EQ(is_empty(mspace), 1);
    EXPECT_NE(allocate(mspace, 0xf000), nullptr);
    EXPECT_EQ(destroy(mspace), 0);
    EXPECT_EQ(destroy(mspace), 1);
}

TEST(LibcInternalTest, ExitFunctions) {
    using Function = PS5_SYSV_ABI void (*)(void*);
    const auto atexit =
        Imported<s32(PS5_SYSV_ABI*)(Function, void*, void*)>("libSceLibcInternal", "tsvEmnenz48");
    const auto finalize = Imported<void(PS5_SYSV_ABI*)(void*)>("libSceLibcInternal", "H2e8t5ScQGc");
    static std::string called;
    const Function function = [](void* argument)
                                  PS5_SYSV_ABI { called += *static_cast<const char*>(argument); };
    std::array<char, 3> names{'a', 'b', 'c'};
    std::array<int, 2> modules{};
    EXPECT_EQ(atexit(function, &names[0], &modules[0]), 0);
    EXPECT_EQ(atexit(function, &names[1], &modules[1]), 0);
    EXPECT_EQ(atexit(function, &names[2], &modules[0]), 0);
    finalize(&modules[0]);
    EXPECT_EQ(called, "ca");
    finalize(&modules[0]);
    EXPECT_EQ(called, "ca");
    finalize(nullptr);
    EXPECT_EQ(called, "cab");
}
