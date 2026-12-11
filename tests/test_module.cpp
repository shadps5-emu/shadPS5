// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/memory.h"
#include "core/module.h"
#include "core/signals.h"
#include "core/tls.h"
#include "elf_builder.h"
#include "memory_file.h"

using namespace Core;
using Libraries::Kernel::ProsperoVirtualQueryInfo;
using TestElf::Blob;
using TestElf::Dynamic;
using TestElf::Segment;

namespace {

constexpr u32 R = 4;
constexpr u32 W = 2;
constexpr u32 X = 1;

constexpr u32 PT_LOAD_ = 1;
constexpr u32 PT_DYNAMIC_ = 2;
constexpr u32 PT_TLS_ = 7;
constexpr u32 PT_NOTE_ = 4;
constexpr u32 PT_DYNLIBDATA_ = 0x61000000;
constexpr u32 PT_PROCPARAM_ = 0x61000001;

// Dynamic tags, as the PS4 and PS5 write them.
constexpr s64 NEEDED = 1;
constexpr s64 PLTRELSZ = 2;
constexpr s64 STRTAB = 5;
constexpr s64 SYMTAB = 6;
constexpr s64 RELA = 7;
constexpr s64 RELASZ = 8;
constexpr s64 RELAENT = 9;
constexpr s64 STRSZ = 10;
constexpr s64 SYMENT = 11;
constexpr s64 INIT = 12;
constexpr s64 SONAME = 14;
constexpr s64 PLTREL = 20;
constexpr s64 JMPREL = 23;
constexpr s64 INIT_ARRAY = 25;
constexpr s64 INIT_ARRAYSZ = 27;
constexpr s64 RELACOUNT = 0x6ffffff9;
constexpr s64 SCE_ORIGINAL_FILENAME = 0x61000009;
constexpr s64 SCE_MODULE_INFO = 0x6100000d;
constexpr s64 SCE_NEEDED_MODULE = 0x6100000f;
constexpr s64 SCE_EXPORT_LIB = 0x61000013;
constexpr s64 SCE_IMPORT_LIB = 0x61000015;
constexpr s64 SCE_HASH = 0x61000025;
constexpr s64 SCE_JMPREL = 0x61000029;
constexpr s64 SCE_PLTREL = 0x6100002b;
constexpr s64 SCE_PLTRELSZ = 0x6100002d;
constexpr s64 SCE_RELA = 0x6100002f;
constexpr s64 SCE_RELASZ = 0x61000031;
constexpr s64 SCE_RELAENT = 0x61000033;
constexpr s64 SCE_STRTAB = 0x61000035;
constexpr s64 SCE_STRSZ = 0x61000037;
constexpr s64 SCE_SYMTAB = 0x61000039;
constexpr s64 SCE_SYMENT = 0x6100003b;
constexpr s64 SCE_HASHSZ = 0x6100003d;
constexpr s64 SCE_SYMTABSZ = 0x6100003f;
constexpr s64 SCE_ORIGINAL_FILENAME_1 = 0x61000041;
constexpr s64 SCE_MODULE_INFO_1 = 0x61000043;
constexpr s64 SCE_NEEDED_MODULE_1 = 0x61000045;
constexpr s64 SCE_EXPORT_LIB_1 = 0x61000047;
constexpr s64 SCE_IMPORT_LIB_1 = 0x61000049;

u8* Ptr(VAddr addr) {
    return reinterpret_cast<u8*>(addr);
}

std::vector<u8> Code() {
    std::vector<u8> code(TestElf::CODE_SIZE);
    for (u64 i = 0; i < code.size(); ++i) {
        code[i] = TestElf::CodeByte(i);
    }
    return code;
}

const std::vector<u8> DATA = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

// Code at 0, then data with 0x5FF0 bytes of zeros after it from 0x4000: 0xC000 bytes in all.
std::vector<Segment> Segments() {
    return {
        {PT_LOAD_, R | X, 0, Code()},
        {PT_LOAD_, R | W, 0x4000, DATA, 0x6000},
    };
}

// The module loads the guest's memory singleton; every test gives back what it took.
class ModuleTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    std::unique_ptr<Module> Load(std::vector<u8> bytes, const char* name = "eboot.bin") {
        return std::make_unique<Module>(memory, name,
                                        std::make_unique<TestElf::MemoryFile>(std::move(bytes)),
                                        max_tls_index, 0);
    }

    u64 FlexibleUsed() const {
        return memory->GetTotalFlexibleSize() - memory->GetAvailableFlexibleSize();
    }

    ProsperoVirtualQueryInfo Query(VAddr addr) {
        ProsperoVirtualQueryInfo info{};
        EXPECT_EQ(memory->VirtualQuery(addr, 0, &info), PROSPERO_OK) << std::hex << addr;
        return info;
    }

    MemoryManager* memory = nullptr;
    u32 max_tls_index = 0;
};

// A module with a dynamic segment, and the given segments after it.
std::vector<u8> WithDynamic(const Dynamic& dynamic, std::vector<Segment> extra = {},
                            const TestElf::Options& options = {}) {
    auto segments = Segments();
    segments.push_back({PT_DYNAMIC_, R, 0, dynamic.Bytes()});
    for (auto& segment : extra) {
        segments.push_back(std::move(segment));
    }
    return TestElf::MakeModule(segments, options);
}

// A PS4 module's dynamic data: strings first, then a symbol and three relocations.
struct Ps4Data {
    Blob data;
    u64 kernel, libc, eboot, prx, file, strsz, symtab, rela, jmprel;
    static constexpr u64 SYMBOLS = 7;
    static constexpr u64 EXPORTED = 0x10;

    // A symbol table entry.
    void Symbol(u64 name, u8 bind, u8 type, u64 value) {
        data.Add(name, 4);
        data.Add(u64(bind << 4 | type), 1);
        data.Add(0, 1);
        data.Add(0, 2);
        data.Add(value);
        data.Add(0);
    }

    Ps4Data() {
        data.AddString("");
        kernel = data.AddString("libkernel");
        libc = data.AddString("libc");
        eboot = data.AddString("eboot");
        prx = data.AddString("libkernel.prx");
        file = data.AddString("eboot.bin");
        // Library and module IDs: B is libkernel, BB libc, A the module itself.
        const u64 imported_function = data.AddString("importedFunc#B#B");
        const u64 imported_object = data.AddString("importedObj#BB#B");
        const u64 exported = data.AddString("exportedFunc#A#A");
        const u64 local = data.AddString("localFunc#B#B");
        const u64 untyped = data.AddString("untyped#B#B");
        const u64 plain = data.AddString("plainName");
        strsz = data.bytes.size();
        data.Pad((data.bytes.size() + 7) & ~u64{7});
        symtab = data.bytes.size();
        Symbol(0, 0, 0, 0);
        Symbol(imported_function, 1 /*global*/, 2 /*function*/, 0);
        Symbol(imported_object, 2 /*weak*/, 1 /*object*/, 0);
        Symbol(exported, 1, 2, EXPORTED);
        Symbol(local, 0 /*local*/, 2, 0);
        Symbol(untyped, 1, 0 /*no type*/, 0);
        Symbol(plain, 1, 2, 0);
        rela = data.Add(0x4000);
        data.Add(8);
        data.Add(0);
        data.Add(0x4008);
        data.Add(8);
        data.Add(0);
        jmprel = data.Add(0x4010);
        data.Add(7);
        data.Add(0);
    }

