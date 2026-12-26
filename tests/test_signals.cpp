// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <span>
#include <string>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/signal_context.h"
#include "common/singleton.h"
#include "core/aerolib/stubs.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/libs.h"
#include "core/signals.h"
#include "core/tls.h"
#include "elf_builder.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace Core;

namespace {

// clang-format off
	const std::vector<u8> CODE = {
		// 0x00: mov rax, [rdi]; ret
		0x48, 0x8B, 0x07, 0xC3,
		// 0x04: mov [rdi], rsi; ret
		0x48, 0x89, 0x37, 0xC3,
		// 0x08: ud2; ret
		0x0F, 0x0B, 0xC3,
		// 0x0B: libc's fatal error: mov dword fs:[0x28], 0xA002000B; int 0x45; ret
		0x64, 0xC7, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, 0x0B, 0x00, 0x02, 0xA0, 0xCD, 0x45, 0xC3,
		// 0x1A: int 0x44; ret; padding
		0xCD, 0x44, 0xC3, 0xCC, 0xCC, 0xCC,
		// 0x20: call 0x00; ret
		0xE8, 0xDB, 0xFF, 0xFF, 0xFF, 0xC3,
		// 0x26: sub rsp, 8; call rdi; add rsp, 8; ret
		0x48, 0x83, 0xEC, 0x08, 0xFF, 0xD7, 0x48, 0x83, 0xC4, 0x08, 0xC3,
		// 0x31: push rbp; mov rbp, rsp; call 0x00; pop rbp; ret
		0x55, 0x48, 0x89, 0xE5, 0xE8, 0xC6, 0xFF, 0xFF, 0xFF, 0x5D, 0xC3,
		// 0x3C: push rbp; mov rbp, rsp; call 0x31; pop rbp; ret
		0x55, 0x48, 0x89, 0xE5, 0xE8, 0xEC, 0xFF, 0xFF, 0xFF, 0x5D, 0xC3,
	};
// clang-format on
constexpr u64 READ = 0x00, WRITE = 0x04, ILLEGAL = 0x08, FATAL_ERROR = 0x0B, OTHER_INT = 0x1A,
              CALLS_READ = 0x20, CALLS_RDI = 0x26, CALLS_WITH_FRAMES = 0x3C;

using Guest = u64(PS5_SYSV_ABI*)(u64, u64);

// Test handlers, which only act while a test wants them to: the dispatcher is the process's.
std::atomic<bool> g_skip_faults = false;
std::atomic<int> g_first_calls = 0;
std::atomic<int> g_second_calls = 0;
std::atomic<int> g_order = 0;
std::atomic<int> g_first_order = 0;
std::atomic<int> g_second_order = 0;

bool FirstHandler(void*, void*) {
    if (g_skip_faults) {
        g_first_calls++;
        g_first_order = ++g_order;
    }
    return false;
}

// Skips the 3-byte instruction that faulted.
bool SecondHandler(void* context, void*) {
    if (!g_skip_faults) {
        return false;
    }
    g_second_calls++;
    g_second_order = ++g_order;
    Common::IncrementRip(context, 3);
    return true;
}

std::atomic<bool> g_same_priority = false;
std::atomic<int> g_earlier_order = 0;
std::atomic<int> g_later_order = 0;

bool EarlierHandler(void*, void*) {
    if (g_same_priority) {
        g_earlier_order = ++g_order;
    }
    return false;
}

// Skips the 3-byte instruction that faulted.
bool LaterHandler(void* context, void*) {
    if (!g_same_priority) {
        return false;
    }
    g_later_order = ++g_order;
    Common::IncrementRip(context, 3);
    return true;
}

bool SkipIllegal(void* context) {
    if (!g_skip_faults) {
        return false;
    }
    Common::IncrementRip(context, 2);
    return true;
}

// The game's code in an eboot loaded with execve, and the crash handlers installed.
class SignalsTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        GTEST_FLAG_SET(death_test_style, "threadsafe");
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_signals_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        // A death test's child process runs SetUp too, while this one has the game's files
        // open, which Windows doesn't let it delete: a game folder per process, and the log
        // where both see it.
        game = root / fmt::format("game{}", ProcessId());
        fs::remove_all(game);
        fs::create_directories(game);
        fs::create_directories(root / "log");
        std::error_code ec;
        fs::remove(root / "log" / "crash.txt", ec);
        TestElf::Ps5Module eboot;
        eboot.code = CODE;
        const auto bytes = eboot.Build();
        std::ofstream(game / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(game, "/app0", true);
        Libraries::InitHLELibs(CurProc().hle_modules);
        const std::vector<std::string> args{"/app0/eboot.bin"};
        ASSERT_EQ(KernExecve(CurProc(), "/app0/eboot.bin", args, {}, image), KernelError::Ok);
        code = CurProc().p_dynlib.libprogram->relocbase;
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        g_skip_faults = false;
        CurProc().p_dynlib.AbortExec();
        if (image.stack.stack_size != 0) {
            memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
        }
        mnt()->UnmountAll();
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static FileSys::MntPoints* mnt() {
        return Common::Singleton<FileSys::MntPoints>::Instance();
    }

    u64 Call(u64 at, u64 a = 0, u64 b = 0) const {
        return reinterpret_cast<Guest>(code + at)(a, b);
    }

    // In the process that dies: the log goes to a file the test reads after.
    // It says so on stderr, which the death tests expect: a child that died before it got
    // here fails the test with what it wrote.
    void LogToFile() const {
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("crash.txt");
        Signals::Instance();
        std::fputs("crash test: logging to crash.txt\n", stderr);
        std::fflush(stderr);
    }

    std::string ReadLog() const {
        std::ifstream in{root / "log" / "crash.txt"};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    static u64 ProcessId() {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<u64>(getpid());
#endif
    }

    MemoryManager* memory = nullptr;
    fs::path root;
    fs::path game;
    VAddr code = 0;
    ExecveImage image{};
};

bool Has(const std::string& log, const std::string& text) {
    return log.find(text) != std::string::npos;
}

} // namespace

TEST_F(SignalsTest, HandlersInPriorityOrder) {
    auto* signals = Signals::Instance();
    signals->RegisterAccessViolationHandler(SecondHandler, 20);
    signals->RegisterAccessViolationHandler(FirstHandler, 10);
    g_skip_faults = true;
    g_first_calls = g_second_calls = g_order = 0;

    u64 value = 0x1234;
    Call(READ, 0x10);
    EXPECT_EQ(g_first_calls, 1);
    EXPECT_EQ(g_second_calls, 1);
    EXPECT_LT(g_first_order, g_second_order) << "the lower priority number first";

    // The skipped read's thread carries on, and so does the code after it.
    Call(WRITE, 0x10, 5);
    EXPECT_EQ(g_second_calls, 2);
    Call(WRITE, reinterpret_cast<u64>(&value), 5);
    EXPECT_EQ(value, 5u) << "no fault, no handler";
    EXPECT_EQ(g_second_calls, 2);
}

// Handlers of the same priority are all kept, in the order they came: the lazy PLT handler and
// the GPU's page tracking both had the first priority, and the second was lost.
TEST_F(SignalsTest, HandlersOfTheSamePriority) {
    auto* signals = Signals::Instance();
    signals->RegisterAccessViolationHandler(EarlierHandler, 15);
    signals->RegisterAccessViolationHandler(LaterHandler, 15);
    g_same_priority = true;
    g_order = g_earlier_order = g_later_order = 0;
    Call(READ, 0x10);
    g_same_priority = false;
    EXPECT_NE(g_earlier_order, 0);
    EXPECT_GT(g_later_order, g_earlier_order) << "the later one too, after";
}

TEST_F(SignalsTest, HandledIllegalInstruction) {
    Signals::Instance()->RegisterIllegalInstructionHandler(SkipIllegal, 10);
    g_skip_faults = true;
    Call(ILLEGAL);
    SUCCEED() << "ud2 was skipped";
}

TEST_F(SignalsTest, UnhandledRead) {
    EXPECT_DEATH(
        {
            LogToFile();
            Call(CALLS_READ, 0x10);
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "Unhandled access violation: read from 0x10")) << log;
    EXPECT_TRUE(Has(log, "eboot.bin+0x0: mov rax, [rdi]")) << log;
    EXPECT_TRUE(Has(log, "rdi=0000000000000010")) << log;
    EXPECT_TRUE(Has(log, "eboot.bin+0x25")) << "the return address on the stack\n" << log;
    // Only addresses in the eboot are named after it: the stack has the host's too.
    const std::regex in_eboot{R"(eboot\.bin\+0x([0-9a-f]+))"};
    for (std::sregex_iterator it{log.begin(), log.end(), in_eboot}, end; it != end; ++it) {
        EXPECT_LT(std::stoull((*it)[1].str(), nullptr, 16), 0x10000u) << it->str();
    }
}

// The calls the frame pointers lead through, the code there, and what the registers point to.
TEST_F(SignalsTest, UnhandledReadWithFrames) {
    static const std::array<u8, 0x80> pointed = [] {
        std::array<u8, 0x80> bytes{};
        bytes[0] = 0xAB;
        bytes[0x7F] = 0xCD;
        return bytes;
    }();
    EXPECT_DEATH(
        {
            LogToFile();
            Call(CALLS_WITH_FRAMES, 0x10, reinterpret_cast<u64>(pointed.data()));
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "eboot.bin+0x0: mov rax, [rdi]")) << log;
    const std::regex called{R"(called from 0x[0-9a-f]+ eboot\.bin\+0x45\n)"};
    EXPECT_TRUE(std::regex_search(log, called)) << log;
    const std::regex code{R"(  code 0x[0-9a-f]+: 488b07c3488937c3)"};
    EXPECT_TRUE(std::regex_search(log, code)) << log;
    // All of the 0x80 bytes there, in four lines.
    const std::regex first{R"(  rsi 0x[0-9a-f]+: ab00)"}, last{R"(  rsi 0x[0-9a-f]+: 0+cd\n)"};
    EXPECT_TRUE(std::regex_search(log, first)) << log;
    EXPECT_TRUE(std::regex_search(log, last)) << log;
    EXPECT_FALSE(Has(log, "  rdi 0x")) << "can't be read: " << log;
}

TEST_F(SignalsTest, StubCallsNameTheirCaller) {
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
    Common::Log::Setup("crash.txt");
    AeroLib::ResetStubCalls();
    const auto stub = AeroLib::GetStub("callerStub");
    const auto other = AeroLib::GetStub("otherStub");
    // From the game's code: callerStub once, otherStub twice. From here, outside its modules:
    // callerStub three times.
    EXPECT_EQ(Call(CALLS_RDI, stub), 0u);
    EXPECT_EQ(Call(CALLS_RDI, other), 0u);
    EXPECT_EQ(Call(CALLS_RDI, other), 0u);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(reinterpret_cast<u64(PS5_SYSV_ABI*)()>(stub)(), 0u);
    }
    AeroLib::LogStubCalls();
    AeroLib::ResetStubCalls();
    AeroLib::LogStubCalls();
    Common::Log::Shutdown();
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "Stub: Unknown (nid: callerStub) called from eboot.bin+0x2c\n"))
        << "the return address, after the call: " << log;
    EXPECT_TRUE(Has(log, "Stub: Unknown (nid: callerStub) called from 0x")) << log;
    // By module, then most called first.
    const auto summary = log.find("Stub calls: 6 calls of 2 functions from 2 callers, by caller");
    ASSERT_NE(summary, std::string::npos) << log;
    const auto lines = log.substr(summary);
    const auto eboot_other = lines.find("  eboot.bin: Unknown (otherStub) x2\n");
    const auto eboot = lines.find("  eboot.bin: Unknown (callerStub) x1\n");
    const auto outside = lines.find("  outside the modules: Unknown (callerStub) x3\n");
    ASSERT_NE(eboot_other, std::string::npos) << log;
    ASSERT_NE(eboot, std::string::npos) << log;
    ASSERT_NE(outside, std::string::npos) << log;
    EXPECT_LT(eboot_other, eboot);
    EXPECT_LT(eboot, outside);
    EXPECT_NE(lines.find("No stubs were called"), std::string::npos) << "after ResetStubCalls";
}

