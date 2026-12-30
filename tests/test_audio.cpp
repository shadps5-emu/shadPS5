// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>

#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/file_sys/fs.h"
#include "core/kernel/address_space.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/audio/audioin.h"
#include "core/libraries/audio/audioin_error.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/audio/audioout2.h"
#include "core/libraries/audio/audioout_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/libraries/user_service/user_service.h"
#include "core/user_settings.h"
#include "elf_builder.h"

namespace fs = std::filesystem;
using namespace Libraries::AudioOut;
using namespace std::chrono_literals;

namespace {

constexpr s32 SYSTEM_USER = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_SYSTEM;
constexpr s32 USER = Libraries::UserService::PROSPERO_USER_SERVICE_USER_ID_FIRST;

ProsperoAudioOutParamExtendedInformation Format(ProsperoAudioOutParamFormat format, u32 attrs = 0) {
    ProsperoAudioOutParamExtendedInformation param{};
    std::memcpy(&param, &attrs, sizeof(attrs));
    param.data_format.Assign(format);
    return param;
}

constexpr s32 Handle(ProsperoAudioOutPort type, s32 port_id) {
    return 0x20000000 | (static_cast<s32>(type) << 16) | port_id;
}

// The audio out on SDL's dummy driver, with its output threads as the game's threads and the
// default user, as the emulator runs a game: a game is loaded, for the threads' TLS.
// OpenAL Soft reads these once: its wave writer plays to a file, at the pace of a device.
fs::path OpenALWaveFile() {
    static const fs::path file = [] {
        // Its own folder: ctest runs the tests side by side, each in its own process.
        const auto dir = fs::temp_directory_path() / "shadps5_audio_test_openal" /
                         ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::create_directories(dir);
        const auto wave = dir / "played.wav";
        const auto conf = dir / "alsoft.conf";
        std::ofstream(conf) << "[general]\ndrivers = wave\nsample-type = float32\n"
                            << "[wave]\nfile = " << wave.string() << "\n";
#ifdef _WIN32
        _putenv_s("ALSOFT_CONF", conf.string().c_str());
#else
        setenv("ALSOFT_CONF", conf.string().c_str(), 1);
#endif
        return wave;
    }();
    return file;
}

// The samples in OpenAL's wave file, past its header: the data chunk is the file's last.
std::vector<float> ReadWave(const fs::path& file) {
    std::ifstream in{file, std::ios::binary};
    const std::string bytes{std::istreambuf_iterator<char>{in}, {}};
    const auto data = bytes.find("data");
    if (data == std::string::npos) {
        return {};
    }
    std::vector<float> samples((bytes.size() - data - 8) / sizeof(float));
    std::memcpy(samples.data(), bytes.data() + data + 8, samples.size() * sizeof(float));
    return samples;
}

class AudioOutTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        memory = Core::Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        root = fs::temp_directory_path() / "shadps5_audio_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        fs::create_directories(root);
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        EmulatorSettings.SetDefaultValues();
        TestElf::Ps5Module eboot;
        eboot.code = {0xC3}; // ret
        eboot.data.assign(0x200, 0);
        const auto bytes = eboot.Build();
        std::ofstream(root / "eboot.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        mnt()->Mount(root, "/app0", true);
        Libraries::InitHLELibs(Core::CurProc().hle_modules);
        const std::vector<std::string> args{"/app0/eboot.bin"};
        ASSERT_EQ(Core::KernExecve(Core::CurProc(), "/app0/eboot.bin", args, {}, image),
                  Core::KernelError::Ok);
        ASSERT_EQ(Core::SysDynlibProcessNeededAndRelocate(Core::CurProc()), Core::KernelError::Ok);
        StartAudio("dummy");
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        Reset();
        Libraries::AudioIn::Reset();
        if (audio_started) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
        Libraries::Kernel::ThrState::Instance()->Reset();
        Core::CurProc().p_dynlib.AbortExec();
        if (image.stack.stack_size != 0) {
            memory->UnmapMemory(image.stack.stack_start, image.stack.stack_size);
        }
        mnt()->UnmountAll();
        EmulatorSettings.SetDefaultValues();
        UserSettingsImpl::SetInstance(nullptr);
        std::error_code ec;
        fs::remove_all(root, ec);
        EXPECT_TRUE(memory->SetupMemoryRegions({})) << "the test left memory in use";
    }

    static Core::FileSys::MntPoints* mnt() {
        return Common::Singleton<Core::FileSys::MntPoints>::Instance();
    }

    void StartAudio(const char* driver) {
        if (audio_started) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, driver);
        audio_started = SDL_InitSubSystem(SDL_INIT_AUDIO);
        ASSERT_TRUE(audio_started) << SDL_GetError();
    }

    static s32 Open(ProsperoAudioOutPort type, s32 user = SYSTEM_USER, u32 length = 256,
                    ProsperoAudioOutParamFormat format = ProsperoAudioOutParamFormat::FloatStereo,
                    u32 freq = 48000) {
        return sceAudioOutOpen(user, type, 0, length, freq, Format(format));
    }

    Core::MemoryManager* memory = nullptr;
    fs::path root;
    Core::ExecveImage image{};
    bool audio_started = false;
};

} // namespace

TEST_F(AudioOutTest, NothingWorksBeforeInit) {
    std::vector<float> samples(512);
    s32 volume[8] = {};
    ProsperoAudioOutPortState state{};
    u64 time = 0;
    const s32 handle = Handle(ProsperoAudioOutPort::Main, 0);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
    EXPECT_EQ(sceAudioOutOutput(handle, samples.data()), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
    EXPECT_EQ(sceAudioOutSetVolume(handle, 3, volume), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
    EXPECT_EQ(sceAudioOutGetPortState(handle, &state), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
    EXPECT_EQ(sceAudioOutGetLastOutputTime(handle, &time), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
}

TEST_F(AudioOutTest, InitsOnce) {
    EXPECT_EQ(sceAudioOutInit(), PROSPERO_OK);
    EXPECT_EQ(sceAudioOutInit(), PROSPERO_AUDIO_OUT_ERROR_ALREADY_INIT);
    // Reset undoes it, for the next game.
    Reset();
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main), PROSPERO_AUDIO_OUT_ERROR_NOT_INIT);
    EXPECT_EQ(sceAudioOutInit(), PROSPERO_OK);
}

TEST_F(AudioOutTest, OpensEachTypeUntilItsPortsRunOut) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    struct Ports {
        ProsperoAudioOutPort type;
        s32 user;
        s32 first;
        s32 count;
    };
    const std::array<Ports, 6> ports = {{
        {ProsperoAudioOutPort::Main, SYSTEM_USER, 0, 8},
        {ProsperoAudioOutPort::Bgm, SYSTEM_USER, 8, 4},
        {ProsperoAudioOutPort::Voice, USER, 12, 4},
        {ProsperoAudioOutPort::PadSpk, USER, 16, 4},
        {ProsperoAudioOutPort::Personal, USER, 20, 4},
        {ProsperoAudioOutPort::Vibration, USER, 25, 4},
    }};
    for (const auto& p : ports) {
        for (s32 i = 0; i < p.count; i++) {
            EXPECT_EQ(Open(p.type, p.user), Handle(p.type, p.first + i))
                << "type " << static_cast<s32>(p.type) << " port " << i;
        }
        EXPECT_EQ(Open(p.type, p.user), PROSPERO_AUDIO_OUT_ERROR_PORT_FULL)
            << "type " << static_cast<s32>(p.type);
    }
    // A closed port is given out again.
    EXPECT_EQ(sceAudioOutClose(Handle(ProsperoAudioOutPort::Main, 3)), PROSPERO_OK);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main), Handle(ProsperoAudioOutPort::Main, 3));
    for (const auto& p : ports) {
        for (s32 i = 0; i < p.count; i++) {
            EXPECT_EQ(sceAudioOutClose(Handle(p.type, p.first + i)), PROSPERO_OK);
        }
    }
}