    Dynamic Tags(bool with_libc = true) const {
        Dynamic dynamic;
        dynamic.Tag(SCE_STRTAB, 0)
            .Tag(SCE_STRSZ, strsz)
            .Tag(SCE_SYMTAB, symtab)
            .Tag(SCE_SYMTABSZ, SYMBOLS * 24)
            .Tag(SCE_SYMENT, 24)
            .Tag(SCE_HASH, symtab)
            .Tag(SCE_HASHSZ, 8)
            .Tag(SCE_RELA, rela)
            .Tag(SCE_RELASZ, 48)
            .Tag(SCE_RELAENT, 24)
            .Tag(SCE_JMPREL, jmprel)
            .Tag(SCE_PLTRELSZ, 24)
            .Tag(SCE_PLTREL, RELA)
            .Tag(INIT, 0x10)
            .Tag(NEEDED, prx)
            .Tag(SCE_ORIGINAL_FILENAME, file)
            .Tag(SCE_MODULE_INFO, TestElf::ModuleValue(eboot, 1, 2, 0))
            .Tag(SCE_NEEDED_MODULE, TestElf::ModuleValue(kernel, 1, 1, 1))
            .Tag(SCE_IMPORT_LIB, TestElf::LibraryValue(kernel, 1, 1))
            .Tag(SCE_IMPORT_LIB, TestElf::LibraryValue(libc, 1, with_libc ? 0x41 : 0x42))
            .Tag(SCE_EXPORT_LIB, TestElf::LibraryValue(eboot, 1, 0));
        return dynamic;
    }

    Segment DataSegment() const {
        return {PT_DYNLIBDATA_, R, 0, data.bytes};
    }
};

// The same for a PS5 module. As in PS5 eboots, the tables are in a no-access segment that
// starts on the last page of the data.
constexpr u64 TABLES = 0xA010;

Dynamic Ps5Tags(const Ps4Data& d) {
    Dynamic dynamic;
    dynamic.Tag(STRTAB, TABLES)
        .Tag(STRSZ, d.strsz)
        .Tag(SYMTAB, TABLES + d.symtab)
        .Tag(SCE_SYMTABSZ, Ps4Data::SYMBOLS * 24) // PS5 modules have it too
        .Tag(SYMENT, 24)
        .Tag(RELA, TABLES + d.rela)
        .Tag(RELASZ, 48)
        .Tag(RELAENT, 24)
        .Tag(RELACOUNT, 2)
        .Tag(JMPREL, TABLES + d.jmprel)
        .Tag(PLTRELSZ, 24)
        .Tag(PLTREL, RELA)
        .Tag(INIT, 0x10)
        .Tag(SONAME, d.prx)
        .Tag(SCE_ORIGINAL_FILENAME_1, d.file)
        .Tag(SCE_MODULE_INFO_1, TestElf::ModuleValue(d.eboot, 1, 2, 0))
        .Tag(SCE_NEEDED_MODULE_1, TestElf::ModuleValue(d.kernel, 1, 1, 1))
        .Tag(SCE_IMPORT_LIB_1, TestElf::LibraryValue(d.kernel, 1, 1))
        .Tag(SCE_IMPORT_LIB_1, TestElf::LibraryValue(d.libc, 1, 0x41))
        .Tag(SCE_EXPORT_LIB_1, TestElf::LibraryValue(d.eboot, 1, 0));
    return dynamic;
}

// The tags with the first tag's value changed.
Dynamic Replaced(Dynamic dynamic, s64 tag, u64 value) {
    auto& bytes = dynamic.blob.bytes;
    for (u64 at = 0; at < bytes.size(); at += 16) {
        s64 found;
        std::memcpy(&found, bytes.data() + at, sizeof(found));
        if (found == tag) {
            TestElf::Put(bytes, at + 8, value, 8);
            break;
        }
    }
    return dynamic;
}

Segment Ps5Tables(const Ps4Data& d) {
    return {PT_LOAD_, 0, TABLES, d.data.bytes, 0x4000};
}

} // namespace

TEST_F(ModuleTest, LoadsTheSegments) {
    const auto module = Load(TestElf::MakeModule(Segments()));
    ASSERT_TRUE(module->IsValid());
    const VAddr base = module->GetBaseAddress();
    EXPECT_GE(base, 0x400000u) << "executables load from 0x400000";
    EXPECT_EQ(module->aligned_base_size, 0xC000u);
    EXPECT_EQ(module->GetEntryAddress(), base + TestElf::ENTRY);
    EXPECT_EQ(FlexibleUsed(), 0xC000u) << "a game's segments are flexible memory";

    EXPECT_EQ(std::vector<u8>(Ptr(base), Ptr(base) + TestElf::CODE_SIZE), Code());
    EXPECT_EQ(std::vector<u8>(Ptr(base + 0x4000), Ptr(base + 0x4010)), DATA);
    for (u64 i = 0x10; i < 0x6000; ++i) {
        ASSERT_EQ(Ptr(base + 0x4000)[i], 0) << "memory past the data is zero, at " << std::hex << i;
    }

    const auto code = Query(base);
    EXPECT_EQ(code.start, base);
    EXPECT_EQ(code.end, base + 0x4000);
    EXPECT_EQ(code.protection, static_cast<s32>(MemoryProt::CpuRead | MemoryProt::CpuExec));
    EXPECT_TRUE(code.is_flexible);
    EXPECT_STREQ(code.name, "eboot.bin");
    const auto data = Query(base + 0x4000);
    EXPECT_EQ(data.end, base + 0xC000);
    EXPECT_EQ(data.protection, static_cast<s32>(MemoryProt::CpuReadWrite));

    const auto info = module->GetModuleInfo();
    ASSERT_EQ(info.num_segments, 2u);
    EXPECT_EQ(info.segments[1].address, base + 0x4000);
    EXPECT_EQ(info.segments[1].size, 0x8000u);
    EXPECT_EQ(info.segments[1].prot, static_cast<s32>(MemoryProt::CpuReadWrite));
}

TEST_F(ModuleTest, ModuleInfoReportsReadOnlyProtection) {
    auto segments = Segments();
    segments[1].flags = R;
    const auto module = Load(TestElf::MakeModule(segments));
    ASSERT_TRUE(module->IsValid());
    const auto info = module->GetModuleInfo();
    ASSERT_EQ(info.num_segments, 2u);
    EXPECT_EQ(info.segments[1].prot, static_cast<s32>(MemoryProt::CpuRead));
}