#if defined(__x86_64__) || defined(_M_X64)
// A fiber's stack may be small: what's below it stays as it was.
TEST_F(SignalsTest, StubCallsTakeLittleStack) {
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
    Common::Log::Setup("crash.txt");
    AeroLib::ResetStubCalls();
    constexpr size_t STACK_SIZE = 0x400;
    alignas(16) static std::array<u8, 0x8000> memory;
    memory.fill(0xAB);
    const void* stack = memory.data() + memory.size();
    u64 function = AeroLib::GetStub("smallStub");
    for (int i = 0; i < 25; i++) {
        asm volatile("movq %%rsp, %%rbx\n"
                     "movq %[stack], %%rsp\n"
                     "callq *%[function]\n"
                     "movq %%rbx, %%rsp\n"
                     :
                     : [stack] "r"(stack), [function] "r"(function)
                     : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0",
                       "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9",
                       "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "cc", "memory");
    }
    EXPECT_TRUE(std::ranges::all_of(std::span{memory}.first(memory.size() - STACK_SIZE),
                                    [](u8 value) { return value == 0xAB; }));
    AeroLib::LogStubCalls();
    AeroLib::ResetStubCalls();
    Common::Log::Shutdown();
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "Stub: Unknown (nid: smallStub) called from")) << log;
    EXPECT_TRUE(Has(log, "smallStub) x25")) << "each is counted: " << log;
}
#endif