TEST_F(AudioOutTest, OpensEveryFormat) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    for (u32 f = 0; f <= 7; f++) {
        const auto format = static_cast<ProsperoAudioOutParamFormat>(f);
        const s32 handle = Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 1024, format);
        ASSERT_EQ(handle, Handle(ProsperoAudioOutPort::Main, 0)) << "format " << f;
        // A buffer of the format's size is taken.
        const u32 channels = (f == 0 || f == 3) ? 1 : (f == 1 || f == 4) ? 2 : 8;
        const u32 bytes = (f >= 3 && f <= 5) || f == 7 ? 4 : 2;
        std::vector<u8> samples(1024 * channels * bytes);
        EXPECT_EQ(sceAudioOutOutput(handle, samples.data()), 1024) << "format " << f;
        EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
    }
}

TEST_F(AudioOutTest, RejectsBadParameters) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 0),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 100),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 2304),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 256,
                   ProsperoAudioOutParamFormat::FloatStereo, 44100),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_SAMPLE_FREQ);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 256,
                   static_cast<ProsperoAudioOutParamFormat>(8)),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT);
    // Mixing into the main output is for personal ports.
    EXPECT_EQ(sceAudioOutOpen(SYSTEM_USER, ProsperoAudioOutPort::Main, 0, 256, 48000,
                              Format(ProsperoAudioOutParamFormat::FloatStereo,
                                     PROSPERO_AUDIO_OUT_PARAM_ATTR_MIX_TO_MAIN)),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT);
    EXPECT_EQ(Open(static_cast<ProsperoAudioOutPort>(9)),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE);
    // A user's own ports need a user who is there.
    EXPECT_EQ(Open(ProsperoAudioOutPort::Voice, SYSTEM_USER),
              PROSPERO_DEVICE_SERVICE_ERROR_INVALID_USER);
    EXPECT_EQ(Open(ProsperoAudioOutPort::Voice, 5555),
              PROSPERO_DEVICE_SERVICE_ERROR_USER_NOT_LOGIN);
}

TEST_F(AudioOutTest, RejectsBadHandles) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    std::vector<float> samples(512);
    s32 volume[8] = {};
    ProsperoAudioOutPortState state{};
    u64 time = 0;
    // No handle magic, or a port past the table.
    for (const s32 handle : {0x12345678, Handle(ProsperoAudioOutPort::Main, 33)}) {
        EXPECT_EQ(sceAudioOutOutput(handle, samples.data()), PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT);
        EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT);
        EXPECT_EQ(sceAudioOutSetVolume(handle, 3, volume), PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT);
        EXPECT_EQ(sceAudioOutGetPortState(handle, &state), PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT);
        EXPECT_EQ(sceAudioOutGetLastOutputTime(handle, &time),
                  PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT);
    }
    // A type with no ports.
    const s32 typeless = 0x20000000 | (6 << 16);
    EXPECT_EQ(sceAudioOutOutput(typeless, samples.data()),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE);
    EXPECT_EQ(sceAudioOutClose(typeless), PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT_TYPE);
    // A port that isn't open.
    const s32 closed = Handle(ProsperoAudioOutPort::Main, 0);
    EXPECT_EQ(sceAudioOutOutput(closed, samples.data()), PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioOutClose(closed), PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioOutSetVolume(closed, 3, volume), PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioOutGetPortState(closed, &state), PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioOutGetLastOutputTime(closed, &time), PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED);
    // Closed twice.
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    ASSERT_EQ(handle, closed);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_AUDIO_OUT_ERROR_NOT_OPENED);
}

TEST_F(AudioOutTest, OutputWaitsForTheBufferBefore) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(handle, 0);
    std::vector<float> samples(256 * 2, 0.25f);
    // 256 frames at 48 kHz are 5.33 ms: the game is held to the output's pace.
    constexpr int BUFFERS = 150;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < BUFFERS; i++) {
        ASSERT_EQ(sceAudioOutOutput(handle, samples.data()), 256);
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto expected = std::chrono::microseconds(1'000'000LL * 256 * (BUFFERS - 1) / 48000);
    EXPECT_GE(elapsed, expected * 9 / 10);
    // Only that it goes on: a CI machine can take several buffers' time to wake a thread.
    EXPECT_LT(elapsed, expected * 10);
    // Without a buffer it waits for the last one to be taken, and sends nothing.
    EXPECT_EQ(sceAudioOutOutput(handle, nullptr), 256);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
}

TEST_F(AudioOutTest, VolumeMustBeAtMostZeroDecibels) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(handle, 0);
    s32 volume[8] = {PROSPERO_AUDIO_OUT_VOLUME_0DB, PROSPERO_AUDIO_OUT_VOLUME_0DB + 1};
    EXPECT_EQ(sceAudioOutSetVolume(handle, PROSPERO_AUDIO_VOLUME_FLAG_L_CH, volume), PROSPERO_OK);
    EXPECT_EQ(sceAudioOutSetVolume(handle, PROSPERO_AUDIO_VOLUME_FLAG_R_CH, volume),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_VOLUME);
    volume[1] = -1;
    EXPECT_EQ(sceAudioOutSetVolume(handle, PROSPERO_AUDIO_VOLUME_FLAG_R_CH, volume),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_VOLUME);
    EXPECT_EQ(sceAudioOutSetVolume(handle, PROSPERO_AUDIO_VOLUME_FLAG_R_CH, nullptr),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
}

