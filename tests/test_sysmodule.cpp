// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// libSceSysmodule, through the functions the game gets: which ids it takes, what a load and an
// unload count, which modules it loads from the PS5's /system/common/lib and which as HLE; and the
// system modules a game needs, which the linker loads the same way.

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/sysmodule/sysmodule.h"
#include "core/libraries/sysmodule/sysmodule_error.h"
#include "elf_builder.h"

namespace fs = std::filesystem;
using namespace Core;
using TestElf::Ps5Library;
using TestElf::Ps5Module;
namespace SysModule = Libraries::SysModule;

namespace {

using IdFn = s32(PS5_SYSV_ABI*)(u16);
using InternalFn = s32(PS5_SYSV_ABI*)(u32);
using HandleFn = s32(PS5_SYSV_ABI*)(u32, s32*);
using WithArgFn = s32(PS5_SYSV_ABI*)(u32, s32, const void*, u64, s32*);
using UnwindFn = s32(PS5_SYSV_ABI*)(VAddr, s32, Libraries::Kernel::ProsperoModuleInfoForUnwind*);
using VoidFn = s32(PS5_SYSV_ABI*)();

u32 started = 0;
u32 last_argc = 0;

// A module named name, whose DT_INIT and DT_FINI count in started, keep their argc in last_argc
// and return start_result.
std::vector<u8> SystemModule(const char* name, s32 start_result = 0x77) {
    std::vector<u8> code(0x10, 0xCC);
    const std::vector<u8> start = {
        0x48, 0xB8, 0,    0,    0,    0,    0, 0, 0, 0, // mov rax, started
        0xFF, 0x00,                                     // inc dword [rax]
        0x48, 0xB8, 0,    0,    0,    0,    0, 0, 0, 0, // mov rax, last_argc
        0x89, 0x38,                                     // mov [rax], edi
        0xB8, 0x77, 0x00, 0x00, 0x00, 0xC3,             // return start_result
    };
    code.insert(code.end(), start.begin(), start.end());
    const u64 counter = reinterpret_cast<u64>(&started);
    const u64 argc = reinterpret_cast<u64>(&last_argc);
    std::memcpy(code.data() + 0x12, &counter, sizeof(counter));
    std::memcpy(code.data() + 0x1E, &argc, sizeof(argc));
    std::memcpy(code.data() + 0x29, &start_result, sizeof(start_result));
    Ps5Module module;
    module.options.type = 0xFE18;
    module.name = name;
    module.exports = {{name, 0}};
    module.code = code;
    module.extra = {{12 /*DT_INIT*/, 0x10}, {13 /*DT_FINI*/, 0x10}};
    return module.Build();
}

// A game folder at /app0, the PS5's /system/common/lib, the HLE libraries, and execve of an eboot
// that needs needed, linked as the game's start links it.
class SysmoduleTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_sysmodule_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        sys = root / "system" / "common" / "lib";
        fs::create_directories(root / "game" / "sce_module");
        fs::create_directories(sys);
        fs::create_directories(root / "log");
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("sysmodule_test.txt");
        mnt()->Mount(root / "game", "/app0", true);
        mnt()->Mount(sys, "/system/common/lib", true);
        Libraries::InitHLELibs(CurProc().hle_modules);
        SysModule::Reset();
        started = 0;
        last_argc = 0;
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        SysModule::Reset();
        CurProc().p_dynlib.AbortExec();
        if (image.stack.stack_size != 0) {
            memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
        }
        mnt()->UnmountAll();
        Common::Log::Shutdown();
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static FileSys::MntPoints* mnt() {
        return Common::Singleton<FileSys::MntPoints>::Instance();
    }

    static DynlibsInfo& dl() {
        return CurProc().p_dynlib;
    }

    static void Write(const fs::path& path, const std::vector<u8>& bytes) {
        fs::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }

    // Loads an eboot that needs these modules, and links it. By default it needs libSceSysmodule,
    // as games do, so its HLE module is loaded and its libkernel imports are bound.
    KernelError Start(std::vector<const char*> needed = {"libSceSysmodule.prx"}) {
        Ps5Module eboot;
        eboot.import_modules = {{"libkernel", 1}};
        eboot.import_libraries = {{"libkernel", 1}};
        eboot.needed = std::move(needed);
        Write(root / "game" / "eboot.bin", eboot.Build());
        const std::vector<std::string> args{"/app0/eboot.bin"};
        if (const auto error = KernExecve(CurProc(), "/app0/eboot.bin", args, {}, image);
            error != KernelError::Ok) {
            return error;
        }
        return SysDynlibProcessNeededAndRelocate(CurProc());
    }

