// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/libraries/videoout/video_out.h"
#include "core/libraries/videoout/videoout_error.h"
#include "elf_builder.h"
#include "video_core/amdgpu/oberon.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace Core;
using namespace Libraries::Kernel;
using namespace Libraries::VideoOut;

namespace {

// The libSceVideoOut function with this NID, as the HLE module exports it to the game.
template <typename F>
F VideoOut(const char* nid) {
    const auto* module = CurProc().hle_modules.FindModule("libSceVideoOut");
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            if (lib.name != "libSceVideoOut") {
                continue;
            }
            for (const auto& entry : lib.exports) {
                if (std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in libSceVideoOut";
    return nullptr;
}

// The libkernel function with this NID, as the HLE libkernel exports it to the game.
template <typename F>
F Libkernel(const char* nid) {
    const auto* module = CurProc().hle_modules.FindModule("libkernel");
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            if (lib.name != "libkernel") {
                continue;
            }
            for (const auto& entry : lib.exports) {
                if (std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in libkernel";
    return nullptr;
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

class VideoOutTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_videoout_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        game = root / fmt::format("game{}", ProcessId());
        fs::remove_all(game);
        fs::create_directories(game);
        TestElf::Ps5Module eboot;
        eboot.code = {0xC3}; // ret
        eboot.data.assign(0x200, 0);
        const auto bytes = eboot.Build();
        std::ofstream(game / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(game, "/app0", true);
        Libraries::InitHLELibs(CurProc().hle_modules);
        const std::vector<std::string> args{"/app0/eboot.bin"};
        ASSERT_EQ(KernExecve(CurProc(), "/app0/eboot.bin", args, {}, image), KernelError::Ok);
        ASSERT_EQ(SysDynlibProcessNeededAndRelocate(CurProc()), KernelError::Ok);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        Libraries::VideoOut::Reset();
        Libraries::VideoOut::SetVblankCallback(nullptr);
        Libraries::VideoOut::SetFlipCallback(nullptr);
        ResetEqueues();
        ThrState::Instance()->Reset();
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

    // Runs start on the game's first thread, as the emulator will, and waits for it.
    static void* RunMain(PthreadEntryFunc start, void* arg = nullptr,
                         const char* name = "GAME_MainThread") {
        PthreadT main = nullptr;
        EXPECT_EQ(posix_pthread_create_name_np(&main, nullptr, start, arg, name), 0);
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
    fs::path root;
    fs::path game;
    ExecveImage image{};
};

using OpenFn = s32(PS5_SYSV_ABI*)(s32, s32, s32, const void*);
using HandleFn = s32(PS5_SYSV_ABI*)(s32);
using SetAttributeFn = void(PS5_SYSV_ABI*)(BufferAttribute2*, u64, u32, u32, u32, u64, u32, u64);
using AddOptionFn = void(PS5_SYSV_ABI*)(BufferAttribute2*, u64);
using RegisterFn = s32(PS5_SYSV_ABI*)(s32, s32, s32, const Buffers*, s32, const BufferAttribute2*,
                                      s32, void*);
using HandleIntFn = s32(PS5_SYSV_ABI*)(s32, s32);
using AddVideoEventFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, s32, void*);
using DeleteVideoEventFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, s32);
using SubmitFlipFn = s32(PS5_SYSV_ABI*)(s32, s32, s32, s64);
using FlipStatusFn = s32(PS5_SYSV_ABI*)(s32, FlipStatus*);
using VblankStatusFn = s32(PS5_SYSV_ABI*)(s32, VblankStatus*);
using EventFn = s32(PS5_SYSV_ABI*)(const ProsperoKernelEvent*);
using EventDataFn = s32(PS5_SYSV_ABI*)(const ProsperoKernelEvent*, s64*);

OpenFn Open() {
    return VideoOut<OpenFn>("Up36PTk687E");
}
HandleFn Close() {
    return VideoOut<HandleFn>("uquVH4-Du78");
}
RegisterFn RegisterBuffers() {
    return VideoOut<RegisterFn>("rKBUtgRrtbk");
}
AddVideoEventFn AddFlipEvent() {
    return VideoOut<AddVideoEventFn>("HXzjK9yI30k");
}
SubmitFlipFn SubmitFlip() {
    return VideoOut<SubmitFlipFn>("U46NwOiJpys");
}
FlipStatusFn GetFlipStatus() {
    return VideoOut<FlipStatusFn>("SbU3dwp80lQ");
}
EventFn GetEventId() {
    return VideoOut<EventFn>("U2JJtSqNKZI");
}
EventDataFn GetEventData() {
    return VideoOut<EventDataFn>("rWUTcKdkUzQ");
}
EventFn GetEventCount() {
    return VideoOut<EventFn>("Mt4QHHkxkOc");
}
HandleFn IsFlipPending() {
    return VideoOut<HandleFn>("zgXifHT9ErY");
}

// Waits for the port's next flip event: its argument.
s64 PS5_SYSV_ABI WaitForFlip(ProsperoKernelEqueue eq) {
    ProsperoKernelEvent ev{};
    int out = -1;
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
    EXPECT_EQ(GetEventId()(&ev), 0);
    EXPECT_EQ(ev.filter, ProsperoKernelEvent::Filter::VideoOut);
    s64 arg = 0;
    EXPECT_EQ(GetEventData()(&ev, &arg), PROSPERO_OK);
    return arg;
}

void* PS5_SYSV_ABI VideoOutPorts(void*) {
    // Opening: the main port is 1, and opens once.
    EXPECT_EQ(Open()(255, 7, 0, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE) << "no such bus";
    EXPECT_EQ(Open()(255, BusTypeMain, 1, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(Open()(0, BusTypeMain, 0, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE)
        << "the system user's only";
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    EXPECT_EQ(handle, 1);
    EXPECT_EQ(Open()(255, BusTypeMain, 0, nullptr), PROSPERO_VIDEO_OUT_ERROR_RESOURCE_BUSY);
    const s32 sub = Open()(255, BusTypeSub, 0, nullptr);
    EXPECT_EQ(sub, 3);
    EXPECT_EQ(Close()(sub), PROSPERO_OK);
    EXPECT_EQ(Close()(sub), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Close()(0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(Close()(4), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);

    // The attribute: everything else zero.
    BufferAttribute2 attribute;
    std::memset(&attribute, 0xCC, sizeof(attribute));
    VideoOut<SetAttributeFn>("PjS5uASwcV8")(&attribute, 0x8000000022000000ULL, 1, 1920, 1080, 4, 5,
                                            6);
    EXPECT_EQ(attribute.pixel_format, 0x8000000022000000ULL);
    EXPECT_EQ(attribute.tiling_mode, 1u);
    EXPECT_EQ(attribute.width, 1920u);
    EXPECT_EQ(attribute.height, 1080u);
    EXPECT_EQ(attribute.option, 4u);
    EXPECT_EQ(attribute.dcc_control, 5u);
    EXPECT_EQ(attribute.dcc_cb_register_clear_color, 6u);
    EXPECT_EQ(attribute.reserved0, 0u);
    EXPECT_EQ(attribute.aspect_ratio, 0u);
    EXPECT_EQ(attribute.pitch_in_pixel, 0u);
    EXPECT_EQ(attribute.pad0, 0u);
    EXPECT_EQ(attribute.reserved1[2], 0u);
    VideoOut<AddOptionFn>("MBlv8YWoyOk")(&attribute, 0x20);
    EXPECT_EQ(attribute.option, 0x24u);
    attribute.option = BufferAttributeOptionAlphaPremultiplied;
    attribute.dcc_control = 0;

    // Registering buffers: checked in this order.
    std::vector<u32> pixels(64);
    const Buffers buffers[2] = {{pixels.data(), nullptr, {}}, {pixels.data() + 32, nullptr, {}}};
    EXPECT_EQ(RegisterBuffers()(2, 0, 0, nullptr, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS)
        << "before the handle";
    EXPECT_EQ(RegisterBuffers()(2, 0, 0, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, nullptr, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, nullptr, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    int option = 0;
    EXPECT_EQ(RegisterBuffers()(handle, 4, 0, buffers, 2, &attribute, 0, &option),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION);
    BufferAttribute2 bad = attribute;
    bad.pitch_in_pixel = 1920;
    EXPECT_EQ(RegisterBuffers()(handle, 4, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_PITCH);
    EXPECT_EQ(RegisterBuffers()(handle, 4, -1, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(RegisterBuffers()(handle, -1, 0, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(RegisterBuffers()(handle, 0, -1, buffers, 2, &attribute, 9, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 15, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 0, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 2, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_CATEGORY);
    const Buffers with_metadata[2] = {{pixels.data(), pixels.data(), {}},
                                      {pixels.data() + 32, pixels.data(), {}}};
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, with_metadata, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS)
        << "uncompressed: no metadata";
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 1, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE)
        << "two at least";
    bad = attribute;
    bad.reserved0 = 1;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    bad = attribute;
    bad.reserved1[1] = 1;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    bad = attribute;
    bad.option = 0x80000007;
    bad.width = 1000;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION);
    bad = attribute;
    bad.width = 1000;
    bad.pixel_format = 0x1234;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_RESOLUTION);
    bad.width = 1920;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_PIXEL_FORMAT);
    bad = attribute;
    bad.pixel_format = 0xc001120400000000ULL;
    bad.width = 3840;
    bad.height = 1600;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_RESOLUTION)
        << "not in this format";
    bad = attribute;
    bad.tiling_mode = 5;
    bad.aspect_ratio = 1;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_TILING_MODE);
    bad.tiling_mode = TilingModeTile;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO);
    bad = attribute;
    bad.option = 4;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION)
        << "options 0 to 2 go together";
    bad.option = 0x40;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_OPTION);
    bad = attribute;
    bad.dcc_control = 0x24;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL)
        << "uncompressed";
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &bad, 1, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_TILING_MODE)
        << "compressed, linear";
    BufferAttribute2 compressed = attribute;
    compressed.tiling_mode = TilingModeTile;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &compressed, 1, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL)
        << "compressed, without DCC";
    compressed.dcc_control = 0x48;
    compressed.width = 3840;
    compressed.height = 2160;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &compressed, 1, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_DCC_CONTROL)
        << "too wide for it";
    compressed.dcc_control = 0x208;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 14, buffers, 2, &compressed, 1, nullptr), PROSPERO_OK)
        << "the last two";
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED)
        << "the set's taken";
    EXPECT_EQ(RegisterBuffers()(handle, 1, 13, buffers, 2, &attribute, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_SLOT_OCCUPIED);
    const auto unregister = VideoOut<HandleIntFn>("N5KDtkIjjJ4");
    EXPECT_EQ(unregister(handle, 1), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(unregister(handle, 4), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(unregister(2, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(unregister(handle, 0), PROSPERO_OK);
    EXPECT_EQ(SubmitFlip()(handle, 14, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX)
        << "unregistered";
    bad = attribute;
    bad.width = 1600;
    bad.height = 900;
    EXPECT_EQ(RegisterBuffers()(handle, 1, 13, buffers, 2, &bad, 0, nullptr), PROSPERO_OK)
        << "free again, at a 16:9 size of its own";
    EXPECT_EQ(unregister(handle, 1), PROSPERO_OK);
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 0, nullptr), PROSPERO_OK);

    // Flip rates.
    const auto set_flip_rate = VideoOut<HandleIntFn>("CBiu4mCE1DA");
    EXPECT_EQ(set_flip_rate(2, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(set_flip_rate(handle, 3), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);
    EXPECT_EQ(set_flip_rate(handle, -1), PROSPERO_VIDEO_OUT_ERROR_INVALID_VALUE);

    // Flips: errors, then one each way.
    FlipStatus status;
    EXPECT_EQ(GetFlipStatus()(handle, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(GetFlipStatus()(2, &status), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 0u);
    EXPECT_EQ(status.flip_arg, -1);
    EXPECT_EQ(status.current_buffer, -1);
    EXPECT_EQ(SubmitFlip()(2, 0, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(SubmitFlip()(handle, 0, 0, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE);
    EXPECT_EQ(SubmitFlip()(handle, 0, 5, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE)
        << "a PS4 process's";
    EXPECT_EQ(SubmitFlip()(handle, 0, 7, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE);
    EXPECT_EQ(SubmitFlip()(handle, 0, 10, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_FLIP_MODE);
    EXPECT_EQ(SubmitFlip()(handle, 16, 0, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX)
        << "before the mode";
    EXPECT_EQ(SubmitFlip()(handle, 16, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(SubmitFlip()(handle, -3, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);
    EXPECT_EQ(SubmitFlip()(handle, 2, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX);

    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "flips"), PROSPERO_OK);
    int udata = 0;
    EXPECT_EQ(AddFlipEvent()(eq + 1000, handle, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(AddFlipEvent()(eq, 2, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(AddFlipEvent()(eq, handle, &udata), PROSPERO_OK);
    EXPECT_EQ(AddFlipEvent()(eq, handle, &udata), PROSPERO_OK) << "again";

    // From the CPU.
    EXPECT_EQ(SubmitFlip()(handle, 1, FlipModeVsync, -5), PROSPERO_OK);
    {
        ProsperoKernelEvent ev{};
        int out = -1;
        EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
        EXPECT_EQ(out, 1);
        EXPECT_EQ(ev.udata, &udata);
        EXPECT_EQ(ev.ident, (0x06ULL << 48) | (static_cast<u64>(handle) << 40))
            << "its kind and port";
        EXPECT_EQ(GetEventCount()(&ev), 1);
        EXPECT_EQ(ev.fflags, 1u);
        s64 arg = 0;
        EXPECT_EQ(GetEventData()(&ev, &arg), PROSPERO_OK);
        EXPECT_EQ(arg, -5) << "signed";
        EXPECT_EQ(GetEventData()(&ev, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        EXPECT_EQ(GetEventData()(nullptr, &arg), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        EXPECT_EQ(GetEventId()(nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        EXPECT_EQ(GetEventCount()(nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
        ProsperoKernelEvent other = ev;
        other.filter = ProsperoKernelEvent::Filter::User;
        EXPECT_EQ(GetEventId()(&other), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        EXPECT_EQ(GetEventData()(&other, &arg), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        EXPECT_EQ(GetEventCount()(&other), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        other = ev;
        other.ident = 3;
        EXPECT_EQ(GetEventId()(&other), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
        other.ident = 0x51ULL << 48;
        EXPECT_EQ(GetEventId()(&other), 8);
        other.ident = 0x60ULL << 48;
        EXPECT_EQ(GetEventId()(&other), 0xe);
        other.ident = 0x07ULL << 48;
        other.data = static_cast<s64>(0x8000000000000000ULL);
        EXPECT_EQ(GetEventData()(&other, &arg), PROSPERO_OK);
        EXPECT_EQ(arg, 0x800000000000) << "a vblank's isn't signed";
    }
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 1u);
    EXPECT_EQ(status.flip_arg, -5);
    EXPECT_EQ(status.current_buffer, 1);
    EXPECT_EQ(status.flip_pending_num, 0);
    EXPECT_EQ(status.gc_queue_num, 0);
    EXPECT_GT(status.process_time, 0u);

    // A flip rate of 2: one flip every third vblank.
    EXPECT_EQ(set_flip_rate(handle, 2), PROSPERO_OK);
    VblankStatus vblank{};
    const auto get_vblank_status = VideoOut<VblankStatusFn>("1FZBKy8HeNU");
    EXPECT_EQ(get_vblank_status(handle, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(get_vblank_status(2, &vblank), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(SubmitFlip()(handle, 0, FlipModeVsync, 1), PROSPERO_OK);
    EXPECT_EQ(SubmitFlip()(handle, 1, FlipModeVsyncMulti, 2), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 1);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    const u64 first = vblank.count;
    EXPECT_EQ(WaitForFlip(eq), 2);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    EXPECT_GE(vblank.count - first, 2u) << "not at the next vblank";
    EXPECT_LE(vblank.count - first, 4u);
    EXPECT_EQ(set_flip_rate(handle, 0), PROSPERO_OK);

    // The queue holds 16.
    s32 result = PROSPERO_OK;
    int queued = 0;
    while (queued < 20 && (result = SubmitFlip()(handle, 0, FlipModeVsync, 0)) == PROSPERO_OK) {
        queued++;
    }
    EXPECT_EQ(result, PROSPERO_VIDEO_OUT_ERROR_FLIP_QUEUE_FULL);
    EXPECT_GE(queued, 16);
    EXPECT_LE(queued, 17) << "a vblank may take one";
    EXPECT_GE(IsFlipPending()(handle), 15);

    // Vblank events, and waits.
    const auto add_vblank_event = VideoOut<AddVideoEventFn>("Xru92wHJRmg");
    const auto add_pre_vblank_event = VideoOut<AddVideoEventFn>("keipklF0pMY");
    ProsperoKernelEqueue vblanks = 0;
    EXPECT_EQ(CreateEqueue()(&vblanks, "vblanks"), PROSPERO_OK);
    EXPECT_EQ(add_vblank_event(vblanks, handle, nullptr), PROSPERO_OK);
    EXPECT_EQ(add_pre_vblank_event(vblanks, handle, nullptr), PROSPERO_OK);
    EXPECT_EQ(add_vblank_event(vblanks, 2, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    // Two vblanks since the events were added, however slow the machine.
    const auto wait_vblank = VideoOut<HandleFn>("j6RaAUlaLv0");
    EXPECT_EQ(wait_vblank(handle), PROSPERO_OK);
    EXPECT_EQ(wait_vblank(handle), PROSPERO_OK);
    ProsperoKernelEvent evs[2]{};
    int out = -1;
    u32 timeout = 1'000'000;
    EXPECT_EQ(WaitEqueue()(vblanks, evs, 2, &out, &timeout), PROSPERO_OK);
    EXPECT_EQ(out, 2);
    bool seen[2] = {};
    for (const auto& ev : evs) {
        const s32 id = GetEventId()(&ev);
        EXPECT_TRUE(id == 1 || id == 2) << id;
        if (id == 1 || id == 2) {
            seen[id - 1] = true;
            EXPECT_GE(GetEventCount()(&ev), 2) << "two vblanks or more since added";
        }
    }
    EXPECT_TRUE(seen[0] && seen[1]);
    EXPECT_EQ(wait_vblank(2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    const u64 before = vblank.count;
    EXPECT_EQ(wait_vblank(handle), PROSPERO_OK);
    EXPECT_EQ(get_vblank_status(handle, &vblank), PROSPERO_OK);
    EXPECT_GT(vblank.count, before);
    EXPECT_GT(vblank.process_time, 0u);

    // Deleting events.
    const auto delete_vblank_event = VideoOut<DeleteVideoEventFn>("oNOQn3knW6s");
    const auto delete_pre_vblank_event = VideoOut<DeleteVideoEventFn>("elWQ9vERF-Q");
    const auto delete_flip_event = VideoOut<DeleteVideoEventFn>("-Ozn0F1AFRg");
    EXPECT_EQ(delete_vblank_event(vblanks, 2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(delete_vblank_event(vblanks + 1000, handle),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(delete_vblank_event(vblanks, handle), PROSPERO_OK);
    EXPECT_EQ(delete_vblank_event(vblanks, handle), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT)
        << "twice";
    EXPECT_EQ(delete_pre_vblank_event(vblanks, handle), PROSPERO_OK);
    EXPECT_EQ(delete_flip_event(vblanks, handle), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT)
        << "never added";
    timeout = 0;
    while (WaitEqueue()(vblanks, evs, 2, &out, &timeout) == PROSPERO_OK) {
    }
    timeout = 60'000;
    EXPECT_EQ(WaitEqueue()(vblanks, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "deleted";

    // Closing ends the flips and deletes the events from their queues, triggered or not.
    while (IsFlipPending()(handle) != 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(SubmitFlip()(handle, 0, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    timeout = 0;
    EXPECT_EQ(WaitEqueue()(eq, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "the last flips' event";
    EXPECT_EQ(Open()(255, BusTypeMain, 0, nullptr), handle) << "opens again";
    EXPECT_EQ(SubmitFlip()(handle, 0, FlipModeVsync, 0), PROSPERO_VIDEO_OUT_ERROR_INVALID_INDEX)
        << "no buffers";
    EXPECT_EQ(SubmitFlip()(handle, BufferIndexBlack, FlipModeVsync, 0), PROSPERO_OK);
    timeout = 60'000;
    EXPECT_EQ(WaitEqueue()(eq, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "no flip event";
    // A slow machine may not have flipped yet.
    while (IsFlipPending()(handle) != 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.count, 1u) << "a new port";
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(vblanks), PROSPERO_OK);
    return nullptr;
}

using DeleteFn = s32(PS5_SYSV_ABI*)(ProsperoKernelEqueue, s32);

AddVideoEventFn AddVblankEvent() {
    return VideoOut<AddVideoEventFn>("Xru92wHJRmg");
}
AddVideoEventFn AddPreVblankStartEvent() {
    return VideoOut<AddVideoEventFn>("keipklF0pMY");
}
DeleteFn DeleteVblankEvent() {
    return VideoOut<DeleteFn>("oNOQn3knW6s");
}
DeleteFn DeletePreVblankStartEvent() {
    return VideoOut<DeleteFn>("elWQ9vERF-Q");
}
HandleFn WaitVblank() {
    return VideoOut<HandleFn>("j6RaAUlaLv0");
}
VblankStatusFn GetVblankStatus() {
    return VideoOut<VblankStatusFn>("1FZBKy8HeNU");
}

// Waits for one event of the queue: the event.
ProsperoKernelEvent PS5_SYSV_ABI NextEvent(ProsperoKernelEqueue eq) {
    ProsperoKernelEvent ev{};
    int out = -1;
    EXPECT_EQ(WaitOne(eq, &ev, &out, 1'000'000), PROSPERO_OK);
    EXPECT_EQ(out, 1);
    return ev;
}

void* PS5_SYSV_ABI VblankEvents(void*) {
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    EXPECT_EQ(handle, 1);
    ProsperoKernelEqueue vblanks = 0;
    ProsperoKernelEqueue pre_vblanks = 0;
    EXPECT_EQ(CreateEqueue()(&vblanks, "vblanks"), PROSPERO_OK);
    EXPECT_EQ(CreateEqueue()(&pre_vblanks, "pre_vblanks"), PROSPERO_OK);

    // Adding: the port first, then the queue.
    int udata = 0;
    EXPECT_EQ(AddVblankEvent()(vblanks + 1000, 2, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(AddVblankEvent()(vblanks + 1000, handle, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(AddPreVblankStartEvent()(pre_vblanks, 0, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(AddPreVblankStartEvent()(pre_vblanks + 1000, handle, nullptr),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(AddVblankEvent()(vblanks, handle, &udata), PROSPERO_OK);
    EXPECT_EQ(AddPreVblankStartEvent()(pre_vblanks, handle, &udata), PROSPERO_OK);

    // A vblank: its kind and port, and the vblank count as its data.
    ProsperoKernelEvent ev = NextEvent(vblanks);
    EXPECT_EQ(ev.ident, (0x07ULL << 48) | (static_cast<u64>(handle) << 40));
    EXPECT_EQ(ev.filter, ProsperoKernelEvent::Filter::VideoOut);
    EXPECT_EQ(ev.udata, &udata);
    EXPECT_EQ(GetEventId()(&ev), 1);
    EXPECT_GE(GetEventCount()(&ev), 1);
    s64 count = 0;
    EXPECT_EQ(GetEventData()(&ev, &count), PROSPERO_OK);
    VblankStatus status{};
    EXPECT_EQ(GetVblankStatus()(handle, &status), PROSPERO_OK);
    EXPECT_GE(count, 1);
    EXPECT_GE(static_cast<s64>(status.count), count) << "the vblank count at the event";
    EXPECT_GT(status.process_time, 0u);
    EXPECT_GT(status.process_time_counter, 0u);

    // A pre-vblank start: its own kind.
    ev = NextEvent(pre_vblanks);
    EXPECT_EQ(ev.ident, (0x59ULL << 48) | (static_cast<u64>(handle) << 40));
    EXPECT_EQ(ev.udata, &udata);
    EXPECT_EQ(GetEventId()(&ev), 2);
    s64 pre_count = 0;
    EXPECT_EQ(GetEventData()(&ev, &pre_count), PROSPERO_OK);
    EXPECT_GE(pre_count, 1);

    // Each vblank triggers each again; the count says how many since the last wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    ev = NextEvent(vblanks);
    EXPECT_GE(GetEventCount()(&ev), 2);
    s64 later = 0;
    EXPECT_EQ(GetEventData()(&ev, &later), PROSPERO_OK);
    EXPECT_GT(later, count);
    ev = NextEvent(pre_vblanks);
    EXPECT_EQ(GetEventData()(&ev, &later), PROSPERO_OK);
    EXPECT_GT(later, pre_count);

    // Waiting for a vblank.
    EXPECT_EQ(WaitVblank()(2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(GetVblankStatus()(handle, &status), PROSPERO_OK);
    const u64 before = status.count;
    EXPECT_EQ(WaitVblank()(handle), PROSPERO_OK);
    EXPECT_EQ(GetVblankStatus()(handle, &status), PROSPERO_OK);
    EXPECT_GT(status.count, before);
    EXPECT_EQ(GetVblankStatus()(handle, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    EXPECT_EQ(GetVblankStatus()(2, nullptr), PROSPERO_VIDEO_OUT_ERROR_INVALID_ADDRESS)
        << "the address before the handle";

    // Deleting: the port, then the queue, then the event.
    EXPECT_EQ(DeletePreVblankStartEvent()(pre_vblanks, 2), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    EXPECT_EQ(DeletePreVblankStartEvent()(pre_vblanks + 1000, handle),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT_QUEUE);
    EXPECT_EQ(DeletePreVblankStartEvent()(vblanks, handle), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT)
        << "not on this queue";
    EXPECT_EQ(DeletePreVblankStartEvent()(pre_vblanks, handle), PROSPERO_OK);
    EXPECT_EQ(DeletePreVblankStartEvent()(pre_vblanks, handle),
              PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
    u32 timeout = 0;
    ProsperoKernelEvent evs[2]{};
    int out = -1;
    while (WaitEqueue()(pre_vblanks, evs, 2, &out, &timeout) == PROSPERO_OK) {
    }
    timeout = 60'000;
    EXPECT_EQ(WaitEqueue()(pre_vblanks, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT)
        << "deleted";
    ev = NextEvent(vblanks);
    EXPECT_EQ(GetEventId()(&ev), 1) << "the vblank event stays";

    // A port's events go when it closes.
    EXPECT_EQ(AddPreVblankStartEvent()(pre_vblanks, handle, nullptr), PROSPERO_OK);
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(DeleteVblankEvent()(vblanks, handle), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE);
    while (WaitEqueue()(vblanks, evs, 2, &out, &timeout) == PROSPERO_OK) {
    }
    EXPECT_EQ(WaitEqueue()(vblanks, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(WaitEqueue()(pre_vblanks, evs, 2, &out, &timeout), PROSPERO_KERNEL_ERROR_ETIMEDOUT);

    // Every bus has them.
    const s32 sub = Open()(255, BusTypeSub, 0, nullptr);
    EXPECT_EQ(sub, 3);
    EXPECT_EQ(AddPreVblankStartEvent()(pre_vblanks, sub, nullptr), PROSPERO_OK);
    ev = NextEvent(pre_vblanks);
    EXPECT_EQ(ev.ident, (0x59ULL << 48) | (static_cast<u64>(sub) << 40));
    EXPECT_EQ(DeleteVblankEvent()(vblanks, sub), PROSPERO_VIDEO_OUT_ERROR_INVALID_EVENT);
    EXPECT_EQ(Close()(sub), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(vblanks), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(pre_vblanks), PROSPERO_OK);
    return nullptr;
}

// What the presenter's callbacks saw.
struct Presented {
    std::mutex mutex;
    std::vector<std::pair<VAddr, u32>> flips;
    std::vector<u64> tags;
    std::atomic<u32> vblanks{0};
};
Presented* g_presented = nullptr;

void* PS5_SYSV_ABI PresenterCallbacks(void*) {
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    std::vector<u32> pixels(64);
    const Buffers buffers[2] = {{pixels.data(), nullptr, {}}, {pixels.data() + 32, nullptr, {}}};
    BufferAttribute2 attribute{};
    attribute.pixel_format = 0x8000000022000000ULL;
    attribute.width = 1920;
    attribute.height = 1080;
    attribute.tiling_mode = TilingModeLinear;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 0, nullptr), PROSPERO_OK);
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "flips"), PROSPERO_OK);
    EXPECT_EQ(AddFlipEvent()(eq, handle, nullptr), PROSPERO_OK);

    EXPECT_EQ(SubmitFlip()(handle, 1, FlipModeVsync, 3), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 3);
    EXPECT_EQ(SubmitFlip()(handle, BufferIndexBlank, FlipModeVsync, 4), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 4);
    // The vblank callback runs after the flip's events, at the same vblank.
    EXPECT_EQ(WaitVblank()(handle), PROSPERO_OK);
    {
        std::scoped_lock lock{g_presented->mutex};
        const auto& flips = g_presented->flips;
        const auto& tags = g_presented->tags;
        EXPECT_EQ(flips.size(), 2u);
        if (flips.size() == 2) {
            EXPECT_EQ(flips[0].first, reinterpret_cast<VAddr>(pixels.data() + 32));
            EXPECT_EQ(flips[0].second, 1920u);
            EXPECT_EQ(flips[1].first, 0u) << "a blank flip";
            EXPECT_EQ(flips[1].second, 0u);
        }
        EXPECT_EQ(tags, (std::vector<u64>{101, 102})) << "one flipped vblank each";
    }
    EXPECT_GT(g_presented->vblanks.load(), 2u);
    FlipStatus status{};
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_GT(status.process_time_counter, 0u);
    EXPECT_GT(status.submit_process_time_counter, 0u);
    EXPECT_LE(status.submit_process_time_counter, status.process_time_counter);
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI OpensAPort(void*) {
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    EXPECT_EQ(handle, 1);
    EXPECT_EQ(WaitVblank()(handle), PROSPERO_OK);
    return nullptr;
}

// The function with this NID that the HLE module exports from the library.
template <typename F>
F Hle(const char* module_name, const char* nid) {
    const auto* module = CurProc().hle_modules.FindModule(module_name);
    if (module != nullptr) {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (std::strcmp(entry.nid, nid) == 0) {
                    return reinterpret_cast<F>(entry.address);
                }
            }
        }
    }
    ADD_FAILURE() << nid << " isn't in " << module_name;
    return nullptr;
}

using SetFlipFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u32, s32, u32, s64);
using SubmitDcbFn = s32(PS5_SYSV_ABI*)(const Libraries::Agc::Packet*);
using IndexSizeFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u8, u8);
using SubmitMultiDcbsFn = s32(PS5_SYSV_ABI*)(u32* const*, const u32*, u32);

void* PS5_SYSV_ABI GpuFlips(void*) {
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    std::vector<u32> pixels(64);
    const Buffers buffers[2] = {{pixels.data(), nullptr, {}}, {pixels.data() + 32, nullptr, {}}};
    BufferAttribute2 attribute{};
    attribute.pixel_format = 0x8000000022000000ULL;
    attribute.width = 1920;
    attribute.height = 1080;
    attribute.tiling_mode = TilingModeLinear;
    EXPECT_EQ(RegisterBuffers()(handle, 0, 0, buffers, 2, &attribute, 0, nullptr), PROSPERO_OK);
    ProsperoKernelEqueue eq = 0;
    EXPECT_EQ(CreateEqueue()(&eq, "flips"), PROSPERO_OK);
    EXPECT_EQ(AddFlipEvent()(eq, handle, nullptr), PROSPERO_OK);
    s32 bus = -1;
    u64* labels = GetBufferLabels(handle, &bus);
    EXPECT_NE(labels, nullptr);
    EXPECT_EQ(bus, BusTypeMain);

    // The flip packet.
    std::vector<u32> memory(160, 0xDEADBEEF);
    Libraries::Agc::CommandBuffer cb{};
    cb.bottom = memory.data();
    cb.top = memory.data() + memory.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    const auto set_flip = Hle<SetFlipFn>("libSceAgc", "YUeqkyT7mEQ");
    const auto submit = Hle<SubmitDcbFn>("libSceAgcDriver", "UglJIZjGssM");
    EXPECT_EQ(set_flip(nullptr, handle, 0, FlipModeVsync, 7), nullptr);
    EXPECT_EQ(set_flip(&cb, 2, 0, FlipModeVsync, 7), nullptr) << "not open";
    EXPECT_EQ(set_flip(&cb, handle, 16, FlipModeVsync, 7), nullptr);
    EXPECT_EQ(set_flip(&cb, handle, -3, FlipModeVsync, 7), nullptr);
    EXPECT_EQ(cb.cursor_up, cb.bottom) << "nothing written";
    u32* cmd = set_flip(&cb, handle, 1, FlipModeVsync, -7);
    EXPECT_EQ(cmd, memory.data());
    EXPECT_EQ(cb.cursor_up, cb.bottom + 64);
    EXPECT_EQ(memory[0], 0xC0027904u);
    EXPECT_EQ(memory[1], 0x342u);
    EXPECT_EQ(memory[2], 0xC7010000u | (1u << 8) | (1u << 3) | 7u);
    EXPECT_EQ(memory[3], 0u) << "the bus";
    EXPECT_EQ(memory[8] | (static_cast<u64>(memory[9]) << 32), static_cast<u64>(-7));
    EXPECT_EQ(memory[13] | (static_cast<u64>(memory[14]) << 32), reinterpret_cast<u64>(labels + 1));
    EXPECT_EQ(memory[15], 1u);
    EXPECT_EQ(memory[17], static_cast<u32>(handle));
    EXPECT_EQ(memory[18], 0xC02C1000u) << "a NOP to the end of the block";
    EXPECT_EQ(memory[63], 0xDEADBEEFu);

    // Submitting it flips, and the label says the buffer is shown.
    EXPECT_EQ(submit(nullptr), PROSPERO_KERNEL_ERROR_EINVAL);
    const Libraries::Agc::Packet none{nullptr, 64, 0, {}};
    EXPECT_EQ(submit(&none), PROSPERO_OK);
    const Libraries::Agc::Packet flip{memory.data(), 64, 0, {}};
    EXPECT_EQ(submit(&flip), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), -7);
    // The GPU runs it on its own thread.
    Libraries::Agc::WaitGpuIdle();
    EXPECT_EQ(labels[1], 1u);
    EXPECT_EQ(labels[0], 0u);
    FlipStatus status{};
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.current_buffer, 1);
    EXPECT_EQ(status.gc_queue_num, 0);
    EXPECT_EQ(status.count, 1u);

    // Among other packets: a filler dword, a register set to USERDATA_2 without R, which isn't a
    // flip, and a blank flip that writes no label, even with an address.
    labels[1] = 0;
    cb.cursor_up = cb.bottom;
    EXPECT_NE(Hle<IndexSizeFn>("libSceAgc", "GIIW2J37e70")(&cb, 1, 0), nullptr);
    memory[3] = 0x80000000u;
    memory[4] = 0xC0027900u;
    memory[5] = 0x342u;
    memory[6] = 0xC7010000u;
    memory[7] = 0;
    cb.cursor_up = cb.bottom + 8;
    cmd = set_flip(&cb, handle, BufferIndexBlank, FlipModeVsync, 9);
    EXPECT_EQ(cmd, memory.data() + 8);
    EXPECT_EQ(memory[8 + 15], 0u);
    memory[8 + 13] = static_cast<u32>(reinterpret_cast<u64>(labels + 1));
    memory[8 + 14] = static_cast<u32>(reinterpret_cast<u64>(labels + 1) >> 32);
    memory[8 + 15] = 5;
    const Libraries::Agc::Packet blank{memory.data(), 72, 0, {}};
    EXPECT_EQ(submit(&blank), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 9);
    Libraries::Agc::WaitGpuIdle();
    EXPECT_EQ(labels[1], 0u);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.current_buffer, BufferIndexBlank);

    // Found among draw packets, and after a NOP of the largest count, which is one dword.
    using DrawAutoFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u32, u64);
    using EventWriteFn =
        u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u8, const volatile void*);
    std::vector<u32> draws(128, 0xDEADBEEF);
    Libraries::Agc::CommandBuffer draw_cb{};
    draw_cb.bottom = draws.data();
    draw_cb.top = draws.data() + draws.size();
    draw_cb.cursor_up = draw_cb.bottom;
    draw_cb.cursor_down = draw_cb.top;
    EXPECT_NE(Hle<DrawAutoFn>("libSceAgc", "Yw0jKSqop+E")(&draw_cb, 3, 0), nullptr);
    *draw_cb.cursor_up++ = 0xFFFF1000u;
    EXPECT_NE(Hle<EventWriteFn>("libSceAgc", "aJf+j5yntiU")(&draw_cb, 0x38, draws.data()), nullptr);
    EXPECT_NE(set_flip(&draw_cb, handle, 1, FlipModeVsync, 11), nullptr);
    const Libraries::Agc::Packet drawn{
        draws.data(), static_cast<u32>(draw_cb.cursor_up - draw_cb.bottom), 0, {}};
    EXPECT_EQ(drawn.dw_num, 3u + 1 + 4 + 64);
    EXPECT_EQ(submit(&drawn), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 11);
    EXPECT_EQ(GetFlipStatus()(handle, &status), PROSPERO_OK);
    EXPECT_EQ(status.current_buffer, 1);

    // Several at once, in order; a missing or empty one is skipped. The Agr submits are the same.
    std::vector<u32> empty;
    u32* const dcbs[3] = {memory.data(), nullptr, empty.data()};
    const u32 sizes[3] = {72, 5, 0};
    const auto submit_multi = Hle<SubmitMultiDcbsFn>("libSceAgcDriver", "6UzEidRZwkg");
    EXPECT_EQ(submit_multi(nullptr, sizes, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(submit_multi(dcbs, nullptr, 1), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(submit_multi(nullptr, nullptr, 0), PROSPERO_OK);
    EXPECT_EQ(submit_multi(dcbs, sizes, 3), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 9);
    std::vector<u32> second(memory.begin() + 8, memory.begin() + 72);
    second[8] = 10;
    u32* const two[2] = {memory.data(), second.data()};
    const u32 two_sizes[2] = {72, 64};
    EXPECT_EQ(Hle<SubmitMultiDcbsFn>("libSceAgcDriver", "+T8Xo6LtFJI")(two, two_sizes, 2),
              PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 9);
    EXPECT_EQ(WaitForFlip(eq), 10);
    EXPECT_EQ(Hle<SubmitDcbFn>("libSceAgcDriver", "AhGvpITrf4M")(&blank), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 9);

    // One cut short, or with a broken block, does nothing. The GPU runs each on its own thread,
    // so each is done before the buffer changes. A flip without R, or a packet of unknown type,
    // stops the emulator (OberonTest).
    const Libraries::Agc::Packet cut{memory.data(), 71, 0, {}};
    EXPECT_EQ(submit(&cut), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    memory[8 + 10] = 0;
    EXPECT_EQ(submit(&blank), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    // A broken block ends its buffer: the flip after it isn't run.
    constexpr u32 FlipDw = Libraries::Agc::Pm4::FLIP_PACKET_DW;
    std::vector<u32> broken_then_whole(memory.begin() + 8, memory.begin() + 8 + FlipDw);
    broken_then_whole.insert(broken_then_whole.end(), memory.begin() + 8,
                             memory.begin() + 8 + FlipDw);
    broken_then_whole[FlipDw + 10] = 0xC0064900u;
    const Libraries::Agc::Packet two_flips{broken_then_whole.data(), 2 * FlipDw, 0, {}};
    EXPECT_EQ(submit(&two_flips), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    memory[8 + 10] = 0xC0064900u;
    memory[8 + 4] = 0;
    EXPECT_EQ(submit(&blank), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    memory[8 + 4] = 0xC0043704u;
    ProsperoKernelEvent ev{};
    int out = -1;
    EXPECT_EQ(WaitOne(eq, &ev, &out, 100'000), PROSPERO_KERNEL_ERROR_ETIMEDOUT);
    EXPECT_EQ(IsFlipPending()(handle), 0);
    EXPECT_EQ(submit(&blank), PROSPERO_OK);
    EXPECT_EQ(WaitForFlip(eq), 9) << "whole again";

    // Frames that take turns on two buffers, each waiting on the GPU until its buffer isn't shown:
    // the next flip clears a buffer's label.
    using WaitSafeFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u32, s32);
    const auto wait_safe = Hle<WaitSafeFn>("libSceAgc", "MWiElSNE8j8");
    std::array<std::vector<u32>, 6> frames;
    for (s32 i = 0; i < static_cast<s32>(frames.size()); i++) {
        auto& frame = frames[i];
        frame.assign(160, 0xDEADBEEF);
        Libraries::Agc::CommandBuffer frame_cb{};
        frame_cb.bottom = frame.data();
        frame_cb.top = frame.data() + frame.size();
        frame_cb.cursor_up = frame_cb.bottom;
        frame_cb.cursor_down = frame_cb.top;
        EXPECT_NE(wait_safe(&frame_cb, handle, i % 2), nullptr);
        EXPECT_NE(set_flip(&frame_cb, handle, i % 2, FlipModeVsync, 100 + i), nullptr);
        const Libraries::Agc::Packet packet{
            frame.data(), static_cast<u32>(frame_cb.cursor_up - frame_cb.bottom), 0, {}};
        EXPECT_EQ(submit(&packet), PROSPERO_OK);
        ProsperoKernelEvent flipped{};
        int flips = -1;
        const s32 result = WaitOne(eq, &flipped, &flips, 1'000'000);
        EXPECT_EQ(result, PROSPERO_OK) << "frame " << i;
        if (result != PROSPERO_OK) {
            // Lets the GPU go on.
            std::atomic_ref{labels[i % 2]}.store(0);
            break;
        }
    }
    Libraries::Agc::WaitGpuIdle();
    EXPECT_EQ(labels[0], 0u);
    EXPECT_EQ(labels[1], 1u) << "the last one is still shown";

    // The packet names the port: the sub bus's here.
    const s32 sub = Open()(255, BusTypeSub, 0, nullptr);
    EXPECT_EQ(sub, 3);
    cb.cursor_up = cb.bottom + 8;
    EXPECT_NE(set_flip(&cb, sub, BufferIndexBlack, FlipModeVsync, 0), nullptr);
    EXPECT_EQ(memory[8 + 3], static_cast<u32>(BusTypeSub));
    EXPECT_EQ(memory[8 + 17], 3u);
    EXPECT_EQ(Close()(sub), PROSPERO_OK);

    // A flip that fails, on a closed port, is skipped.
    cb.cursor_up = cb.bottom;
    EXPECT_NE(set_flip(&cb, handle, 0, FlipModeVsync, 11), nullptr);
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(submit(&flip), PROSPERO_OK);
    Libraries::Agc::WaitGpuIdle();
    EXPECT_EQ(labels[0], 1u) << "the GPU still writes the label";
    EXPECT_EQ(DeleteEqueue()(eq), PROSPERO_OK);
    return nullptr;
}

void* PS5_SYSV_ABI ReopensAfterReset(void*) {
    EXPECT_EQ(WaitVblank()(1), PROSPERO_VIDEO_OUT_ERROR_INVALID_HANDLE) << "closed";
    EXPECT_EQ(Open()(255, BusTypeMain, 0, nullptr), 1) << "and opens again";
    EXPECT_EQ(WaitVblank()(1), PROSPERO_OK) << "the vblanks start again";
    return nullptr;
}

using WaitUntilSafeFn = u32*(PS5_SYSV_ABI*)(Libraries::Agc::CommandBuffer*, u32, s32);

void* PS5_SYSV_ABI WaitsUntilSafeForRendering(void*) {
    const s32 handle = Open()(255, BusTypeMain, 0, nullptr);
    EXPECT_GT(handle, 0);
    std::vector<u32> memory(80, 0xDEADBEEF);
    Libraries::Agc::CommandBuffer cb{};
    cb.bottom = memory.data();
    cb.top = memory.data() + memory.size();
    cb.cursor_up = cb.bottom;
    cb.cursor_down = cb.top;
    const auto wait = Hle<WaitUntilSafeFn>("libSceAgc", "MWiElSNE8j8");
    EXPECT_EQ(wait(&cb, 2, 0), nullptr) << "not open";
    EXPECT_EQ(wait(&cb, handle, 16), nullptr);
    EXPECT_EQ(wait(&cb, handle, -3), nullptr);
    EXPECT_EQ(cb.cursor_up, cb.bottom) << "nothing written";

    // The block: tags around a wait until the buffer's label is 0, then filler.
    s32 bus = -1;
    u64* labels = GetBufferLabels(handle, &bus);
    const u64 label = reinterpret_cast<u64>(labels + 3);
    u32* cmd = wait(&cb, handle, 3);
    EXPECT_EQ(cmd, memory.data());
    if (cmd == nullptr) {
        return nullptr;
    }
    EXPECT_EQ(cb.cursor_up - cb.bottom, 32);
    const u32 expected[16] = {
        0xC0017900u | (1 << 2),
        0x342,
        0xCB000003,
        0xC0079300u,
        0x10u | 3u | (1u << 8) | (3u << 25),
        static_cast<u32>(label),
        static_cast<u32>(label >> 32),
        0,
        0,
        0xFFFFFFFF,
        0xFFFFFFFF,
        0x40,
        0xC0017900u | (1 << 2),
        0x342,
        0xCB000023,
        0xC00F1000u,
    };
    for (size_t i = 0; i < std::size(expected); i++) {
        EXPECT_EQ(cmd[i], expected[i]) << i;
    }
    // No buffer: a NOP in the wait's place.
    cmd = wait(&cb, handle, BufferIndexBlank);
    EXPECT_EQ(cmd[2], 0xCB00001Fu);
    EXPECT_EQ(cmd[3], 0xC0071000u);
    EXPECT_EQ(cmd[14], 0xCB00003Fu);

    // The GPU waits while the label isn't 0, and goes on once it is.
    labels[3] = 1;
    const Libraries::Agc::Packet packet{memory.data(), 64, 0, {}};
    const auto submit_dcb = Hle<SubmitDcbFn>("libSceAgcDriver", "UglJIZjGssM");
    EXPECT_EQ(submit_dcb(&packet), PROSPERO_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(Libraries::Agc::Gpu().IsGpuIdle());
    std::atomic_ref<u64>{labels[3]}.store(0);
    Libraries::Agc::WaitGpuIdle();
    EXPECT_EQ(Close()(handle), PROSPERO_OK);
    EXPECT_EQ(wait(&cb, handle, BufferIndexBlank), nullptr) << "closed: no label needed";
    return nullptr;
}

} // namespace

TEST_F(VideoOutTest, Ports) {
    RunMain(VideoOutPorts);
}

TEST_F(VideoOutTest, WaitsUntilSafeForRendering) {
    RunMain(WaitsUntilSafeForRendering);
}

TEST_F(VideoOutTest, FlipsFromTheGpu) {
    RunMain(GpuFlips);
}

TEST_F(VideoOutTest, VblankAndPreVblankStartEvents) {
    RunMain(VblankEvents);
}

TEST_F(VideoOutTest, PresenterCallbacks) {
    Presented presented;
    g_presented = &presented;
    SetFlipCallback([&presented](VAddr address, const BufferAttribute2& attribute) {
        std::scoped_lock lock{presented.mutex};
        presented.flips.emplace_back(address, attribute.width);
        return u64{100} + presented.flips.size();
    });
    SetVblankCallback([&presented](bool flipped, u64 frame_tag) {
        presented.vblanks++;
        if (flipped) {
            std::scoped_lock lock{presented.mutex};
            presented.tags.push_back(frame_tag);
        }
    });
    RunMain(PresenterCallbacks);
    SetVblankCallback(nullptr);
    SetFlipCallback(nullptr);
    g_presented = nullptr;
}

TEST_F(VideoOutTest, ResetClosesThePorts) {
    std::atomic<u32> vblanks{0};
    SetVblankCallback([&vblanks](bool, u64) { vblanks++; });
    RunMain(OpensAPort);
    EXPECT_GT(vblanks.load(), 0u);
    Reset();
    const u32 at_reset = vblanks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(vblanks.load(), at_reset) << "the vblank thread stopped";
    SetVblankCallback(nullptr);
    RunMain(ReopensAfterReset);
}