// SDL's disk driver writes what's played to a file, as 32-bit floats in stereo at 48 kHz.
TEST_F(AudioOutTest, VolumeReachesTheBackend) {
    const auto file = root / "played.raw";
    SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, file.string().c_str());
    SDL_SetHint(SDL_HINT_AUDIO_FORMAT, "F32");
    SDL_SetHint(SDL_HINT_AUDIO_CHANNELS, "2");
    SDL_SetHint(SDL_HINT_AUDIO_FREQUENCY, "48000");
    StartAudio("disk");
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(handle, 0);
    std::vector<float> samples(256 * 2, 0.5f);
    const auto play = [&](int buffers) {
        for (int i = 0; i < buffers; i++) {
            ASSERT_EQ(sceAudioOutOutput(handle, samples.data()), 256);
        }
        // What's queued is played.
        ASSERT_EQ(sceAudioOutOutput(handle, nullptr), 256);
        std::this_thread::sleep_for(100ms);
    };
    play(40);
    // Half the game's volume on both channels...
    s32 volume[8] = {PROSPERO_AUDIO_OUT_VOLUME_0DB / 2, PROSPERO_AUDIO_OUT_VOLUME_0DB / 2};
    ASSERT_EQ(
        sceAudioOutSetVolume(
            handle, PROSPERO_AUDIO_VOLUME_FLAG_L_CH | PROSPERO_AUDIO_VOLUME_FLAG_R_CH, volume),
        PROSPERO_OK);
    play(40);
    // ...and half the slider: the slider is read with each buffer.
    EmulatorSettings.SetVolumeSlider(50);
    play(40);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    audio_started = false;

    std::ifstream in{file, std::ios::binary};
    ASSERT_TRUE(in);
    std::vector<float> played;
    float sample = 0;
    while (in.read(reinterpret_cast<char*>(&sample), sizeof(sample))) {
        played.push_back(sample);
    }
    // The levels that were played, in order, each held for at least a buffer.
    std::vector<float> levels;
    float current = -1.0f;
    size_t run = 0;
    for (const float x : played) {
        const float level = std::round(std::abs(x) * 1000.0f) / 1000.0f;
        run = level == current ? run + 1 : 1;
        current = level;
        if (run == 512 && level != 0.0f && (levels.empty() || levels.back() != level)) {
            levels.push_back(level);
        }
    }
    EXPECT_EQ(levels, (std::vector<float>{0.5f, 0.25f, 0.125f}));
}

TEST_F(AudioOutTest, PortState) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 main = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(main, 0);
    ProsperoAudioOutPortState state{};
    ASSERT_EQ(sceAudioOutGetPortState(main, &state), PROSPERO_OK);
    EXPECT_TRUE(state.output & PROSPERO_AUDIO_OUT_STATE_OUTPUT_CONNECTED_PRIMARY);
    EXPECT_EQ(state.channel, 2);
    EXPECT_EQ(state.volume, -1);
    EXPECT_EQ(sceAudioOutGetPortState(main, nullptr), PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER);
    EXPECT_EQ(sceAudioOutClose(main), PROSPERO_OK);
}

TEST_F(AudioOutTest, LastOutputTime) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(handle, 0);
    u64 time = 1;
    ASSERT_EQ(sceAudioOutGetLastOutputTime(handle, &time), PROSPERO_OK);
    EXPECT_EQ(time, 0u) << "nothing played yet";
    EXPECT_EQ(sceAudioOutGetLastOutputTime(handle, nullptr),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER);

    std::vector<float> samples(256 * 2);
    ASSERT_EQ(sceAudioOutOutput(handle, samples.data()), 256);
    ASSERT_EQ(sceAudioOutOutput(handle, nullptr), 256);
    u64 first = 0;
    ASSERT_EQ(sceAudioOutGetLastOutputTime(handle, &first), PROSPERO_OK);
    EXPECT_GT(first, 0u);
    std::this_thread::sleep_for(20ms);
    ASSERT_EQ(sceAudioOutOutput(handle, samples.data()), 256);
    ASSERT_EQ(sceAudioOutOutput(handle, nullptr), 256);
    u64 second = 0;
    ASSERT_EQ(sceAudioOutGetLastOutputTime(handle, &second), PROSPERO_OK);
    // In microseconds of the process's time.
    EXPECT_GE(second - first, 15'000u);
    EXPECT_LT(second - first, 1'000'000u);
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
}

// The game reaches it through the HLE module's exports.
TEST_F(AudioOutTest, ExportedByTheHleModule) {
    const auto* module = Core::CurProc().hle_modules.FindModule("libSceAudioOut");
    ASSERT_NE(module, nullptr);
    const auto address = [&](const char* nid) -> u64 {
        for (const auto& lib : module->libraries) {
            for (const auto& entry : lib.exports) {
                if (lib.name == "libSceAudioOut" && std::strcmp(entry.nid, nid) == 0) {
                    return entry.address;
                }
            }
        }
        return 0;
    };
    using InitFn = s32 PS5_SYSV_ABI (*)();
    const auto init = reinterpret_cast<InitFn>(address("JfEPXVxhFqA"));
    ASSERT_NE(init, nullptr);
    EXPECT_EQ(init(), PROSPERO_OK);
    EXPECT_EQ(init(), PROSPERO_AUDIO_OUT_ERROR_ALREADY_INIT);
    EXPECT_NE(address("ekNvsT22rsY"), 0u) << "sceAudioOutOpen";
    EXPECT_NE(address("QOQtbeDqsT4"), 0u) << "sceAudioOutOutput";
}

// A 7.1 device has the back pair, then the side: the Std formats too, and the plain ones the other
// way round, in S16 and in float alike.
TEST_F(AudioOutTest, SurroundsReachTheirSpeakers) {
    using Format = ProsperoAudioOutParamFormat;
    const auto order_of = [](const float* frame) {
        std::array<int, 8> order{};
        std::transform(frame, frame + 8, order.begin(),
                       [](float level) { return static_cast<int>(std::lround(level * 16)) - 1; });
        return order;
    };
    const auto channels_of = [&](Format format, const void* samples) {
        const auto file = root / fmt::format("played{}.raw", static_cast<u32>(format));
        SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, file.string().c_str());
        SDL_SetHint(SDL_HINT_AUDIO_FORMAT, "F32");
        SDL_SetHint(SDL_HINT_AUDIO_CHANNELS, "8");
        SDL_SetHint(SDL_HINT_AUDIO_FREQUENCY, "48000");
        StartAudio("disk");
        EXPECT_EQ(sceAudioOutInit(), PROSPERO_OK);
        const s32 handle = Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 256, format);
        for (int i = 0; i < 30; i++) {
            EXPECT_EQ(sceAudioOutOutput(handle, const_cast<void*>(samples)), 256);
        }
        std::this_thread::sleep_for(100ms);
        Reset();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio_started = false;
        std::ifstream in{file, std::ios::binary};
        std::array<float, 8> frame{};
        std::array<int, 8> order{};
        while (in.read(reinterpret_cast<char*>(frame.data()), sizeof(frame))) {
            if (frame[0] != 0.0f) {
                order = order_of(frame.data());
                break;
            }
        }
        return order;
    };
    // Each channel plays its own index, plus one, in sixteenths.
    std::vector<s16> s16_samples(256 * 8);
    std::vector<float> float_samples(256 * 8);
    for (size_t i = 0; i < float_samples.size(); i++) {
        float_samples[i] = static_cast<float>(i % 8 + 1) / 16.0f;
        s16_samples[i] = static_cast<s16>(float_samples[i] * 32768.0f);
    }
    const std::array<int, 8> as_is{0, 1, 2, 3, 4, 5, 6, 7};
    const std::array<int, 8> swapped{0, 1, 2, 3, 6, 7, 4, 5};
    EXPECT_EQ(channels_of(Format::S16_8CH, s16_samples.data()), swapped);
    EXPECT_EQ(channels_of(Format::Float_8CH, float_samples.data()), swapped);
    EXPECT_EQ(channels_of(Format::S16_8CH_Std, s16_samples.data()), as_is);
    EXPECT_EQ(channels_of(Format::Float_8CH_Std, float_samples.data()), as_is);

    // OpenAL's wave writer.
    const auto file = OpenALWaveFile();
    EmulatorSettings.SetAudioBackend(AudioBackend::OpenAL);
    EmulatorSettings.SetOpenALOutputMode(OpenALOutputMode::OutputSurround71);
    EmulatorSettings.SetOpenALHrtf(OpenALHrtfMode::HrtfOff);
    const auto openal_channels_of = [&](Format format, void* samples) {
        EXPECT_EQ(sceAudioOutInit(), PROSPERO_OK);
        const s32 handle = Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 256, format);
        for (int i = 0; i < 40; i++) {
            EXPECT_EQ(sceAudioOutOutput(handle, samples), 256);
        }
        Reset();
        // The order most frames have, silence aside: OpenAL fades the end out, and a source that
        // ran dry on a busy machine restarts over the fade, louder.
        const auto played = ReadWave(file);
        std::map<std::array<int, 8>, size_t> orders;
        for (size_t frame = 0; frame < played.size() / 8; frame++) {
            if (played[frame * 8 + 7] != 0.0f) {
                orders[order_of(&played[frame * 8])]++;
            }
        }
        const auto most =
            std::ranges::max_element(orders, {}, [](const auto& entry) { return entry.second; });
        return most == orders.end() ? std::array<int, 8>{} : most->first;
    };
    EXPECT_EQ(openal_channels_of(Format::S16_8CH, s16_samples.data()), swapped);
    EXPECT_EQ(openal_channels_of(Format::Float_8CH, float_samples.data()), swapped);
    EXPECT_EQ(openal_channels_of(Format::S16_8CH_Std, s16_samples.data()), as_is);
    EXPECT_EQ(openal_channels_of(Format::Float_8CH_Std, float_samples.data()), as_is);
}

