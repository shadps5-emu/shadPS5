// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// A game the emulator's linker loaded, whose first thread runs a test's guest code, and the
// event queue functions as the game gets them.

#pragma once

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>
#include <fmt/format.h>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/libraries/videoout/video_out.h"
#include "core/linker.h"
#include "core/memory.h"
#include "elf_builder.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace Guest {

using namespace Core;
using namespace Libraries::Kernel;

// The HLE table the test's functions come from.
inline Loader::SymbolsResolver* g_hle = nullptr;

// The function with this NID in this library and module, as the game gets it.
template <typename F>
F Hle(const char* nid, const char* library, const char* module) {
    Loader::SymbolResolver wanted{};
    wanted.name = nid;
    wanted.library = library;
    wanted.module = module;
    wanted.library_version = 1;
    const auto* symbol = g_hle->FindSymbol(wanted);
    EXPECT_NE(symbol, nullptr) << nid;
    return symbol ? reinterpret_cast<F>(symbol->virtual_address) : nullptr;
}

template <typename F>
F Libkernel(const char* nid) {
    return Hle<F>(nid, "libkernel", "libkernel");
}

using CreateFn = s32(PS5_SYSV_ABI*)(PthreadT*, const PthreadAttrT*, PthreadEntryFunc, void*,
                                    const char*);
using JoinFn = s32(PS5_SYSV_ABI*)(PthreadT, void**);

// scePthreadCreate and scePthreadJoin.
inline CreateFn Create() {
    return Libkernel<CreateFn>("6UgtwV+0zb4");
}
inline JoinFn Join() {
    return Libkernel<JoinFn>("onNY9Byn-W8");
}

using CreateEqueueFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue*, const char*);
using DeleteEqueueFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue);
using WaitEqueueFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, ProsperoKernelEvent*, int, int*,
                                        ProsperoKernelUseconds*);

inline CreateEqueueFn CreateEqueue() {
    return Libkernel<CreateEqueueFn>("D0OdFMjp46I");
}
inline DeleteEqueueFn DeleteEqueue() {
    return Libkernel<DeleteEqueueFn>("jpFjmgAC5AE");
}
inline WaitEqueueFn WaitEqueue() {
    return Libkernel<WaitEqueueFn>("fzyMKs9kim0");
}

// Waits for one event; the result, and in out how many came. Sysv, as MinGW's GCC fails on
// the call otherwise.
inline s32 PS5_SYSV_ABI WaitOne(ProsperoKernelEqueue eq, ProsperoKernelEvent* ev, int* out,
                                u32 timeout_us) {
    *out = -1;
    return WaitEqueue()(eq, ev, 1, out, &timeout_us);
}

// A game in /app0, loaded by the emulator's linker; every test gives back its memory, and its
// ports and queues.
class GameTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
        root = std::filesystem::temp_directory_path() /
               fmt::format("shadps5_{}_{}", test->test_suite_name(), ProcessId());
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        // ret
        const auto bytes = TestElf::MakeModule({{1 /*PT_LOAD*/, 5 /*R X*/, 0, {0xC3}}});
        std::ofstream(root / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(root, "/app0", true);
        Libraries::InitHLELibs(&linker()->GetHLESymbols());
        g_hle = &linker()->GetHLESymbols();
        ASSERT_EQ(linker()->LoadModule("/app0/eboot.bin"), 0);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        Libraries::VideoOut::Reset();
        ResetEqueues();
        ThrState::Instance()->Reset();
        linker()->Reset();
        g_hle = nullptr;
        mnt()->UnmountAll();
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static FileSys::MntPoints* mnt() {
        return Common::Singleton<FileSys::MntPoints>::Instance();
    }

    static Linker* linker() {
        return Common::Singleton<Linker>::Instance();
    }

    // Runs start on the game's first thread, as the emulator will, and waits for it.
    static void* RunMain(PthreadEntryFunc start, void* arg = nullptr) {
        PthreadT main = nullptr;
        EXPECT_EQ(posix_pthread_create_name_np(&main, nullptr, start, arg, "GAME_MainThread"), 0);
        void* ret = nullptr;
        EXPECT_EQ(posix_pthread_join(main, &ret), 0);
        return ret;
    }

    static u64 ProcessId() {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<u64>(getpid());
#endif
    }

    MemoryManager* memory = nullptr;
    std::filesystem::path root;
};

} // namespace Guest
