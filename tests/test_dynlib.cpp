// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/aerolib/stubs.h"
#include "core/devtools/guest_code.h"
#include "core/devtools/widget/disassembler.h"
#include "core/devtools/widget/module_list.h"
#include "core/emulator_settings.h"
#include "core/exception_log.h"
#include "core/fiber_stacks.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/kernel/nid.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "elf_builder.h"
#include "imgui_text.h"

namespace fs = std::filesystem;
using namespace Core;
using TestElf::Ps5Library;
using TestElf::Ps5Module;
using TestElf::Ps5Symbol;
using TestElf::Rela;

namespace {

constexpr u64 STACK_GUARD = 0xDEADBEEF54321ABC; // libkernel's f7uOxY9mM1U

// A game folder at /app0, the HLE libraries, and execve of its eboot into the process.
class DynlibTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_dynlib_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        fs::create_directories(root / "game" / "sce_module");
        fs::create_directories(root / "log");
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("dynlib_test.txt");
        Common::Singleton<FileSys::MntPoints>::Instance()->Mount(root / "game", "/app0", true);
        Libraries::InitHLELibs(CurProc().hle_modules);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        Release();
        memory->GetVmMap().GetAslr().SetUp(false, 0);
        Common::Singleton<FileSys::MntPoints>::Instance()->UnmountAll();
        Common::Log::Shutdown();
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static DynlibsInfo& dl() {
        return CurProc().p_dynlib;
    }

    void Write(const fs::path& path, const std::vector<u8>& bytes) const {
        fs::create_directories((root / "game" / path).parent_path());
        std::ofstream(root / "game" / path, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }

    KernelError Exec(const std::vector<u8>& eboot) {
        Write("eboot.bin", eboot);
        const std::vector<std::string> args{"/app0/eboot.bin"};
        return KernExecve(CurProc(), "/app0/eboot.bin", args, {}, image);
    }

    // What the game's start does first: loads what the modules need and relocates them.
    static KernelError Link() {
        return SysDynlibProcessNeededAndRelocate(CurProc());
    }

    void Release() {
        dl().AbortExec();
        if (image.stack.stack_size != 0) {
            memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
        }
        image = {};
    }

    static LibraryInfo* Find(std::string_view name) {
        for (auto& object : dl().objects) {
            if (object.name == name) {
                return &object;
            }
        }
        return nullptr;
    }

    static u64 Read(VAddr address) {
        u64 value{};
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
        return value;
    }

    std::string Log() const {
        Common::Log::Flush();
        std::ifstream in{root / "log" / "dynlib_test.txt"};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    MemoryManager* memory = nullptr;
    fs::path root;
    fs::path saved_log;
    ExecveImage image{};
};

// Where the eboot goes when addresses aren't randomized. Windows can have its own memory there:
// then it is the first free address after.
void ExpectUsualImageBase(VAddr image_base) {
#ifdef _WIN32
    EXPECT_GE(image_base, 0x400000u);
    EXPECT_LT(image_base, 0x80000000u);
#else
    EXPECT_EQ(image_base, 0x400000u);
#endif
}

// The eboot imports from libkernel (module and library 1) and from libGame (2).
Ps5Module Eboot() {
    Ps5Module eboot;
    eboot.import_modules = {{"libkernel", 1}, {"libGame", 2}};
    eboot.import_libraries = {{"libkernel", 1}, {"libGame", 2}};
    return eboot;
}

// A library module for sce_module: funcA at 0x20, dataB at DATA and rodataC in its read-only
// data, in its library libGame.
Ps5Module GameLibrary(const char* name = "libGame") {
    Ps5Module lib;
    lib.options.type = 0xFE18;
    lib.name = name;
    lib.exports = {{"libGame", 0}};
    lib.symbols = {{"funcA", 0, 0, 2, 0x20},
                   {"dataB", 0, 0, 1, Ps5Module::DATA},
                   {"rodataC", 0, 0, 1, Ps5Module::RODATA + 0x60}};
    return lib;
}

} // namespace

TEST_F(DynlibTest, ExecLoadsThePs5Eboot) {
    auto module = Eboot();
    module.code = {0xC3, 0x11, 0x22, 0x33};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);

    const LibraryInfo* eboot = dl().libprogram;
    ASSERT_NE(eboot, nullptr);
    EXPECT_EQ(eboot->name, "eboot.bin");
    ExpectUsualImageBase(eboot->image_base);
    EXPECT_EQ(eboot->relocbase, eboot->image_base);
    EXPECT_EQ(Read(eboot->relocbase) & 0xFFFFFFFF, 0x332211C3u);
    EXPECT_EQ(image.entry_addr, eboot->relocbase + TestElf::ENTRY);
    EXPECT_EQ(eboot->proc_param_virtual_addr, eboot->relocbase + Ps5Module::RODATA);
    // The PS5's proc param: the PS4 SDK, then the PS5's.
    EXPECT_EQ(dl().sdk_version, 0x02000009u);
    EXPECT_EQ(dl().ps4_sdk_version, 0x08050001u);
    s32 version{};
    EXPECT_EQ(Libraries::Kernel::sceKernelGetCompiledSdkVersion(&version), 0);
    EXPECT_EQ(version, 0x08050001);

    // libkernel is HLE, and so is libSceLibcInternal without the firmware's libraries.
    ASSERT_NE(dl().libkernel, nullptr);
    EXPECT_TRUE(dl().libkernel->is_hle);
    EXPECT_NE(dl().libkernel->hle_process_entry, nullptr);
    ASSERT_NE(dl().libc_internal, nullptr);
    EXPECT_TRUE(dl().libc_internal->is_hle);
}

TEST_F(DynlibTest, TheInitialStack) {
    ASSERT_EQ(Exec(Eboot().Build()), KernelError::Ok);
    ASSERT_NE(image.stack.stack_base, 0u);
    EXPECT_EQ(image.stack.user_stack_top, 0x7eeffc000u);
    EXPECT_GT(image.stack.stack_base, image.stack.stack_start);
    // argc, argv, NULL, the environment, NULL, then the aux vector with the eboot's entry.
    const VAddr base = image.stack.stack_base;
    ASSERT_EQ(Read(base), 1u);
    EXPECT_STREQ(reinterpret_cast<const char*>(Read(base + 8)), "/app0/eboot.bin");
    EXPECT_EQ(Read(base + 16), 0u);
    EXPECT_EQ(Read(base + 24), 0u);
    VAddr entry = 0;
    for (VAddr aux = base + 32; Read(aux) != 0; aux += 16) {
        if (Read(aux) == static_cast<u64>(ElfAuxType::Entry)) {
            entry = Read(aux + 8);
        }
    }
    EXPECT_EQ(entry, image.entry_addr);
}

