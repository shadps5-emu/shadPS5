// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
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
