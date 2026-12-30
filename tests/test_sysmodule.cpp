// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// libSceSysmodule, through the functions the game gets: which ids it takes, what a load and an
// unload count, which modules it loads from the PS5's /system/common/lib and which as HLE; and the
// system modules a game needs, which the linker loads the same way.

#include <gtest/gtest.h>

#include <algorithm>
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
#include "core/libraries/sysmodule/sysmodule_table.h"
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
using AddrFn = s32(PS5_SYSV_ABI*)(VAddr);
using HandleOutFn = s32(PS5_SYSV_ABI*)(s32*);
using ByNameFn = s32(PS5_SYSV_ABI*)(const char*, s32, const void*, u32, s32*);
using UnloadByHandleFn = s32(PS5_SYSV_ABI*)(s32, s32, const void*, u32, s32*);

u32 started = 0;
u32 last_argc = 0;

// A module named name, whose DT_INIT and DT_FINI count in started, keep their argc in last_argc
// and return start_result. With a param SDK, it has a module param built for that PS5 SDK.
std::vector<u8> SystemModule(const char* name, s32 start_result = 0x77, u32 param_sdk = 0) {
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
    if (param_sdk != 0) {
        module.param_segment = 0x61000002;
        module.procparam_magic = 0x3C13F4BF;
        module.param_size = 0x20;
        module.options.ps5_sdk = param_sdk;
    }
    return module.Build();
}

// The table row of a module, by its id.
SysModule::ProsperoSysmoduleModuleInternal& Row(u32 id) {
    return *std::ranges::find(SysModule::g_modules_array, id,
                              &SysModule::ProsperoSysmoduleModuleInternal::id);
}

// A game folder at /app0, the PS5's /system/common/lib, /system/priv/lib and
// /system_ex/common_ex/lib, the HLE libraries, and execve of an eboot that needs needed, linked as
// the game's start links it.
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
        priv = root / "system" / "priv" / "lib";
        common_ex = root / "system_ex" / "common_ex" / "lib";
        fs::create_directories(root / "game" / "sce_module");
        fs::create_directories(sys);
        fs::create_directories(priv);
        fs::create_directories(common_ex);
        fs::create_directories(root / "log");
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("sysmodule_test.txt");
        mnt()->Mount(root / "game", "/app0", true);
        mnt()->Mount(sys, "/system/common/lib", true);
        mnt()->Mount(priv, "/system/priv/lib", true);
        mnt()->Mount(common_ex, "/system_ex/common_ex/lib", true);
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
        return Start(eboot);
    }

    KernelError Start(const Ps5Module& eboot) {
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
    fs::path priv;
    fs::path common_ex;
    fs::path saved_log;
    ExecveImage image{};
};