TEST_F(AudioOutTest, AttributesByPortTypeAndSdk) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const auto opens = [](ProsperoAudioOutPort type, u32 attrs) {
        const bool shared = type == ProsperoAudioOutPort::Main || type == ProsperoAudioOutPort::Bgm;
        const s32 handle = sceAudioOutOpen(shared ? SYSTEM_USER : USER, type, 0, 256, 48000,
                                           Format(ProsperoAudioOutParamFormat::FloatStereo, attrs));
        if (handle < 0) {
            EXPECT_EQ(handle, PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT);
            return false;
        }
        EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
        return true;
    };
    constexpr u32 ATTR_RESTRICTED = PROSPERO_AUDIO_OUT_PARAM_ATTR_RESTRICTED;
    constexpr u32 ATTR_MIX = PROSPERO_AUDIO_OUT_PARAM_ATTR_MIX_TO_MAIN;
    constexpr u32 ATTR_VR = PROSPERO_AUDIO_OUT_PARAM_ATTR_VR_CONTROLLER;
    constexpr u32 ATTR_PASSTHROUGH = PROSPERO_AUDIO_OUT_PARAM_ATTR_CHANNEL_PASSTHROUGH;
    using Port = ProsperoAudioOutPort;
    auto& sdk = Core::CurProc().p_dynlib.sdk_version;
    for (const u32 version : {0x02000009u, 0x03000000u}) {
        sdk = version;
        const bool sdk3 = version >= 0x03000000;
        for (const Port type :
             {Port::Main, Port::Bgm, Port::Voice, Port::Personal, Port::PadSpk, Port::Vibration}) {
            SCOPED_TRACE(fmt::format("type {} sdk {:#x}", static_cast<s32>(type), version));
            EXPECT_TRUE(opens(type, ATTR_RESTRICTED));
            EXPECT_EQ(opens(type, ATTR_MIX), type == Port::Personal);
            EXPECT_EQ(opens(type, ATTR_VR), sdk3 && type == Port::Vibration);
            EXPECT_EQ(opens(type, ATTR_PASSTHROUGH),
                      sdk3 && (type == Port::Main || type == Port::Bgm));
            EXPECT_FALSE(opens(type, 0x00100000)) << "reserved";
        }
    }
}

TEST_F(AudioOutTest, VolumeNeedsAChannel) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    s32 volume[8] = {};
    EXPECT_EQ(sceAudioOutSetVolume(handle, 0, volume), PROSPERO_AUDIO_OUT_ERROR_INVALID_FLAG);
}

TEST_F(AudioOutTest, OutputsTogether) {
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 a = Open(ProsperoAudioOutPort::Main);
    const s32 b = Open(ProsperoAudioOutPort::Main);
    const s32 longer = Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 512);
    std::vector<float> samples(512 * 2);
    ProsperoAudioOutOutputParam ab[] = {{a, samples.data()}, {b, samples.data()}};
    ProsperoAudioOutOutputParam ba[] = {{b, samples.data()}, {a, nullptr}};
    ProsperoAudioOutOutputParam twice[] = {{a, samples.data()}, {a, samples.data()}};
    ProsperoAudioOutOutputParam sizes[] = {{a, samples.data()}, {longer, samples.data()}};
    EXPECT_EQ(sceAudioOutOutputs(ab, 0), PROSPERO_AUDIO_OUT_ERROR_INVALID_PARAM);
    EXPECT_EQ(sceAudioOutOutputs(ab, 34), PROSPERO_AUDIO_OUT_ERROR_PORT_FULL);
    EXPECT_EQ(sceAudioOutOutputs(nullptr, 2), PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER);
    EXPECT_EQ(sceAudioOutOutputs(twice, 2), PROSPERO_AUDIO_OUT_ERROR_BUSY);
    EXPECT_EQ(sceAudioOutOutputs(sizes, 2), PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE);
    // The errors let go of the ports, and the ports pace the game as one does.
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 40; i++) {
        ASSERT_EQ(sceAudioOutOutputs(ab, 2), 256);
        ASSERT_EQ(sceAudioOutOutputs(ba, 2), 256);
    }
    EXPECT_GE(std::chrono::steady_clock::now() - start, 200ms);

    // Two threads with the ports in opposite orders: one plays or is told busy, neither hangs.
    std::atomic<int> played{0};
    const auto run = [&](ProsperoAudioOutOutputParam* param) {
        for (int i = 0; i < 100; i++) {
            const s32 result = sceAudioOutOutputs(param, 2);
            EXPECT_TRUE(result == 256 || result == PROSPERO_AUDIO_OUT_ERROR_BUSY) << result;
            played += result == 256;
        }
    };
    std::thread first{run, ab};
    std::thread second{run, ba};
    first.join();
    second.join();
    EXPECT_GT(played, 0);
    EXPECT_EQ(sceAudioOutClose(a), PROSPERO_OK) << "nothing still holds it";
    EXPECT_EQ(sceAudioOutClose(b), PROSPERO_OK);
}