// Randomized, the eboot, its modules and the stack are elsewhere in their areas, linked as ever:
// at the same addresses for the same seed, at others for another.
TEST_F(DynlibTest, RandomizedAddresses) {
    auto module = Eboot();
    module.needed = {"libGame.prx", "libOther.prx"};
    module.symbols = {{"funcA", 2, 2}};
    module.relas = {{Ps5Module::DATA, TestElf::R_64, 1}};
    Write("sce_module/libGame.prx", GameLibrary().Build());
    Write("sce_module/libOther.prx", GameLibrary("libOther").Build());
    struct Addresses {
        VAddr eboot, game, stack;
        bool operator==(const Addresses&) const = default;
    };
    const auto run = [&](u32 seed) {
        memory->GetVmMap().GetAslr().SetUp(true, seed);
        EXPECT_EQ(Exec(module.Build()), KernelError::Ok);
        EXPECT_EQ(Link(), KernelError::Ok);
        const auto* game = Find("libGame.prx");
        Addresses out{};
        if (dl().libprogram != nullptr && game != nullptr) {
            out = {dl().libprogram->image_base, game->image_base, image.stack.user_stack_top};
            EXPECT_GE(out.eboot, PROC_IMAGE_AREA.start);
            EXPECT_LE(out.eboot + dl().libprogram->mapsize, PROC_IMAGE_AREA.end);
            EXPECT_GE(out.game, DL_AREA.start);
            EXPECT_LE(out.game + game->mapsize, DL_AREA.end);
            EXPECT_EQ(Read(dl().libprogram->relocbase + Ps5Module::DATA), game->relocbase + 0x20)
                << "funcA, where it is this time";
            EXPECT_EQ(image.entry_addr, dl().libprogram->relocbase + TestElf::ENTRY);
            EXPECT_EQ(out.stack, memory->GetVmMap().GetAslr().StackTop());
            EXPECT_EQ(image.stack.stack_start + image.stack.stack_size, out.stack);
        } else {
            ADD_FAILURE() << "not loaded";
        }
        Release();
        return out;
    };
    const Addresses first = run(1);
    const Addresses second = run(2);
    EXPECT_NE(first.eboot, 0x400000u);
    EXPECT_NE(first.game, DL_AREA.start);
    EXPECT_NE(first.eboot, second.eboot);
    EXPECT_NE(first.game, second.game);
    EXPECT_NE(first.stack, second.stack);
    EXPECT_EQ(run(1), first);
}

TEST_F(DynlibTest, SelfEboot) {
    // The SELF leaves the library version's data out, as the PS5's do.
    auto module = Eboot();
    module.libversion = true;
    ASSERT_EQ(Exec(TestElf::WrapInSelf(module.Build(), true, 0x6fffff01)), KernelError::Ok);
    ASSERT_NE(dl().libprogram, nullptr);
    EXPECT_TRUE(dl().libprogram->elf.IsSelfFile());
    EXPECT_EQ(dl().sdk_version, 0x02000009u);
    EXPECT_EQ(Link(), KernelError::Ok);
    EXPECT_EQ(Log().find("Unable to read"), std::string::npos);
}

TEST_F(DynlibTest, TheLoaderSegment) {
    ASSERT_EQ(Exec(Eboot().Build()), KernelError::Ok);
    const VAddr base = dl().libprogram->relocbase;
    // Not on a page, in data's last page: data is as it was, the tables follow it.
    EXPECT_EQ(Read(base + Ps5Module::DATA), TestElf::UNTOUCHED);
    EXPECT_EQ(std::string_view{reinterpret_cast<const char*>(base + Ps5Module::LOADER + 1)},
              "eboot");
    // Its pages after data's stay readable and writable.
    u32 prot{};
    VAddr start{}, end{};
    ASSERT_EQ(memory->QueryProtection(base + 0x10000, &start, &end, &prot), KernelError::Ok);
    EXPECT_EQ(static_cast<MemoryProt>(prot), MemoryProt::CpuReadWrite);
    EXPECT_EQ(start, base + 0x10000);
}