// The libSceSysmodule function with this NID, as its HLE module exports it from library.
template <typename F>
F Sys(const char* nid, std::string_view library = "libSceSysmodule") {
    const auto* module = CurProc().hle_modules.FindModule("libSceSysmodule");
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == library && std::strcmp(entry.nid, nid) == 0) {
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

    // libSceBemp2sys (0xc1): no file and no HLE, so it counts as
    // loaded.
    s32 handle = -1;
    EXPECT_EQ(is_loaded(0xc1), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(handle_of(0xc1, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load(0xc1), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xc1), PROSPERO_OK);
    EXPECT_EQ(handle_of(0xc1, &handle), PROSPERO_OK);
    EXPECT_EQ(handle, 100) << "the first that counts as loaded";
    EXPECT_EQ(handle_of(0xc1, nullptr), PROSPERO_OK);
    EXPECT_EQ(handle_of(0, &handle), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(handle_of(0x80000000, &handle), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(NumModules(), modules) << "nothing loaded";

    // Loaded twice, so unloaded twice.
    EXPECT_EQ(load(0xc1), PROSPERO_OK);
    EXPECT_EQ(unload(0xc1), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xc1), PROSPERO_OK);
    EXPECT_EQ(unload(0xc1), PROSPERO_OK);
    EXPECT_EQ(is_loaded(0xc1), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(unload(0xc1), PROSPERO_SYSMODULE_ERROR_UNLOADED);

    // libSceNgs2.native (0xb) loads libSceAjmi (internal 0x8000007e) first.
    EXPECT_EQ(is_loaded_internal(0x8000007e), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load(0xb), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x8000007e), PROSPERO_OK);
    EXPECT_EQ(handle_of(0x8000007e, &handle), PROSPERO_OK);
    ASSERT_NE(dl().FindObjByHandle(handle), nullptr) << "the HLE one";
    EXPECT_EQ(dl().FindObjByHandle(handle)->name, "libSceAjmi.sprx");
    EXPECT_EQ(handle_of(0xb, &handle), PROSPERO_OK);
    EXPECT_EQ(handle, 101);
    EXPECT_EQ(is_loaded_internal(0), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_internal(0xb), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x8000007e), PROSPERO_SYSMODULE_ERROR_UNLOADED)
        << "unloaded with it";
    EXPECT_EQ(unload_internal(0x80000000), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);

    // Debug modules, such as libScePerf (5), only load on a development kit, which shadPS5 isn't.
    EXPECT_EQ(load(5), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(is_loaded(5), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    // Unloading one with arguments checks only the id's mask, as the PS5 library does, and skips
    // it as a debug module: nothing to do.
    s32 debug_result = -1;
    EXPECT_EQ(unload_with_arg(5, 0, nullptr, 0, &debug_result), PROSPERO_OK);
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
    EXPECT_EQ(load_with_arg(0xc1, 0, nullptr, 1, &result), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(result, -1);
    EXPECT_EQ(load_with_arg(0xc1, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, PROSPERO_OK);
    result = -1;
    EXPECT_EQ(unload_with_arg(0xc1, 0, nullptr, 1, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_with_arg(0x80000000, 0, nullptr, 0, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(result, -1);
    // Nothing is unloaded for a module that only counts as loaded: no result.
    EXPECT_EQ(unload_with_arg(0xc1, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, -1);
    EXPECT_EQ(load_with_arg(0, 0, nullptr, 0, &result), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);

    EXPECT_EQ(camera(), 0);

    // A game's end: nothing counts as loaded, and handles start over.
    EXPECT_EQ(load(0xc1), PROSPERO_OK);
    SysModule::Reset();
    EXPECT_EQ(is_loaded(0xc1), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load(0xc1), PROSPERO_OK);
    EXPECT_EQ(handle_of(0xc1, &handle), PROSPERO_OK);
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
    EXPECT_EQ(NumModules(), modules + 2) << "with libSceAjmi, which it needs and is HLE";
    EXPECT_EQ(started, 1u);
    EXPECT_EQ(load(0xb), PROSPERO_OK);
    EXPECT_EQ(started, 1u) << "only counted";

    // A module that isn't allowed isn't loaded from the folder, even when it's there.
    Write(sys / "libSceBemp2sys.sprx", SystemModule("libSceBemp2sys"));
    EXPECT_EQ(load(0xc1), PROSPERO_OK);
    EXPECT_EQ(NumModules(), modules + 2);

    // An allowed one that isn't there counts as loaded, with nothing in its place.
    EXPECT_EQ(load(0x10c), PROSPERO_OK) << "libSceCesCs";
    EXPECT_EQ(handle_of(0x10c, &handle), PROSPERO_OK);
    EXPECT_GE(handle, 100);
    EXPECT_EQ(NumModules(), modules + 2);
    EXPECT_NE(Log().find("/system/common/lib/libSceCesCs.sprx isn't there and has no HLE"),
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

    // One that can't be loaded is libkernel's error, as the PS5 library returns it. The result
    // is written all the same.
    std::ofstream(sys / "libSceXml.sprx") << "not a module";
    EXPECT_EQ(load(0x17), PROSPERO_KERNEL_ERROR_ENOEXEC);
    EXPECT_EQ(handle_of(0x17, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    result = -1;
    EXPECT_EQ(load_with_arg(0x17, 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_ENOEXEC);
    EXPECT_EQ(result, 0);

    // So is one whose start fails: EINVAL for a game built before PS5 SDK 9.00, with the start's
    // result.
    Write(sys / "libSceXml.sprx", SystemModule("libSceXml", -1));
    EXPECT_EQ(load(0x17), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(handle_of(0x17, &handle), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    result = 0;
    EXPECT_EQ(load_with_arg(0x17, 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(result, -1);

    // ESTART from 9.00 on, from libkernel and the library alike.
    dl().sdk_version = 0x09000000;
    EXPECT_EQ(load(0x17), PROSPERO_KERNEL_ERROR_ESTART);
    EXPECT_EQ(Libraries::Kernel::sceKernelLoadStartModuleForSysmodule(
                  "/system/common/lib/libSceXml.sprx", 0, nullptr, 0, nullptr, nullptr),
              PROSPERO_KERNEL_ERROR_ESTART);
    dl().sdk_version = 0x08FFFFFF;
    EXPECT_EQ(load(0x17), PROSPERO_KERNEL_ERROR_EINVAL);

    // The library refuses a load past its count's limit.
    Row(0xc1).is_loaded = 0x7fffffff;
    EXPECT_EQ(load(0xc1), PROSPERO_SYSMODULE_ERROR_FATAL);
    Row(0xc1).is_loaded = 0x7ffffffe;
    EXPECT_EQ(load(0xc1), PROSPERO_OK);
    EXPECT_EQ(Row(0xc1).is_loaded, 0x7fffffff);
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

TEST_F(SysmoduleTest, ChecksTheGamesOwnLibraries) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto load_with_arg = Sys<WithArgFn>("hHrGoGoNf+s");
    ASSERT_TRUE(handle_of && load_with_arg);
    const auto game_lib = [&](const char* name) {
        return root / "game" / "sce_module" / (std::string(name) + ".prx");
    };

    // The result is written when the game doesn't have one either.
    s32 result = -1;
    EXPECT_EQ(load_with_arg(0x38, 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(result, 0);

    // libSceFace (0x38) starts without the caller's arguments, which only system modules get.
    Write(game_lib("libSceFace"), SystemModule("libSceFace"));
    const char* args[] = {"a", "b"};
    last_argc = 99;
    result = -1;
    EXPECT_EQ(load_with_arg(0x38, 2, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(last_argc, 0u);
    EXPECT_EQ(result, 0x77);

    // libScePfs (0x12c), built for the game's SDK (2.00 here), loads.
    Write(game_lib("libScePfs"), SystemModule("libScePfs", 0x77, 0x02000009));
    EXPECT_EQ(load_with_arg(0x12c, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(handle_of(0x12c, nullptr), PROSPERO_OK);

    // libSceJobManager (0xfe), built for a newer one, is started, then stopped and unloaded:
    // ESDKVERSION, with the start's result.
    Write(game_lib("libSceJobManager"), SystemModule("libSceJobManager", 0x77, 0x03000000));
    const u32 modules = NumModules();
    started = 0;
    result = -1;
    EXPECT_EQ(load_with_arg(0xfe, 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_ESDKVERSION);
    EXPECT_EQ(result, 0x77);
    EXPECT_EQ(started, 2u) << "its start, then its stop";
    EXPECT_EQ(NumModules(), modules) << "unloaded";
    EXPECT_EQ(handle_of(0xfe, nullptr), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(Libraries::Kernel::KernelCheckModuleSdkVersion(0x0200FFFF), PROSPERO_OK);
    EXPECT_EQ(Libraries::Kernel::KernelCheckModuleSdkVersion(0x02010000),
              PROSPERO_KERNEL_ERROR_EOPNOTSUPP);
}

TEST_F(SysmoduleTest, PreloadsTheCoreModules) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto is_loaded_internal = Sys<InternalFn>("ynFKQ5bfGks");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    const auto load_internal = Sys<InternalFn>("39iV5E1HoCk");
    const auto unload_internal = Sys<InternalFn>("vXZhrtJxkGc");
    const auto preload = Sys<VoidFn>("DOO+zuW1lrE");
    ASSERT_TRUE(is_loaded_internal && handle_of && load_internal && unload_internal && preload);
    const auto handle = [&](u32 id) {
        s32 value = -1;
        EXPECT_EQ(handle_of(id, &value), PROSPERO_OK) << std::hex << id;
        return value;
    };

    // libSceRtc is there and libSceAgc, libSceAgcDriver, libSceAjm.native, libSceAjmi,
    // libSceAudioIn, libSceAudioOut, libSceCommonDialog, libSceNet, libSceNetCtl,
    // libSceNpGameIntent, libSceNpManager, libScePad, libSceSaveData.native, libSceSystemService,
    // libSceUserService and libSceVideoOut have an HLE module; the others aren't and have none:
    // they count as loaded.
    Write(sys / "libSceRtc.sprx", SystemModule("libSceRtc"));
    const u32 modules = NumModules();
    EXPECT_EQ(Find("libSceAgc.sprx"), nullptr);
    EXPECT_EQ(Find("libSceVideoOut.sprx"), nullptr);
    EXPECT_EQ(preload(), PROSPERO_OK);
    EXPECT_EQ(NumModules(), modules + 17);
    EXPECT_NE(Find("libSceRtc.sprx"), nullptr);
    EXPECT_NE(Find("libSceAgc.sprx"), nullptr);
    EXPECT_NE(Find("libSceAjm.native.sprx"), nullptr);
    EXPECT_NE(Find("libSceAjmi.sprx"), nullptr);
    EXPECT_NE(Find("libSceAudioIn.sprx"), nullptr);
    EXPECT_NE(Find("libSceAudioOut.sprx"), nullptr);
    EXPECT_NE(Find("libSceVideoOut.sprx"), nullptr);
    EXPECT_NE(Find("libSceAgcDriver.sprx"), nullptr);
    EXPECT_NE(Find("libSceUserService.sprx"), nullptr);
    EXPECT_NE(Find("libScePad.sprx"), nullptr);
    EXPECT_NE(Find("libSceSaveData.native.sprx"), nullptr);
    EXPECT_NE(Find("libSceCommonDialog.sprx"), nullptr);
    EXPECT_NE(Find("libSceSystemService.sprx"), nullptr);
    EXPECT_NE(Find("libSceNpGameIntent.sprx"), nullptr);
    EXPECT_NE(Find("libSceNet.sprx"), nullptr);
    EXPECT_NE(Find("libSceNetCtl.sprx"), nullptr);
    EXPECT_NE(Find("libSceNpManager.sprx"), nullptr);
    EXPECT_EQ(started, 1u);
    for (const u32 id :
         {0x80000020u, 0x8000001cu, 0x80000022u, 0x80000080u, 0x80000094u, 0x80000001u, 0x80000024u,
          0x80000010u, 0x80000011u, 0x80000018u, 0x8000008du, 0x800000c2u, 0x800000b7u}) {
        EXPECT_EQ(is_loaded_internal(id), PROSPERO_OK) << std::hex << id;
    }
    // A retail console skips libSceMat, libSceDbg, libSceRazorCpu_debug, libSceWorkspace and
    // libSceHdrScopes.
    for (const u32 id : {0x80000048u, 0x80000025u, 0x80000075u, 0x800000bbu, 0x800000bdu}) {
        EXPECT_EQ(is_loaded_internal(id), PROSPERO_SYSMODULE_ERROR_UNLOADED) << std::hex << id;
    }
    // libc, which the game doesn't have, is the system's.
    EXPECT_NE(Log().find("path = /system/common/lib/libc.sprx"), std::string::npos);
    // In the order for a game built before PS5 SDK 8.00 (2.00 here): libSceAmpr, then
    // libSceRazorCpu.
    EXPECT_LT(handle(0x800000b7), handle(0x800000c2));

    // The preload's modules stay: an unload that would end their last load does nothing.
    const s32 rtc = handle(0x80000020);
    EXPECT_EQ(unload_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(handle(0x80000020), rtc);
    EXPECT_EQ(load_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(Row(0x80000020).is_loaded, 2);
    EXPECT_EQ(unload_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(Row(0x80000020).is_loaded, 1) << "a load that isn't the last one ends";
    EXPECT_EQ(unload_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(Row(0x80000020).is_loaded, 1);
    EXPECT_EQ(is_loaded_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(started, 1u) << "never stopped";
    // Others still unload: libSceXml isn't preloaded.
    EXPECT_EQ(Sys<IdFn>("g8cM39EUZ6o")(0x17), PROSPERO_OK);
    EXPECT_EQ(Sys<IdFn>("eR2bZFAAU0Q")(0x17), PROSPERO_OK);
    EXPECT_EQ(Sys<IdFn>("fMP5NHUOaMk")(0x17), PROSPERO_SYSMODULE_ERROR_UNLOADED);

    // A game built with 8.00 or newer gets the other order: libSceRazorCpu before libSceAmpr.
    // Without the preload, nothing is kept.
    SysModule::Reset();
    dl().sdk_version = 0x08000000;
    EXPECT_EQ(load_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(unload_internal(0x80000020), PROSPERO_OK);
    EXPECT_EQ(is_loaded_internal(0x80000020), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(preload(), PROSPERO_OK);
    EXPECT_LT(handle(0x800000c2), handle(0x800000b7));
}

TEST_F(SysmoduleTest, PreloadsTheGamesLibc) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto preload = Sys<VoidFn>("DOO+zuW1lrE");
    ASSERT_TRUE(preload);
    Write(root / "game" / "sce_module" / "libc.prx", SystemModule("libc"));
    EXPECT_EQ(preload(), PROSPERO_OK);
    EXPECT_NE(Find("libc.prx"), nullptr);
    EXPECT_EQ(started, 1u);
    EXPECT_EQ(Log().find("path = /system/common/lib/libc.sprx"), std::string::npos);
}

TEST_F(SysmoduleTest, PreloadEndsTheProcessForABrokenModule) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto preload = Sys<VoidFn>("DOO+zuW1lrE");
    ASSERT_TRUE(preload);
    std::ofstream(sys / "libSceRtc.sprx") << "not a module";
    EXPECT_DEATH(preload(), "") << "the library raises an exception";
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
    // libSceSysmodule (twice) and libSceScreenShot have HLE modules or none; libSceUlt may load
    // from /system/common/lib, and is there.
    Write(sys / "libSceUlt.sprx", SystemModule("libSceUlt"));
    ASSERT_EQ(Start({"libSceSysmodule.prx", "libSceUlt.prx", "libSceScreenShot.prx",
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
    EXPECT_NE(log.find("Left to HLE: libSceScreenShot.prx, libkernel.prx"), std::string::npos)
        << log;
}

TEST_F(SysmoduleTest, NeededModulesThatMayNotLoadFromTheFolder) {
    // libSceBemp2sys isn't allowed from /system/common/lib, so it's left to stubs even
    // when it's there.
    Write(sys / "libSceBemp2sys.sprx", SystemModule("libSceBemp2sys"));
    ASSERT_EQ(Start({"libSceBemp2sys.prx"}), KernelError::Ok);
    EXPECT_EQ(Find("libSceBemp2sys.sprx"), nullptr);
    EXPECT_NE(Log().find("Left to HLE: libSceBemp2sys.prx"), std::string::npos);
}

TEST_F(SysmoduleTest, NeededNativeModulesAreHle) {
    // One the PS5 names <name>.native, which the game asks for by that name. Its library has the
    // name too, but not its module, as in the PS5's.
    Ps5Module eboot;
    eboot.needed = {"libSceMsgDialog.native.prx", "libSceCommonDialog.prx"};
    eboot.import_modules = {{"libSceMsgDialog", 1}, {"libSceCommonDialog", 2}};
    eboot.import_libraries = {{"libSceMsgDialog.native", 1}, {"libSceCommonDialog", 2}};
    eboot.symbols = {{"b06Hh0DPEaE", 1, 1}, {"uoUpLGNkygk", 2, 2}};
    eboot.jmprels = {{Ps5Module::PLTGOT, TestElf::R_JUMP_SLOT, 1},
                     {Ps5Module::PLTGOT + 8, TestElf::R_JUMP_SLOT, 2}};
    ASSERT_EQ(Start(eboot), KernelError::Ok);
    const auto* dialog = Find("libSceMsgDialog.native.sprx");
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(dialog->is_hle);
    const auto hle = [](std::string_view module, std::string_view nid) -> const void* {
        for (const auto& lib : CurProc().hle_modules.FindModule(module)->libraries) {
            for (const auto& entry : lib.exports) {
                if (entry.nid == nid) {
                    return reinterpret_cast<const void*>(entry.address);
                }
            }
        }
        return nullptr;
    };

    // The game's calls go to it, not to a stub.
    const auto slot = [](u64 index) {
        const VAddr address = dl().libprogram->relocbase + Ps5Module::PLTGOT + index * sizeof(u64);
        return *reinterpret_cast<const void* const*>(address);
    };
    ASSERT_NE(hle("libSceMsgDialog.native.sprx", "b06Hh0DPEaE"), nullptr);
    EXPECT_EQ(slot(0), hle("libSceMsgDialog.native.sprx", "b06Hh0DPEaE"));
    ASSERT_NE(hle("libSceCommonDialog.sprx", "uoUpLGNkygk"), nullptr);
    EXPECT_EQ(slot(1), hle("libSceCommonDialog.sprx", "uoUpLGNkygk"));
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
    ASSERT_EQ(table.entries.size(), 8u);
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

TEST_F(SysmoduleTest, LoadsFromTheFolderItsRowNames) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load_internal = Sys<InternalFn>("39iV5E1HoCk");
    ASSERT_TRUE(load_internal);
    const u32 modules = NumModules();

    // libSceAc3Enc (internal 0x80000013) is a /system/priv/lib module, libScePosixForWebKit
    // (0x80000098) a /system_ex/common_ex/lib one.
    EXPECT_EQ(load_internal(0x80000013), PROSPERO_OK);
    EXPECT_NE(Log().find("path = /system/priv/lib/libSceAc3Enc.sprx"), std::string::npos);
    EXPECT_EQ(load_internal(0x80000098), PROSPERO_OK);
    EXPECT_NE(Log().find("path = /system_ex/common_ex/lib/libScePosixForWebKit.sprx"),
              std::string::npos);

    // /system_ex is a system folder too: a module that may not load from there isn't loaded,
    // though it's there.
    Write(common_ex / "libSceJsc.sprx", SystemModule("libSceJsc"));
    EXPECT_EQ(load_internal(0x800000b0), PROSPERO_OK);
    EXPECT_NE(Log().find("path = /system_ex/common_ex/lib/libSceJsc.sprx"), std::string::npos);
    EXPECT_EQ(NumModules(), modules + 1) << "libSceAjmi, which libSceAc3Enc needs and is HLE";
    EXPECT_EQ(started, 0u);
}

TEST_F(SysmoduleTest, TellsItsModulesAddresses) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto called_from = Sys<AddrFn>("ctfO7dQ7geg");
    const auto load = Sys<IdFn>("g8cM39EUZ6o");
    const auto handle_of = Sys<HandleFn>("D8cuU4d72xM");
    ASSERT_TRUE(called_from && load && handle_of);

    Write(sys / "libSceJson2.sprx", SystemModule("libSceJson2"));
    EXPECT_EQ(load(0xe7), PROSPERO_OK);
    EXPECT_EQ(load(0xc1), PROSPERO_OK) << "counts as loaded";
    s32 handle = -1;
    ASSERT_EQ(handle_of(0xe7, &handle), PROSPERO_OK);
    const auto* json = dl().FindObjByHandle(handle);
    ASSERT_NE(json, nullptr);
    EXPECT_EQ(called_from(json->mapbase), 1);
    EXPECT_EQ(called_from(json->mapbase + json->mapsize - 1), 1);
    EXPECT_EQ(called_from(json->mapbase + json->mapsize), 0);
    EXPECT_EQ(called_from(dl().libprogram->mapbase), 0) << "the game's own";
    EXPECT_FALSE(Libraries::Kernel::KernelIsAddressInModule(handle, json->mapbase - 1));
}

TEST_F(SysmoduleTest, MapsLibcForLibkernel) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto map_libc = Sys<HandleOutFn>("lZ6RvVl0vo0");
    const auto preload = Sys<VoidFn>("DOO+zuW1lrE");
    ASSERT_TRUE(map_libc && preload);

    // Before the preload, nothing.
    s32 handle = 0;
    EXPECT_EQ(map_libc(&handle), 0x5d);
    EXPECT_EQ(handle, -1);

    // After it: neither the game's nor the system's libc is there.
    EXPECT_EQ(preload(), PROSPERO_OK);
    handle = 0;
    EXPECT_EQ(map_libc(&handle), -1);
    EXPECT_EQ(handle, -1);
    EXPECT_NE(Log().find("path = /system/common/lib/libc.sprx"), std::string::npos);

    // The game's.
    Write(root / "game" / "sce_module" / "libc.prx", SystemModule("libc"));
    EXPECT_EQ(map_libc(&handle), 0);
    ASSERT_NE(dl().FindObjByHandle(handle), nullptr);
    EXPECT_EQ(dl().FindObjByHandle(handle)->name, "libc.prx");
    EXPECT_EQ(started, 0u) << "mapped, not started";
}

TEST_F(SysmoduleTest, LoadsAndUnloadsByName) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load_by_name = Sys<ByNameFn>("CU8m+Qs+HN4");
    const auto unload_by_name = Sys<UnloadByHandleFn>("vpTHmA6Knvg");
    const auto is_loaded = Sys<IdFn>("fMP5NHUOaMk");
    ASSERT_TRUE(load_by_name && unload_by_name && is_loaded);

    s32 result = -1;
    EXPECT_EQ(load_by_name(nullptr, 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(load_by_name("libSceJson2", 0, nullptr, 0, &result), PROSPERO_KERNEL_ERROR_ENOENT)
        << "nowhere";
    const std::string log = Log();
    const auto at = [&](std::string_view path) { return log.find(std::string("path = ") += path); };
    EXPECT_LT(at("/system_ex/priv_ex/lib/libSceJson2.sprx"),
              at("/system_ex/common_ex/lib/libSceJson2.sprx"));
    EXPECT_LT(at("/system_ex/common_ex/lib/libSceJson2.sprx"),
              at("/system/priv/lib/libSceJson2.sprx"));
    EXPECT_LT(at("/system/priv/lib/libSceJson2.sprx"), at("/system/common/lib/libSceJson2.sprx"));
    EXPECT_LT(at("/system/common/lib/libSceJson2.sprx"), at("/system/priv/lib/libSceJson2.prx"));
    EXPECT_LT(at("/system/priv/lib/libSceJson2.prx"), at("/system/common/lib/libSceJson2.prx"));
    EXPECT_NE(at("/system/common/lib/libSceJson2.prx"), std::string::npos);

    // The first folder that has it, with the arguments, without counting it.
    Write(sys / "libSceJson2.sprx", SystemModule("libSceJson2"));
    const char* args[] = {"a", "b"};
    result = -1;
    const s32 handle = load_by_name("libSceJson2", 2, args, 0, &result);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(dl().FindObjByHandle(handle)->name, "libSceJson2.sprx");
    EXPECT_EQ(result, 0x77);
    EXPECT_EQ(last_argc, 2u);
    EXPECT_EQ(is_loaded(0xe7), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(Log().find("path = /system/priv/lib/libSceJson2.prx", log.size()), std::string::npos)
        << "stopped at common/lib";

    // Unloaded by its handle, stopped with its arguments.
    result = -1;
    EXPECT_EQ(unload_by_name(handle, 1, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, 0x77);
    EXPECT_EQ(last_argc, 1u);
    EXPECT_EQ(dl().FindObjByHandle(handle), nullptr);
}

TEST_F(SysmoduleTest, UnlockedAndJvmExports) {
    ASSERT_EQ(Start(), KernelError::Ok);
    const auto load_unlocked = Sys<WithArgFn>("kMn8gDsKp9Y");
    const auto unload_unlocked = Sys<WithArgFn>("6XFxHG0KhBg");
    const auto is_loaded_unlocked = Sys<InternalFn>("cbjGaiFpMeE");
    const auto jvm_load = Sys<InternalFn>("5gs662NWKhE", "libSceSysmodule_jvm");
    const auto jvm_unload = Sys<InternalFn>("9Q9uHJVfB4w", "libSceSysmodule_jvm");
    const auto jvm_is_loaded = Sys<InternalFn>("uQqnJudN5fY", "libSceSysmodule_jvm");
    ASSERT_TRUE(load_unlocked && unload_unlocked && is_loaded_unlocked && jvm_load && jvm_unload &&
                jvm_is_loaded);

    // The WithArg and is-loaded functions, unlocked.
    s32 result = -1;
    EXPECT_EQ(load_unlocked(0x8000001c, 0, nullptr, 1, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(load_unlocked(0x80000000, 0, nullptr, 0, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(load_unlocked(5, 0, nullptr, 0, &result), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE)
        << "a debug module";
    EXPECT_EQ(is_loaded_unlocked(0x8000001c), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    EXPECT_EQ(load_unlocked(0x8000001c, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(result, 0);
    EXPECT_EQ(is_loaded_unlocked(0x8000001c), PROSPERO_OK);
    EXPECT_EQ(is_loaded_unlocked(0x80000000), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_unlocked(0x8000001c, 0, nullptr, 1, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_unlocked(0x80000000, 0, nullptr, 0, &result),
              PROSPERO_SYSMODULE_ERROR_INVALID_VALUE);
    EXPECT_EQ(unload_unlocked(0x8000001c, 0, nullptr, 0, &result), PROSPERO_OK);
    EXPECT_EQ(is_loaded_unlocked(0x8000001c), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    // With its arguments and result.
    Write(sys / "libSceJson2.sprx", SystemModule("libSceJson2"));
    const char* args[] = {"a", "b"};
    result = -1;
    EXPECT_EQ(load_unlocked(0xe7, 2, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(last_argc, 2u);
    EXPECT_EQ(result, 0x77);
    EXPECT_EQ(unload_unlocked(0xe7, 1, args, 0, &result), PROSPERO_OK);
    EXPECT_EQ(last_argc, 1u);

    // The jvm library's, for the internal ids of the preload's public modules alone: libSceRtc is
    // one; public ids (libSceXml's 0x17), libSceMat and unknown ids aren't.
    EXPECT_EQ(jvm_load(0x80000020), PROSPERO_OK);
    EXPECT_EQ(jvm_is_loaded(0x80000020), PROSPERO_OK);
    EXPECT_EQ(jvm_unload(0x80000020), PROSPERO_OK);
    EXPECT_EQ(jvm_is_loaded(0x80000020), PROSPERO_SYSMODULE_ERROR_UNLOADED);
    for (const u32 id : {0x17u, 0x80000048u, 0x80000000u, 0x80000095u}) {
        EXPECT_EQ(jvm_load(id), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE) << std::hex << id;
        EXPECT_EQ(jvm_unload(id), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE) << std::hex << id;
        EXPECT_EQ(jvm_is_loaded(id), PROSPERO_SYSMODULE_ERROR_INVALID_VALUE) << std::hex << id;
    }
    // Every one of the 28 loads.
    for (const u32 id :
         {0x80000001u, 0x80000002u, 0x80000009u, 0x8000000au, 0x8000000bu, 0x8000000cu,
          0x8000000du, 0x8000000fu, 0x80000010u, 0x80000011u, 0x80000018u, 0x8000001cu,
          0x8000001du, 0x8000001eu, 0x8000001fu, 0x80000020u, 0x80000021u, 0x80000022u,
          0x80000023u, 0x80000024u, 0x80000026u, 0x80000078u, 0x8000007eu, 0x80000080u,
          0x8000008cu, 0x8000008du, 0x8000008fu, 0x80000094u}) {
        EXPECT_EQ(jvm_load(id), PROSPERO_OK) << std::hex << id;
    }
}
