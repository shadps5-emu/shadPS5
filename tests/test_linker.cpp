// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "common/arch.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/aerolib/aerolib.h"
#include "core/aerolib/stubs.h"
#include "core/file_sys/fs.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/tcb.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/linker.h"
#include "core/memory.h"
#include "core/tls.h"
#include "elf_builder.h"

namespace fs = std::filesystem;
using namespace Core;
using TestElf::Segment;

namespace {

// Code at 0, data at 0x4000: 0xC000 bytes of flexible memory.
std::vector<u8> ModuleFile(const TestElf::Options& options = {}) {
    return TestElf::MakeModule(
        {
            {1 /*PT_LOAD*/, 5 /*R X*/, 0, {0xC3}},
            {1, 6 /*R W*/, 0x4000, {1, 2, 3}, 0x6000},
        },
        options);
}

// Modules in a folder mounted as /app0; every test gives back the memory it took.
class LinkerTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        // A folder per test, as ctest runs them side by side.
        root = fs::temp_directory_path() / "shadps5_linker_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        fs::create_directories(root / "sce_module");
        mnt()->Mount(root, "/app0", true);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        linker.reset();
        // The TLS tests use the emulator's linker.
        Libraries::Kernel::ThrState::Instance()->Reset();
        Common::Singleton<Linker>::Instance()->Reset();
        mnt()->UnmountAll();
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static FileSys::MntPoints* mnt() {
        return Common::Singleton<FileSys::MntPoints>::Instance();
    }

    void Write(const fs::path& name, const std::vector<u8>& bytes) {
        std::ofstream(root / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }

    u64 FlexibleUsed() const {
        return memory->GetTotalFlexibleSize() - memory->GetAvailableFlexibleSize();
    }

    MemoryManager* memory = nullptr;
    fs::path root;
    std::unique_ptr<Linker> linker;
};

using TestElf::IMPORT;
using TestElf::LOCAL;
using TestElf::LOCAL_ADDR;
using TestElf::R_64;
using TestElf::R_DTPMOD64;
using TestElf::R_GLOB_DAT;
using TestElf::R_JUMP_SLOT;
using TestElf::R_RELATIVE;
using TestElf::Rela;
using TestElf::RelocModule;
using TestElf::UNTOUCHED;

// A library for the registration tests.
s32 PS5_SYSV_ABI FakeAdd(s32 a, s32 b) {
    return a + b;
}
u64 PS5_SYSV_ABI FakeTwice(u64 value) {
    return value * 2;
}
u32 fake_counter = 7;

void RegisterFakeLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("addNid12345", "libSceFake", 1, "libSceFake", FakeAdd);
    LIB_FUNCTION("twiceNid123", "libSceFake", 1, "libSceFake", FakeTwice);
    LIB_FUNCTION("addNid12345", "libSceOther", 1, "libSceFake", FakeTwice);
    LIB_OBJ("counterNid1", "libSceFake", 1, "libSceFake", &fake_counter);
}

Loader::SymbolResolver Wanted(const char* nid, const char* library, const char* module) {
    Loader::SymbolResolver wanted{};
    wanted.name = nid;
    wanted.library = library;
    wanted.module = module;
    wanted.library_version = 1;
    return wanted;
}

u64 Read64(VAddr addr) {
    u64 value;
    std::memcpy(&value, reinterpret_cast<const void*>(addr), sizeof(value));
    return value;
}

} // namespace

TEST_F(LinkerTest, LoadsModules) {
    TestElf::Options library;
    library.type = 0xFE18;
    Write("eboot.bin", ModuleFile());
    Write("sce_module/libgame.prx", ModuleFile(library));
    linker = std::make_unique<Linker>();

    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0) << "the eboot is module 0";
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libgame.prx"), 1);
    const Core::Module* eboot = linker->GetModule(0);
    const Core::Module* lib = linker->GetModule(1);
    ASSERT_NE(eboot, nullptr);
    ASSERT_NE(lib, nullptr);
    EXPECT_EQ(eboot->id, 0);
    EXPECT_EQ(lib->id, 1);
    EXPECT_EQ(eboot->name, "eboot.bin");
    EXPECT_EQ(lib->name, "libgame.prx");
    EXPECT_TRUE(lib->IsSharedLib());
    EXPECT_NE(eboot->GetBaseAddress(), lib->GetBaseAddress());
    EXPECT_EQ(FlexibleUsed(), 2 * 0xC000u);

    EXPECT_EQ(linker->GetModule(2), nullptr);
    EXPECT_EQ(linker->GetModule(-1), nullptr);
}

TEST_F(LinkerTest, FindsModules) {
    Write("eboot.bin", ModuleFile());
    Write("sce_module/libgame.prx", ModuleFile());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libgame.prx"), 1);

    EXPECT_EQ(linker->FindByName("/app0/eboot.bin"), 0u);
    EXPECT_EQ(linker->FindByName("/app0/sce_module/libgame.prx"), 1u);
    EXPECT_EQ(linker->FindByName("/app0/libgame.prx"), u32(-1));

    const Core::Module* lib = linker->GetModule(1);
    const VAddr base = lib->GetBaseAddress();
    EXPECT_EQ(linker->FindByAddress(base), lib);
    EXPECT_EQ(linker->FindByAddress(base + 0xBFFF), lib);
    EXPECT_NE(linker->FindByAddress(base + 0xC000), lib) << "just past it";
    EXPECT_EQ(linker->FindByAddress(linker->GetModule(0)->GetBaseAddress() + 0x10),
              linker->GetModule(0));
    EXPECT_EQ(linker->FindByAddress(0x1000), nullptr);
}

TEST_F(LinkerTest, ModulesThatCantBeLoaded) {
    auto broken = ModuleFile();
    TestElf::Put(broken, 0x18, 0x100000, 8); // the entry point, outside
    Write("broken.prx", broken);
    Write("text.prx", {'h', 'i'});
    linker = std::make_unique<Linker>();

    EXPECT_EQ(linker->LoadModule("/app0/missing.prx"), -1);
    EXPECT_EQ(linker->LoadModule("/app0/broken.prx"), -1);
    EXPECT_EQ(linker->LoadModule("/app0/text.prx"), -1);
    EXPECT_EQ(linker->LoadModule("/app1/eboot.bin"), -1) << "not mounted";
    EXPECT_EQ(linker->LoadModule("eboot.bin"), -1) << "guest paths only";
    EXPECT_EQ(linker->GetModule(0), nullptr) << "nothing was added";
    EXPECT_EQ(FlexibleUsed(), 0u);

    // The next one that loads still gets ID 0.
    Write("eboot.bin", ModuleFile());
    EXPECT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
}

TEST_F(LinkerTest, TlsIndexes) {
    auto segments = std::vector<Segment>{
        {1, 5, 0, {0xC3}},
        {7 /*PT_TLS*/, 4, 0, {1, 2}, 0x10, 8},
    };
    Write("eboot.bin", TestElf::MakeModule(segments));
    Write("notls.prx", ModuleFile());
    Write("tls.prx", TestElf::MakeModule(segments));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/notls.prx"), 1);
    ASSERT_EQ(linker->LoadModule("/app0/tls.prx"), 2);
    EXPECT_EQ(linker->GetModule(0)->tls.modid, 1u);
    EXPECT_EQ(linker->GetModule(1)->tls.modid, 0u) << "no TLS";
    EXPECT_EQ(linker->GetModule(2)->tls.modid, 2u);
    EXPECT_EQ(linker->MaxTlsIndex(), 2u);
}

TEST_F(LinkerTest, GivesItsMemoryBack) {
    Write("eboot.bin", ModuleFile());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_NE(FlexibleUsed(), 0u);
    linker.reset();
    EXPECT_EQ(FlexibleUsed(), 0u);
}