// What CRI's sound thread asks before each push: how many are not played yet, and how many fit.
TEST_F(AudioOutTest, AudioOut2QueueLevel) {
    using namespace Libraries::AudioOut2;
    Libraries::HleModuleDefinition module{"libSceAudioOut"};
    Libraries::AudioOut2::RegisterLib(module);
    const auto& exports = module.libraries.front().exports;
    EXPECT_TRUE(std::ranges::any_of(
        exports, [](const auto& e) { return std::string_view{e.nid} == "R7d0F1g2qsU"; }));

    ASSERT_EQ(sceAudioOut2Initialize(), PROSPERO_OK);
    ProsperoAudioOut2ContextParam param;
    ASSERT_EQ(sceAudioOut2ContextResetParam(&param), PROSPERO_OK);
    param.queue_depth = 2;
    param.num_grains = 2048;
    u64 context = ~0ull;
    ASSERT_EQ(sceAudioOut2ContextCreate(&param, nullptr, 0, &context), PROSPERO_OK);

    u32 level = ~0u, available = ~0u;
    ASSERT_EQ(sceAudioOut2ContextGetQueueLevel(context, &level, &available), PROSPERO_OK);
    EXPECT_EQ(level, 0u);
    EXPECT_EQ(available, 2u);

    // One is queued while the output plays, and a push that waits for it is the second.
    std::atomic<bool> done{false};
    std::thread pusher{[&] {
        for (int i = 0; i < 12; i++) {
            EXPECT_EQ(sceAudioOut2ContextPush(context, 1), PROSPERO_OK);
        }
        done = true;
    }};
    u32 most = 0;
    while (!done) {
        ASSERT_EQ(sceAudioOut2ContextGetQueueLevel(context, &level, &available), PROSPERO_OK);
        EXPECT_EQ(level + available, 2u);
        most = std::max(most, level);
        std::this_thread::sleep_for(1ms);
    }
    pusher.join();
    EXPECT_EQ(most, 2u);

    // It drains, and either pointer can be null.
    const auto end = std::chrono::steady_clock::now() + 5s;
    do {
        std::this_thread::sleep_for(1ms);
        ASSERT_EQ(sceAudioOut2ContextGetQueueLevel(context, &level, nullptr), PROSPERO_OK);
    } while (level != 0 && std::chrono::steady_clock::now() < end);
    EXPECT_EQ(level, 0u);
    available = ~0u;
    ASSERT_EQ(sceAudioOut2ContextGetQueueLevel(context, nullptr, &available), PROSPERO_OK);
    EXPECT_EQ(available, 2u);

    ASSERT_EQ(sceAudioOut2ContextDestroy(context), PROSPERO_OK);
    EXPECT_EQ(sceAudioOut2ContextGetQueueLevel(context, &level, &available),
              PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT);
}

// What FMOD does: a 7.1 main port, and an object to the right. And the controller speaker of Quake,
// one channel of 16 bits.
TEST_F(AudioOutTest, AudioOut2MixesItsPorts) {
    using namespace Libraries::AudioOut2;
    const auto file = root / "played.raw";
    SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, file.string().c_str());
    SDL_SetHint(SDL_HINT_AUDIO_FORMAT, "F32");
    SDL_SetHint(SDL_HINT_AUDIO_CHANNELS, "8");
    SDL_SetHint(SDL_HINT_AUDIO_FREQUENCY, "48000");
    StartAudio("disk");

    ASSERT_EQ(sceAudioOut2Initialize(), PROSPERO_OK);
    EXPECT_EQ(sceAudioOut2Initialize(), PROSPERO_AUDIO_OUT2_ERROR_ALREADY_INIT);
    EXPECT_EQ(sceAudioOutInit(), PROSPERO_OK) << "the game's own init";
    EXPECT_EQ(sceAudioOutInit(), PROSPERO_AUDIO_OUT_ERROR_ALREADY_INIT);

    ProsperoAudioOut2ContextParam param;
    ASSERT_EQ(sceAudioOut2ContextResetParam(&param), PROSPERO_OK);
    param.max_ports = 18;
    param.num_grains = 256;
    u64 size = 0;
    ASSERT_EQ(sceAudioOut2ContextQueryMemory(&param, &size), PROSPERO_OK);
    EXPECT_NE(size, 0u);
    std::vector<u8> memory_(size);
    u64 context = ~0ull;
    ASSERT_EQ(sceAudioOut2ContextCreate(&param, memory_.data(), size, &context), PROSPERO_OK);
    u64 user = ~0ull;
    ASSERT_EQ(sceAudioOut2UserCreate(0xff, &user), PROSPERO_OK);
    const auto create = [&](u16 type, u32 format) {
        ProsperoAudioOut2PortParam port_param{};
        port_param.port_type = type;
        port_param.data_format = format;
        port_param.sampling_freq = 48000;
        port_param.user = user;
        u64 port = ~0ull;
        EXPECT_EQ(sceAudioOut2PortCreate(context, &port_param, &port), PROSPERO_OK);
        return port;
    };
    const u64 bed = create(PROSPERO_AUDIO_OUT2_PORT_TYPE_MAIN, 0x800);
    const u64 standard = create(PROSPERO_AUDIO_OUT2_PORT_TYPE_MAIN, 0x880);
    const u64 object = create(PROSPERO_AUDIO_OUT2_PORT_TYPE_OBJECT, 0x100);
    const u64 vibration = create(PROSPERO_AUDIO_OUT2_PORT_TYPE_VIBRATION, 0x200);
    const u64 speaker = create(PROSPERO_AUDIO_OUT2_PORT_TYPE_PADSPK, 0x101);
    ProsperoAudioOut2PortParam unknown_type{};
    unknown_type.data_format = 0x102;
    unknown_type.sampling_freq = 48000;
    u64 no_port = ~0ull;
    EXPECT_LT(sceAudioOut2PortCreate(context, &unknown_type, &no_port), 0);

    ProsperoAudioOut2PortState state;
    std::memset(&state, 0xCC, sizeof(state));
    ASSERT_EQ(sceAudioOut2PortGetState(bed, &state), PROSPERO_OK);
    EXPECT_EQ(state.output, 1);
    EXPECT_EQ(state.num_channels, 8);
    EXPECT_EQ(state.volume, 127);
    EXPECT_EQ(state.flags, 0u);
    ASSERT_EQ(sceAudioOut2PortGetState(object, &state), PROSPERO_OK);
    EXPECT_EQ(state.num_channels, 1);
    EXPECT_LT(sceAudioOut2PortGetState(bed, nullptr), 0);
    EXPECT_LT(sceAudioOut2PortGetState(~0ull, &state), 0);

    // Each channel plays its own index, plus one, in sixteenths.
    std::vector<float> bed_samples(256 * 8);
    for (size_t i = 0; i < bed_samples.size(); i++) {
        bed_samples[i] = static_cast<float>(i % 8 + 1) / 16.0f;
    }
    // The standard order's last four channels, from one to four.
    std::vector<float> standard_samples(256 * 8);
    for (size_t i = 0; i < standard_samples.size(); i++) {
        standard_samples[i] = i % 8 < 4 ? 0.0f : static_cast<float>(i % 8 - 3) / 16.0f;
    }
    const float* standard_pcm = standard_samples.data();
    std::vector<float> other_samples(256 * 2, 0.5f);
    const float* bed_pcm = bed_samples.data();
    const float* other_pcm = other_samples.data();
    // Not longer than it has to be: read as floats, the end would be past it.
    std::vector<s16> speaker_samples(256, -16384);
    const s16* speaker_pcm = speaker_samples.data();
    const float gain = 0.5f;
    const std::array<float, 3> position{3.0f, 0.0f, 0.0f};
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 60; i++) {
        const ProsperoAudioOut2Attribute bed_attribute{0, 0, &bed_pcm, sizeof(bed_pcm)};
        ASSERT_EQ(sceAudioOut2PortSetAttributes(bed, &bed_attribute, 1), PROSPERO_OK);
        const ProsperoAudioOut2Attribute standard_attribute{0, 0, &standard_pcm,
                                                            sizeof(standard_pcm)};
        ASSERT_EQ(sceAudioOut2PortSetAttributes(standard, &standard_attribute, 1), PROSPERO_OK);
        const std::array<ProsperoAudioOut2Attribute, 3> attributes{
            {{0, 0, &other_pcm, sizeof(other_pcm)},
             {1, 0, &gain, sizeof(gain)},
             {3, 0, &position, sizeof(position)}}};
        ASSERT_EQ(sceAudioOut2PortSetAttributes(object, attributes.data(), 3), PROSPERO_OK);
        ASSERT_EQ(sceAudioOut2PortSetAttributes(vibration, attributes.data(), 1), PROSPERO_OK);
        const ProsperoAudioOut2Attribute speaker_attribute{0, 0, &speaker_pcm, sizeof(speaker_pcm)};
        ASSERT_EQ(sceAudioOut2PortSetAttributes(speaker, &speaker_attribute, 1), PROSPERO_OK);
        ASSERT_EQ(sceAudioOut2ContextAdvance(context), PROSPERO_OK);
        ASSERT_EQ(sceAudioOut2ContextPush(context, 1), PROSPERO_OK);
    }
    // 60 pushes of 5.3 ms.
    EXPECT_GT(std::chrono::steady_clock::now() - begin, 250ms) << "a push waits";
    std::this_thread::sleep_for(100ms);

    EXPECT_EQ(sceAudioOut2PortDestroy(object), PROSPERO_OK);
    EXPECT_LT(sceAudioOut2PortDestroy(object), 0);
    EXPECT_EQ(sceAudioOut2UserDestroy(user), PROSPERO_OK);
    EXPECT_EQ(sceAudioOut2ContextDestroy(context), PROSPERO_OK);
    EXPECT_LT(sceAudioOut2PortDestroy(bed), 0) << "gone with its context";
    EXPECT_LT(sceAudioOut2ContextPush(context, 1), 0);
    Libraries::AudioOut::Reset();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    audio_started = false;

    // The host has the back pair before the side pair, as the standard order does. The object adds
    // a quarter to the right. The speaker adds minus a half, at -9 dB, to both.
    std::ifstream in{file, std::ios::binary};
    std::array<float, 8> frame{};
    bool played = false;
    while (!played && in.read(reinterpret_cast<char*>(frame.data()), sizeof(frame))) {
        played = frame[0] != 0.0f;
    }
    ASSERT_TRUE(played);
    const float speaker_level = -0.5f * 16.0f * PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_DEFAULT /
                                PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_0DB;
    const std::array<float, 8> expected{
        1 + speaker_level, 6 + speaker_level, 3, 4, 7 + 1, 8 + 2, 5 + 3, 6 + 4};
    for (size_t i = 0; i < frame.size(); i++) {
        EXPECT_NEAR(frame[i] * 16.0f, expected[i], 0.01f) << "channel " << i;
    }
}