TEST_F(ModuleTest, ModuleInfoExcludesPs5LoaderSegments) {
    const Ps4Data data;
    const auto ps5 = Load(WithDynamic(Ps5Tags(data), {Ps5Tables(data)}));
    ASSERT_TRUE(ps5->IsValid());
    const auto info = ps5->GetModuleInfo();
    ASSERT_EQ(info.num_segments, 2u);
    EXPECT_EQ(info.segments[0].address, ps5->GetBaseAddress());
    EXPECT_EQ(info.segments[1].address, ps5->GetBaseAddress() + 0x4000);

    TestElf::Options ps4_options;
    ps4_options.abi_version = 0;
    const auto ps4 = Load(WithDynamic(data.Tags(), {data.DataSegment()}, ps4_options));
    ASSERT_TRUE(ps4->IsValid());
    EXPECT_EQ(ps4->GetModuleInfo().num_segments, 3u);
}

TEST_F(ModuleTest, MissingSelfLibraryVersionIsNotAnError) {
    TestElf::Options options;
    options.type = 0xFE18;
    auto self = TestElf::MakeSelf(options);
    constexpr u64 phdr = 0x20 + 0x20 * 3 + 0x40 + 56;
    TestElf::Put(self, phdr, 0x6FFFFF01, 4);
    TestElf::Put(self, phdr + 8, TestElf::PROCPARAM_OFFSET + TestElf::PROCPARAM_SIZE, 8);
    TestElf::Put(self, 0x20 + 0x20, 0, 8);

    const auto saved_log_dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
    const auto log_dir = std::filesystem::temp_directory_path() / "shadps5_missing_self_libversion";
    std::filesystem::create_directories(log_dir);
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, log_dir);
    Common::Log::Setup("module.txt");
    const auto module = Load(std::move(self), "libGame.prx");
    Common::Log::Shutdown();
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log_dir);

    std::ifstream log_file(log_dir / "module.txt");
    EXPECT_TRUE(log_file.is_open());
    const std::string log{std::istreambuf_iterator<char>{log_file}, {}};
    log_file.close();
    std::filesystem::remove(log_dir / "module.txt");
    std::filesystem::remove(log_dir);
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(log.find("Unable to read SCE Library Version segment"), std::string::npos);
    EXPECT_EQ(log.find("No SELF segment holds"), std::string::npos);
}

TEST_F(ModuleTest, GivesItsMemoryBack) {
    VAddr base = 0;
    {
        const auto module = Load(TestElf::MakeModule(Segments()));
        ASSERT_TRUE(module->IsValid());
        base = module->GetBaseAddress();
        std::memset(Ptr(base + 0x4000), 0xAB, 0x8000);
    }
    EXPECT_EQ(FlexibleUsed(), 0u);

    // The next module gets zeroed memory, not what the last one left.
    const auto module = Load(TestElf::MakeModule(Segments()));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(Ptr(module->GetBaseAddress() + 0x4000)[0x10], 0);
}

TEST_F(ModuleTest, ModulesGetTheirOwnPlace) {
    TestElf::Options library;
    library.type = 0xFE18;
    const auto first = Load(TestElf::MakeModule(Segments()));
    const auto second = Load(TestElf::MakeModule(Segments()));
    const auto lib = Load(TestElf::MakeModule(Segments(), library), "libgame.prx");
    ASSERT_TRUE(first->IsValid());
    ASSERT_TRUE(second->IsValid());
    ASSERT_TRUE(lib->IsValid());
    EXPECT_GE(second->GetBaseAddress(), first->GetBaseAddress() + 0xC000);
    EXPECT_GE(lib->GetBaseAddress(), 0x80000000u) << "game libraries load from 0x80000000";
    EXPECT_TRUE(lib->IsSharedLib());
    EXPECT_EQ(FlexibleUsed(), 3 * 0xC000u);
}

TEST_F(ModuleTest, NotEnoughFlexibleMemory) {
    // Leave room for the code, not for the data.
    const u64 fill = memory->GetAvailableFlexibleSize() - 0x4000;
    void* filler = nullptr;
    ASSERT_EQ(memory->MapMemory(&filler, 0, fill, MemoryProt::CpuReadWrite, MemoryMapFlags::NoFlags,
                                VMAType::Flexible, "filler"),
              PROSPERO_OK);

    const auto module = Load(TestElf::MakeModule(Segments()));
    EXPECT_FALSE(module->IsValid());
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), 0x4000u) << "the code's memory came back";

    ASSERT_EQ(memory->UnmapMemory(reinterpret_cast<VAddr>(filler), fill), PROSPERO_OK);
}

TEST_F(ModuleTest, BrokenModules) {
    using TestElf::PhdrField;
    const struct {
        u64 at;
        u64 value;
        const char* what;
        int size = 8;
    } changes[] = {
        {PhdrField(0, 32), 0x50, "more data than memory"},
        {PhdrField(1, 16), 0, "overlapping segments"},
        {PhdrField(1, 16), 0x20, "overlapping inside a page"},
        {PhdrField(1, 16), 0xFFFFFFFFFFFFC000, "past the end of the address space"},
        {PhdrField(1, 40), 0x400000000, "bigger than the PS5's memory"},
        {PhdrField(1, 48), 0x3000, "alignment not a power of two"},
        {PhdrField(1, 8), 0x10000, "data past the end of the file"},
        {0x18, 0xC000, "entry point outside"},
    };
    for (const auto& change : changes) {
        auto bytes = TestElf::MakeModule(Segments());
        TestElf::Put(bytes, change.at, change.value, change.size);
        const auto module = Load(bytes);
        EXPECT_FALSE(module->IsValid()) << change.what;
        EXPECT_EQ(FlexibleUsed(), 0u) << change.what;
    }

    auto nothing = TestElf::MakeModule(Segments());
    TestElf::Put(nothing, PhdrField(0, 0), PT_NOTE_, 4);
    TestElf::Put(nothing, PhdrField(1, 0), PT_NOTE_, 4);
    EXPECT_FALSE(Load(nothing)->IsValid()) << "nothing to load";
    EXPECT_FALSE(Load({1, 2, 3})->IsValid()) << "not an ELF";
    EXPECT_FALSE(Load(TestElf::MakeSelf({}, true, true))->IsValid()) << "encrypted";
}