TEST_F(DynlibTest, Ps5Tags) {
    auto module = GameLibrary();
    module.options.type = 0xFE10;
    module.needed = {"libSceSomething.prx"};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    const LibraryInfo* eboot = dl().libprogram;
    // DT_SCE_MODULE_INFO_1, DT_SCE_ORIGINAL_FILENAME_1 and DT_SCE_EXPORT_LIB_1.
    EXPECT_EQ(std::string_view{eboot->info.name.data()}, "libGame.sprx");
    EXPECT_EQ(eboot->original_filename, "libGame.prx");
    ASSERT_NE(eboot->GetSubLib(0), nullptr);
    EXPECT_EQ(eboot->ObjGetStr(eboot->GetSubLib(0)->name_offset), "libGame");
    EXPECT_TRUE(eboot->GetSubLib(0)->exported);
    ASSERT_NE(eboot->GetSubModule(0), nullptr);
    EXPECT_EQ(eboot->ObjGetStr(eboot->GetSubModule(0)->name_offset), "libGame");
    // DT_PLTGOT holds an address; there's no fingerprint.
    EXPECT_EQ(eboot->pltgot, eboot->relocbase + Ps5Module::PLTGOT);
    for (const u8 byte : eboot->info.fingerprint) {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_NE(eboot->needed.begin(), eboot->needed.end());
    EXPECT_EQ(eboot->needed.begin()->name, "libSceSomething.prx");
}

TEST_F(DynlibTest, BrokenTables) {
    const s64 required[] = {4 /*HASH*/,
                            5 /*STRTAB*/,
                            6 /*SYMTAB*/,
                            7 /*RELA*/,
                            23 /*JMPREL*/,
                            3 /*PLTGOT*/,
                            0x6100003f /*SYMTABSZ*/,
                            0x6100003d /*HASHSZ*/,
                            9 /*RELAENT*/,
                            20 /*PLTREL*/};
    for (const s64 tag : required) {
        auto module = Eboot();
        module.drop = {tag};
        EXPECT_NE(Exec(module.Build()), KernelError::Ok) << std::hex << tag;
        EXPECT_EQ(dl().libprogram, nullptr) << std::hex << tag;
        Release();
    }
    // Tables outside the loader segment, a PLTREL that isn't RELA, an entry size that's wrong.
    const std::pair<s64, u64> wrong[] = {
        {5, 0x100}, {6, Ps5Module::LOADER + 0x10000}, {20, 17}, {11, 16}, {9, 16}};
    for (const auto& [tag, value] : wrong) {
        auto module = Eboot();
        module.drop = {tag};
        module.extra = {{tag, value}};
        EXPECT_NE(Exec(module.Build()), KernelError::Ok) << std::hex << tag;
        Release();
    }
}

TEST_F(DynlibTest, NoLoaderSegment) {
    // With access: it's not where the loader finds the tables, and there's no
    // PT_SCE_DYNLIBDATA.
    for (const u32 flags : {4u, 2u, 1u}) {
        auto module = Eboot();
        module.loader_flags = flags;
        EXPECT_NE(Exec(module.Build()), KernelError::Ok) << flags;
        EXPECT_EQ(dl().libprogram, nullptr) << flags;
        Release();
    }
}

TEST_F(DynlibTest, Relocations) {
    auto module = Eboot();
    module.symbols = {
        {"f7uOxY9mM1U", 1, 1, 1},    // 1: libkernel's stack guard, an object
        {"959qrazPIrg", 1, 1},       // 2: sceKernelGetProcParam
        {"missingNid0", 2, 2},       // 3: nothing has it
        {"local", 0, 0, 2, 0x10, 0}, // 4: the eboot's own, local
    };
    module.relas = {
        {Ps5Module::DATA, TestElf::R_64, 1},
        {Ps5Module::DATA + 8, TestElf::R_RELATIVE, 0, Ps5Module::RODATA + 0x60},
        {Ps5Module::DATA + 16, TestElf::R_GLOB_DAT, 4},
        {Ps5Module::RELRO, TestElf::R_RELATIVE, 0, 0x10},
    };
    module.jmprels = {
        {Ps5Module::PLTGOT, TestElf::R_JUMP_SLOT, 2},
        {Ps5Module::PLTGOT + 8, TestElf::R_JUMP_SLOT, 3},
    };
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    const VAddr base = dl().libprogram->relocbase;

    // An import from the HLE libkernel.
    EXPECT_EQ(Read(Read(base + Ps5Module::DATA)), STACK_GUARD);
    // Into read-only data, which the PS4's modules don't have.
    EXPECT_EQ(Read(base + Ps5Module::DATA + 8), base + Ps5Module::RODATA + 0x60);
    EXPECT_EQ(Read(base + Ps5Module::DATA + 16), base + 0x10);
    EXPECT_EQ(Read(base + Ps5Module::RELRO), base + 0x10);

    // The jump slots are bound now: an HLE function, and a stub for what nothing has.
    using GetProcParam = void*(PS5_SYSV_ABI*)();
    const auto get_proc_param = reinterpret_cast<GetProcParam>(Read(base + Ps5Module::PLTGOT));
    EXPECT_EQ(reinterpret_cast<VAddr>(get_proc_param()), base + Ps5Module::RODATA);
    EXPECT_EQ(Read(base + Ps5Module::PLTGOT + 8), AeroLib::GetStub("missingNid0"));
}

// As Unity's games import them: from libkernel, in a library of their own.
TEST_F(DynlibTest, ImportsSyncOnAddress) {
    auto module = Eboot();
    module.import_libraries.push_back({"libkernel_sync_on_address", 3});
    module.symbols = {{"Hc4CaR6JBL0", 3, 1}, {"q2y-wDIVWZA", 3, 1}};
    module.jmprels = {
        {Ps5Module::PLTGOT, TestElf::R_JUMP_SLOT, 1},
        {Ps5Module::PLTGOT + 8, TestElf::R_JUMP_SLOT, 2},
    };
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    const VAddr got = dl().libprogram->relocbase + Ps5Module::PLTGOT;
    ASSERT_NE(Read(got), AeroLib::GetStub("Hc4CaR6JBL0"));
    ASSERT_NE(Read(got + 8), AeroLib::GetStub("q2y-wDIVWZA"));
    using Wait = s32(PS5_SYSV_ABI*)(const void*, u32, u32*, const char*);
    using Wake = s32(PS5_SYSV_ABI*)(const void*, s32);
    const u32 word = 5;
    u32 timeout = 1000;
    EXPECT_EQ(reinterpret_cast<Wait>(Read(got))(&word, 5, &timeout, "word"),
              PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(reinterpret_cast<Wake>(Read(got + 8))(&word, 1), 0);
}

TEST_F(DynlibTest, DlsymFindsTheEbootsOwnFunctions) {
    // Unity's code module asks the eboot (handle 0) for functions by name.
    const std::string same = Core::Kernel::ComputeNidString("inItsLibrary");
    const std::string other = Core::Kernel::ComputeNidString("scriptingGetMem");
    auto module = GameLibrary("eboot");
    module.options.type = 0xFE10;
    module.exports = {{"eboot", 0}, {"scripting", 1}};
    module.symbols = {{same.c_str(), 0, 0, 2, 0x20}, {other.c_str(), 1, 0, 2, 0x30}};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    const VAddr base = dl().libprogram->relocbase;
    void* address = nullptr;
    EXPECT_EQ(SysDynlibDlsym(CurProc(), 0, "inItsLibrary", &address), KernelError::Ok);
    EXPECT_EQ(reinterpret_cast<VAddr>(address), base + 0x20);
    EXPECT_EQ(SysDynlibDlsym(CurProc(), 0, "scriptingGetMem", &address), KernelError::Ok);
    EXPECT_EQ(reinterpret_cast<VAddr>(address), base + 0x30);
    EXPECT_EQ(SysDynlibDlsym(CurProc(), 0, "notThere", &address), KernelError::Srch);
    EXPECT_NE(Log().find("'notThere' ("), std::string::npos);
}

TEST_F(DynlibTest, DlsymGivesTheMemoryFunctionAnEbootLacks) {
    auto module = Eboot();
    module.symbols = {{"LwG8g3niqwA", 1, 1}};
    module.jmprels = {{Ps5Module::PLTGOT, TestElf::R_JUMP_SLOT, 1}};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    using Dlsym = s32(PS5_SYSV_ABI*)(s32, const char*, void**);
    using GetMem = void*(PS5_SYSV_ABI*)(u32, u64);
    const auto dlsym =
        reinterpret_cast<Dlsym>(Read(dl().libprogram->relocbase + Ps5Module::PLTGOT));
    void* address = nullptr;
    EXPECT_EQ(dlsym(0, "somethingElse", &address), PROSPERO_KERNEL_ERROR_ESRCH);
    EXPECT_EQ(address, nullptr);
    ASSERT_EQ(dlsym(0, "scriptingGetMem", &address), PROSPERO_OK);
    ASSERT_NE(address, nullptr);
    // As IL2CPP's garbage collector asks for it: aligned, and cleared.
    auto* memory_block = static_cast<u8*>(reinterpret_cast<GetMem>(address)(0x1000, 0x40000));
    ASSERT_NE(memory_block, nullptr);
    EXPECT_EQ(reinterpret_cast<VAddr>(memory_block) % 0x4000, 0u);
    EXPECT_EQ(memory_block[0], 0);
    memory_block[0x3FFFF] = 1;
    // The only direct memory there is, unmapped with it.
    EXPECT_EQ(Libraries::Kernel::sceKernelReleaseDirectMemory(0, 0x40000), PROSPERO_OK);
}

TEST_F(DynlibTest, GnuRelroIsReadOnlyOnceRelocated) {
    auto module = Eboot();
    module.relas = {{Ps5Module::RELRO, TestElf::R_RELATIVE, 0, 0x10}};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    const LibraryInfo* eboot = dl().libprogram;
    EXPECT_EQ(eboot->relro_addr, eboot->relocbase + Ps5Module::RELRO);
    EXPECT_EQ(eboot->relro_size, 0x4000u);
    ASSERT_EQ(Link(), KernelError::Ok);
    u32 prot{};
    ASSERT_EQ(memory->QueryProtection(eboot->relro_addr, nullptr, nullptr, &prot), KernelError::Ok);
    EXPECT_EQ(static_cast<MemoryProt>(prot), MemoryProt::CpuRead);
    EXPECT_EQ(Read(eboot->relro_addr), eboot->relocbase + 0x10);

    // Without PT_GNU_RELRO it's data, and stays writable.
    Release();
    module.gnu_relro = false;
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    EXPECT_EQ(dl().libprogram->relro_addr, 0u);
}

TEST_F(DynlibTest, UnwindTableInTheReadOnlyData) {
    auto eboot = Eboot();
    eboot.needed = {"libGame.prx"};
    eboot.unwind_table = true;
    auto library = GameLibrary();
    library.unwind_table = true;
    Write("sce_module/libGame.prx", library.Build());
    ASSERT_EQ(Exec(eboot.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);

    // The game's C++ runtime can't unwind through a module that has no table address.
    const auto* game = Find("libGame.prx");
    ASSERT_NE(game, nullptr);
    for (const auto* object : {static_cast<const LibraryInfo*>(dl().libprogram), game}) {
        Libraries::Kernel::ProsperoModuleInfoForUnwind info{};
        info.st_size = sizeof(info);
        ASSERT_EQ(Libraries::Kernel::sceKernelGetModuleInfoForUnwind(object->mapbase, 1, &info),
                  PROSPERO_OK);
        EXPECT_EQ(info.eh_frame_hdr_addr, object->relocbase + TestElf::Ps5Module::UNWIND_HEADER);
        EXPECT_EQ(info.eh_frame_addr, object->relocbase + TestElf::Ps5Module::UNWIND_TABLE);
        EXPECT_EQ(info.eh_frame_size, 0x1cu);
        EXPECT_EQ(info.seg0_addr, object->mapbase);
    }
}

TEST_F(DynlibTest, DataSpansEveryWritableSegment) {
    // With PT_GNU_RELRO, data is the last segment only.
    auto module = Eboot();
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    const LibraryInfo* eboot = dl().libprogram;
    EXPECT_EQ(eboot->data_addr, eboot->relocbase + Ps5Module::DATA);
    EXPECT_EQ(eboot->data_size, 0x4000u);

    // Without it, as homebrew has it, the GOT and what's relocated can be in the first writable
    // segment: data runs from there to the end of the last one.
    Release();
    module.gnu_relro = false;
    module.drop = {3 /*DT_PLTGOT*/};
    module.extra = {{3, Ps5Module::RELRO + 0x10}};
    module.relas = {{Ps5Module::RELRO + 0x20, TestElf::R_RELATIVE, 0, 0x40}};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    eboot = dl().libprogram;
    EXPECT_EQ(eboot->data_addr, eboot->relocbase + Ps5Module::RELRO);
    EXPECT_EQ(eboot->data_size, Ps5Module::DATA + 0x4000 - Ps5Module::RELRO);
    EXPECT_EQ(eboot->pltgot, eboot->relocbase + Ps5Module::RELRO + 0x10);
    ASSERT_EQ(Link(), KernelError::Ok);
    EXPECT_EQ(Read(eboot->relocbase + Ps5Module::RELRO + 0x20), eboot->relocbase + 0x40);

    // A GOT outside every writable segment is still refused.
    Release();
    module.extra = {{3, Ps5Module::RODATA + 0x10}};
    module.relas = {};
    EXPECT_EQ(Exec(module.Build()), KernelError::NoExec);
}

TEST_F(DynlibTest, UnsupportedRelocation) {
    auto module = Eboot();
    module.relas = {{Ps5Module::DATA, 37 /*R_X86_64_IRELATIVE*/, 0}};
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    EXPECT_NE(Link(), KernelError::Ok);
    EXPECT_NE(Log().find("Unsupported relocation type 37"), std::string::npos);
}

TEST_F(DynlibTest, NeededModules) {
    auto module = Eboot();
    module.needed = {"libGame.prx", "libSceSystem.prx", "libkernel.prx", "libRoot.prx", "a/b.prx"};
    module.symbols = {{"funcA", 2, 2}, {"dataB", 2, 2, 1}, {"rodataC", 2, 2, 1}};
    module.relas = {{Ps5Module::DATA, TestElf::R_64, 1},
                    {Ps5Module::DATA + 8, TestElf::R_64, 2},
                    {Ps5Module::DATA + 16, TestElf::R_64, 3}};
    Write("sce_module/libGame.prx", GameLibrary().Build());
    // sce_module comes first.
    Write("libGame.prx", {1, 2, 3});
    // Not in sce_module: in /app0.
    Write("libRoot.prx", GameLibrary("libRoot").Build());
    // libkernel is HLE, whatever the game has.
    Write("sce_module/libkernel.prx", {1, 2, 3});
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    // execve loads only the eboot and libkernel.
    EXPECT_EQ(Find("libGame.prx"), nullptr);

    ASSERT_EQ(Link(), KernelError::Ok);
    const LibraryInfo* game = Find("libGame.prx");
    ASSERT_NE(game, nullptr);
    EXPECT_EQ(game->lib_path, "/app0/sce_module/libGame.prx");
    EXPECT_NE(game->id, 0);
    const LibraryInfo* other = Find("libRoot.prx");
    ASSERT_NE(other, nullptr);
    EXPECT_EQ(other->lib_path, "/app0/libRoot.prx");
    EXPECT_EQ(Find("libSceSystem.prx"), nullptr);
    EXPECT_EQ(Find("libkernel.prx"), nullptr);
    const std::string log = Log();
    EXPECT_NE(log.find("Loaded /app0/sce_module/libGame.prx at 0x"), std::string::npos);
    EXPECT_NE(log.find("Left to HLE: libSceSystem.prx, libkernel.prx"), std::string::npos);
    EXPECT_NE(log.find("needs 'a/b.prx', which is not a module's name"), std::string::npos);

    // The eboot's imports come from it, its read-only data too.
    const VAddr data = dl().libprogram->relocbase + Ps5Module::DATA;
    EXPECT_EQ(Read(data), game->relocbase + 0x20);
    EXPECT_EQ(Read(data + 8), game->relocbase + Ps5Module::DATA);
    EXPECT_EQ(Read(data + 16), game->relocbase + Ps5Module::RODATA + 0x60);

    // They're the eboot's: in its DAG, and started with it at the game's start.
    const auto has = [game](const Stailq<ObjListEntry>& list) {
        return std::ranges::contains(list, game, &ObjListEntry::obj);
    };
    EXPECT_TRUE(has(dl().libprogram->dagmembers));
    EXPECT_TRUE(has(dl().list_main));
}

TEST_F(DynlibTest, ModuleList) {
    Ps5Module eboot = Eboot();
    eboot.needed = {"libGame.prx"};
    Write("sce_module/libGame.prx", GameLibrary().Build());
    ASSERT_EQ(Exec(eboot.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    Core::Devtools::Widget::ModuleList list;
    list.open = true;
    const std::string text = TestImGui::DrawnText([&] { list.Draw(); });
    EXPECT_NE(text.find("| libGame.prx | Game Module | LLE |"), std::string::npos) << text;
    EXPECT_NE(text.find("| libkernel.sprx | System Module | HLE |"), std::string::npos) << text;
    EXPECT_EQ(text.find("eboot.bin"), std::string::npos) << text;

    // A module is listed once, however often it's added; as LLE and HLE, it's listed twice.
    Core::Devtools::Widget::ModuleList::AddModule("libGame.prx", false, true);
    Core::Devtools::Widget::ModuleList::AddModule("libGame.prx", false, true);
    const std::string again = TestImGui::DrawnText([&] { list.Draw(); });
    const auto count = [](const std::string& in, const std::string& what) {
        size_t n = 0;
        for (auto at = in.find(what); at != std::string::npos; at = in.find(what, at + 1)) {
            ++n;
        }
        return n;
    };
    EXPECT_EQ(count(again, "| libGame.prx |"), 1u) << again;
    Core::Devtools::Widget::ModuleList::AddModule("libGame.prx", false, false);
    const std::string both = TestImGui::DrawnText([&] { list.Draw(); });
    EXPECT_EQ(count(both, "| libGame.prx |"), 2u) << both;
    EXPECT_NE(both.find("| libGame.prx | Game Module | HLE |"), std::string::npos) << both;
}

TEST_F(DynlibTest, DescribeSymbolName) {
    Ps5Module eboot = Eboot();
    eboot.needed = {"libGame.prx"};
    Write("sce_module/libGame.prx", GameLibrary().Build());
    ASSERT_EQ(Exec(eboot.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    const LibraryInfo* game = nullptr;
    for (const auto& object : dl().objects) {
        if (object.name == "libGame.prx") {
            game = &object;
        }
    }
    ASSERT_NE(game, nullptr);
    ASSERT_NE(game->rel_data, nullptr);
    const std::string_view strings{game->rel_data->str_table, game->rel_data->str_table_size};
    // Its symbols are "nid#L#M": the library they name is given.
    const auto func = strings.find("funcA#");
    ASSERT_NE(func, std::string_view::npos);
    EXPECT_EQ(game->DescribeSymbolName(func), "funcA (libGame)");
    // A string without one, its module name, is the NID itself.
    const auto name = strings.find(std::string_view{"libGame\0", 8});
    ASSERT_NE(name, std::string_view::npos);
    EXPECT_EQ(game->DescribeSymbolName(name), "libGame");
    // Past the table, nothing.
    EXPECT_EQ(game->DescribeSymbolName(game->rel_data->str_table_size), "");
}

TEST_F(DynlibTest, DevtoolsDisassembler) {
    Ps5Module eboot = Eboot();
    // call +5, mov eax, 1, ret
    eboot.code = {0xE8, 0x05, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
    ASSERT_EQ(Exec(eboot.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    const LibraryInfo* module = dl().libprogram;
    ASSERT_NE(module, nullptr);

    const auto modules = Core::Devtools::GuestCode::ListModules(dl());
    ASSERT_EQ(modules.size(), 1u) << "the HLE libraries have no code to show";
    const auto& listed = modules.front();
    EXPECT_EQ(listed.name, "eboot.bin");
    EXPECT_EQ(listed.base, module->relocbase);
    EXPECT_EQ(listed.entry, module->relocbase + TestElf::ENTRY);
    ASSERT_FALSE(listed.code.empty());
    EXPECT_EQ(listed.code.front().start, module->relocbase);

    const auto reader = Core::Devtools::GuestCode::LiveReader(dl(), *Core::Memory::Instance());
    const auto lines = Core::Devtools::GuestCode::Disassemble(reader, module->relocbase, 3);
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_TRUE(lines[0].is_branch);
    EXPECT_TRUE(lines[0].is_call);
    EXPECT_EQ(lines[0].target, module->relocbase + 10);
    EXPECT_EQ(lines[0].comment, "eboot.bin+0xa");
    EXPECT_EQ(lines[1].length, 5u);
    EXPECT_NE(lines[1].text.find("mov eax"), std::string::npos) << lines[1].text;
    EXPECT_NE(lines[2].text.find("ret"), std::string::npos) << lines[2].text;
    EXPECT_FALSE(lines[0].patched);

    // Outside the code, nothing is read.
    u8 byte = 0;
    EXPECT_EQ(reader.read(module->relocbase + 0x10000000, &byte, 1), 0u);

    Core::Devtools::Widget::Disassembler window;
    window.open = true;
    window.GoTo(module->relocbase);
    const std::string text = TestImGui::DrawnText([&] { window.Draw(); });
    EXPECT_NE(text.find("call"), std::string::npos) << text;
    EXPECT_NE(text.find("eboot.bin+0x0"), std::string::npos) << text;
}

TEST_F(DynlibTest, NeededModulesOfNeededModules) {
    auto module = Eboot();
    module.needed = {"libGame.prx"};
    auto game = GameLibrary();
    game.needed = {"libDep.prx", "libGame.prx"};
    Write("sce_module/libGame.prx", game.Build());
    Write("sce_module/libDep.prx", GameLibrary("libDep").Build());
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    EXPECT_NE(Find("libGame.prx"), nullptr);
    EXPECT_NE(Find("libDep.prx"), nullptr);
    int loaded = 0;
    for (const auto& object : dl().objects) {
        loaded += object.name == "libGame.prx" ? 1 : 0;
    }
    EXPECT_EQ(loaded, 1) << "loaded once";
}

TEST_F(DynlibTest, NeededModuleThatCantBeLoaded) {
    auto module = Eboot();
    module.needed = {"libGame.prx"};
    Write("sce_module/libGame.prx", {1, 2, 3});
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    EXPECT_NE(Link(), KernelError::Ok);
    EXPECT_NE(Log().find("Can't load /app0/sce_module/libGame.prx"), std::string::npos);
}

TEST_F(DynlibTest, ProcParamMagic) {
    auto module = Eboot();
    module.procparam_magic = 0x12345678;
    ASSERT_EQ(Exec(module.Build()), KernelError::Ok);
    EXPECT_EQ(Link(), KernelError::NoExec);
}

TEST_F(DynlibTest, RunAgain) {
    for (int run = 0; run < 3; ++run) {
        auto module = Eboot();
        module.needed = {"libGame.prx"};
        Write("sce_module/libGame.prx", GameLibrary().Build());
        ASSERT_EQ(Exec(module.Build()), KernelError::Ok) << run;
        ASSERT_EQ(Link(), KernelError::Ok) << run;
        ExpectUsualImageBase(dl().libprogram->image_base);
        void* heap[10]{};
        dl().SetHeapApi(heap);
        Release();
        EXPECT_EQ(dl().libprogram, nullptr);
        EXPECT_EQ(dl().objects.begin(), dl().objects.end());
        EXPECT_EQ(dl().heap_api, nullptr);
        EXPECT_EQ(dl().sdk_version, 0u);
        EXPECT_EQ(dl().ps4_sdk_version, 0u);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize()) << run;
    }
}

TEST_F(DynlibTest, HleModules) {
    const auto& registry = CurProc().hle_modules;
    const auto* kernel = registry.FindModule("libkernel.sprx");
    ASSERT_NE(kernel, nullptr);
    EXPECT_EQ(kernel->name, "libkernel");
    EXPECT_EQ(kernel->entry, &Libraries::Kernel::HleProcessEntry);
    EXPECT_EQ(registry.FindModule("libkernel_debug.sprx"), kernel);
    EXPECT_EQ(registry.FindModule("libSceNgs2.sprx"), nullptr);
    EXPECT_FALSE(Libraries::IsSystemModuleLleAllowed("libSceNgs2.sprx"));

    // Every export is in libkernel's module, once per library.
    size_t exports = 0;
    for (const auto& library : kernel->libraries) {
        EXPECT_EQ(library.module, "libkernel");
        for (size_t i = 0; i < library.exports.size(); ++i) {
            for (size_t j = i + 1; j < library.exports.size(); ++j) {
                EXPECT_STRNE(library.exports[i].nid, library.exports[j].nid) << library.name;
            }
        }
        exports += library.exports.size();
    }
    EXPECT_GE(exports, 80u);
}

// --- Logging the game's exceptions ------------------------------------------------

namespace {

// What the wrapped functions got.
struct Thrown {
    u64 args[3]{};
    int calls = 0;
};
Thrown g_thrown;

void PS5_SYSV_ABI FakeThrow(u64 a0, u64 a1, u64 a2) {
    g_thrown.args[0] = a0;
    g_thrown.args[1] = a1;
    g_thrown.args[2] = a2;
    g_thrown.calls++;
}

using ThrowFn = void(PS5_SYSV_ABI*)(u64, u64, u64);

// As the game calls it. A guest-ABI caller: MinGW's GCC can't make this call from a test.
// The call stays in here, as the log is checked for where it came from.
__attribute__((noinline)) PS5_SYSV_ABI void CallAsTheGame(VAddr function, u64 a0, u64 a1, u64 a2) {
    reinterpret_cast<ThrowFn>(function)(a0, a1, a2);
    asm volatile(""); // not a tail call
}

// An Itanium type_info: a vtable, then the mangled name.
struct FakeTypeInfo {
    const void* vtable;
    const char* name;
};

// The eboot imports __cxa_throw and funcA from libGame, through its PLT. Its code at 0 calls
// rdi with the next three arguments: mov rax, rdi; mov rdi, rsi; mov rsi, rdx; mov rdx, rcx;
// sub rsp, 8; call rax; add rsp, 8; ret. The call returns to 0x12.
Ps5Module Thrower() {
    Ps5Module eboot = Eboot();
    eboot.code = {0x48, 0x89, 0xF8, 0x48, 0x89, 0xF7, 0x48, 0x89, 0xD6, 0x48, 0x89, 0xCA,
                  0x48, 0x83, 0xEC, 0x08, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x08, 0xC3};
    eboot.needed = {"libGame.prx"};
    eboot.symbols = {{"vkuuLfhnSZI", 2, 2}, {"funcA", 2, 2}};
    eboot.jmprels = {
        {Ps5Module::PLTGOT, TestElf::R_JUMP_SLOT, 1},
        {Ps5Module::PLTGOT + 8, TestElf::R_JUMP_SLOT, 2},
    };
    return eboot;
}

// libGame, with __cxa_throw at 0x10 as well.
Ps5Module ThrowingLibrary() {
    Ps5Module lib = GameLibrary();
    lib.symbols.push_back({"vkuuLfhnSZI", 0, 0, 2, 0x10});
    return lib;
}

} // namespace

TEST_F(DynlibTest, ExceptionLog) {
    Common::Log::Setup("exceptions.txt");
    const auto real = reinterpret_cast<VAddr>(&FakeThrow);
    g_thrown = {};

    // Off, as it is by default: nothing wrapped.
    EmulatorSettings.SetLogExceptions(false);
    EXPECT_EQ(Core::ExceptionLog::Hook("vkuuLfhnSZI", real), real);

    EmulatorSettings.SetLogExceptions(true);
    EXPECT_EQ(Core::ExceptionLog::Hook("funcA", real), real) << "not a throw";
    EXPECT_EQ(Core::ExceptionLog::Hook("vkuuLfhnSZI", 0), 0u) << "nothing to wrap";
    const VAddr thrower = Core::ExceptionLog::Hook("vkuuLfhnSZI", real);
    EXPECT_NE(thrower, real);
    EXPECT_EQ(Core::ExceptionLog::Hook("vkuuLfhnSZI", real), thrower) << "one wrapper";
    const VAddr rethrower = Core::ExceptionLog::Hook("ZL9FV4mJXxo", real);
    const VAddr out_of_range = Core::ExceptionLog::Hook("ozMAr28BwSY", real);
    EXPECT_NE(rethrower, thrower);

    // __cxa_throw: logged, then called with the same arguments.
    const FakeTypeInfo type{nullptr, "St12out_of_range"};
    u64 object[4] = {0x11, 0x22, 0x33, 0x44};
    CallAsTheGame(thrower, reinterpret_cast<u64>(object), reinterpret_cast<u64>(&type), 0x5678);
    EXPECT_EQ(g_thrown.calls, 1);
    EXPECT_EQ(g_thrown.args[0], reinterpret_cast<u64>(object));
    EXPECT_EQ(g_thrown.args[1], reinterpret_cast<u64>(&type));
    EXPECT_EQ(g_thrown.args[2], 0x5678u);
    const char message[] = "invalid vector<T> subscript";
    CallAsTheGame(out_of_range, reinterpret_cast<u64>(message), 0, 0);
    EXPECT_EQ(g_thrown.args[0], reinterpret_cast<u64>(message));
    CallAsTheGame(rethrower, 0, 0, 0);
    EXPECT_EQ(g_thrown.calls, 3);

    // Through the linker: the eboot's PLT import of __cxa_throw from libGame is wrapped; its
    // import of funcA isn't.
    Write("sce_module/libGame.prx", ThrowingLibrary().Build());
    ASSERT_EQ(Exec(Thrower().Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    const LibraryInfo* game = nullptr;
    for (const auto& object : dl().objects) {
        if (object.name == "libGame.prx") {
            game = &object;
        }
    }
    ASSERT_NE(game, nullptr);
    const VAddr base = dl().libprogram->relocbase;
    const VAddr bound = Read(base + Ps5Module::PLTGOT);
    EXPECT_NE(bound, game->relocbase + 0x10) << "wrapped";
    EXPECT_NE(bound, 0u);
    EXPECT_EQ(Read(base + Ps5Module::PLTGOT + 8), game->relocbase + 0x20);

    // A message in the guest's memory is logged; the type's name stays: other words aren't text.
    const VAddr data = base + Ps5Module::DATA;
    Libraries::Kernel::ProsperoVirtualQueryInfo info{};
    ASSERT_EQ(memory->VirtualQuery(data, 0, &info), KernelError::Ok);
    ASSERT_TRUE((info.protection & 2) != 0) << "writable";
    std::memcpy(reinterpret_cast<void*>(data), "parse error - unexpected end of input", 38);
    std::memcpy(reinterpret_cast<void*>(data + 0x40), "\x01\x02", 3);
    static const char host_text[] = "host memory";
    u64 with_message[4] = {0x11, reinterpret_cast<u64>(host_text), data, data + 0x40};
    CallAsTheGame(thrower, reinterpret_cast<u64>(with_message), reinterpret_cast<u64>(&type), 0);

    // From the game's code: the caller is named by its module. Text the guest can't read isn't.
    const VAddr relro = base + Ps5Module::RELRO;
    ASSERT_EQ(memory->Protect(relro, 0x4000, MemoryProt::CpuReadWrite), KernelError::Ok);
    std::memcpy(reinterpret_cast<void*>(relro), "unreadable", 11);
    ASSERT_EQ(memory->Protect(relro, 0x4000, MemoryProt::NoAccess), KernelError::Ok);
    u64 hidden[4] = {0x55, relro, 0, 0};
    const FakeTypeInfo game_type{nullptr, "St13runtime_error"};
    CallAsTheGame(base, thrower, reinterpret_cast<u64>(hidden), reinterpret_cast<u64>(&game_type));

    // Off again: bound as it is.
    EmulatorSettings.SetLogExceptions(false);
    Release();
    ASSERT_EQ(Exec(Thrower().Build()), KernelError::Ok);
    ASSERT_EQ(Link(), KernelError::Ok);
    for (const auto& object : dl().objects) {
        if (object.name == "libGame.prx") {
            game = &object;
        }
    }
    EXPECT_EQ(Read(dl().libprogram->relocbase + Ps5Module::PLTGOT), game->relocbase + 0x10)
        << "off again";

    // The reset lets the wrappers go: a new one is made.
    Core::ExceptionLog::Reset();
    EmulatorSettings.SetLogExceptions(true);
    Core::ExceptionLog::Hook("ZL9FV4mJXxo", real);
    EmulatorSettings.SetLogExceptions(false);

    Common::Log::Shutdown();
    std::ifstream in{root / "log" / "exceptions.txt"};
    const std::string log{std::istreambuf_iterator<char>(in), {}};
    EXPECT_NE(log.find("The game throws "), std::string::npos) << log;
    EXPECT_NE(log.find("St12out_of_range"), std::string::npos) << log;
#if __has_include(<cxxabi.h>)
    EXPECT_NE(log.find("std::out_of_range (St12out_of_range)"), std::string::npos)
        << "demangled: " << log;
#endif
    EXPECT_NE(log.find(fmt::format("object {:#x}, starting 0x11 0x22 0x33 0x44",
                                   reinterpret_cast<u64>(object))),
              std::string::npos)
        << log;
    EXPECT_NE(log.find("in thread (no guest thread)"), std::string::npos) << log;
    // The caller: the call in CallAsTheGame, outside the modules.
    // The type is demangled only where the host has cxxabi.h: not with clang-cl.
    const auto from = log.find(" from 0x", log.find("St12out_of_range"));
    ASSERT_NE(from, std::string::npos) << log;
    const u64 caller = std::stoull(log.substr(from + 6, 18), nullptr, 16);
    EXPECT_GT(caller, reinterpret_cast<u64>(&CallAsTheGame));
    EXPECT_LT(caller, reinterpret_cast<u64>(&CallAsTheGame) + 0x100);
    size_t made = 0;
    for (auto at = log.find("Logging the calls of ZL9FV4mJXxo"); at != std::string::npos;
         at = log.find("Logging the calls of ZL9FV4mJXxo", at + 1)) {
        made++;
    }
    EXPECT_EQ(made, 2u) << "made again after the reset";
    EXPECT_NE(log.find("The game throws std::out_of_range from "), std::string::npos) << log;
    EXPECT_NE(log.find(": invalid vector<T> subscript"), std::string::npos) << log;
    EXPECT_NE(log.find("The game rethrows from "), std::string::npos) << log;
    EXPECT_NE(log.find("Logging the calls of vkuuLfhnSZI"), std::string::npos) << log;
    EXPECT_NE(log.find("  word 2 points to \"parse error - unexpected end of input\""),
              std::string::npos)
        << log;
    EXPECT_EQ(log.find("word 3 points"), std::string::npos) << "not text: " << log;
    EXPECT_EQ(log.find("word 1 points"), std::string::npos) << "host memory isn't read: " << log;
    // Its line, whether the type is demangled or not.
    const auto runtime_error = log.find("St13runtime_error");
    ASSERT_NE(runtime_error, std::string::npos) << log;
    const auto line = log.substr(runtime_error, log.find('\n', runtime_error) - runtime_error);
    EXPECT_NE(line.find(" from eboot.bin+0x12 in thread"), std::string::npos) << line;
    EXPECT_EQ(log.find("unreadable"), std::string::npos) << "no access: " << log;
}

namespace {

struct FakeFiber {
    void* stack;
    u64 size;
    const void* option;
    u32 flags;
    u32 build_version;
    s32 result;
};

s32 PS5_SYSV_ABI FakeInitialize(void* fiber, const char*, void*, u64, void* stack, u64 size,
                                const void* option, u32 build_version) {
    auto& fake = *static_cast<FakeFiber*>(fiber);
    fake = {stack, size, option, 0, build_version, fake.result};
    return fake.result;
}

s32 PS5_SYSV_ABI FakeInitializeWithFlags(void* fiber, const char*, void*, u64, void* stack,
                                         u64 size, const void* option, u32 flags,
                                         u32 build_version) {
    auto& fake = *static_cast<FakeFiber*>(fiber);
    fake = {stack, size, option, flags, build_version, fake.result};
    return fake.result;
}

s32 PS5_SYSV_ABI FakeFinalize(void* fiber) {
    return static_cast<FakeFiber*>(fiber)->result;
}

} // namespace

// A fiber with a small stack gets a bigger one, until it's let go.
TEST(FiberStacksTest, SmallStacksAreReplaced) {
    using Core::FiberStacks::Hook;
    const auto initialize = reinterpret_cast<decltype(&FakeInitialize)>(
        Hook("hVYD7Ou2pCQ", reinterpret_cast<VAddr>(&FakeInitialize)));
    const auto initialize_with_flags = reinterpret_cast<decltype(&FakeInitializeWithFlags)>(
        Hook("7+OJIpko9RY", reinterpret_cast<VAddr>(&FakeInitializeWithFlags)));
    const auto finalize = reinterpret_cast<decltype(&FakeFinalize)>(
        Hook("JeNX5F-NzQU", reinterpret_cast<VAddr>(&FakeFinalize)));
    EXPECT_EQ(Hook("a0LLrZWac0M", 0x1234), 0x1234u) << "not one that makes a fiber";
    EXPECT_EQ(Hook("hVYD7Ou2pCQ", 0), 0u);

    alignas(16) u8 small[0x2000];
    FakeFiber fiber{};
    ASSERT_EQ(initialize(&fiber, "small", nullptr, 0, small, sizeof(small), small, 7), 0);
    EXPECT_NE(fiber.stack, small);
    EXPECT_EQ(reinterpret_cast<u64>(fiber.stack) % 16, 0u);
    EXPECT_EQ(fiber.size, sizeof(small) + 128 * 1024);
    EXPECT_EQ(fiber.option, small);
    EXPECT_EQ(fiber.build_version, 7u);
    std::memset(fiber.stack, 0x5A, fiber.size);

    // One that runs can't be let go, and keeps its stack.
    fiber.result = -1;
    EXPECT_EQ(finalize(&fiber), -1);
    std::memset(fiber.stack, 0xA5, fiber.size);
    fiber.result = 0;
    EXPECT_EQ(finalize(&fiber), 0);
    EXPECT_EQ(finalize(&fiber), 0) << "without a stack of ours";

    ASSERT_EQ(initialize_with_flags(&fiber, "", nullptr, 0, small, 0x1000, nullptr, 3, 9), 0);
    EXPECT_NE(fiber.stack, small);
    EXPECT_EQ(fiber.flags, 3u);
    EXPECT_EQ(fiber.build_version, 9u);

    // A big stack, none, and what isn't one stay as they are.
    initialize(&fiber, "", nullptr, 0, small, 128 * 1024, nullptr, 0);
    EXPECT_EQ(fiber.stack, small);
    initialize(&fiber, "", nullptr, 0, nullptr, 0, nullptr, 0);
    EXPECT_EQ(fiber.stack, nullptr);
    initialize(&fiber, "", nullptr, 0, small + 8, 0x1000, nullptr, 0);
    EXPECT_EQ(fiber.stack, small + 8);
    initialize(&fiber, "", nullptr, 0, small, 0x108, nullptr, 0);
    EXPECT_EQ(fiber.size, 0x108u);
    Core::FiberStacks::Reset();
}