TEST_F(AudioOutTest, OpenALPlaysAtTheGamesVolume) {
    const auto file = OpenALWaveFile();
    EmulatorSettings.SetAudioBackend(AudioBackend::OpenAL);
    EmulatorSettings.SetOpenALOutputMode(OpenALOutputMode::OutputStereo);
    EmulatorSettings.SetOpenALHrtf(OpenALHrtfMode::HrtfOff);
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 handle = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(handle, 0);
    // Left and right differ, so a swap would show.
    std::vector<float> samples(256 * 2);
    for (size_t i = 0; i < samples.size(); i++) {
        samples[i] = i % 2 == 0 ? 0.5f : 0.25f;
    }
    const auto play = [&] {
        for (int i = 0; i < 60; i++) {
            ASSERT_EQ(sceAudioOutOutput(handle, samples.data()), 256);
        }
    };
    play();
    s32 volume[8] = {PROSPERO_AUDIO_OUT_VOLUME_0DB / 2, PROSPERO_AUDIO_OUT_VOLUME_0DB / 2};
    ASSERT_EQ(sceAudioOutSetVolume(handle, 3, volume), PROSPERO_OK);
    play();
    EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
    Reset();

    const auto played = ReadWave(file);
    size_t full = 0;
    size_t half = 0;
    for (size_t i = 0; i + 1 < played.size(); i += 2) {
        const auto is_close = [&](float left, float right) {
            return std::abs(played[i] - left) < 0.01f && std::abs(played[i + 1] - right) < 0.01f;
        };
        full += is_close(0.5f, 0.25f);
        half += is_close(0.25f, 0.125f);
    }
    EXPECT_GT(full, 256u * 30);
    EXPECT_GT(half, 256u * 30);
}

TEST_F(AudioOutTest, OpenALOpensEveryFormat) {
    OpenALWaveFile();
    EmulatorSettings.SetAudioBackend(AudioBackend::OpenAL);
    std::vector<u8> samples(256 * 8 * sizeof(float));
    for (const u32 mode : {OpenALOutputMode::OutputStereo, OpenALOutputMode::OutputSurround51,
                           OpenALOutputMode::OutputSurround71}) {
        EmulatorSettings.SetOpenALOutputMode(mode);
        ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
        for (u32 format = 0; format <= 7; format++) {
            SCOPED_TRACE(fmt::format("mode {} format {}", mode, format));
            const s32 handle = Open(ProsperoAudioOutPort::Main, SYSTEM_USER, 256,
                                    static_cast<ProsperoAudioOutParamFormat>(format));
            ASSERT_GT(handle, 0);
            for (int i = 0; i < 10; i++) {
                EXPECT_EQ(sceAudioOutOutput(handle, samples.data()), 256);
            }
            ProsperoAudioOutPortState state{};
            EXPECT_EQ(sceAudioOutGetPortState(handle, &state), PROSPERO_OK);
            const bool surround = format == 2 || format >= 5;
            const int device = mode == OpenALOutputMode::OutputStereo       ? 2
                               : mode == OpenALOutputMode::OutputSurround51 ? 6
                                                                            : 8;
            EXPECT_EQ(state.channel, surround ? device : (format == 0 || format == 3) ? 1 : 2);
            EXPECT_EQ(sceAudioOutClose(handle), PROSPERO_OK);
        }
        Reset();
    }
}