TEST_F(ModuleTest, ParamsAndTls) {
    auto segments = Segments();
    segments.push_back({PT_PROCPARAM_, R, 0x4000, DATA});
    segments.push_back({PT_TLS_, R, 0x4008, {1, 2, 3, 4, 5, 6, 7, 8}, 0x20, 16});
    max_tls_index = 3;
    const auto module = Load(TestElf::MakeModule(segments));
    ASSERT_TRUE(module->IsValid());
    const VAddr base = module->GetBaseAddress();
    EXPECT_EQ(module->GetProcParam(), base + 0x4000);
    EXPECT_EQ(module->tls.modid, 4u);
    EXPECT_EQ(max_tls_index, 4u);
    EXPECT_EQ(module->tls.image_virtual_addr, base + 0x4008);
    EXPECT_EQ(module->tls.init_image_size, 8u);
    EXPECT_EQ(module->tls.image_size, 0x20u);
    EXPECT_EQ(module->tls.align, 16u);

    // More initial data than the image holds: only the image's part initializes it.
    segments.back() = {PT_TLS_, R, 0x4000, DATA, 0xC, 4};
    const auto bigger = Load(TestElf::MakeModule(segments));
    ASSERT_TRUE(bigger->IsValid());
    EXPECT_EQ(bigger->tls.init_image_size, 0xCu);
}

TEST_F(ModuleTest, ParamsAndTlsOutside) {
    const std::vector<Segment> cases[] = {
        {{PT_TLS_, R, 0xB000, DATA, 0x2000}},
        {{PT_TLS_, R, 0x4000, DATA, 0x20, 3}},
        {{PT_PROCPARAM_, R, 0xC000, DATA}},
        {{PT_PROCPARAM_, R, 0x4000, DATA}, {PT_PROCPARAM_, R, 0x4000, DATA}},
        {{0x61000002 /*PT_SCE_MODULE_PARAM*/, R, 0x10000, DATA}},
    };
    for (const auto& extra : cases) {
        auto segments = Segments();
        segments.insert(segments.end(), extra.begin(), extra.end());
        const auto module = Load(TestElf::MakeModule(segments));
        EXPECT_FALSE(module->IsValid()) << std::hex << extra[0].type << " at " << extra[0].vaddr;
        EXPECT_EQ(FlexibleUsed(), 0u);
    }
}

TEST_F(ModuleTest, NoAccessSegments) {
    auto segments = Segments();
    segments.push_back({PT_LOAD_, 0, 0xC000, DATA});
    const auto ps5 = Load(TestElf::MakeModule(segments));
    ASSERT_TRUE(ps5->IsValid());
    const auto tables = Query(ps5->GetBaseAddress() + 0xC000);
    EXPECT_EQ(tables.protection, static_cast<s32>(MemoryProt::CpuReadWrite | MemoryProt::CpuExec))
        << "a PS5 module's no-access segment stays accessible";
    EXPECT_FALSE(tables.is_flexible) << "and isn't flexible memory";
    EXPECT_EQ(FlexibleUsed(), 0xC000u);

    TestElf::Options ps4;
    ps4.abi_version = 0;
    const auto old = Load(TestElf::MakeModule(segments, ps4));
    ASSERT_TRUE(old->IsValid());
    EXPECT_EQ(Query(old->GetBaseAddress() + 0xC000).protection, 0);
    EXPECT_EQ(FlexibleUsed(), 0xC000u + 0x10000u) << "a PS4 module's is";
}

TEST_F(ModuleTest, SegmentsSharingAPage) {
    // As in PS5 eboots: the data's last page is also the no-access segment's first.
    auto segments = Segments();
    segments.push_back({PT_LOAD_, 0, 0xA010, DATA, 0x4000});
    // And one that starts inside a page of its own.
    segments.push_back({PT_LOAD_, R, 0x10010, DATA});
    const auto module = Load(TestElf::MakeModule(segments));
    ASSERT_TRUE(module->IsValid());
    const VAddr base = module->GetBaseAddress();
    // shadPS4 size a segment from its start: 0x10010 + 0x4000, on pages.
    EXPECT_EQ(module->aligned_base_size, 0x18000u);
    EXPECT_EQ(std::vector<u8>(Ptr(base + 0xA010), Ptr(base + 0xA020)), DATA);
    EXPECT_EQ(std::vector<u8>(Ptr(base + 0x4000), Ptr(base + 0x4010)), DATA);
    EXPECT_EQ(Ptr(base + 0xA00F)[0], 0);

    const auto shared = Query(base + 0xA010);
    EXPECT_EQ(shared.protection, static_cast<s32>(MemoryProt::CpuReadWrite))
        << "the shared page is the data's";
    EXPECT_TRUE(shared.is_flexible);
    const auto own = Query(base + 0xC000);
    EXPECT_EQ(own.start, base + 0xC000);
    EXPECT_EQ(own.end, base + 0x10000);
    EXPECT_EQ(own.protection, static_cast<s32>(MemoryProt::CpuReadWrite | MemoryProt::CpuExec));
    EXPECT_FALSE(own.is_flexible);
    Ptr(base + 0xFFFF)[0] = 1; // mapped to its end

    const auto last = Query(base + 0x10010);
    EXPECT_EQ(last.start, base + 0x10000);
    EXPECT_EQ(last.protection, static_cast<s32>(MemoryProt::CpuRead));
    EXPECT_EQ(std::vector<u8>(Ptr(base + 0x10010), Ptr(base + 0x10020)), DATA);
    EXPECT_EQ(FlexibleUsed(), 0x14000u);
}

TEST_F(ModuleTest, Ps4DynamicInfo) {
    const Ps4Data d;
    const auto module = Load(WithDynamic(d.Tags(), {d.DataSegment()}));
    ASSERT_TRUE(module->IsValid());
    const auto& info = module->dynamic_info;
    const u8* data = module->m_dynamic_data.data();

    EXPECT_EQ(reinterpret_cast<const u8*>(info.str_table), data);
    EXPECT_EQ(info.str_table_size, d.strsz);
    EXPECT_EQ(reinterpret_cast<const u8*>(info.symbol_table), data + d.symtab);
    EXPECT_EQ(info.symbol_table_total_size, Ps4Data::SYMBOLS * 24);
    EXPECT_EQ(reinterpret_cast<const u8*>(info.hash_table), data + d.symtab);
    EXPECT_EQ(reinterpret_cast<const u8*>(info.relocation_table), data + d.rela);
    EXPECT_EQ(reinterpret_cast<const u8*>(info.jmp_relocation_table), data + d.jmprel);
    EXPECT_EQ(info.relocation_table_size, 48u);
    EXPECT_EQ(info.jmp_relocation_table_size, 24u);
    EXPECT_EQ(info.jmp_relocation_type, RELA);
    EXPECT_EQ(info.init_virtual_addr, 0x10u);
    ASSERT_EQ(info.needed.size(), 1u);
    EXPECT_STREQ(info.needed[0], "libkernel.prx");
    EXPECT_EQ(info.filename, "eboot.bin");

    ASSERT_EQ(module->GetExportModules().size(), 1u);
    EXPECT_EQ(module->GetExportModules()[0].name, "eboot");
    EXPECT_EQ(module->GetExportModules()[0].version_major, 1);
    EXPECT_EQ(module->GetExportModules()[0].version_minor, 2);
    EXPECT_STREQ(module->GetModuleInfo().name.data(), "eboot.sprx");
    ASSERT_EQ(module->GetImportModules().size(), 1u);
    EXPECT_EQ(module->GetImportModules()[0].name, "libkernel");
    EXPECT_EQ(module->GetImportModules()[0].enc_id, "B");
    ASSERT_EQ(module->GetImportLibs().size(), 2u);
    EXPECT_EQ(module->GetImportLibs()[1].name, "libc");
    EXPECT_EQ(module->GetImportLibs()[1].enc_id, "BB");
    ASSERT_EQ(module->GetExportLibs().size(), 1u);
    EXPECT_EQ(module->GetExportLibs()[0].enc_id, "A");

    std::vector<u64> offsets;
    module->ForEachRelocation(
        [&](const elf_relocation* rel, u32, bool) { offsets.push_back(rel->rel_offset); });
    EXPECT_EQ(offsets, (std::vector<u64>{0x4000, 0x4008, 0x4010}));
    EXPECT_EQ(module->rela_bits.size(), 1u);
}