TEST_F(LinkerTest, NeededModules) {
    TestElf::Options library;
    library.type = 0xFE18;
    // The eboot needs A, a system library and B; A needs C, and itself.
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libA.prx", "libSceSystem.prx", "libB.prx"}));
    Write("sce_module/libA.prx", TestElf::MakeModuleNeeding({"libC.prx", "libA.prx"}, library));
    Write("libB.prx", TestElf::MakeModuleNeeding({"libA.prx"}, library));
    Write("sce_module/libC.prx", TestElf::MakeModuleNeeding({}, library));
    Write("sce_module/unused.prx", TestElf::MakeModuleNeeding({}, library));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);

    ASSERT_TRUE(linker->LoadNeededModules());
    EXPECT_EQ(linker->FindByName("/app0/sce_module/libA.prx"), 1u);
    EXPECT_EQ(linker->FindByName("/app0/libB.prx"), 2u) << "from the game's root folder";
    EXPECT_EQ(linker->FindByName("/app0/sce_module/libC.prx"), 3u) << "needed by a needed one";
    EXPECT_EQ(linker->GetModule(4), nullptr) << "each once, and only what's needed";
    EXPECT_EQ(FlexibleUsed(), 4 * 0xC000u);

    // Again: everything is already there.
    ASSERT_TRUE(linker->LoadNeededModules());
    EXPECT_EQ(linker->GetModule(4), nullptr);
}

#ifdef ARCH_X86_64
namespace {
u32 start_counter = 0;

std::vector<u8> StartingModule(const std::vector<const char*>& needed, u64 init = 0x10) {
    std::vector<u8> code(0x10, 0xCC);
    const std::vector<u8> start = {
        0x48, 0xB8, 0,    0,    0,    0,    0,    0, 0, 0, // mov rax, counter
        0x8B, 0x08, 0xFF, 0xC1, 0x89, 0x08,                   // increment counter
        0x89, 0x0D, 0xDA, 0x3F, 0x00, 0x00,                   // store at base+0x4000
        0x31, 0xC0, 0xC3,
    };
    code.insert(code.end(), start.begin(), start.end());
    const u64 counter = reinterpret_cast<u64>(&start_counter);
    std::memcpy(code.data() + 0x12, &counter, sizeof(counter));
    TestElf::Options library;
    library.type = 0xFE18;
    return TestElf::MakeModuleNeeding(needed, library, code, init);
}

u32 StartedAs(const Module* module) {
    u32 value;
    std::memcpy(&value, reinterpret_cast<const void*>(module->GetBaseAddress() + 0x4000),
                sizeof(value));
    return value;
}
} // namespace

TEST_F(LinkerTest, StartsDependenciesOnceInDependencyOrder) {
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libB.prx", "libA.prx", "libN.prx"}));
    Write("sce_module/libA.prx", StartingModule({"libC.prx", "libA.prx"}));
    Write("sce_module/libB.prx", StartingModule({"libA.prx"}));
    Write("sce_module/libC.prx", StartingModule({}));
    Write("sce_module/libN.prx", TestElf::MakeModuleNeeding({}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->LoadNeededModules());
    ASSERT_TRUE(linker->RelocateAllImports());
    start_counter = 0;
    ASSERT_TRUE(linker->StartAllModules());
    EXPECT_EQ(StartedAs(linker->GetModule(4)), 1u);
    EXPECT_EQ(StartedAs(linker->GetModule(2)), 2u);
    EXPECT_EQ(StartedAs(linker->GetModule(1)), 3u);
    EXPECT_EQ(StartedAs(linker->GetModule(3)), 0x030201u);
    ASSERT_TRUE(linker->StartAllModules());
    EXPECT_EQ(start_counter, 3u);
}

TEST_F(LinkerTest, StartsDependencyCyclesInLoadOrder) {
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libX.prx"}));
    Write("sce_module/libX.prx", StartingModule({"libY.prx"}));
    Write("sce_module/libY.prx", StartingModule({"libX.prx"}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->LoadNeededModules());
    ASSERT_TRUE(linker->RelocateAllImports());
    start_counter = 0;
    ASSERT_TRUE(linker->StartAllModules());
    EXPECT_EQ(StartedAs(linker->GetModule(1)), 1u);
    EXPECT_EQ(StartedAs(linker->GetModule(2)), 2u);
}

TEST_F(LinkerTest, RejectsNonExecutableModuleStartBeforeStartingAny) {
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libGood.prx", "libBad.prx"}));
    Write("sce_module/libGood.prx", StartingModule({}));
    Write("sce_module/libBad.prx", StartingModule({}, 0x4000));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->LoadNeededModules());
    ASSERT_TRUE(linker->RelocateAllImports());
    start_counter = 0;
    EXPECT_FALSE(linker->StartAllModules());
    EXPECT_EQ(start_counter, 0u);
}

namespace {
bool expect_module_started = false;

u32 PS5_SYSV_ABI StartOnGuestThread(u64, const void*, void*) {
    const auto* tcb = GetTcbBase();
    if (!tcb || !tcb->tcb_thread || tcb->tcb_thread != Libraries::Kernel::g_curthread) {
        std::_Exit(47);
    }
    ++start_counter;
    return 0;
}

void PS5_SYSV_ABI VerifyGuestEntry(const EntryParams* params, void(PS5_SYSV_ABI* exit_func)(),
                                   const u64* initial_stack) {
    const auto* tcb = GetTcbBase();
    void* stack_start = nullptr;
    void* stack_end = nullptr;
    const auto stack_address = reinterpret_cast<VAddr>(initial_stack);
    const bool valid =
        params && params->argc == 2 && std::strcmp(params->argv[0], "eboot.bin") == 0 &&
        std::strcmp(params->argv[1], "argument") == 0 && params->argv[2] == nullptr &&
        initial_stack[0] == 2 && initial_stack[1] == reinterpret_cast<u64>(params->argv[0]) &&
        tcb && tcb->tcb_self == tcb && tcb->tcb_thread == Libraries::Kernel::g_curthread &&
        tcb->tcb_thread != nullptr && (!expect_module_started || start_counter == 1) &&
        Memory::Instance()->IsStack(stack_address, &stack_start, &stack_end) == 0 &&
        stack_address >= reinterpret_cast<VAddr>(stack_start) &&
        stack_address < reinterpret_cast<VAddr>(stack_end);
    if (!valid) {
        std::_Exit(42);
    }
    exit_func();
    auto* linker = Common::Singleton<Linker>::Instance();
    const auto* record =
        linker->GetHLESymbols().FindSymbol(Wanted("6Z83sYWFlA8", "libkernel", "libkernel"));
    if (!record) {
        std::_Exit(43);
    }
    reinterpret_cast<void(PS5_SYSV_ABI*)(s32)>(record->virtual_address)(0);
    std::_Exit(44);
}

std::vector<u8> GuestEntryCode() {
    std::vector<u8> code(0x10, 0xCC);
    // Pass the initial stack as the third argument, then enter the test callback.
    const std::vector<u8> entry = {0x48, 0x89, 0xE2, 0x48, 0xB8, 0, 0, 0, 0, 0,
                                   0,    0,    0,    0xFF, 0xE0};
    code.insert(code.end(), entry.begin(), entry.end());
    const u64 callback = reinterpret_cast<u64>(&VerifyGuestEntry);
    std::memcpy(code.data() + 0x15, &callback, sizeof(callback));
    return code;
}
} // namespace

TEST_F(LinkerTest, ExecutesMainEntryWithGuestStackAndTls) {
    ASSERT_EXIT(
        ([&] {
            expect_module_started = true;
            start_counter = 0;
            Write("eboot.bin",
                  TestElf::MakeModuleNeeding({"libStart.prx"}, {}, GuestEntryCode()));
            std::vector<u8> start_code(0x10, 0xCC);
            const std::vector<u8> entry = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
            start_code.insert(start_code.end(), entry.begin(), entry.end());
            const u64 callback = reinterpret_cast<u64>(&StartOnGuestThread);
            std::memcpy(start_code.data() + 0x12, &callback, sizeof(callback));
            TestElf::Options library;
            library.type = 0xFE18;
            Write("sce_module/libStart.prx",
                  TestElf::MakeModuleNeeding({}, library, start_code, 0x10));
            auto* runtime_linker = Common::Singleton<Linker>::Instance();
            Libraries::InitHLELibs(&runtime_linker->GetHLESymbols());
            if (runtime_linker->LoadModule("/app0/eboot.bin") != 0 ||
                !runtime_linker->LoadNeededModules() ||
                !runtime_linker->RelocateAllImports()) {
                std::_Exit(45);
            }
            auto* thread = runtime_linker->Execute({"eboot.bin", "argument"});
            if (!thread || Libraries::Kernel::posix_pthread_join(thread, nullptr) != 0) {
                std::_Exit(45);
            }
            std::_Exit(46);
        }()),
        ::testing::ExitedWithCode(0), "");
}

TEST_F(LinkerTest, ExecutesWithStubbedImports) {
    ASSERT_EXIT(
        ([&] {
            Write("eboot.bin",
                  RelocModule({{0x4000, R_64, IMPORT}}, {}, false, 0x4000, GuestEntryCode()));
            auto* runtime_linker = Common::Singleton<Linker>::Instance();
            Libraries::InitHLELibs(&runtime_linker->GetHLESymbols());
            if (runtime_linker->LoadModule("/app0/eboot.bin") != 0 ||
                !runtime_linker->RelocateAllImports()) {
                std::_Exit(45);
            }
            auto* thread = runtime_linker->Execute({"eboot.bin", "argument"});
            if (!thread || Libraries::Kernel::posix_pthread_join(thread, nullptr) != 0) {
                std::_Exit(45);
            }
            std::_Exit(46);
        }()),
        ::testing::ExitedWithCode(0), "");
}

TEST_F(LinkerTest, GuestStartupFailureReleasesStackAndTls) {
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libBad.prx"}));
    Write("sce_module/libBad.prx", StartingModule({}, 0x4000));
    auto* runtime_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(runtime_linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(runtime_linker->LoadNeededModules());
    ASSERT_TRUE(runtime_linker->RelocateAllImports());
    const auto flexible_before = memory->GetAvailableFlexibleSize();
    for (int i = 0; i < 2; ++i) {
        auto* thread = runtime_linker->Execute({"eboot.bin"});
        ASSERT_NE(thread, nullptr);
        EXPECT_EQ(Libraries::Kernel::posix_pthread_join(thread, nullptr), 0);
        EXPECT_TRUE(runtime_linker->StartupFailed());
        Libraries::Kernel::ThrState::Instance()->Reset();
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), flexible_before);
    }
}
#endif