    static u32 NumModules() {
        return static_cast<u32>(std::ranges::distance(dl().objects));
    }

    static LibraryInfo* Find(std::string_view name) {
        for (auto& object : dl().objects) {
            if (object.name == name) {
                return &object;
            }
        }
        return nullptr;
    }

    std::string Log() const {
        Common::Log::Flush();
        std::ifstream in{root / "log" / "sysmodule_test.txt"};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    MemoryManager* memory = nullptr;
    fs::path root;
    fs::path sys;
    fs::path saved_log;
    ExecveImage image{};
};

// The libSceSysmodule function with this NID, as its HLE module exports it.
template <typename F>
F Sys(const char* nid) {
    const auto* module = CurProc().hle_modules.FindModule("libSceSysmodule");
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == "libSceSysmodule" && std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in libSceSysmodule";
    return nullptr;
}

} // namespace

TEST_F(SysmoduleTest, CountsLoadsAndUnloads) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load = Sys<IdFn>("g8cM39EUZ6o");
    const auto unload = Sys<IdFn>("eR2bZFAAU0Q");
    const auto is_loaded = Sys<IdFn>("fMP5NHUOaMk");
    const auto is_loaded_internal = Sys<InternalFn>("ynFKQ5bfGks");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto load_internal = Sys<InternalFn>("39iV5E1HoCk");
    const auto unload_internal = Sys<InternalFn>("vXZhrtJxkGc");
    const auto load_with_arg = Sys<WithArgFn>("hHrGoGoNf+s");
    const auto unload_with_arg = Sys<WithArgFn>("aKa6YfBKZs4");
    const auto camera = Sys<VoidFn>("no6T3EfiS3E");
    ASSERT_TRUE(load && unload && is_loaded && is_loaded_internal && handle_of && load_internal &&
                unload_internal && load_with_arg && unload_with_arg && camera);
    const u32 modules = NumModules();

    // Ids that aren't in the PS5's table.
    EXPECT_EQ(load(0), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(load(0x9999), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(load_internal(0x80000000), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(load_internal(0x8000FFFF), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(is_loaded(0), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(is_loaded(0x9999), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload(0), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload(0x9999), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);

    // libSceMsgDialog.native (0xa4), which the game loads: no file and no HLE, so it counts as
    // loaded.
    s32 handle = -1;
    EXPECT_EQ(is_loaded(0xa4), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(handle_of(0xa4, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load(0xa4), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xa4), PROSPERO_OK);
    EXPECT_EQ(handle_of(0xa4, &handle), PROSPERO_OK);
    EXPECT_EQ(handle, 100) << "the first that counts as loaded";
    EXPECT_EQ(handle_of(0xa4, nullptr), PROSPERO_OK);
    EXPECT_EQ(handle_of(0, &handle), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(handle_of(0x80000000, &handle), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(NumModules(), modules) << "nothing loaded";

    // Loaded twice, so unloaded twice.
    EXPECT_EQ(load(0xa4), PROSPERO_OK);
    EXPECT_EQ(unload(0xa4), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xa4), PROSPERO_OK);
    EXPECT_EQ(unload(0xa4), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xa4), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(unload(0xa4), PROSPERO_SYSMODULE_ERROR_UNLOADED);

    // libSceNgs2.native (0xb) loads libSceAjmi (internal 0x8000007e) first.
    EXPECT_EQ(is_loaded_internal(0x8000007e), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load(0xb), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x8000007e), PROSPERO_OK);
    EXPECT_EQ(handle_of(0x8000007e, &handle), PROSPERO_OK);
    EXPECT_EQ(handle, 101);
    EXPECT_EQ(handle_of(0xb, &handle), PROSPERO_OK);
    EXPECT_EQ(handle, 102) << "after the module it needs";
    EXPECT_EQ(is_loaded_internal(0), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_internal(0xb), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x8000007e), PROSPERO_SYSMODULE_ERROR_UNLOADED)
        << "unloaded with it";
    EXPECT_EQ(unload_internal(0x80000000), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);

    // Debug modules, such as libScePerf (5), only load on a development kit, which shadPS5 isn't.
    EXPECT_EQ(load(5), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(is_loaded(5), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    // Nor unload with arguments, as shadPS4 checks the id as its load does.
    s32 debug_result = -1;
    EXPECT_EQ(unload_with_arg(5, 0, nullptr, 0, &debug_result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(debug_result, -1);

    // Internal id 0x80000096 is libSceVideoCoreInterface (0xae).
    EXPECT_EQ(load_internal(0x80000096), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xae), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x80000096), PROSPERO_OK);
    EXPECT_EQ(handle_of(0x80000096, nullptr), PROSPERO_OK);
    EXPECT_EQ(unload_internal(0x80000096), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xae), PROSPERO_SYSMODULE_ERROR_UNLOADED);

    // With arguments: the last must be 0, and the result is the module's.
    s32 result = -1;
    EXPECT_EQ(load_with_arg(0xa4, 0, nullptr, 1, &result), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(result, -1);
    EXPECT_EQ(load_with_arg(0xa4, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, PROSPERO_OK);
    result = -1;
    EXPECT_EQ(unload_with_arg(0xa4, 0, nullptr, 1, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_with_arg(0x80000000, 0, nullptr, 0, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(result, -1);
    // Nothing is unloaded for a module that only counts as loaded: no result.
    EXPECT_EQ(unload_with_arg(0xa4, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, -1);
    EXPECT_EQ(load_with_arg(0, 0, nullptr, 0, &result), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);

    EXPECT_EQ(camera(), 0);

    // A game's end: nothing counts as loaded, and handles start over.
    EXPECT_EQ(load(0xa4), PROSPERO_OK);
    SysModule::Reset();
    EXPECT_EQ(is_loaded(0xa4), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load(0xa4), PROSPERO_OK);
    EXPECT_EQ(handle_of(0xa4, &handle), PROSPERO_OK);
    EXPECT_EQ(handle, 100);
}

TEST_F(SysmoduleTest, LoadsSystemModulesFromTheFolder) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load = Sys<IdFn>("g8cM39EUZ6o");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto load_with_arg = Sys<WithArgFn>("hHrGoGoNf+s");
    ASSERT_TRUE(load && handle_of && load_with_arg);
    const u32 modules = NumModules();

    // Ngs2, by the PS5's file name, loaded and started.
    Write(sys / "libSceNgs2.native.sprx", SystemModule("libSceNgs2"));
    Write(sys / "libSceNgs2.sprx", SystemModule("libSceNgs2"));
    EXPECT_EQ(load(0xb), PROSPERO_OK);
    s32 handle = -1;
    EXPECT_EQ(handle_of(0xb, &handle), PROSPERO_OK);
    ASSERT_NE(dl().FindObjByHandle(handle), nullptr) << "the linker's";
    EXPECT_EQ(dl().FindObjByHandle(handle)->name, "libSceNgs2.native.sprx");
    EXPECT_EQ(NumModules(), modules + 1) << "libSceAjmi isn't allowed, so nothing is loaded for it";
    EXPECT_EQ(started, 1u);
    EXPECT_EQ(load(0xb), PROSPERO_OK);
    EXPECT_EQ(started, 1u) << "only counted";

    // A module that isn't allowed isn't loaded from the folder, even when it's there.
    Write(sys / "libSceMsgDialog.native.sprx", SystemModule("libSceMsgDialog"));
    EXPECT_EQ(load(0xa4), PROSPERO_OK);
    EXPECT_EQ(NumModules(), modules + 1);

    // An allowed one that isn't there counts as loaded, with nothing in its place.
    EXPECT_EQ(load(0x10c), PROSPERO_OK) << "libSceCesCs";
    EXPECT_EQ(handle_of(0x10c, &handle), PROSPERO_OK);
    EXPECT_GE(handle, 100);
    EXPECT_EQ(NumModules(), modules + 1);
    EXPECT_NE(Log().find("libSceCesCs.sprx isn't in /system/common/lib and has no HLE"),
              std::string::npos);

    // With arguments, the result is what its initializer returned.
    Write(sys / "libSceJson2.sprx", SystemModule("libSceJson2"));
    s32 result = -1;
    EXPECT_EQ(load_with_arg(0xe7, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, 0x77);
    EXPECT_EQ(started, 2u);

    // A module's arguments are its own, not the modules it needs: libSceSsl needs libSceRtc.
    Write(sys / "libSceRtc.sprx", SystemModule("libSceRtc"));
    const char* args[] = {"a", "b"};
    last_argc = 99;
    result = -1;
    EXPECT_EQ(load_with_arg(0x8000000b, 2, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(started, 3u) << "libSceRtc";
    EXPECT_EQ(last_argc, 0u);
    EXPECT_EQ(result, 0) << "libSceSsl's, which counts as loaded";

    // One that can't be loaded is libkernel's error, as shadPS4 returns it.
    std::ofstream(sys / "libSceXml.sprx") << "not a module";
    EXPECT_EQ(load(0x17), PROSPERO_KERNEL_ERROR_ENOEXEC);
    EXPECT_EQ(handle_of(0x17, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);

    // So is one whose start fails: EINVAL, as libkernel loads it with no flags, never ESTART.
    Write(sys / "libSceXml.sprx", SystemModule("libSceXml", -1));
    EXPECT_EQ(load(0x17), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(handle_of(0x17, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);
}

TEST_F(SysmoduleTest, UnloadsWhatItLoaded) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load = Sys<IdFn>("g8cM39EUZ6o");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto load_with_arg = Sys<WithArgFn>("hHrGoGoNf+s");
    const auto unload_with_arg = Sys<WithArgFn>("aKa6YfBKZs4");
    ASSERT_TRUE(load && handle_of && load_with_arg && unload_with_arg);

    // libSceJson2 (0xe7), loaded twice: the first unload only counts.
    Write(sys / "libSceJson2.sprx", SystemModule("libSceJson2"));
    EXPECT_EQ(load(0xe7), PROSPERO_OK);
    EXPECT_EQ(load(0xe7), PROSPERO_OK);
    s32 handle = -1;
    EXPECT_EQ(handle_of(0xe7, &handle), PROSPERO_OK);
    EXPECT_EQ(started, 1u);
    s32 result = -1;
    EXPECT_EQ(unload_with_arg(0xe7, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_NE(dl().FindObjByHandle(handle), nullptr);
    EXPECT_EQ(started, 1u);
    EXPECT_EQ(result, -1) << "nothing was unloaded";

    // The last unloads it, with the arguments, and gives its result.
    const char* args[] = {"a", "b"};
    EXPECT_EQ(unload_with_arg(0xe7, 2, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(dl().FindObjByHandle(handle), nullptr) << "unloaded";
    EXPECT_EQ(started, 2u) << "its DT_FINI ran";
    EXPECT_EQ(last_argc, 2u);
    EXPECT_EQ(result, 0x77);
    EXPECT_EQ(handle_of(0xe7, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);

    // A module's dependencies are unloaded without its arguments: libSceSsl (0x8000000b),
    // which counts as loaded, needs libSceRtc, which is loaded.
    Write(sys / "libSceRtc.sprx", SystemModule("libSceRtc"));
    EXPECT_EQ(load_with_arg(0x8000000b, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(handle_of(0x80000020, &handle), PROSPERO_OK);
    ASSERT_NE(dl().FindObjByHandle(handle), nullptr);
    started = 0;
    last_argc = 99;
    result = -1;
    EXPECT_EQ(unload_with_arg(0x8000000b, 2, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(dl().FindObjByHandle(handle), nullptr) << "libSceRtc";
    EXPECT_EQ(started, 1u);
    EXPECT_EQ(last_argc, 0u);
    EXPECT_EQ(result, -1) << "libSceSsl's, which had nothing to unload";

    // A module that only counted as loaded, there by its next load, is unloaded at its end.
    EXPECT_EQ(load(0x17), PROSPERO_OK) << "libSceXml, not there";
    EXPECT_EQ(unload_with_arg(0x17, 0, nullptr, 0, &result), PROSPERO_OK);
    Write(sys / "libSceXml.sprx", SystemModule("libSceXml"));
    EXPECT_EQ(load(0x17), PROSPERO_OK);
    EXPECT_EQ(handle_of(0x17, &handle), PROSPERO_OK);
    ASSERT_NE(dl().FindObjByHandle(handle), nullptr);
    EXPECT_EQ(unload_with_arg(0x17, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(dl().FindObjByHandle(handle), nullptr);

    // An unload that libkernel refuses is the error: the module is already gone.
    EXPECT_EQ(load(0xe7), PROSPERO_OK);
    EXPECT_EQ(handle_of(0xe7, &handle), PROSPERO_OK);
    ASSERT_EQ(Libraries::Kernel::sceKernelStopUnloadModule(handle, 0, nullptr, 0, nullptr, nullptr),
              PROSPERO_OK);
    EXPECT_EQ(unload_with_arg(0xe7, 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_ESRCH);
}

TEST_F(SysmoduleTest, LoadsTheGamesOwnLibraries) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load = Sys<IdFn>("g8cM39EUZ6o");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto unwind = Sys<UnwindFn>("4fU5yvOkVG4");
    ASSERT_TRUE(load && handle_of && unwind);

    // libSceFace (0x38) is in /app0/sce_module.
    EXPECT_EQ(load(0x38), PROSPERO_KERNEL_ERROR_ENOENT) << "the game doesn't have it";
    Write(root / "game" / "sce_module" / "libSceFace.prx", SystemModule("libSceFace"));
    EXPECT_EQ(load(0x38), PROSPERO_OK);
    s32 handle = -1;
    EXPECT_EQ(handle_of(0x38, &handle), PROSPERO_OK);
    const auto* face = dl().FindObjByHandle(handle);
    ASSERT_NE(face, nullptr);
    EXPECT_EQ(started, 1u);

    // Its name is hidden from unwinders, as the PS5 library hides the game's own; others aren't.
    Libraries::Kernel::ProsperoModuleInfoForUnwind info{};
    info.st_size = sizeof(info);
    EXPECT_EQ(unwind(face->image_base, 1, &info), PROSPERO_OK);
    EXPECT_EQ(info.name[0], '\0');
    info = {};
    info.st_size = sizeof(info);
    EXPECT_EQ(unwind(dl().libprogram->image_base, 1, &info), PROSPERO_OK);
    EXPECT_STREQ(info.name.data(), "eboot.bin");
}

TEST_F(SysmoduleTest, PreloadsRtcForLibkernel) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto is_loaded_internal = Sys<InternalFn>("ynFKQ5bfGks");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto preload = Sys<VoidFn>("DOO+zuW1lrE");
    ASSERT_TRUE(is_loaded_internal && handle_of && preload);
    const u32 modules = NumModules();

    // None in the folder: it counts as loaded.
    EXPECT_EQ(preload(), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(NumModules(), modules);
    SysModule::Reset();

    // There, it's loaded and started.
    Write(sys / "libSceRtc.sprx", SystemModule("libSceRtc"));
    EXPECT_EQ(preload(), PROSPERO_OK);
    s32 handle = -1;
    EXPECT_EQ(handle_of(0x80000020, &handle), PROSPERO_OK);
    ASSERT_NE(dl().FindObjByHandle(handle), nullptr);
    EXPECT_EQ(dl().FindObjByHandle(handle)->name, "libSceRtc.sprx");
    EXPECT_EQ(started, 1u);
    EXPECT_EQ(preload(), PROSPERO_OK);
    EXPECT_EQ(NumModules(), modules + 1) << "only counted";
    EXPECT_EQ(started, 1u);
}

TEST_F(SysmoduleTest, LibkernelLoadsTheHleSysmodule) {
    // What the PS5's rtld does before the game's entry: libSceSysmodule from /system/common/lib,
    // HLE as it isn't there, then its preload.
    ASSERT_EQ(Start(), KernelError::Ok);
    const s32 handle = Libraries::Kernel::sceKernelLoadStartModuleForSysmodule(
        "/system/common/lib/libSceSysmodule.sprx", 0, nullptr, 0, nullptr, nullptr);
    ASSERT_GT(handle, 0);
    const auto* object = dl().FindObjByHandle(handle);
    ASSERT_NE(object, nullptr);
    EXPECT_TRUE(object->is_hle);
    void* preload = dl().Dlsym(handle, "sceSysmodulePreloadModuleForLibkernel");
    EXPECT_EQ(preload, reinterpret_cast<void*>(Sys<VoidFn>("DOO+zuW1lrE")));
}

TEST_F(SysmoduleTest, NeededSystemModules) {
    // libSceSysmodule (twice) and libSceAudioOut have HLE modules or none; libSceUlt may load
    // from /system/common/lib, and is there.
    Write(sys / "libSceUlt.sprx", SystemModule("libSceUlt"));
    ASSERT_EQ(Start({"libSceSysmodule.prx", "libSceUlt.prx", "libSceAudioOut.prx",
                     "libSceSysmodule.prx", "libkernel.prx"}),
              KernelError::Ok);

    // HLE, once.
    const auto& hle_modules = CurProc().hle_modules;
    ASSERT_NE(hle_modules.FindModule("libSceSysmodule"), nullptr);
    const auto in_main = [&](const LibraryInfo* object) {
        return std::ranges::count(dl().list_main, object, &ObjListEntry::obj);
    };
    const LibraryInfo* sysmodule = nullptr;
    for (const auto& entry : dl().list_main) {
        if (entry.obj->is_hle && entry.obj->hle_definition &&
            entry.obj->hle_definition->name == "libSceSysmodule") {
            sysmodule = entry.obj;
        }
    }
    ASSERT_NE(sysmodule, nullptr);
    EXPECT_EQ(in_main(sysmodule), 1);
    EXPECT_GT(sysmodule->id, 0);
    // The eboot's needed entry is it, so the eboot's symbols are looked up in it.
    const auto in_dag = [&](const LibraryInfo* object) {
        return std::ranges::count(dl().libprogram->dagmembers, object, &ObjListEntry::obj);
    };
    EXPECT_EQ(in_dag(sysmodule), 1);

    // From the folder.
    const auto* ult = Find("libSceUlt.sprx");
    ASSERT_NE(ult, nullptr);
    EXPECT_FALSE(ult->is_hle);
    EXPECT_EQ(in_main(ult), 1);

    // Neither: its functions are stubs, as before.
    const auto log = Log();
    EXPECT_NE(log.find("Loaded the HLE libSceSysmodule.prx"), std::string::npos) << log;
    EXPECT_NE(log.find("Left to HLE: libSceAudioOut.prx, libkernel.prx"), std::string::npos) << log;
}

TEST_F(SysmoduleTest, NeededModulesThatMayNotLoadFromTheFolder) {
    // libSceMsgDialog.native isn't allowed from /system/common/lib, so it's left to stubs even
    // when it's there.
    Write(sys / "libSceMsgDialog.native.sprx", SystemModule("libSceMsgDialog"));
    ASSERT_EQ(Start({"libSceMsgDialog.native.prx"}), KernelError::Ok);
    EXPECT_EQ(Find("libSceMsgDialog.native.prx"), nullptr);
    EXPECT_NE(Log().find("Left to HLE: libSceMsgDialog.native.prx"), std::string::npos);
}

TEST_F(SysmoduleTest, ImportsAreTheLoadedLibkernels) {
    // Loading libSceSysmodule binds its libkernel imports to libkernel's functions.
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto* definition = CurProc().hle_modules.FindModule("libSceSysmodule");
    ASSERT_NE(definition, nullptr);
    EXPECT_TRUE(definition->imports_bound);
    ASSERT_EQ(definition->imports.size(), 1u);
    const auto& table = definition->imports[0];
    EXPECT_EQ(table.module, "libkernel");
    EXPECT_EQ(table.library, "libkernel");
    EXPECT_EQ(table.version, 1);
    ASSERT_EQ(table.entries.size(), 3u);
    const auto* libkernel = CurProc().hle_modules.FindModule("libkernel");
    ASSERT_NE(libkernel, nullptr);
    for (const auto& import : table.entries) {
        VAddr exported = 0;
        for (const auto& lib : libkernel->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == "libkernel" && import.nid == entry.nid) {
                    exported = entry.address;
                }
            }
        }
        EXPECT_NE(exported, 0u) << import.nid;
        EXPECT_EQ(*import.target, exported) << import.nid;
    }
}