TEST_F(ModuleTest, Ps5DynamicInfo) {
    const Ps4Data d;
    const auto module = Load(WithDynamic(Ps5Tags(d), {Ps5Tables(d)}));
    ASSERT_TRUE(module->IsValid());
    const auto& info = module->dynamic_info;
    const VAddr tables = module->GetBaseAddress() + TABLES;

    EXPECT_EQ(reinterpret_cast<VAddr>(info.str_table), tables) << "in the loaded module";
    EXPECT_EQ(info.str_table_size, d.strsz);
    EXPECT_EQ(reinterpret_cast<VAddr>(info.symbol_table), tables + d.symtab);
    EXPECT_EQ(info.symbol_table_entries_size, 24u);
    EXPECT_EQ(reinterpret_cast<VAddr>(info.relocation_table), tables + d.rela);
    EXPECT_EQ(reinterpret_cast<VAddr>(info.jmp_relocation_table), tables + d.jmprel);
    EXPECT_EQ(info.relocation_table_size, 48u);
    EXPECT_EQ(info.relocation_table_entries_size, 24u);
    EXPECT_EQ(info.relative_relocation_count, 2u);
    EXPECT_EQ(info.jmp_relocation_table_size, 24u);
    EXPECT_EQ(info.jmp_relocation_type, RELA);
    EXPECT_EQ(info.so_name, "libkernel.prx");
    EXPECT_EQ(info.filename, "eboot.bin");

    ASSERT_EQ(module->GetExportModules().size(), 1u);
    EXPECT_STREQ(module->GetModuleInfo().name.data(), "eboot.sprx");
    ASSERT_EQ(module->GetImportModules().size(), 1u);
    EXPECT_EQ(module->GetImportModules()[0].name, "libkernel");
    ASSERT_EQ(module->GetImportLibs().size(), 2u);
    EXPECT_EQ(module->GetImportLibs()[1].enc_id, "BB");
    ASSERT_EQ(module->GetExportLibs().size(), 1u);
    EXPECT_EQ(module->GetExportLibs()[0].name, "eboot");

    u32 count = 0;
    module->ForEachRelocation([&](const elf_relocation*, u32, bool) { ++count; });
    EXPECT_EQ(count, 3u);
}

TEST_F(ModuleTest, Symbols) {
    const Ps4Data d;
    const std::vector<u8> modules[] = {
        WithDynamic(d.Tags(), {d.DataSegment()}),
        WithDynamic(Ps5Tags(d), {Ps5Tables(d)}),
    };
    for (const auto& bytes : modules) {
        const auto module = Load(bytes);
        ASSERT_TRUE(module->IsValid());

        // Global and weak functions and objects with three-part names; the rest are skipped.
        const auto imports = module->import_sym.GetSymbols();
        ASSERT_EQ(imports.size(), 2u);
        EXPECT_EQ(imports[0].symbol.name, "importedFunc");
        EXPECT_EQ(imports[0].symbol.library, "libkernel");
        EXPECT_EQ(imports[0].symbol.library_version, 1);
        EXPECT_EQ(imports[0].symbol.module, "libkernel");
        EXPECT_EQ(imports[0].symbol.type, Loader::SymbolType::Function);
        EXPECT_EQ(imports[0].virtual_address, 0u);
        EXPECT_EQ(imports[1].symbol.name, "importedObj");
        EXPECT_EQ(imports[1].symbol.library, "libc");
        EXPECT_EQ(imports[1].symbol.type, Loader::SymbolType::Object);

        const auto exports = module->export_sym.GetSymbols();
        ASSERT_EQ(exports.size(), 1u);
        EXPECT_EQ(exports[0].symbol.name, "exportedFunc");
        EXPECT_EQ(exports[0].symbol.library, "eboot");
        EXPECT_EQ(exports[0].symbol.module, "eboot");
        const VAddr exported = module->GetBaseAddress() + Ps4Data::EXPORTED;
        EXPECT_EQ(exports[0].virtual_address, exported);
        EXPECT_EQ(module->FindByNid("exportedFunc"), reinterpret_cast<void*>(exported));
        EXPECT_EQ(module->FindByNid("importedFunc"), nullptr) << "only exports";

        Loader::SymbolResolver wanted{};
        wanted.name = "exportedFunc";
        wanted.library = "eboot";
        wanted.module = "eboot";
        wanted.library_version = 9; // ignored, as on the console
        const auto* found = module->export_sym.FindSymbol(wanted);
        ASSERT_NE(found, nullptr);
        EXPECT_EQ(found->virtual_address, exported);
        wanted.library = "libc";
        EXPECT_EQ(module->export_sym.FindSymbol(wanted), nullptr);

        EXPECT_EQ(module->FindLibrary("BB")->name, "libc");
        EXPECT_EQ(module->FindLibrary("A")->name, "eboot");
        EXPECT_EQ(module->FindLibrary("")->name, "eboot") << "the first export";
        EXPECT_EQ(module->FindLibrary("C"), nullptr);
        EXPECT_EQ(module->FindModule("B")->name, "libkernel");
        EXPECT_EQ(module->FindModule("")->name, "eboot");
    }
}

TEST_F(ModuleTest, NoExportsToFind) {
    const auto module = Load(TestElf::MakeModule(Segments()));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(module->FindLibrary(""), nullptr) << "shadPS4 reads past an empty list here";
    EXPECT_EQ(module->FindModule(""), nullptr);
    EXPECT_EQ(module->import_sym.GetSize(), 0u);
}

TEST_F(ModuleTest, BrokenSymbols) {
    const Ps4Data d;
    auto outside = d;
    TestElf::Put(outside.data.bytes, d.symtab + 3 * 24 + 8, 0xC000, 8); // the export's address
    const struct {
        std::vector<u8> bytes;
        const char* what;
    } cases[] = {
        {WithDynamic(d.Tags(false), {d.DataSegment()}), "a library the module doesn't have"},
        {WithDynamic(d.Tags(), {outside.DataSegment()}), "an export outside the module"},
        {WithDynamic(Replaced(d.Tags(), SCE_STRSZ, d.file + 10), {d.DataSegment()}),
         "names past the string table"},
        {WithDynamic(Replaced(d.Tags(), SCE_SYMTABSZ, Ps4Data::SYMBOLS * 24 - 1),
                     {d.DataSegment()}),
         "part of a symbol"},
    };
    for (const auto& test : cases) {
        const auto module = Load(test.bytes);
        EXPECT_FALSE(module->IsValid()) << test.what;
        EXPECT_EQ(FlexibleUsed(), 0u) << test.what;
    }
}

