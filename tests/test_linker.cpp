// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/libs.h"
#include "core/linker.h"
#include "core/memory.h"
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
    linker = std::make_unique<Linker>(memory);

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
    linker = std::make_unique<Linker>(memory);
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
    linker = std::make_unique<Linker>(memory);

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
    linker = std::make_unique<Linker>(memory);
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
    linker = std::make_unique<Linker>(memory);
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
    linker = std::make_unique<Linker>(memory);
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

TEST_F(LinkerTest, SceModuleFirst) {
    Write("eboot.bin", TestElf::MakeModuleNeeding({"libA.prx"}));
    Write("libA.prx", TestElf::MakeModuleNeeding({}));
    Write("sce_module/libA.prx", TestElf::MakeModuleNeeding({}));
    linker = std::make_unique<Linker>(memory);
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
    linker = std::make_unique<Linker>(memory);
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
    linker = std::make_unique<Linker>(memory);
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
        linker = std::make_unique<Linker>(memory);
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
            EXPECT_EQ(Read64(data + 0x20), UNTOUCHED) << "imports wait for step 6";
            EXPECT_EQ(Read64(data + 0x28), UNTOUCHED);
            EXPECT_EQ(Read64(data + 0x30), UNTOUCHED);
            EXPECT_EQ(Read64(data + 0x38), base + LOCAL_ADDR);
        }
        linker.reset();
    }
}

TEST_F(LinkerTest, AppliedOnce) {
    Write("eboot.bin", RelocModule({{0x4000, R_RELATIVE, 0, 0x10}}, {}));
    linker = std::make_unique<Linker>(memory);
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
        linker = std::make_unique<Linker>(memory);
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
    linker = std::make_unique<Linker>(memory);
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_EQ(linker->GetModule(0)->aligned_base_size, 0x10000u);
    EXPECT_FALSE(linker->RelocateAllImports()) << "on no segment";
    linker.reset();

    // The same across two segments' pages is fine.
    Write("eboot.bin", RelocModule({{0x3FFC, R_RELATIVE, 0}}, {}));
    linker = std::make_unique<Linker>(memory);
    ASSERT_EQ(linker->LoadModule("/app0/eboot.bin"), 0);
    EXPECT_TRUE(linker->RelocateAllImports()) << "across two segments";
}

TEST_F(LinkerTest, HleRegistration) {
    linker = std::make_unique<Linker>(memory);
    auto& hle = linker->GetHLESymbols();
    EXPECT_EQ(hle.GetSize(), 0u);
    Libraries::InitHLELibs(&hle);
    EXPECT_EQ(hle.GetSize(), 0u) << "no libraries yet";

    RegisterFakeLib(&hle);
    ASSERT_EQ(hle.GetSize(), 4u);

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
    linker = std::make_unique<Linker>(memory);
    RegisterFakeLib(&linker->GetHLESymbols());
    linker = std::make_unique<Linker>(memory);
    EXPECT_EQ(linker->GetHLESymbols().GetSize(), 0u) << "a new linker starts empty";
}