TEST_F(AudioOutTest, OpenALPortsOnTwoDevicesAndNone) {
    OpenALWaveFile();
    EmulatorSettings.SetAudioBackend(AudioBackend::OpenAL);
    // The wave writer's own name and the default one: two devices, each with its context.
    EmulatorSettings.SetOpenALPadSpkOutputDevice("Wave File Writer");
    ASSERT_EQ(sceAudioOutInit(), PROSPERO_OK);
    const s32 main = Open(ProsperoAudioOutPort::Main);
    const s32 pad =
        Open(ProsperoAudioOutPort::PadSpk, USER, 256, ProsperoAudioOutParamFormat::S16Mono);
    ASSERT_GT(main, 0);
    ASSERT_GT(pad, 0);
    std::vector<float> samples(256 * 2);
    s32 volume[8] = {100, 200};
    std::thread other{[&] {
        for (int i = 0; i < 100; i++) {
            EXPECT_EQ(sceAudioOutOutput(pad, samples.data()), 256);
        }
    }};
    for (int i = 0; i < 100; i++) {
        volume[0] = i * 100;
        EXPECT_EQ(sceAudioOutOutput(main, samples.data()), 256);
        EXPECT_EQ(sceAudioOutSetVolume(main, 3, volume), PROSPERO_OK);
    }
    other.join();
    // The main device goes on when the other one closes.
    EXPECT_EQ(sceAudioOutClose(pad), PROSPERO_OK);
    EXPECT_EQ(sceAudioOutOutput(main, samples.data()), 256);
    EXPECT_EQ(sceAudioOutClose(main), PROSPERO_OK);

    // With no device the game still runs at its pace, silently.
    EmulatorSettings.SetOpenALMainOutputDevice("None");
    const s32 none = Open(ProsperoAudioOutPort::Main);
    ASSERT_GT(none, 0);
    EXPECT_EQ(sceAudioOutSetVolume(none, 3, volume), PROSPERO_OK);
    EXPECT_EQ(sceAudioOutOutput(none, samples.data()), 256);
    EXPECT_EQ(sceAudioOutClose(none), PROSPERO_OK);
}

// ---- libSceAudioIn ----

namespace {

constexpr u32 MIC_MONO = 0;
constexpr u32 MIC_STEREO = 2;

// SDL's disk driver as the microphone: a sound that rises by one each sample, at 48 kHz, from
// MIC_START.
constexpr int MIC_START = -30000;
constexpr int MIC_SAMPLES = 60000;

void UseMicFile(const fs::path& file) {
    SDL_SetHint(SDL_HINT_AUDIO_DISK_INPUT_FILE, file.string().c_str());
    SDL_SetHint(SDL_HINT_AUDIO_FORMAT, "S16");
    SDL_SetHint(SDL_HINT_AUDIO_CHANNELS, "1");
    SDL_SetHint(SDL_HINT_AUDIO_FREQUENCY, "48000");
}

void WriteMicFile(const fs::path& file) {
    std::ofstream out{file, std::ios::binary};
    for (int i = 0; i < MIC_SAMPLES; i++) {
        const s16 sample = static_cast<s16>(MIC_START + i);
        out.write(reinterpret_cast<const char*>(&sample), sizeof(sample));
    }
}

} // namespace

TEST_F(AudioOutTest, MicrophoneChecks) {
    using namespace Libraries::AudioIn;
    std::vector<s16> samples(2048 * 2);
    EXPECT_EQ(sceAudioInInit(), PROSPERO_OK);
    EXPECT_EQ(sceAudioInOpen(USER, 1, 0, 0, 16000, MIC_MONO), PROSPERO_AUDIO_IN_ERROR_INVALID_SIZE);
    EXPECT_EQ(sceAudioInOpen(USER, 1, 0, 2049, 16000, MIC_MONO),
              PROSPERO_AUDIO_IN_ERROR_INVALID_SIZE);
    EXPECT_EQ(sceAudioInOpen(USER, 1, 0, 256, 44100, MIC_MONO),
              PROSPERO_AUDIO_IN_ERROR_INVALID_FREQ);
    EXPECT_EQ(sceAudioInOpen(USER, 1, 0, 256, 16000, 1), PROSPERO_AUDIO_IN_ERROR_INVALID_PARAM);
    EXPECT_EQ(sceAudioInInput(0x20000000, samples.data()), PROSPERO_AUDIO_IN_ERROR_INVALID_HANDLE);
    EXPECT_EQ(sceAudioInInput(0x30000007, samples.data()), PROSPERO_AUDIO_IN_ERROR_INVALID_HANDLE);
    EXPECT_EQ(sceAudioInInput(0x30010000, samples.data()), PROSPERO_AUDIO_IN_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioInGetSilentState(0x30010000), PROSPERO_AUDIO_IN_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioInClose(0x30010000), PROSPERO_AUDIO_IN_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioInClose(-1), PROSPERO_AUDIO_IN_ERROR_INVALID_HANDLE);

    std::vector<s32> handles;
    for (int i = 0; i < 7; i++) {
        handles.push_back(sceAudioInHqOpen(USER, 1, 0, 256, 16000, MIC_MONO));
        EXPECT_EQ(handles.back(), 0x30010000 | i);
    }
    EXPECT_EQ(sceAudioInOpen(USER, 1, 0, 256, 16000, MIC_MONO), PROSPERO_AUDIO_IN_ERROR_PORT_FULL);
    EXPECT_EQ(sceAudioInInput(handles[0], nullptr), PROSPERO_AUDIO_IN_ERROR_INVALID_POINTER);
    EXPECT_EQ(sceAudioInClose(handles[3]), PROSPERO_OK);
    EXPECT_EQ(sceAudioInClose(handles[3]), PROSPERO_AUDIO_IN_ERROR_NOT_OPENED);
    EXPECT_EQ(sceAudioInOpen(USER, 0, 0, 256, 48000, MIC_STEREO), 0x30000003);
    // The next game finds them all closed.
    Libraries::AudioIn::Reset();
    EXPECT_EQ(sceAudioInInput(handles[0], samples.data()), PROSPERO_AUDIO_IN_ERROR_NOT_OPENED);
}