TEST_F(ModuleTest, Ps4AndPs5TagsForTheSameThing) {
    const Ps4Data d;
    const std::pair<s64, u64> extra[] = {
        {STRTAB, TABLES},
        {SCE_NEEDED_MODULE_1, TestElf::ModuleValue(d.kernel, 1, 1, 1)},
        {SCE_ORIGINAL_FILENAME_1, d.file},
    };
    for (const auto& [tag, value] : extra) {
        Dynamic dynamic = d.Tags();
        dynamic.Tag(tag, value);
        const auto module = Load(WithDynamic(dynamic, {d.DataSegment(), Ps5Tables(d)}));
        EXPECT_FALSE(module->IsValid()) << std::hex << tag;
        EXPECT_EQ(FlexibleUsed(), 0u);
    }
}

TEST_F(ModuleTest, BrokenDynamicInfo) {
    const Ps4Data d;
    const struct {
        Dynamic dynamic;
        const char* what;
    } cases[] = {
        {Dynamic{}.Tag(SCE_STRTAB, 0).Tag(SCE_STRSZ, d.strsz).Tag(NEEDED, d.strsz),
         "name past the string table"},
        {Dynamic{}.Tag(SCE_STRTAB, 0).Tag(SCE_STRSZ, d.file + 3).Tag(NEEDED, d.file),
         "name without its terminator"},
        {Dynamic{}.Tag(NEEDED, d.prx), "name without a string table"},
        {Dynamic{}.Tag(SCE_NEEDED_MODULE, TestElf::ModuleValue(d.kernel, 1, 1, 1)),
         "module name without a string table"},
        {Dynamic{}.Tag(SCE_STRTAB, 8).Tag(SCE_STRSZ, d.data.bytes.size()),
         "string table past the dynamic data"},
        {Dynamic{}.Tag(SCE_RELA, d.rela).Tag(SCE_RELASZ, 25), "part of a relocation"},
        {Dynamic{}.Tag(SCE_JMPREL, d.jmprel).Tag(SCE_PLTRELSZ, 23), "part of a jump slot"},
        {Dynamic{}.Tag(SCE_JMPREL, d.jmprel).Tag(SCE_PLTRELSZ, 48), "jump slots past the data"},
        {Dynamic{}.Tag(STRTAB, 0xC000 - 4).Tag(STRSZ, 8), "PS5 string table past the module"},
        {Dynamic{}.Tag(STRTAB, ~u64{0}).Tag(STRSZ, 8), "PS5 string table far away"},
        {Dynamic{}.Tag(INIT, 0x20000), "init outside the module"},
        {Dynamic{}.Tag(INIT_ARRAY, 0xBFF8).Tag(INIT_ARRAYSZ, 16), "init array past the module"},
    };
    for (const auto& test : cases) {
        const auto module = Load(WithDynamic(test.dynamic, {d.DataSegment()}));
        EXPECT_FALSE(module->IsValid()) << test.what;
        EXPECT_EQ(FlexibleUsed(), 0u) << test.what;
    }

    // The same, right.
    const Dynamic good[] = {
        Dynamic{}.Tag(SCE_STRTAB, 0).Tag(SCE_STRSZ, d.strsz).Tag(NEEDED, d.file),
        Dynamic{}.Tag(SCE_STRTAB, 8).Tag(SCE_STRSZ, d.data.bytes.size() - 8),
        Dynamic{}.Tag(STRTAB, 0xC000 - 8).Tag(STRSZ, 8),
        Dynamic{}.Tag(INIT_ARRAY, 0xBFF8).Tag(INIT_ARRAYSZ, 8),
    };
    for (const auto& dynamic : good) {
        EXPECT_TRUE(Load(WithDynamic(dynamic, {d.DataSegment()}))->IsValid());
    }
}

TEST_F(ModuleTest, DynamicWithoutEnd) {
    const Ps4Data d;
    auto tags = d.Tags().Bytes();
    tags.resize(tags.size() - 16); // no DT_NULL
    auto segments = Segments();
    segments.push_back({PT_DYNAMIC_, R, 0, tags});
    segments.push_back(d.DataSegment());
    const auto module = Load(TestElf::MakeModule(segments));
    ASSERT_TRUE(module->IsValid()) << "the segment's end ends the tags";
    EXPECT_EQ(module->GetExportLibs().size(), 1u);
}

TEST_F(ModuleTest, LongModuleName) {
    Blob strings;
    strings.AddString("");
    const std::string long_name(300, 'm');
    const u64 name = strings.AddString(long_name.c_str());
    Dynamic dynamic;
    dynamic.Tag(SCE_STRTAB, 0)
        .Tag(SCE_STRSZ, strings.bytes.size())
        .Tag(SCE_MODULE_INFO, TestElf::ModuleValue(name, 1, 0, 0));
    const auto module = Load(WithDynamic(dynamic, {{PT_DYNLIBDATA_, R, 0, strings.bytes}}));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(module->GetExportModules()[0].name, long_name);
    EXPECT_EQ(std::string(module->GetModuleInfo().name.data()), std::string(255, 'm'))
        << "the kernel's name is cut to fit";
}