TEST_F(LinkerTest, SceModuleFirst) {
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libA.prx"}));
    Write("libA.prx", TestElf::MakeModuleNeeding({}));
    Write("sce_module/libA.prx", TestElf::MakeModuleNeeding({}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->LoadNeededModules());
    EXPECT_EQ(linker->FindByName("/app0/sce_module/libA.prx"), 1u);
    EXPECT_EQ(linker->FindByName("/app0/libA.prx"), u32(-1));
}

TEST_F(LinkerTest, NeededModulesLeftToHle) {
    // libkernel is always HLE, even when the game has it. Names with folders aren't modules'.
    Write("eboot.bin",
          TestElf::MakeModuleNeeding({"libkernel.prx", "LibKernel_sys.prx", "../eboot.bin",
                                      "sce_module/libA.prx", "", "libc.prx"}));
    Write("sce_module/libkernel.prx", TestElf::MakeModuleNeeding({}));
    Write("sce_module/LibKernel_sys.prx", TestElf::MakeModuleNeeding({}));
    Write("sce_module/libA.prx", TestElf::MakeModuleNeeding({}));
    Write("sce_module/libc.prx", TestElf::MakeModuleNeeding({}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->LoadNeededModules());
    EXPECT_EQ(linker->FindByName("/app0/sce_module/libc.prx"), 1u)
        << "a system library the game has is loaded";
    EXPECT_EQ(linker->GetModule(2), nullptr);
}

TEST_F(LinkerTest, NeededModuleThatCantBeLoaded) {
    auto broken = TestElf::MakeModuleNeeding({});
    TestElf::Put(broken, 0x18, 0x100000, 8); // the entry point, outside
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libA.prx", "libBroken.prx"}));
    Write("sce_module/libA.prx", TestElf::MakeModuleNeeding({}));
    Write("sce_module/libBroken.prx", broken);
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_FALSE(linker->LoadNeededModules());
    EXPECT_EQ(linker->GetModule(2), nullptr);
    // The linker gives everything back when it goes (TearDown checks).
}

TEST_F(LinkerTest, Relocations) {
    const std::vector<Rela> relas = {
        {0x4000, R_RELATIVE, 0, 0x123}, {0x4008, R_DTPMOD64, 0},
        {0x4010, R_64, LOCAL, 8},       {0x4018, R_GLOB_DAT, LOCAL, 99}, // no addend for GLOB_DAT
        {0x4020, R_64, IMPORT, 8},      {0x4028, R_GLOB_DAT, IMPORT},
    };
    const std::vector<Rela> jmprels = {
        {0x4030, R_JUMP_SLOT, IMPORT},
        {0x4038, R_JUMP_SLOT, LOCAL},
    };
    for (const bool ps5 : {false, true}) {
        Write("eboot.bin", RelocModule(relas, jmprels, ps5));
        linker = std::make_unique<Linker>();
        ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0) << ps5;
        const Core::Module* module = linker->GetModule(0);
        const VAddr base = module->GetBaseAddress();
        const VAddr data = base + 0x4000;
        ASSERT_EQ(module->tls.modid, 1u);

        for (int pass = 0; pass < 2; ++pass) {
            // The second time changes nothing.
            ASSERT_TRUE(linker->RelocateAllImports()) << ps5;
            EXPECT_EQ(Read64(data), base + 0x123) << ps5;
            EXPECT_EQ(Read64(data + 0x08), 1u) << "the module's TLS ID";
            EXPECT_EQ(Read64(data + 0x10), base + LOCAL_ADDR + 8);
            EXPECT_EQ(Read64(data + 0x18), base + LOCAL_ADDR);
            // Nothing has the import: a stub, with the addend as for the function.
            const u64 stub = Core::AeroLib::GetStub("imported");
            EXPECT_EQ(Read64(data + 0x20), stub + 8);
            EXPECT_EQ(Read64(data + 0x28), stub);
            EXPECT_EQ(Read64(data + 0x30), stub);
            EXPECT_EQ(Read64(data + 0x38), base + LOCAL_ADDR);
        }
        linker.reset();
    }
}

TEST_F(LinkerTest, AppliedOnce) {
    Write("eboot.bin", RelocModule({{0x4000, R_RELATIVE, 0, 0x10}}, {}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    const VAddr data = linker->GetModule(0)->GetBaseAddress() + 0x4000;
    ASSERT_TRUE(linker->RelocateAllImports());
    std::memset(reinterpret_cast<void*>(data), 0, 8);
    ASSERT_TRUE(linker->RelocateAllImports());
    EXPECT_EQ(Read64(data), 0u) << "an applied relocation isn't applied again";
}

TEST_F(LinkerTest, RelocationsThatCantBeApplied) {
    const struct {
        std::vector<Rela> relas;
        std::vector<Rela> jmprels;
        const char* what;
    } cases[] = {
        {{{0xC000, R_RELATIVE, 0}}, {}, "past the module"},
        {{{0xBFF9, R_RELATIVE, 0}}, {}, "partly past the module"},
        {{{0x4000, R_64, 3}}, {}, "a symbol past the table"},
        {{}, {{0x4000, R_JUMP_SLOT, 3}}, "a jump slot's symbol past the table"},
        {{{0x4000, 18 /*R_X86_64_TPOFF64*/, 0}}, {}, "a type that isn't handled"},
        {{{0x4000, R_RELATIVE, 0}, {0x4008, 99, 0}}, {}, "after a good one"},
        {{{0x4008, 99, 0}, {0x4000, R_RELATIVE, 0}}, {}, "before a good one"},
    };
    for (const auto& test : cases) {
        Write("eboot.bin", RelocModule(test.relas, test.jmprels));
        linker = std::make_unique<Linker>();
        ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0) << test.what;
        EXPECT_FALSE(linker->RelocateAllImports()) << test.what;
        if (test.what == std::string("before a good one")) {
            EXPECT_EQ(Read64(linker->GetModule(0)->GetBaseAddress() + 0x4000), UNTOUCHED)
                << "nothing after the one that can't be applied";
        }
        linker.reset();
    }

    // Data at 0x8000 leaves 0x4000 - 0x8000 inside the module, on no segment.
    Write("eboot.bin", RelocModule({{0x4000, R_RELATIVE, 0}}, {}, false, 0x8000));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_EQ(linker->GetModule(0)->aligned_base_size, 0x10000u);
    EXPECT_FALSE(linker->RelocateAllImports()) << "on no segment";
    linker.reset();

    // The same across two segments' pages is fine.
    Write("eboot.bin", RelocModule({{0x3FFC, R_RELATIVE, 0}}, {}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_TRUE(linker->RelocateAllImports()) << "across two segments";
}

TEST_F(LinkerTest, HleRegistration) {
    linker = std::make_unique<Linker>();
    auto& hle = linker->GetHLESymbols();
    EXPECT_EQ(hle.GetSize(), 0u);
    Libraries::InitHLELibs(&hle);
    const u32 libkernel = hle.GetSize();
    EXPECT_NE(hle.FindSymbol(Wanted("6UgtwV+0zb4", "libkernel", "libkernel")), nullptr);

    RegisterFakeLib(&hle);
    ASSERT_EQ(hle.GetSize(), libkernel + 4);

    // Functions, called through the address the linker will write into the game.
    const auto* add = hle.FindSymbol(Wanted("addNid12345", "libSceFake", "libSceFake"));
    ASSERT_NE(add, nullptr);
    EXPECT_EQ(add->symbol.type, Loader::SymbolType::Function);
    EXPECT_EQ(add->symbol.library_version, 1);
    const auto add_fn = reinterpret_cast<s32(PS5_SYSV_ABI*)(s32, s32)>(add->virtual_address);
    EXPECT_EQ(add_fn(40, 2), 42);
    const auto* twice = hle.FindSymbol(Wanted("twiceNid123", "libSceFake", "libSceFake"));
    ASSERT_NE(twice, nullptr);
    EXPECT_EQ(reinterpret_cast<u64(PS5_SYSV_ABI*)(u64)>(twice->virtual_address)(21), 42u);

    // The same NID in another library is another symbol.
    const auto* other = hle.FindSymbol(Wanted("addNid12345", "libSceOther", "libSceFake"));
    ASSERT_NE(other, nullptr);
    EXPECT_NE(other->virtual_address, add->virtual_address);

    // Objects are their address.
    const auto* counter = hle.FindSymbol(Wanted("counterNid1", "libSceFake", "libSceFake"));
    ASSERT_NE(counter, nullptr);
    EXPECT_EQ(counter->symbol.type, Loader::SymbolType::Object);
    EXPECT_EQ(counter->virtual_address, reinterpret_cast<u64>(&fake_counter));

    // The version is ignored; the library and module aren't.
    auto any_version = Wanted("twiceNid123", "libSceFake", "libSceFake");
    any_version.library_version = 3;
    EXPECT_NE(hle.FindSymbol(any_version), nullptr);
    EXPECT_EQ(hle.FindSymbol(Wanted("twiceNid123", "libSceOther", "libSceFake")), nullptr);
    EXPECT_EQ(hle.FindSymbol(Wanted("twiceNid123", "libSceFake", "libkernel")), nullptr);
    EXPECT_EQ(hle.FindSymbol(Wanted("missingNid1", "libSceFake", "libSceFake")), nullptr);
}

TEST_F(LinkerTest, HleSymbolsBelongToTheLinker) {
    linker = std::make_unique<Linker>();
    RegisterFakeLib(&linker->GetHLESymbols());
    linker = std::make_unique<Linker>();
    EXPECT_EQ(linker->GetHLESymbols().GetSize(), 0u) << "a new linker starts empty";
}

namespace {

using TestElf::LinkLib;
using TestElf::LinkMod;
using TestElf::LinkModule;
using TestElf::LinkSymbol;

// A game library that exports two functions and an object. Library and module ID 0 is "A".
std::vector<u8> GameLibrary(u16 version = 1) {
    TestElf::Options library;
    library.type = 0xFE18;
    return LinkModule({{"libGame", version, 0, true}}, {{"libGame", 0, true}},
                      {
                          {"funcA#A#A", 1, 2, 0x10},
                          {"funcB#A#A", 1, 2, 0x20},
                          {"objC#A#A", 1, 1, 0x4100},
                      },
                      {}, {}, library);
}

// An eboot that imports libGame (ID 1, "B") and libSceHle (ID 2, "C").
constexpr u32 FUNC_A = 1, FUNC_B = 2, OBJ_C = 3, HLE_FUNC = 4, MISSING = 5, WEAK_MISSING = 6;
std::vector<u8> Importer(const std::vector<Rela>& relas, const std::vector<Rela>& jmprels) {
    return LinkModule({{"libGame", 1, 1}, {"libSceHle", 1, 2}}, {{"libGame", 1}, {"libSceHle", 2}},
                      {
                          {"funcA#B#B", 1, 2},
                          {"funcB#B#B", 1, 2},
                          {"objC#B#B", 1, 1},
                          {"hleFunc#C#C", 1, 2},
                          {"missing#B#B", 1, 2},
                          {"weakMissing#B#B", 2, 2},
                      },
                      relas, jmprels);
}

u64 PS5_SYSV_ABI HleFunc() {
    return 0;
}

void RegisterHle(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("hleFunc", "libSceHle", 1, "libSceHle", HleFunc);
}

} // namespace

TEST_F(LinkerTest, ImportsFromModules) {
    Write("eboot.bin", Importer(
                           {
                               {0x4000, R_64, FUNC_A, 8},
                               {0x4008, R_GLOB_DAT, OBJ_C, 5}, // no addend for GLOB_DAT
                               {0x4010, R_64, MISSING},
                               {0x4018, R_GLOB_DAT, WEAK_MISSING},
                           },
                           {
                               {0x4020, R_JUMP_SLOT, FUNC_B},
                               {0x4028, R_JUMP_SLOT, HLE_FUNC},
                               {0x4030, R_JUMP_SLOT, FUNC_A},
                           }));
    Write("sce_module/libGame.prx", GameLibrary());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    RegisterHle(&linker->GetHLESymbols());
    ASSERT_TRUE(linker->RelocateAllImports());

    const VAddr data = linker->GetModule(0)->GetBaseAddress() + 0x4000;
    const VAddr lib = linker->GetModule(1)->GetBaseAddress();
    EXPECT_EQ(Read64(data), lib + 0x10 + 8);
    EXPECT_EQ(Read64(data + 0x08), lib + 0x4100);
    EXPECT_EQ(Read64(data + 0x10), Core::AeroLib::GetStub("missing")) << "nothing has it";
    EXPECT_EQ(Read64(data + 0x18), Core::AeroLib::GetStub("weakMissing"))
        << "weak, and nothing has it";
    EXPECT_EQ(Read64(data + 0x20), lib + 0x20);
    EXPECT_EQ(Read64(data + 0x28), reinterpret_cast<u64>(HOST_CALL(HleFunc)));
    EXPECT_EQ(Read64(data + 0x30), lib + 0x10);
}

TEST_F(LinkerTest, HleFirst) {
    Write("eboot.bin", Importer({}, {{0x4000, R_JUMP_SLOT, FUNC_A}}));
    Write("sce_module/libGame.prx", GameLibrary());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    auto* sym = &linker->GetHLESymbols();
    LIB_FUNCTION("funcA", "libGame", 1, "libGame", HleFunc);
    ASSERT_TRUE(linker->RelocateAllImports());
    EXPECT_EQ(Read64(linker->GetModule(0)->GetBaseAddress() + 0x4000),
              reinterpret_cast<u64>(HOST_CALL(HleFunc)));
}

TEST_F(LinkerTest, LibraryVersionMustMatch) {
    Write("eboot.bin", Importer({{0x4000, R_64, FUNC_A}}, {}));
    Write("sce_module/libGame.prx", GameLibrary(2));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    ASSERT_TRUE(linker->RelocateAllImports());
    EXPECT_EQ(Read64(linker->GetModule(0)->GetBaseAddress() + 0x4000),
              Core::AeroLib::GetStub("funcA"))
        << "the library is version 2, the import version 1";
}

TEST_F(LinkerTest, ResolvedOnALaterPass) {
    Write("eboot.bin", Importer({{0x4000, R_64, FUNC_A, 1}, {0x4008, R_RELATIVE, 0, 2}}, {}));
    Write("sce_module/libGame.prx", GameLibrary());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->RelocateAllImports());
    const VAddr data = linker->GetModule(0)->GetBaseAddress() + 0x4000;
    EXPECT_EQ(Read64(data), Core::AeroLib::GetStub("funcA") + 1) << "libGame isn't loaded yet";

    // Once it is, only the import is applied.
    std::memset(reinterpret_cast<void*>(data + 8), 0, 8);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    ASSERT_TRUE(linker->RelocateAllImports());
    EXPECT_EQ(Read64(data), linker->GetModule(1)->GetBaseAddress() + 0x10 + 1);
    EXPECT_EQ(Read64(data + 8), 0u);

    // And then it isn't applied again.
    std::memset(reinterpret_cast<void*>(data), 0, 8);
    ASSERT_TRUE(linker->RelocateAllImports());
    EXPECT_EQ(Read64(data), 0u);
}

TEST_F(LinkerTest, ResolveByName) {
    Write("eboot.bin", Importer({}, {}));
    Write("sce_module/libGame.prx", GameLibrary());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    RegisterHle(&linker->GetHLESymbols());
    Core::Module* eboot = linker->GetModule(0);

    Loader::SymbolRecord record{};
    bool from_hle = true;
    ASSERT_TRUE(
        linker->Resolve("funcB#B#B", Loader::SymbolType::Function, eboot, &record, &from_hle));
    EXPECT_FALSE(from_hle);
    EXPECT_EQ(record.virtual_address, linker->GetModule(1)->GetBaseAddress() + 0x20);
    ASSERT_TRUE(
        linker->Resolve("hleFunc#C#C", Loader::SymbolType::Function, eboot, &record, &from_hle));
    EXPECT_TRUE(from_hle);

    // Only a NoType symbol's name can be the NID alone, meaning the module's first export.
    Core::Module* lib = linker->GetModule(1);
    EXPECT_FALSE(linker->Resolve("funcA", Loader::SymbolType::Function, lib, &record));
    ASSERT_TRUE(linker->Resolve("funcA", Loader::SymbolType::NoType, lib, &record));
    EXPECT_EQ(record.virtual_address, lib->GetBaseAddress() + 0x10);

    // A function nothing has gets a stub, an object nothing.
    EXPECT_FALSE(linker->Resolve("missing#B#B", Loader::SymbolType::Function, eboot, &record));
    EXPECT_EQ(record.virtual_address, Core::AeroLib::GetStub("missing"));
    EXPECT_FALSE(linker->Resolve("missing#B#B", Loader::SymbolType::Object, eboot, &record));
    EXPECT_EQ(record.virtual_address, 0u);

    // Names that don't say where the symbol is from.
    for (const char* name : {"funcB#Z#B", "funcB#B", "funcB", ""}) {
        record.virtual_address = 1;
        EXPECT_FALSE(linker->Resolve(name, Loader::SymbolType::Function, eboot, &record)) << name;
        EXPECT_EQ(record.virtual_address, 0u) << name;
    }
}

TEST_F(LinkerTest, ImportCounts) {
    const fs::path saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, root);
    Common::Log::Setup("linker.txt");

    // funcA twice, an HLE function, and one nothing has.
    Write("eboot.bin", Importer({{0x4000, R_64, FUNC_A}, {0x4008, R_64, MISSING}},
                                {{0x4010, R_JUMP_SLOT, FUNC_A}, {0x4018, R_JUMP_SLOT, HLE_FUNC}}));
    Write("sce_module/libGame.prx", GameLibrary());
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    RegisterHle(&linker->GetHLESymbols());
    ASSERT_TRUE(linker->RelocateAllImports());

    Common::Log::Shutdown();
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
    std::ifstream in{root / "linker.txt"};
    const std::string log{std::istreambuf_iterator<char>(in), {}};
    EXPECT_NE(log.find("eboot.bin: 3 relocations applied, 2 imports resolved (1 HLE, 1 from "
                       "modules), 1 stubbed, 0 not resolved"),
              std::string::npos)
        << log;
}

TEST_F(LinkerTest, Stubs) {
    const fs::path saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, root);
    Common::Log::Setup("stubs.txt");

    // Two imports of one function, another function and an object, none of which anything has.
    Write("eboot.bin", Importer({{0x4000, R_64, FUNC_A}, {0x4008, R_GLOB_DAT, OBJ_C}},
                                {{0x4010, R_JUMP_SLOT, FUNC_A}, {0x4018, R_JUMP_SLOT, FUNC_B}}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(linker->RelocateAllImports());
    const VAddr data = linker->GetModule(0)->GetBaseAddress() + 0x4000;
    const u64 stub_a = Read64(data);
    EXPECT_EQ(Read64(data + 0x10), stub_a) << "one stub per NID";
    EXPECT_NE(Read64(data + 0x18), stub_a);
    EXPECT_EQ(Read64(data + 0x08), UNTOUCHED) << "objects get no stub";

    // The game calls it as it would the function: it returns 0, and says which it was.
    const auto stub = reinterpret_cast<u64(PS5_SYSV_ABI*)(u64, u64)>(stub_a);
    EXPECT_EQ(stub(1, 2), 0u);
    EXPECT_EQ(reinterpret_cast<u64(PS5_SYSV_ABI*)()>(Read64(data + 0x18))(), 0u);

    // Another pass, now with the library there, replaces the stubs.
    Write("sce_module/libGame.prx", GameLibrary());
    ASSERT_EQ(linker->LoadModule("/app0/sce_module/libGame.prx"), 1);
    ASSERT_TRUE(linker->RelocateAllImports());
    const VAddr lib = linker->GetModule(1)->GetBaseAddress();
    EXPECT_EQ(Read64(data), lib + 0x10);
    EXPECT_EQ(Read64(data + 0x08), lib + 0x4100);
    EXPECT_EQ(Read64(data + 0x10), lib + 0x10);
    EXPECT_EQ(Read64(data + 0x18), lib + 0x20);

    Common::Log::Shutdown();
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
    std::ifstream in{root / "stubs.txt"};
    const std::string log{std::istreambuf_iterator<char>(in), {}};
    EXPECT_NE(log.find("Stub resolved funcA as Unknown !!! (lib: libGame, mod: libGame)"),
              std::string::npos);
    EXPECT_NE(log.find("Stub resolved objC as Unknown object (lib: libGame, mod: libGame)"),
              std::string::npos);
    EXPECT_NE(log.find("Stub: Unknown (nid: funcA) called, returning zero to"), std::string::npos);
    EXPECT_NE(log.find("Stub: Unknown (nid: funcB) called, returning zero to"), std::string::npos);
    EXPECT_NE(log.find("eboot.bin: 0 relocations applied, 0 imports resolved (0 HLE, 0 from "
                       "modules), 2 stubbed, 1 not resolved"),
              std::string::npos)
        << log;
    EXPECT_NE(log.find("eboot.bin: 4 relocations applied, 3 imports resolved (0 HLE, 3 from "
                       "modules), 0 stubbed, 0 not resolved"),
              std::string::npos);
}

TEST_F(LinkerTest, NidNames) {
    using Core::AeroLib::FindByNid;
    ASSERT_NE(FindByNid("1jfXLRVzisc"), nullptr);
    EXPECT_STREQ(FindByNid("1jfXLRVzisc")->name, "sceKernelUsleep");
    EXPECT_STREQ(FindByNid("f7uOxY9mM1U")->name, "__stack_chk_guard");
    // The table's first, middle and last.
    EXPECT_STREQ(FindByNid("++-URPJNZ18")->name,
                 "_ZN9Inspector17ScriptDebugServer23removeBreakpointActionsEm");
    EXPECT_STREQ(FindByNid("U4erA1GQP98")->name, "YGSetLogger");
    ASSERT_NE(FindByNid("zzwBT4Nl7t0"), nullptr);
    EXPECT_EQ(FindByNid("23LRUSvYu1M"), nullptr) << "a PS5 Agc NID shadPS4 doesn't have";
    EXPECT_EQ(FindByNid(""), nullptr);
    EXPECT_EQ(FindByNid("zzzzzzzzzzz"), nullptr);
    EXPECT_EQ(FindByNid("+"), nullptr);
}

TEST_F(LinkerTest, StubsWithNames) {
    const fs::path saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, root);
    Common::Log::Setup("names.txt");

    // sceKernelUsleep twice, __stack_chk_guard, and a NID aerolib doesn't know.
    Write("eboot.bin", LinkModule({{"libkernel", 1, 1}}, {{"libkernel", 1}},
                                  {
                                      {"1jfXLRVzisc#B#B", 1, 2},
                                      {"f7uOxY9mM1U#B#B", 1, 1},
                                      {"23LRUSvYu1M#B#B", 1, 2},
                                  },
                                  {{0x4000, R_64, 1}, {0x4008, R_GLOB_DAT, 2}},
                                  {{0x4010, R_JUMP_SLOT, 1}, {0x4018, R_JUMP_SLOT, 3}}));
    linker = std::make_unique<Linker>();
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    const auto imports = linker->GetModule(0)->import_sym.GetSymbols();
    ASSERT_EQ(imports.size(), 3u);
    EXPECT_EQ(imports[0].symbol.nidName, "sceKernelUsleep");
    EXPECT_EQ(imports[1].symbol.nidName, "__stack_chk_guard");
    EXPECT_EQ(imports[2].symbol.nidName, "UNK");

    ASSERT_TRUE(linker->RelocateAllImports());
    const VAddr data = linker->GetModule(0)->GetBaseAddress() + 0x4000;
    const u64 usleep = Read64(data);
    EXPECT_EQ(usleep, Core::AeroLib::GetStub("1jfXLRVzisc"));
    EXPECT_EQ(Read64(data + 0x10), usleep) << "one stub per NID";
    EXPECT_EQ(Read64(data + 0x08), UNTOUCHED);
    EXPECT_EQ(reinterpret_cast<u64(PS5_SYSV_ABI*)(u64)>(usleep)(100), 0u);
    EXPECT_EQ(reinterpret_cast<u64(PS5_SYSV_ABI*)()>(Read64(data + 0x18))(), 0u);

    Loader::SymbolRecord record{};
    EXPECT_FALSE(linker->Resolve("1jfXLRVzisc#B#B", Loader::SymbolType::Function,
                                 linker->GetModule(0), &record));
    EXPECT_EQ(record.symbol.nidName, "sceKernelUsleep");

    Common::Log::Shutdown();
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
    std::ifstream in{root / "names.txt"};
    const std::string log{std::istreambuf_iterator<char>(in), {}};
    EXPECT_NE(log.find("Stub resolved 1jfXLRVzisc as sceKernelUsleep (lib: libkernel, mod: "
                       "libkernel)"),
              std::string::npos)
        << log;
    EXPECT_NE(log.find("Stub resolved f7uOxY9mM1U as __stack_chk_guard (lib: libkernel"),
              std::string::npos);
    EXPECT_NE(log.find("Stub resolved 23LRUSvYu1M as Unknown !!! (lib: libkernel"),
              std::string::npos);
    EXPECT_NE(log.find("Stub: sceKernelUsleep (nid: 1jfXLRVzisc) called, returning zero to"),
              std::string::npos);
    EXPECT_NE(log.find("Stub: Unknown (nid: 23LRUSvYu1M) called, returning zero to"),
              std::string::npos);
}

namespace {

// A module whose TLS image starts with init and is memsz bytes, aligned to align: its first
// bytes in the module's data at 0x4000. 0xC000 bytes.
std::vector<u8> TlsModuleFile(const std::vector<u8>& init, u64 memsz, u64 align) {
    return TestElf::MakeModule({
        {1, 5, 0, {0xC3}},
        {1, 6, 0x4000, init, 0x6000},
        {7 /*PT_TLS*/, 4, 0x4000, init, memsz, align},
    });
}

// The game's heap, for the TLS that isn't the primary thread's: its blocks start dirty.
struct FakeHeap {
    static inline int mallocs = 0;
    static inline int frees = 0;

    static void* PS5_SYSV_ABI Malloc(u64 size) {
        mallocs++;
        void* block = std::malloc(size);
        std::memset(block, 0xCC, size);
        return block;
    }
    static void PS5_SYSV_ABI Free(void* block) {
        frees++;
        std::free(block);
    }

    // Sets it as the linker's heap.
    static void Use(Linker* linker) {
        mallocs = frees = 0;
        static HeapAPI api{};
        api.heap_malloc = &Malloc;
        api.heap_free = &Free;
        linker->SetHeapAPI(reinterpret_cast<void**>(&api));
    }
};

// Runs f on a thread of its own, so the TCB it sets goes with it.
template <typename F>
void OnThread(F&& f) {
    std::thread(std::forward<F>(f)).join();
}

bool AllAre(const u8* bytes, size_t size, u8 value) {
    for (size_t i = 0; i < size; i++) {
        if (bytes[i] != value) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_F(LinkerTest, StaticTlsSize) {
    Write("eboot.bin", TlsModuleFile({1, 2, 3}, 0x24, 16));
    Write("tls.prx", TlsModuleFile({4}, 0x100, 8));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(tls_linker->LoadModule("/app0/tls.prx"), 1);
    EXPECT_EQ(tls_linker->StaticTlsSize(), 0x30u) << "the eboot's image, aligned";
    EXPECT_EQ(tls_linker->GetModule(0)->tls.offset, 0x30u);
    EXPECT_EQ(tls_linker->GetModule(1)->tls.offset, 0u) << "a library's TLS isn't static";
    EXPECT_EQ(tls_linker->GenerationCounter(), 1u);
}

TEST_F(LinkerTest, PrimaryThreadTls) {
    Write("eboot.bin", TlsModuleFile({1, 2, 3}, 0x30, 16));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    const u64 before = FlexibleUsed();

    Tcb* tcb = Libraries::Kernel::TcbCtor(nullptr, 1);
    ASSERT_NE(tcb, nullptr);
    u8* image = reinterpret_cast<u8*>(tcb) - 0x30;
    EXPECT_EQ(reinterpret_cast<VAddr>(image), 0x881000000u) << "flexible memory, past libkernel's";
    EXPECT_TRUE(tls_linker->IsPrimaryTls(image));
    EXPECT_EQ(FlexibleUsed() - before, 0x4000u);
    EXPECT_EQ(tcb->tcb_self, tcb);
    EXPECT_EQ(tcb->tcb_canary, 0xDEADBEEF54321ABCu);
    EXPECT_EQ(tcb->tcb_thread, nullptr);

    const u8 init[] = {1, 2, 3};
    EXPECT_EQ(std::memcmp(image, init, 3), 0) << "the eboot's init image";
    EXPECT_TRUE(AllAre(image + 3, 0x30 - 3, 0)) << "the rest is zero";

    DtvEntry* dtv = tcb->tcb_dtv;
    EXPECT_EQ(dtv[0].counter, 1u) << "generation";
    EXPECT_EQ(dtv[1].counter, 1u) << "modules with TLS";
    EXPECT_EQ(dtv[2].pointer, image) << "the eboot's block is its static TLS";

    Libraries::Kernel::TcbDtor(tcb);
    EXPECT_FALSE(tls_linker->IsPrimaryTls(image));
    EXPECT_EQ(FlexibleUsed(), before);
}

TEST_F(LinkerTest, MultipleInitialThreadsKeepPrimaryTls) {
    Write("eboot.bin", TlsModuleFile({1, 2, 3}, 0x30, 16));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    FakeHeap::Use(tls_linker);
    const u64 before = FlexibleUsed();

    Tcb* first = Libraries::Kernel::TcbCtor(nullptr, 1);
    ASSERT_NE(first, nullptr);
    auto* first_image = reinterpret_cast<u8*>(first) - 0x30;
    Tcb* second = Libraries::Kernel::TcbCtor(nullptr, 1);
    ASSERT_NE(second, nullptr);
    auto* second_image = reinterpret_cast<u8*>(second) - 0x30;
    EXPECT_TRUE(tls_linker->IsPrimaryTls(first_image));
    EXPECT_FALSE(tls_linker->IsPrimaryTls(second_image));
    EXPECT_EQ(FlexibleUsed() - before, 0x4000u);
    EXPECT_EQ(FakeHeap::mallocs, 1);

    Libraries::Kernel::TcbDtor(second);
    EXPECT_EQ(FakeHeap::frees, 1);
    EXPECT_TRUE(tls_linker->IsPrimaryTls(first_image));
    Libraries::Kernel::TcbDtor(first);
    EXPECT_EQ(FlexibleUsed(), before);
}

TEST_F(LinkerTest, OtherThreadsTls) {
    Write("eboot.bin", TlsModuleFile({1, 2, 3}, 0x30, 16));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    FakeHeap::Use(tls_linker);
    const u64 before = FlexibleUsed();

    Tcb* tcb = Libraries::Kernel::TcbCtor(nullptr, 0);
    ASSERT_NE(tcb, nullptr);
    EXPECT_EQ(FakeHeap::mallocs, 1) << "the game's heap";
    EXPECT_EQ(FlexibleUsed(), before);
    u8* image = reinterpret_cast<u8*>(tcb) - 0x30;
    EXPECT_FALSE(tls_linker->IsPrimaryTls(image));
    EXPECT_EQ(image[0], 1);
    EXPECT_EQ(image[2], 3);
    EXPECT_TRUE(AllAre(image + 3, 0x30 - 3, 0)) << "the heap's block was dirty";
    EXPECT_EQ(tcb->tcb_self, tcb);
    EXPECT_EQ(tcb->tcb_dtv[2].pointer, image);

    Libraries::Kernel::TcbDtor(tcb);
    EXPECT_EQ(FakeHeap::frees, 1);
}

TEST_F(LinkerTest, TlsGetAddr) {
    Write("eboot.bin", TlsModuleFile({1, 2, 3}, 0x30, 16));
    Write("notls.prx", ModuleFile());
    Write("tls.prx", TlsModuleFile({7, 8}, 0x20, 8));
    Write("later.prx", TlsModuleFile({9}, 0x10, 8));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(tls_linker->LoadModule("/app0/notls.prx"), 1);
    ASSERT_EQ(tls_linker->LoadModule("/app0/tls.prx"), 2);
    ASSERT_EQ(tls_linker->GetModule(2)->tls.modid, 2u) << "the module at position 1 has no TLS";
    FakeHeap::Use(tls_linker);

    OnThread([&] {
        Tcb* tcb = Libraries::Kernel::TcbCtor(nullptr, 1);
        SetTcbBase(tcb);
        ASSERT_EQ(GetTcbBase(), tcb);
        u8* image = reinterpret_cast<u8*>(tcb) - 0x30;

        EXPECT_EQ(tls_linker->TlsGetAddr(1, 4), image + 4) << "the eboot's static TLS";
        EXPECT_EQ(FakeHeap::mallocs, 0);

        // tls.prx's block, on first use.
        u8* block = static_cast<u8*>(tls_linker->TlsGetAddr(2, 1)) - 1;
        EXPECT_EQ(FakeHeap::mallocs, 1);
        EXPECT_EQ(block[0], 7);
        EXPECT_EQ(block[1], 8);
        EXPECT_TRUE(AllAre(block + 2, 0x20 - 2, 0));
        EXPECT_EQ(tcb->tcb_dtv[3].pointer, block);
        EXPECT_EQ(tls_linker->TlsGetAddr(2, 0), block) << "once";
        EXPECT_EQ(FakeHeap::mallocs, 1);

        // A module loaded after the thread started: its DTV grows.
        ASSERT_EQ(tls_linker->LoadModule("/app0/later.prx"), 3);
        tls_linker->AdvanceGenerationCounter();
        u8* later = static_cast<u8*>(tls_linker->TlsGetAddr(3, 0));
        EXPECT_EQ(later[0], 9);
        EXPECT_EQ(FakeHeap::mallocs, 2);
        DtvEntry* dtv = tcb->tcb_dtv;
        EXPECT_EQ(dtv[0].counter, 2u);
        EXPECT_EQ(dtv[1].counter, 3u);
        EXPECT_EQ(dtv[2].pointer, image);
        EXPECT_EQ(dtv[3].pointer, block);
        EXPECT_EQ(dtv[4].pointer, later);

        Libraries::Kernel::TcbDtor(tcb);
        EXPECT_EQ(FakeHeap::frees, 2) << "the last module's block too";
    });
}

TEST_F(LinkerTest, ResetLetsTheGameGo) {
    Write("eboot.bin", TlsModuleFile({1}, 0x10, 16));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    tls_linker->AdvanceGenerationCounter();
    FakeHeap::Use(tls_linker);
    Tcb* tcb = Libraries::Kernel::TcbCtor(nullptr, 1);
    ASSERT_NE(tcb, nullptr);
    delete[] tcb->tcb_dtv;

    tls_linker->Reset();
    EXPECT_EQ(FlexibleUsed(), 0u) << "the modules and the primary thread's TLS";
    EXPECT_EQ(tls_linker->GetModule(0), nullptr);
    EXPECT_EQ(tls_linker->MaxTlsIndex(), 0u);
    EXPECT_EQ(tls_linker->StaticTlsSize(), 0u);
    EXPECT_EQ(tls_linker->GenerationCounter(), 1u);

    // The next game starts from nothing.
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_EQ(tls_linker->GetModule(0)->tls.modid, 1u);
    tcb = Libraries::Kernel::TcbCtor(nullptr, 0);
    EXPECT_EQ(FakeHeap::mallocs, 0) << "the old game's heap is gone";
    Libraries::Kernel::TcbDtor(tcb);
}

namespace {

// libkernel's symbol with this NID, from the HLE table.
const Loader::SymbolRecord* Libkernel(Linker* tls_linker, const char* nid) {
    return tls_linker->GetHLESymbols().FindSymbol(Wanted(nid, "libkernel", "libkernel"));
}

struct TlsIndex {
    u64 ti_module;
    u64 ti_offset;
};

} // namespace

TEST_F(LinkerTest, LibkernelSymbols) {
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    Libraries::InitHLELibs(&tls_linker->GetHLESymbols());
    for (const char* nid : {"vNe1w4diLCs", "p5EcQeEeJAE", "Ou3iL1abvng", "9BcDykPmo1I"}) {
        const auto* function = Libkernel(tls_linker, nid);
        ASSERT_NE(function, nullptr) << nid;
        EXPECT_EQ(function->symbol.type, Loader::SymbolType::Function) << nid;
    }
    const auto* guard = Libkernel(tls_linker, "f7uOxY9mM1U");
    ASSERT_NE(guard, nullptr);
    EXPECT_EQ(guard->symbol.type, Loader::SymbolType::Object);
    EXPECT_EQ(*reinterpret_cast<const u64*>(guard->virtual_address), 0xDEADBEEF54321ABCu)
        << "__stack_chk_guard: what the TCB's canary is too";
}

TEST_F(LinkerTest, TlsGetAddrFromTheGame) {
    Write("eboot.bin", TlsModuleFile({1, 2, 3}, 0x30, 16));
    Write("notls.prx", ModuleFile());
    Write("tls.prx", TlsModuleFile({7, 8}, 0x20, 8));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_EQ(tls_linker->LoadModule("/app0/notls.prx"), 1);
    ASSERT_EQ(tls_linker->LoadModule("/app0/tls.prx"), 2);
    Libraries::InitHLELibs(&tls_linker->GetHLESymbols());
    const auto* tls_get_addr = Libkernel(tls_linker, "vNe1w4diLCs");
    ASSERT_NE(tls_get_addr, nullptr);
    const auto get =
        reinterpret_cast<void*(PS5_SYSV_ABI*)(TlsIndex*)>(tls_get_addr->virtual_address);

    OnThread([&] {
        Tcb* tcb = Libraries::Kernel::TcbCtor(nullptr, 1);
        SetTcbBase(tcb);
        u8* image = reinterpret_cast<u8*>(tcb) - 0x30;
        TlsIndex eboot{1, 4};
        EXPECT_EQ(get(&eboot), image + 4);
        TlsIndex lib{2, 1};
        u8* block = static_cast<u8*>(get(&lib)) - 1;
        EXPECT_EQ(block[0], 7);
        EXPECT_EQ(block[1], 8);
        EXPECT_EQ(tls_linker->TlsGetAddr(2, 1), block + 1) << "the same block";
        Libraries::Kernel::TcbDtor(tcb);
    });
}

TEST_F(LinkerTest, HeapApiFromTheGame) {
    Write("eboot.bin", TlsModuleFile({1}, 0x10, 16));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    Libraries::InitHLELibs(&tls_linker->GetHLESymbols());
    const auto* set_heap = Libkernel(tls_linker, "p5EcQeEeJAE");
    ASSERT_NE(set_heap, nullptr);

    // What libc passes: its heap's functions, malloc first and free second.
    static HeapAPI api{};
    api.heap_malloc = &FakeHeap::Malloc;
    api.heap_free = &FakeHeap::Free;
    FakeHeap::mallocs = FakeHeap::frees = 0;
    reinterpret_cast<void(PS5_SYSV_ABI*)(void**)>(set_heap->virtual_address)(
        reinterpret_cast<void**>(&api));

    Tcb* tcb = Libraries::Kernel::TcbCtor(nullptr, 0);
    EXPECT_EQ(FakeHeap::mallocs, 1) << "a thread's TLS comes from the game's heap";
    Libraries::Kernel::TcbDtor(tcb);
    EXPECT_EQ(FakeHeap::frees, 1);
}

TEST_F(LinkerTest, ErrnoIsPerThread) {
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    Libraries::InitHLELibs(&tls_linker->GetHLESymbols());
    const auto* error = Libkernel(tls_linker, "9BcDykPmo1I");
    ASSERT_NE(error, nullptr);
    const auto get = reinterpret_cast<s32*(PS5_SYSV_ABI*)()>(error->virtual_address);

    s32* mine = get();
    ASSERT_NE(mine, nullptr);
    EXPECT_EQ(mine, get()) << "the same each time";
    Libraries::Kernel::ErrSceToPosix(0x80020016); // PROSPERO_KERNEL_ERROR_EINVAL
    EXPECT_EQ(*mine, 22) << "EINVAL";
    EXPECT_EQ(Libraries::Kernel::ErrnoToSceKernelError(*mine), 0x80020016);

    OnThread([&] {
        s32* theirs = get();
        EXPECT_NE(theirs, mine);
        EXPECT_EQ(*theirs, 0) << "another thread's starts at 0";
    });
    EXPECT_EQ(*mine, 22);
}

TEST_F(LinkerTest, StackCheckFailStops) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    Libraries::InitHLELibs(&tls_linker->GetHLESymbols());
    const auto* fail = Libkernel(tls_linker, "Ou3iL1abvng");
    ASSERT_NE(fail, nullptr);
    const auto call = reinterpret_cast<void(PS5_SYSV_ABI*)()>(fail->virtual_address);
    EXPECT_DEATH(call(), "");
}

TEST_F(LinkerTest, GameImportsFromLibkernel) {
    // Like libc: __tls_get_addr through the PLT and the stack guard as data.
    Write("eboot.bin", LinkModule({{"libkernel", 1, 1}}, {{"libkernel", 1}},
                                  {
                                      {"vNe1w4diLCs#B#B", 1, 2},
                                      {"f7uOxY9mM1U#B#B", 1, 1},
                                  },
                                  {{0x4000, R_GLOB_DAT, 2}}, {{0x4008, R_JUMP_SLOT, 1}}));
    auto* tls_linker = Common::Singleton<Linker>::Instance();
    Libraries::InitHLELibs(&tls_linker->GetHLESymbols());
    ASSERT_EQ(tls_linker->LoadModule("/app0/eboot.bin"), 0);
    ASSERT_TRUE(tls_linker->RelocateAllImports());

    const VAddr data = tls_linker->GetModule(0)->GetBaseAddress() + 0x4000;
    EXPECT_EQ(Read64(data), Libkernel(tls_linker, "f7uOxY9mM1U")->virtual_address);
    EXPECT_EQ(Read64(data + 8), Libkernel(tls_linker, "vNe1w4diLCs")->virtual_address);
}

// --- libSceAgc ------------------------------------------------------------------------------

namespace {

using Libraries::Agc::RegisterDefaults;
using Libraries::Agc::ShaderRegister;
using AgcInitFn = s32(PS5_SYSV_ABI*)(void*, u32);
using DefaultsFn = RegisterDefaults*(PS5_SYSV_ABI*)(u32);

// A table is there when it has registers, and each entry is three words, the last zero.
void ExpectConsistent(const RegisterDefaults* d, const char* which, u32 version) {
    SCOPED_TRACE(fmt::format("{} version {}", which, version));
    ASSERT_NE(d, nullptr);
    ASSERT_GT(d->count, 0u);
    ASSERT_NE(d->types, nullptr);
    ShaderRegister** const tables[] = {d->tbl0, d->tbl1, d->tbl2, d->tbl3};
    const u32 counts[] = {d->tbl0_register_count, d->tbl1_register_count, d->tbl2_register_count,
                          d->tbl3_register_count};
    for (int t = 0; t < 4; t++) {
        EXPECT_EQ(tables[t] == nullptr, counts[t] == 0) << "table " << t;
    }
    for (u32 i = 0; i < d->count; i++) {
        EXPECT_EQ(d->types[i * 3 + 2], 0u) << "entry " << i;
    }
}

} // namespace

TEST_F(LinkerTest, AgcRegisterDefaults) {
    linker = std::make_unique<Linker>();
    auto& hle = linker->GetHLESymbols();
    Libraries::InitHLELibs(&hle);
    const auto* init = hle.FindSymbol(Wanted("23LRUSvYu1M", "libSceAgc", "libSceAgc"));
    const auto* pub = hle.FindSymbol(Wanted("2JtWUUiYBXs", "libSceAgc", "libSceAgc"));
    const auto* internal = hle.FindSymbol(Wanted("wRbq6ZjNop4", "libSceAgc", "libSceAgc"));
    ASSERT_NE(init, nullptr);
    ASSERT_NE(pub, nullptr);
    ASSERT_NE(internal, nullptr);
    u32 state[4]{};
    EXPECT_EQ(reinterpret_cast<AgcInitFn>(init->virtual_address)(state, 8), PROSPERO_OK);
    const auto get_public = reinterpret_cast<DefaultsFn>(pub->virtual_address);
    const auto get_internal = reinterpret_cast<DefaultsFn>(internal->virtual_address);

    // Dreaming Sarah's version: tables with 127 and 22 entries.
    const RegisterDefaults* p8 = get_public(8);
    ASSERT_NE(p8, nullptr);
    EXPECT_EQ(p8->count, 127u);
    EXPECT_EQ(p8->tbl0_register_count, 489u);
    EXPECT_EQ(p8->tbl1_register_count, 159u);
    EXPECT_EQ(p8->tbl2_register_count, 55u);
    EXPECT_EQ(p8->tbl3, nullptr);
    // A pointer table's entries index the registers.
    EXPECT_EQ(p8->tbl0[0]->offset, 0x0202u);
    EXPECT_EQ(p8->tbl0[0]->value, 0x00cc0010u);
    EXPECT_EQ(p8->tbl0[77]->offset, 0x0081u) << "register 0x1e7";
    EXPECT_EQ(p8->tbl0[77]->value, 0x80000000u);
    EXPECT_EQ(p8->tbl1[0]->offset, 0x0212u);
    EXPECT_EQ(p8->tbl1[28]->offset, 0x000cu) << "register 0x7f";
    EXPECT_EQ(p8->tbl2[0]->offset, 0x041fu);
    EXPECT_EQ(p8->tbl2[19]->offset, 0x025cu) << "register 0x34";
    EXPECT_EQ(get_public(8), p8) << "the same each time";
    const RegisterDefaults* i8 = get_internal(8);
    ASSERT_NE(i8, nullptr);
    EXPECT_NE(i8, p8);
    EXPECT_EQ(i8->count, 22u);

    // Version 0's internal defaults, register by register.
    const RegisterDefaults* i0 = get_internal(0);
    ASSERT_NE(i0, nullptr);
    EXPECT_EQ(i0->count, 15u);
    ASSERT_NE(i0->tbl0, nullptr);
    EXPECT_EQ(i0->tbl0[0]->offset, 0x01b5u);
    EXPECT_EQ(i0->tbl0[0]->value, 1u);
    ASSERT_NE(i0->tbl1, nullptr);
    EXPECT_EQ(i0->tbl1[0]->offset, 0x0216u);
    EXPECT_EQ(i0->tbl1[0]->value, 0xffffffffu);
    EXPECT_EQ(i0->tbl1[11]->offset, 0x0006u);
    EXPECT_EQ(i0->tbl2, nullptr);
    ASSERT_NE(i0->tbl3, nullptr);
    EXPECT_EQ(i0->tbl3[1]->offset, 0x026eu) << "the pointers, not the registers, are indexed";
    EXPECT_EQ(i0->tbl3_register_count, 4u);
    EXPECT_EQ(i0->types[0], 0xf58fea31u);
    EXPECT_EQ(i0->types[1], 0x00040400u);

    // Every version, and past the last: the last.
    for (u32 version = 0; version <= 13; version++) {
        ExpectConsistent(get_public(version), "public", version);
        ExpectConsistent(get_internal(version), "internal", version);
    }
    EXPECT_EQ(get_public(14)->count, get_public(13)->count);
    EXPECT_EQ(get_public(1000)->types, get_public(13)->types);
    EXPECT_EQ(get_internal(14)->types, get_internal(13)->types);
    EXPECT_NE(get_internal(13)->types, get_internal(12)->types) << "13 has its own";
}