// What the microphone hears reaches the game, all of it and in order.
TEST_F(AudioOutTest, MicrophoneIsHeard) {
    using namespace Libraries::AudioIn;
    const auto file = root / "mic.raw";
    WriteMicFile(file);
    UseMicFile(file);
    StartAudio("disk");
    const s32 handle = sceAudioInOpen(USER, 1, 0, 256, 48000, MIC_MONO);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(sceAudioInGetSilentState(handle), 0);
    std::vector<s16> heard;
    std::vector<s16> samples(256);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 40; i++) {
        ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
        heard.insert(heard.end(), samples.begin(), samples.end());
    }
    // It waits for them: 40 blocks are 213 ms, though the driver gives a block early.
    EXPECT_GT(std::chrono::steady_clock::now() - start, 120ms);
    for (size_t i = 0; i < heard.size(); i++) {
        ASSERT_NEAR(heard[i], MIC_START + static_cast<int>(i), 1) << i;
    }

    // Another port has the same microphone: at 16 kHz it rises three times as fast.
    const s32 voice = sceAudioInOpen(USER, 0, 0, 512, 16000, MIC_MONO);
    ASSERT_GT(voice, 0);
    std::vector<s16> block(512);
    ASSERT_EQ(sceAudioInInput(voice, block.data()), 512);
    ASSERT_EQ(sceAudioInInput(voice, block.data()), 512);
    EXPECT_NEAR(block[400] - block[100], 900, 5);
    EXPECT_EQ(sceAudioInClose(voice), PROSPERO_OK);

    // A game that didn't read for a while hears what's said now, not then.
    ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
    const int before = samples.back();
    std::this_thread::sleep_for(500ms);
    ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
    EXPECT_GT(samples[0], before + 48 * 400);
    EXPECT_EQ(sceAudioInClose(handle), PROSPERO_OK);

    // For stereo SDL has the driver read the file again, in stereo: left, right, left.
    const s32 stereo = sceAudioInOpen(USER, 1, 0, 256, 48000, MIC_STEREO);
    ASSERT_GT(stereo, 0);
    std::vector<s16> both(256 * 2);
    ASSERT_EQ(sceAudioInInput(stereo, both.data()), 256);
    for (size_t i = 0; i < both.size(); i++) {
        ASSERT_NEAR(both[i], MIC_START + static_cast<int>(i), 1) << i;
    }
    EXPECT_EQ(sceAudioInClose(stereo), PROSPERO_OK);
}

// Without a microphone a game hears silence, which takes as long as sound.
TEST_F(AudioOutTest, NoMicrophoneIsSilence) {
    using namespace Libraries::AudioIn;
    EmulatorSettings.SetSDLMicDevice("None");
    const s32 handle = sceAudioInOpen(USER, 1, 0, 256, 16000, MIC_MONO);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(sceAudioInGetSilentState(handle), PROSPERO_AUDIO_IN_SILENT_STATE_DEVICE_NONE);
    std::vector<s16> samples(257, 77);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; i++) {
        ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
    }
    const auto took = std::chrono::steady_clock::now() - start;
    EXPECT_GT(took, 300ms);
    EXPECT_LT(took, 600ms);
    EXPECT_TRUE(std::all_of(samples.begin(), samples.begin() + 256, [](s16 s) { return s == 0; }));
    EXPECT_EQ(samples[256], 77);

    // Reset while a thread reads.
    std::atomic<bool> reading{false};
    std::thread reader{[&] {
        while (sceAudioInInput(handle, samples.data()) == 256) {
            reading = true;
        }
    }};
    while (!reading) {
        std::this_thread::sleep_for(1ms);
    }
    Libraries::AudioIn::Reset();
    reader.join();
}

// One that's connected while the game runs is found.
TEST_F(AudioOutTest, AMicrophoneCanComeLater) {
    using namespace Libraries::AudioIn;
    const auto file = root / "later.raw";
    UseMicFile(file);
    StartAudio("disk");
    EmulatorSettings.SetSDLMicDevice("A microphone that isn't there");
    const s32 handle = sceAudioInOpen(USER, 1, 0, 256, 48000, MIC_MONO);
    ASSERT_GT(handle, 0);
    EXPECT_EQ(sceAudioInGetSilentState(handle), PROSPERO_AUDIO_IN_SILENT_STATE_DEVICE_NONE);
    WriteMicFile(file);
    std::vector<s16> samples(256);
    bool heard = false;
    for (int i = 0; i < 1000 && !heard; i++) {
        ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
        heard = std::any_of(samples.begin(), samples.end(), [](s16 s) { return s != 0; });
    }
    EXPECT_TRUE(heard);
    EXPECT_EQ(sceAudioInGetSilentState(handle), 0);
}

// With the OpenAL backend it's OpenAL's microphone. Its wave writer has none.
TEST_F(AudioOutTest, OpenALWithoutAMicrophone) {
    using namespace Libraries::AudioIn;
    OpenALWaveFile();
    EmulatorSettings.SetAudioBackend(AudioBackend::OpenAL);
    for (const char* name : {"Default Device", "A microphone that isn't there", "None"}) {
        EmulatorSettings.SetOpenALMicDevice(name);
        const s32 handle = sceAudioInOpen(USER, 1, 0, 256, 16000, MIC_STEREO);
        ASSERT_GT(handle, 0) << name;
        EXPECT_EQ(sceAudioInGetSilentState(handle), PROSPERO_AUDIO_IN_SILENT_STATE_DEVICE_NONE);
        std::vector<s16> samples(256 * 2 + 1, 77);
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 5; i++) {
            ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
        }
        EXPECT_GT(std::chrono::steady_clock::now() - start, 70ms);
        EXPECT_TRUE(std::all_of(samples.begin(), samples.end() - 1, [](s16 s) { return s == 0; }));
        EXPECT_EQ(samples.back(), 77);
        EXPECT_EQ(sceAudioInClose(handle), PROSPERO_OK);
    }
}

// OpenAL can't record from a file, so this one is run by hand, with a microphone that hears a sound
// as loud as SHADPS5_TEST_MIC_LEVEL and is named SHADPS5_TEST_MIC.
TEST_F(AudioOutTest, OpenALMicrophoneIsHeard) {
    using namespace Libraries::AudioIn;
    const char* name = std::getenv("SHADPS5_TEST_MIC");
    const char* level = std::getenv("SHADPS5_TEST_MIC_LEVEL");
    if (name == nullptr || level == nullptr) {
        GTEST_SKIP() << "needs a microphone";
    }
    EmulatorSettings.SetAudioBackend(AudioBackend::OpenAL);
    EmulatorSettings.SetOpenALMicDevice(name);
    for (const auto& [freq, format] :
         {std::pair{48000u, MIC_STEREO}, {48000u, MIC_MONO}, {16000u, MIC_MONO}}) {
        const s32 handle = sceAudioInOpen(USER, 1, 0, 256, freq, format);
        ASSERT_GT(handle, 0);
        EXPECT_EQ(sceAudioInGetSilentState(handle), 0);
        const u32 channels = format == MIC_STEREO ? 2 : 1;
        const int blocks = static_cast<int>(2 * freq / 256);
        std::vector<s16> samples(256 * channels);
        std::vector<s16> heard;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < blocks; i++) {
            ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
            heard.insert(heard.end(), samples.begin(), samples.end());
        }
        const auto took = std::chrono::steady_clock::now() - start;
        // Though it can take a second to start.
        EXPECT_GT(took, 1700ms);
        EXPECT_LT(took, 2500ms);
        EXPECT_NEAR(*std::max_element(heard.end() - heard.size() / 4, heard.end()),
                    std::atoi(level), 700)
            << freq << " Hz, " << channels << " channels";
        // Left unread for longer than OpenAL keeps, it goes on with what's new.
        std::this_thread::sleep_for(1500ms);
        ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
        const auto next = std::chrono::steady_clock::now();
        ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
        ASSERT_EQ(sceAudioInInput(handle, samples.data()), 256);
        EXPECT_LT(std::chrono::steady_clock::now() - next, 200ms);
        EXPECT_EQ(sceAudioInClose(handle), PROSPERO_OK);
    }
}