namespace {

// Guest code that uses the TCB through fs, as PS5 games and libc do, and some that doesn't.
// clang-format off
	const std::vector<u8> FS_CODE = {
		// 0x00: mov rax, fs:[0], with the 66 prefixes the eboots have; ret
		0x66, 0x66, 0x66, 0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0xC3,
		// 0x0D: libc's fatal error code: mov dword fs:[0x28], 0xA002000B; mov rax, fs:[0x28]; ret
		0x64, 0xC7, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, 0x0B, 0x00, 0x02, 0xA0,
		0x64, 0x48, 0x8B, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, 0xC3,
		// 0x23: mov fs:[0x30], rdi; mov rax, rdi; xor rax, fs:[0x30]; ret
		0x64, 0x48, 0x89, 0x3C, 0x25, 0x30, 0x00, 0x00, 0x00, 0x48, 0x89, 0xF8,
		0x64, 0x48, 0x33, 0x04, 0x25, 0x30, 0x00, 0x00, 0x00, 0xC3,
		// 0x39: mov r11, fs:[0]; xor eax, eax; cmp r11, fs:[0]; sete al; ret
		0x64, 0x4C, 0x8B, 0x1C, 0x25, 0x00, 0x00, 0x00, 0x00, 0x31, 0xC0,
		0x64, 0x4C, 0x3B, 0x1C, 0x25, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x94, 0xC0, 0xC3,
		// 0x51: not the TCB through fs: mov rax, gs:[0]; mov rax, fs:[0x100];
		// mov dword fs:[0x40], 1; ret
		0x65, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x01, 0x00, 0x00,
		0x64, 0xC7, 0x04, 0x25, 0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xC3,
	};
// clang-format on
constexpr u64 FS_READ = 0x00, FS_STORE = 0x0D, FS_STORE_REG = 0x23, FS_CMP = 0x39, NOT_TCB = 0x51;

// Whether this host's fs is patched to gs when a module loads (Linux), or to a trampoline when
// the code first runs (Windows, macOS). On an Apple Silicon Mac the tests run under Rosetta 2,
// where the first run of each patched place is slow.
#if defined(__x86_64__) && !defined(_WIN32) && !defined(__APPLE__)
constexpr bool PATCHES_FS = true;
constexpr bool PATCHES_FS_WHEN_RUN = false;

// The host's stack guard, which glibc keeps at fs:[0x28].
u64 HostStackGuard() {
    u64 guard = 0;
    asm volatile("mov %%fs:0x28, %0" : "=r"(guard));
    return guard;
}
#else
constexpr bool PATCHES_FS = false;
#if defined(_WIN32) || (defined(__APPLE__) && defined(__x86_64__))
constexpr bool PATCHES_FS_WHEN_RUN = true;
#else
constexpr bool PATCHES_FS_WHEN_RUN = false;
#endif

u64 HostStackGuard() {
    return 0;
}
#endif

std::vector<u8> FsModule() {
    auto segments = Segments();
    segments[0].data = FS_CODE;
    // The same bytes as data aren't code.
    segments[1].data = FS_CODE;
    return TestElf::MakeModule(segments);
}

std::vector<u8> Bytes(VAddr at, u64 size) {
    const auto* p = reinterpret_cast<const u8*>(at);
    return {p, p + size};
}

// The code's bytes, with the fs prefix of the instruction at each offset swapped for gs.
std::vector<u8> WithGs(u64 from, u64 size, std::initializer_list<u64> prefixes) {
    std::vector<u8> bytes(FS_CODE.begin() + from, FS_CODE.begin() + from + size);
    for (const u64 at : prefixes) {
        EXPECT_EQ(bytes[at - from], 0x64);
        bytes[at - from] = 0x65;
    }
    return bytes;
}

} // namespace

TEST_F(ModuleTest, FsAccessesPatched) {
    if constexpr (!PATCHES_FS) {
        GTEST_SKIP() << "fs isn't patched when a module loads on this host";
    }
    const auto module = Load(FsModule());
    ASSERT_TRUE(module->IsValid());
    const VAddr code = module->GetBaseAddress();

    // The same instruction through gs, with no prefixes left over, then nops to the same length.
    const std::vector<u8> read = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00};
    EXPECT_EQ(Bytes(code + FS_READ, read.size()), read);
    EXPECT_EQ(Bytes(code + FS_READ + 9, 4), (std::vector<u8>{0x0F, 0x1F, 0x00, 0xC3}))
        << "a 3-byte nop, and the next instruction where it was";

    EXPECT_EQ(Bytes(code + FS_STORE, 0x23 - FS_STORE),
              WithGs(FS_STORE, 0x23 - FS_STORE, {0x0D, 0x19}));
    EXPECT_EQ(Bytes(code + FS_STORE_REG, FS_CMP - FS_STORE_REG),
              WithGs(FS_STORE_REG, FS_CMP - FS_STORE_REG, {0x23, 0x2F}));
    EXPECT_EQ(Bytes(code + FS_CMP, NOT_TCB - FS_CMP),
              WithGs(FS_CMP, NOT_TCB - FS_CMP, {0x39, 0x44}));
    EXPECT_EQ(Bytes(code + NOT_TCB, FS_CODE.size() - NOT_TCB),
              std::vector<u8>(FS_CODE.begin() + NOT_TCB, FS_CODE.end()))
        << "gs, and fs past the TCB";
    EXPECT_EQ(Bytes(code + 0x4000, FS_CODE.size()), FS_CODE) << "data isn't patched";
}

TEST_F(ModuleTest, FsAccessesReachTheTcb) {
    if constexpr (!PATCHES_FS && !PATCHES_FS_WHEN_RUN) {
        GTEST_SKIP() << "fs is patched on this host in a later step";
    }
    const auto module = Load(FsModule());
    ASSERT_TRUE(module->IsValid());
    const VAddr code = module->GetBaseAddress();

    std::thread([&] {
        Tcb tcb{};
        tcb.tcb_self = &tcb;
        tcb.tcb_canary = 0xDEADBEEF54321ABC;
        SetTcbBase(&tcb);
        const u64 host_guard = HostStackGuard();

        using Guest = u64(PS5_SYSV_ABI*)(u64);
        const auto call = [&](u64 at, u64 arg = 0) {
            return reinterpret_cast<Guest>(code + at)(arg);
        };
        EXPECT_EQ(call(FS_READ), reinterpret_cast<u64>(&tcb));
        EXPECT_EQ(call(FS_STORE), 0xDEADBEEFA002000Bu) << "the error code in the TCB's canary";
        EXPECT_EQ(tcb.tcb_canary, 0xDEADBEEFA002000Bu);
        EXPECT_EQ(call(FS_STORE_REG, 0x1234), 0u);
        EXPECT_EQ(reinterpret_cast<u64>(tcb.tcb_fiber), 0x1234u) << "the TCB's field at 0x30";
        EXPECT_EQ(call(FS_CMP), 1u);

        EXPECT_EQ(HostStackGuard(), host_guard) << "the host's stack guard wasn't touched";
    }).join();
}

TEST_F(ModuleTest, PatchedAgainWhenLoadedAgain) {
    if constexpr (!PATCHES_FS) {
        GTEST_SKIP() << "fs isn't patched when a module loads on this host";
    }
    VAddr first_base = 0;
    {
        const auto module = Load(FsModule());
        first_base = module->GetBaseAddress();
    }
    // The same place, after the first one went.
    const auto module = Load(FsModule());
    ASSERT_EQ(module->GetBaseAddress(), first_base);
    EXPECT_EQ(Bytes(module->GetBaseAddress() + FS_STORE, 1), std::vector<u8>{0x65});
}

namespace {

constexpr u64 TRAMPOLINE_SIZE = 0x800000;

// Access violations, counted by a handler that runs before the patches' one.
std::atomic<int> g_faults = 0;
bool CountFaults(void*, void*) {
    g_faults++;
    return false;
}

// The instruction at code is a near jump into [area, area + size).
bool JumpsInto(VAddr code, VAddr area, u64 size) {
    const auto* p = reinterpret_cast<const u8*>(code);
    if (p[0] != 0xE9) {
        return false;
    }
    s32 rel = 0;
    std::memcpy(&rel, p + 1, sizeof(rel));
    const VAddr target = code + 5 + static_cast<s64>(rel);
    return target >= area && target < area + size;
}

} // namespace

