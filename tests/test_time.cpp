// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <xbyak/xbyak.h>
#include <xbyak/xbyak_util.h>

#include "core/cpu_patches.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/time.h"

using namespace Libraries::Kernel;

namespace {

// Times away from daylight saving changes: winter, summer and 1971. Windows has no local time
// before 1970.
constexpr s64 TIMES[] = {1700000000, 1690000000, 86400 * 400};

std::tm Utc(s64 time) {
    const auto t = static_cast<std::time_t>(time);
    std::tm tm{};
#ifdef _WIN64
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    return tm;
}

std::tm Local(s64 time) {
    const auto t = static_cast<std::time_t>(time);
    std::tm tm{};
#ifdef _WIN64
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

// The local time read as if it were UTC is the host's local time.
void ExpectLocalTime(s64 utc, s64 local) {
    const auto expected = Local(utc);
    const auto got = Utc(local);
    EXPECT_EQ(got.tm_year, expected.tm_year) << utc;
    EXPECT_EQ(got.tm_yday, expected.tm_yday) << utc;
    EXPECT_EQ(got.tm_hour, expected.tm_hour) << utc;
    EXPECT_EQ(got.tm_min, expected.tm_min) << utc;
    EXPECT_EQ(got.tm_sec, expected.tm_sec) << utc;
}

void ExpectConversions() {
    for (const s64 utc : TIMES) {
        s64 local = 0;
        ProsperoKernelTimesec st{};
        s32 dst = 99;
        ASSERT_EQ(sceKernelConvertUtcToLocaltime(utc, &local, &st, &dst), PROSPERO_OK);
        ExpectLocalTime(utc, local);
        EXPECT_EQ(st.t, utc);
        EXPECT_EQ(local - utc, static_cast<s32>(st.west_sec) + static_cast<s64>(st.dst_sec));
        EXPECT_EQ(st.dst_sec, Local(utc).tm_isdst > 0 ? 3600u : 0u) << utc;
        // The timezone's, also in winter.
        if (st.dst_sec != 0) {
            EXPECT_EQ(dst, static_cast<s32>(st.dst_sec));
        }

        s64 back = 0;
        ProsperoKernelTimesec back_st{};
        ASSERT_EQ(sceKernelConvertLocaltimeToUtc(local, -1, &back, &back_st, nullptr), PROSPERO_OK);
        EXPECT_EQ(back, utc);
        EXPECT_EQ(back_st.t, utc);
        EXPECT_EQ(back_st.west_sec, st.west_sec);
        EXPECT_EQ(back_st.dst_sec, st.dst_sec);
    }
}

} // namespace

TEST(TimeTest, ConvertsWithTheHostsTimezone) {
    ExpectConversions();
}

#ifndef _WIN64
// A timezone with daylight saving time, where the summer and winter offsets differ.
TEST(TimeTest, ConvertsWithDaylightSavingTime) {
    const char* old = std::getenv("TZ");
    const std::optional<std::string> saved = old ? std::optional<std::string>(old) : std::nullopt;
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();

    s64 winter = 0;
    s64 summer = 0;
    s32 dst = 0;
    ProsperoKernelTimesec st{};
    EXPECT_EQ(sceKernelConvertUtcToLocaltime(1700000000, &winter, &st, &dst), PROSPERO_OK);
    EXPECT_EQ(winter, 1700000000 - 5 * 3600);
    EXPECT_EQ(static_cast<s32>(st.west_sec), -5 * 3600);
    EXPECT_EQ(st.dst_sec, 0u);
    EXPECT_EQ(dst, 3600);
    EXPECT_EQ(sceKernelConvertUtcToLocaltime(1690000000, &summer, &st, &dst), PROSPERO_OK);
    EXPECT_EQ(summer, 1690000000 - 4 * 3600);
    EXPECT_EQ(static_cast<s32>(st.west_sec), -5 * 3600);
    EXPECT_EQ(dst, 3600);
    ExpectConversions();

    const auto to_utc = [&](s64 local, s32 is_dst, s32 expected_dst) {
        s64 utc = 0;
        s32 dst_seconds = 99;
        EXPECT_EQ(sceKernelConvertLocaltimeToUtc(local, is_dst, &utc, &st, &dst_seconds),
                  PROSPERO_OK);
        EXPECT_EQ(static_cast<s32>(st.dst_sec), expected_dst);
        // The timezone's, whether it's in effect or not.
        EXPECT_EQ(dst_seconds, 3600);
        return utc;
    };
    // 2023-11-05 01:30, which is there twice.
    EXPECT_EQ(to_utc(1699147800, 0, 0), 1699147800 + 5 * 3600);
    EXPECT_EQ(to_utc(1699147800, 1, 3600), 1699147800 + 4 * 3600);
    // 2023-03-12 02:30, which isn't: standard time.
    EXPECT_EQ(to_utc(1678588200, 0, 0), 1678588200 + 5 * 3600);
    EXPECT_EQ(to_utc(1678588200, 1, 0), 1678588200 + 5 * 3600);
    // Winter and summer, whatever tm_isdst says.
    EXPECT_EQ(to_utc(winter, 1, 0), 1700000000);
    EXPECT_EQ(to_utc(summer, 0, 3600), 1690000000);

    // One that has none.
    setenv("TZ", "JST-9", 1);
    tzset();
    s64 utc = 0;
    EXPECT_EQ(sceKernelConvertLocaltimeToUtc(1700000000, 1, &utc, &st, &dst), PROSPERO_OK);
    EXPECT_EQ(utc, 1700000000 - 9 * 3600);
    EXPECT_EQ(static_cast<s32>(st.west_sec), 9 * 3600);
    EXPECT_EQ(dst, 0);

    if (saved) {
        setenv("TZ", saved->c_str(), 1);
    } else {
        unsetenv("TZ");
    }
    tzset();
}
#endif

TEST(TimeTest, OutputsAreOptional) {
    EXPECT_EQ(sceKernelConvertUtcToLocaltime(1700000000, nullptr, nullptr, nullptr), PROSPERO_OK);
    EXPECT_EQ(sceKernelConvertLocaltimeToUtc(1700000000, 0, nullptr, nullptr, nullptr),
              PROSPERO_OK);
}

TEST(TimeTest, TscCountsAtThePs5sFrequency) {
    EXPECT_EQ(sceKernelGetTscFrequency(), 1'594'023'850u);
    EXPECT_EQ(sceKernelGetProcessTimeCounterFrequency(), sceKernelGetTscFrequency());

    const auto start = std::chrono::steady_clock::now();
    const u64 start_tsc = sceKernelReadTsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const u64 end_tsc = sceKernelReadTsc();
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    ASSERT_GT(end_tsc, start_tsc);
    const double counted =
        static_cast<double>(end_tsc - start_tsc) / static_cast<double>(sceKernelGetTscFrequency());
    EXPECT_NEAR(counted, elapsed, elapsed * 0.05);
}

// A game's own rdtsc, which Quake may time itself with, reads what sceKernelReadTsc does.
TEST(TimeTest, TheGamesRdtscCountsLikeTheTsc) {
    using namespace Xbyak::util;
    constexpr size_t ModuleSize = 0x1000;
    Xbyak::CodeGenerator c{ModuleSize * 2}; // a module, and its trampolines after it
    const auto add = [&] {
        c.align(16);
        return c.getCurr();
    };
    // As compilers put it, with the shift right after.
    const auto* const plain = add();
    c.rdtsc();
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.ret();
    const auto* const with_cpu = add();
    c.rdtscp();
    c.mov(r8d, ecx);
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.ret();
    // With another instruction in between, and the flags kept: the carry is the lowest bit.
    const auto* const with_flags = add();
    c.stc();
    c.rdtsc();
    c.mov(r8, rax);
    c.setc(r9b);
    c.shl(rdx, 32);
    c.or_(rdx, r8);
    c.mov(rax, rdx);
    c.or_(al, 1);
    c.and_(al, r9b);
    c.ret();
    // With something at an offset from the instruction pointer, which is moved along.
    Xbyak::Label data;
    const auto* const relative = add();
    c.rdtsc();
    c.mov(r8, ptr[rip + data]);
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.cmp(r8d, 0x1234);
    c.mov(ecx, 0);
    c.cmovne(rax, rcx);
    c.ret();
    // The same bytes in a constant: they're left alone.
    const auto* const constant = add();
    c.mov(eax, 0x310F);
    c.ret();
    // The bytes before code that shifts a register of its own, as in one game's data.
    const auto* const other_shift = add();
    c.rdtsc();
    c.mov(edx, 3);
    c.shl(rdx, 32);
    c.mov(rax, rdx);
    c.ret();
    c.align(16);
    c.L(data);
    c.dq(0x1234);
    c.nop(ModuleSize - c.getSize());

    auto* const module = const_cast<u8*>(c.getCode());
    Core::RegisterPatchModule(module, ModuleSize, module + ModuleSize, ModuleSize);
    EXPECT_EQ(Core::PatchTscReads(reinterpret_cast<u64>(module), ModuleSize, TscMultiplier()), 4u);
    EXPECT_EQ(Core::PatchTscReads(reinterpret_cast<u64>(module), ModuleSize, TscMultiplier()), 0u)
        << "once";

    const auto call = [](const u8* code) {
        return reinterpret_cast<u64(PS5_SYSV_ABI*)()>(reinterpret_cast<uintptr_t>(code))();
    };
    for (const u8* read : {plain, with_cpu, relative}) {
        for (int i = 0; i < 1000; ++i) {
            const u64 before = sceKernelReadTsc();
            const u64 tsc = call(read);
            ASSERT_GE(tsc, before);
            ASSERT_LE(tsc, sceKernelReadTsc());
        }
    }
    EXPECT_EQ(call(with_flags) & 0xFF, 1u);
    EXPECT_EQ(call(constant), 0x310Fu);
    EXPECT_EQ(call(other_shift), 0x3'0000'0000u);
    Core::UnregisterPatchModule(module);
}

// Where there's no room for a jump's trampoline, the read traps and counts the same.
TEST(TimeTest, ATrappedRdtscCountsLikeTheTsc) {
    using namespace Xbyak::util;
    constexpr size_t ModuleSize = 0x1000;
    Xbyak::CodeGenerator c{ModuleSize * 2};
    const auto add = [&] {
        c.align(16);
        return c.getCurr();
    };
    const auto* const plain = add();
    c.rdtsc();
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.ret();
    const auto* const with_cpu = add();
    c.mov(ecx, -1);
    c.rdtscp();
    c.shl(rdx, 32);
    c.or_(rax, rdx);
    c.cmp(ecx, -1);
    c.mov(ecx, 0);
    c.cmove(rax, rcx);
    c.ret();
    c.nop(ModuleSize - c.getSize());
    auto* const module = const_cast<u8*>(c.getCode());
    Core::RegisterPatchModule(module, ModuleSize, module + ModuleSize, 8);
    EXPECT_EQ(Core::PatchTscReads(reinterpret_cast<u64>(module), ModuleSize, TscMultiplier()), 2u);
    for (const u8* read : {plain, with_cpu}) {
        for (int i = 0; i < 100; ++i) {
            const u64 before = sceKernelReadTsc();
            const u64 tsc =
                reinterpret_cast<u64(PS5_SYSV_ABI*)()>(reinterpret_cast<uintptr_t>(read))();
            ASSERT_GE(tsc, before);
            ASSERT_LE(tsc, sceKernelReadTsc());
        }
    }
    Core::UnregisterPatchModule(module);
}

TEST(TimeTest, ProcessTimeCounterCountsLikeTheTsc) {
    const u64 counter = sceKernelGetProcessTimeCounter();
    const u64 tsc = sceKernelReadTsc();
    EXPECT_LE(counter, tsc);
    EXPECT_GE(sceKernelGetProcessTimeCounter(), counter);
}

// The fs accesses in libSceFiber's code and libc's, and what looks like one.
// SSE4a's instructions do on every CPU what AMD's do: patched ahead of time, patched when they
// fault, or executed then.
TEST(CpuPatchesTest, RunsSse4a) {
    using namespace Xbyak::util;
    constexpr size_t ModuleSize = 0x10000;
    constexpr u64 Field = 0x0123456789ABCDEF;
    constexpr u64 Other = 0xFEDCBA9876543210;
    constexpr u64 RedZone = 0x1122334455667788;
    enum class Mode { AheadOfTime, WhenItFaults, Executed };
    struct Output {
        // The register, with its upper half.
        std::array<u64, 4> ymm;
        std::array<u64, 4> registers;
        u64 red_zone;
        u64 carry;
        // What movntss and movntsd store.
        std::array<u64, 2> stored;
    };
    struct Case {
        std::vector<u8> code;
        u64 expected;
        std::array<u64, 2> stored{};
        // xmm9 and xmm12 instead of xmm0 and xmm1
        bool high{};
        bool is_store{};
        // The length and the index, in a register.
        std::optional<u64> field{};
    };
    const std::vector<Case> cases = {
        {.code = {0x66, 0x0F, 0x78, 0xC0, 24, 8}, .expected = 0x89ABCD},
        {.code = {0x66, 0x0F, 0x78, 0xC0, 0, 0}, .expected = Field},
        {.code = {0x66, 0x41, 0x0F, 0x78, 0xC1, 1, 63}, .expected = 0, .high = true},
        {.code = {0x66, 0x41, 0x0F, 0x78, 0xC1, 60, 4}, .expected = Field >> 4, .high = true},
        // insertq xmm0, xmm1, 0x18, 0x00, a game's
        {.code = {0xF2, 0x0F, 0x78, 0xC1, 0x18, 0}, .expected = 0x0123456789543210},
        {.code = {0xF2, 0x0F, 0x78, 0xC1, 8, 56}, .expected = 0x1023456789ABCDEF},
        {.code = {0xF2, 0x0F, 0x78, 0xC1, 32, 16}, .expected = 0x012376543210CDEF},
        {.code = {0xF2, 0x0F, 0x78, 0xC1, 0, 0}, .expected = Other},
        {.code = {0xF2, 0x45, 0x0F, 0x78, 0xCC, 4, 4},
         .expected = Field & ~u64{0xF0},
         .high = true},
        // extrq xmm0, xmm1 and insertq xmm0, xmm1
        {.code = {0x66, 0x0F, 0x79, 0xC1}, .expected = 0x9ABC, .field = 0x0C10},
        {.code = {0xF2, 0x0F, 0x79, 0xC1}, .expected = 0x01234567893210EF, .field = 0x0810},
        {.code = {0xF2, 0x45, 0x0F, 0x79, 0xCC}, .expected = Other, .high = true, .field = 0},
        // movntsd [r8], xmm0; movntss [r8 + 8], xmm9
        {.code = {0xF2, 0x41, 0x0F, 0x2B, 0x00},
         .expected = Field,
         .stored = {Field, 0},
         .is_store = true},
        {.code = {0xF3, 0x45, 0x0F, 0x2B, 0x48, 0x08},
         .expected = Field,
         .stored = {0, Field & 0xFFFFFFFF},
         .high = true,
         .is_store = true},
    };
    const bool host_has_sse4a = Xbyak::util::Cpu{}.has(Xbyak::util::Cpu::tSSE4a);
    for (const Mode mode : {Mode::AheadOfTime, Mode::WhenItFaults, Mode::Executed}) {
        SCOPED_TRACE(static_cast<int>(mode));
        Xbyak::CodeGenerator c{ModuleSize * 2};
        std::vector<const u8*> functions;
        for (const Case& test : cases) {
            c.align(16);
            functions.push_back(c.getCurr());
            const Xbyak::Ymm dst(test.high ? 9 : 0);
            const Xbyak::Xmm src(test.high ? 12 : 1);
            // rdi and rsi: the registers' values, rdx: the output
            c.mov(r10, rdx);
            c.lea(r8, ptr[r10 + offsetof(Output, stored)]);
            c.vmovdqu(dst, ptr[rdi]);
            c.vmovdqu(src, ptr[rsi]);
            c.mov(rax, RedZone);
            c.mov(ptr[rsp - 8], rax);
            c.mov(eax, 1);
            c.mov(ecx, 2);
            c.mov(edx, 3);
            c.stc();
            c.db(test.code.data(), test.code.size());
            c.mov(ptr[r10 + offsetof(Output, registers)], rax);
            c.mov(ptr[r10 + offsetof(Output, registers) + 8], rcx);
            c.mov(ptr[r10 + offsetof(Output, registers) + 16], rdx);
            c.mov(eax, 0);
            c.setc(al);
            c.mov(ptr[r10 + offsetof(Output, carry)], rax);
            c.mov(rax, ptr[rsp - 8]);
            c.mov(ptr[r10 + offsetof(Output, red_zone)], rax);
            c.vmovdqu(ptr[r10 + offsetof(Output, ymm)], dst);
            c.vzeroupper();
            c.ret();
        }
        c.nop(ModuleSize - c.getSize());
        auto* const module = const_cast<u8*>(c.getCode());
        Core::RegisterPatchModule(module, ModuleSize, module + ModuleSize,
                                  mode == Mode::Executed ? 8 : ModuleSize);
        if (mode == Mode::AheadOfTime) {
            const u64 patched =
                Core::PrePatchInstructions(reinterpret_cast<u64>(module), ModuleSize);
            // Linux goes through all the code, and finds the stores too.
            if (host_has_sse4a) {
                EXPECT_EQ(patched, 0u);
            } else {
                EXPECT_GE(patched, 9u);
            }
        }
        // Twice, as one that faults is patched for the next time.
        for (int time = 0; time < 2; ++time) {
            for (size_t i = 0; i < cases.size(); ++i) {
                SCOPED_TRACE(testing::Message() << "case " << i << ", time " << time);
                const Case& test = cases[i];
                const std::array<u64, 4> dst{Field, 5, 6, 7};
                std::array<u64, 2> src{Other, test.field.value_or(8)};
                if (test.field && test.code[0] == 0x66) {
                    src = {*test.field, 8};
                }
                Output output{};
                reinterpret_cast<void(PS5_SYSV_ABI*)(const u64*, const u64*, Output*)>(
                    reinterpret_cast<uintptr_t>(functions[i]))(dst.data(), src.data(), &output);
                EXPECT_EQ(output.ymm[0], test.expected) << std::hex << output.ymm[0];
                EXPECT_EQ(output.ymm[1], test.is_store ? 5u : 0u);
                EXPECT_EQ(output.ymm[2], 6u);
                EXPECT_EQ(output.ymm[3], 7u);
                EXPECT_EQ(output.registers, (std::array<u64, 4>{1, 2, 3, 0}));
                EXPECT_EQ(output.red_zone, RedZone);
                EXPECT_EQ(output.carry, 1u);
                EXPECT_EQ(output.stored, test.stored);
            }
        }
        Core::UnregisterPatchModule(module);
    }
}

TEST(CpuPatchesTest, FindsBitFieldInstructions) {
    const std::vector<u8> code{
        0x0F, 0x78,                          // cut at the start
        0x66, 0x0F, 0x78, 0xC0, 24,   8,     // extrq xmm0, 24, 8
        0xF2, 0x45, 0x0F, 0x78, 0xCC, 4,  4, // insertq xmm9, xmm12, 4, 4
        0x66, 0x0F, 0x78, 0xC8, 24,   8,     // another opcode
        0xF2, 0x0F, 0x78, 0x01, 24,   8,     // memory
        0xF2, 0x0F, 0x78, 0xC1, 24,   48,    // more than 64 bits
        0x0F, 0x78, 0xC1, 24,   8,           // without a prefix
        0xF2, 0x0F, 0x78, 0xC1, 0,    0,     // insertq xmm0, xmm1, 0, 0
        0xF2, 0x0F, 0x78, 0xC1, 24,          // cut
    };
    EXPECT_EQ(Core::FindBitFieldInstructions(code), (std::vector<u64>{2, 8, 38}));
    EXPECT_TRUE(Core::FindBitFieldInstructions({}).empty());
}

TEST(CpuPatchesTest, FindsTcbAccesses) {
    const std::vector<u8> code{
        0x90,                                                 // nop
        0x64, 0x48, 0x8B, 0x04, 0x25, 0x38, 0x00, 0x00, 0x00, // mov rax, fs:[0x38]
        0x64, 0x4C, 0x8B, 0x3C, 0x25, 0x00, 0x00, 0x00, 0x00, // mov r15, fs:[0]
        0x64, 0xC7, 0x04, 0x25, 0x28, 0,    0,    0,    0x07, 0,
        0x02, 0xA0,                                              // mov dword fs:[0x28], ...
        0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x10, 0x00,    // past the TCB
        0x66, 0x64, 0x48, 0x8B, 0x04, 0x25, 0,    0,    0,    0, // with a prefix before it
        0x64, 0x48, 0x8B, 0x04, 0x24,                            // mov rax, fs:[rsp]
        0x64, 0x48, 0x8B, 0x04, 0x25, 0x00,                      // cut
    };
    EXPECT_EQ(Core::FindTcbAccesses(code), (std::vector<u64>{1, 10, 19}));
    EXPECT_TRUE(Core::FindTcbAccesses({}).empty());
}