TEST_F(SignalsTest, UnhandledWrite) {
    EXPECT_DEATH(
        {
            LogToFile();
            // A stub the game called, which the report ends with.
            reinterpret_cast<u64(PS5_SYSV_ABI*)()>(AeroLib::GetStub("crashStub"))();
            Call(WRITE, 0x20, 7);
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "Unhandled access violation: write to 0x20")) << log;
    EXPECT_TRUE(Has(log, "eboot.bin+0x4: mov [rdi], rsi")) << log;
    EXPECT_TRUE(Has(log, "rsi=0000000000000007")) << log;
    EXPECT_TRUE(Has(log, "Stub calls: 1 call of 1 function from 1 caller, by caller")) << log;
    EXPECT_TRUE(Has(log, "  outside the modules: Unknown (crashStub) x1")) << log;
}

TEST_F(SignalsTest, UnhandledIllegalInstruction) {
    EXPECT_DEATH(
        {
            LogToFile();
            Call(ILLEGAL);
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "Unhandled illegal instruction")) << log;
    EXPECT_TRUE(Has(log, "eboot.bin+0x8: ud2")) << log;
}

TEST_F(SignalsTest, Ps5FatalError) {
#if !defined(__x86_64__) && !defined(_M_X64)
    GTEST_SKIP() << "the guest's code runs on x86-64 hosts";
#endif
    EXPECT_DEATH(
        {
            LogToFile();
            std::thread([this] {
                Tcb tcb{};
                tcb.tcb_self = &tcb;
                SetTcbBase(&tcb);
                Call(FATAL_ERROR);
            }).join();
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "PS5 fatal error 0xA002000B (int 0x45)")) << log;
    EXPECT_TRUE(Has(log, "eboot.bin+0x17: int 0x45")) << log;
}

TEST_F(SignalsTest, AssertsStillCrash) {
    EXPECT_DEATH(
        {
            LogToFile();
            ASSERT_MSG(false, "the assert's own message");
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_TRUE(Has(log, "the assert's own message")) << log;
    EXPECT_FALSE(Has(log, "Unhandled")) << "the assert's crash isn't reported as a fault\n" << log;
}

TEST_F(SignalsTest, OtherInterruptsAreNotFatalErrors) {
    EXPECT_DEATH(
        {
            LogToFile();
            std::thread([this] {
                Tcb tcb{};
                tcb.tcb_self = &tcb;
                tcb.tcb_canary = 0xA002000B;
                SetTcbBase(&tcb);
                Call(OTHER_INT);
            }).join();
        },
        "crash test: logging to crash.txt");
    const auto log = ReadLog();
    EXPECT_FALSE(Has(log, "PS5 fatal error")) << log;
    EXPECT_TRUE(Has(log, "Unhandled")) << "an access violation on Linux and Windows\n" << log;
    EXPECT_TRUE(Has(log, "eboot.bin+0x1a: int 0x44")) << log;
}