TEST_F(ModuleTest, TrampolineArea) {
#if !defined(__x86_64__) && !defined(_M_X64)
    GTEST_SKIP() << "the trampolines are x86-64 code";
#endif
    const auto module = Load(TestElf::MakeModule(Segments()));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(FlexibleUsed(), 0xC000u) << "the module, not its trampolines";
    const VAddr area = module->GetBaseAddress() + module->aligned_base_size;
    const auto info = Query(area);
    EXPECT_EQ(info.start, area) << "right after the module";
    EXPECT_EQ(info.end, area + TRAMPOLINE_SIZE);
    EXPECT_FALSE(info.is_flexible);
    EXPECT_EQ(std::string(info.name), "eboot.bin");
    EXPECT_EQ(info.protection, 7) << "read, write, execute";
}

TEST_F(ModuleTest, FsAccessesPatchedWhenRun) {
    if constexpr (!PATCHES_FS_WHEN_RUN) {
        GTEST_SKIP() << "fs isn't patched when the code runs on this host";
    }
    const auto module = Load(FsModule());
    ASSERT_TRUE(module->IsValid());
    const VAddr code = module->GetBaseAddress();
    const VAddr area = code + module->aligned_base_size;
    EXPECT_EQ(Bytes(code, FS_CODE.size()), FS_CODE) << "nothing patched before it runs";
    Signals::Instance()->RegisterAccessViolationHandler(CountFaults, 0);

    std::thread([&] {
        Tcb tcb{};
        tcb.tcb_self = &tcb;
        SetTcbBase(&tcb);
        using Guest = u64(PS5_SYSV_ABI*)(u64);
        const auto call = [&](u64 at, u64 arg = 0) {
            return reinterpret_cast<Guest>(code + at)(arg);
        };

        g_faults = 0;
        EXPECT_EQ(call(FS_READ), reinterpret_cast<u64>(&tcb));
        EXPECT_EQ(g_faults, 1) << "fs:[0] faults once, then it's patched";
        call(FS_STORE);
        call(FS_STORE_REG, 1);
        call(FS_CMP);
        EXPECT_EQ(g_faults, 7) << "each of the 7 instructions once";

        // Every fs instruction is now a jump to its trampoline.
        for (const u64 at : {FS_READ, FS_STORE, FS_STORE + 12, FS_STORE_REG, FS_STORE_REG + 12,
                             FS_CMP, FS_CMP + 11}) {
            EXPECT_TRUE(JumpsInto(code + at, area, TRAMPOLINE_SIZE)) << std::hex << at;
        }
        EXPECT_EQ(Bytes(code + NOT_TCB, 9),
                  std::vector<u8>(FS_CODE.begin() + NOT_TCB, FS_CODE.begin() + NOT_TCB + 9))
            << "gs isn't patched";

        // No faults the second time.
        g_faults = 0;
        EXPECT_EQ(call(FS_READ), reinterpret_cast<u64>(&tcb));
        EXPECT_EQ(call(FS_STORE), 0xA002000Bu | (u64{0} << 32));
        EXPECT_EQ(call(FS_CMP), 1u);
        EXPECT_EQ(g_faults, 0);
    }).join();
}

TEST_F(ModuleTest, PatchedWhenRunAgainAfterLoadingAgain) {
    if constexpr (!PATCHES_FS_WHEN_RUN) {
        GTEST_SKIP() << "fs isn't patched when the code runs on this host";
    }
    VAddr first_base = 0;
    std::thread([&] {
        Tcb tcb{};
        tcb.tcb_self = &tcb;
        SetTcbBase(&tcb);
        using Guest = u64(PS5_SYSV_ABI*)(u64);
        {
            const auto module = Load(FsModule());
            first_base = module->GetBaseAddress();
            EXPECT_EQ(reinterpret_cast<Guest>(first_base + FS_READ)(0),
                      reinterpret_cast<u64>(&tcb));
        }
        const auto module = Load(FsModule());
        ASSERT_EQ(module->GetBaseAddress(), first_base);
        EXPECT_EQ(Bytes(first_base, FS_CODE.size()), FS_CODE) << "a fresh copy";
        EXPECT_EQ(reinterpret_cast<Guest>(first_base + FS_READ)(0), reinterpret_cast<u64>(&tcb))
            << "patched again, with a trampoline in the new area";
    }).join();
}

// --- EH frames --------------------------------------------------------------------

namespace {

constexpr u32 PT_GNU_EH_FRAME_ = 0x6474E550;

// A module whose data segment starts with an EH frame header pointing at frame.
std::vector<u8> ModuleWithEhFrame(u64 frame, u64 header_vaddr = 0x4000, u8 version = 1) {
    const s32 rel = static_cast<s32>(static_cast<s64>(frame) - static_cast<s64>(0x4000 + 4));
    std::vector<u8> header = {version, 0x1B, 0x03, 0x3B, 0, 0, 0, 0, 1, 0, 0, 0};
    std::memcpy(header.data() + 4, &rel, 4);
    auto segments = Segments();
    segments[1].data = header;
    segments.push_back({PT_GNU_EH_FRAME_, R, header_vaddr, header});
    return TestElf::MakeModule(segments);
}

} // namespace

TEST_F(ModuleTest, EhFrame) {
    // The frame after the header: it runs to the end of the module.
    auto module = Load(ModuleWithEhFrame(0x4800));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(module->eh_frame_hdr_addr, 0x4000u);
    EXPECT_EQ(module->eh_frame_hdr_size, 12u);
    EXPECT_EQ(module->eh_frame_addr, 0x4800u);
    EXPECT_EQ(module->eh_frame_size, module->aligned_base_size - 0x4000);
    module.reset();

    // Before it: up to the header.
    module = Load(ModuleWithEhFrame(0x100));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(module->eh_frame_addr, 0x100u);
    EXPECT_EQ(module->eh_frame_size, 0x3F00u);
    module.reset();

    // A header outside the segments, or of another version, isn't read; the first is logged.
    const auto saved_log_dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
    const auto log_dir = std::filesystem::temp_directory_path() / "shadps5_eh_frame_outside";
    std::filesystem::create_directories(log_dir);
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, log_dir);
    Common::Log::Setup("module.txt");
    module = Load(ModuleWithEhFrame(0x100, 0x20000));
    Common::Log::Shutdown();
    Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log_dir);
    std::ifstream log_file(log_dir / "module.txt");
    const std::string log{std::istreambuf_iterator<char>{log_file}, {}};
    log_file.close();
    std::filesystem::remove_all(log_dir);
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(module->eh_frame_size, 0u);
    EXPECT_NE(log.find("The EH frame header of"), std::string::npos) << log;
    module.reset();
    module = Load(ModuleWithEhFrame(0x100, 0x4000, 2));
    ASSERT_TRUE(module->IsValid());
    EXPECT_EQ(module->eh_frame_size, 0u);
}
