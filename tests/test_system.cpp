// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "core/libraries/rtc/rtc.h"
#include "core/libraries/rtc/rtc_error.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/save_data/savedata_error.h"
#include "core/libraries/save_data/savedatadialog.h"
#include "core/libraries/system/commondialog.h"
#include "core/libraries/system/msgdialog.h"
#include "core/libraries/system/msgdialog_ui.h"
#include "core/libraries/system/systemservice.h"
#include "core/libraries/system/systemservice_error.h"
#include "guest_test.h"
#include "imgui/imgui_layer.h"

namespace ImGui {
// The layers the stub keeps, as the renderer would draw them.
extern std::mutex g_stub_layers_mutex;
extern std::vector<Layer*> g_stub_layers;
} // namespace ImGui

using namespace Guest;
using Libraries::CommonDialog::Error;
using Libraries::CommonDialog::Status;
namespace MsgDialog = Libraries::MsgDialog;
namespace SaveData = Libraries::SaveData;
namespace SaveDataDialog = Libraries::SaveData::Dialog;
namespace SystemService = Libraries::SystemService;

namespace {

using ErrorFn = Error(PS5_SYSV_ABI*)();
using StatusFn = Status(PS5_SYSV_ABI*)();
using MsgOpenFn = Error(PS5_SYSV_ABI*)(const MsgDialog::ProsperoParam*);
using MsgResultFn = Error(PS5_SYSV_ABI*)(MsgDialog::DialogResult*);

template <typename F>
F Msg(const char* nid) {
    return Hle<F>(nid, "libSceMsgDialog.native", "libSceMsgDialog");
}

class SystemTest : public GameTest {
protected:
    void SetUp() override {
        GameTest::SetUp();
        if (IsSkipped()) {
            return;
        }
        MsgDialog::Reset();
        SaveDataDialog::Reset();
        Libraries::CommonDialog::Reset();
        SaveData::Reset();
        SystemService::Reset();
    }

    void TearDown() override {
        MsgDialog::Reset();
        SaveDataDialog::Reset();
        Libraries::CommonDialog::Reset();
        SaveData::Reset();
        GameTest::TearDown();
    }
};

// A frame of ImGui, drawing the dialogs' layers as the renderer does.
class Frames {
public:
    Frames() {
        IMGUI_CHECKVERSION();
        context = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.DisplaySize = {1280.0f, 720.0f};
        io.DeltaTime = 1.0f / 60.0f;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* pixels = nullptr;
        int width = 0;
        int height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }

    ~Frames() {
        ImGui::DestroyContext(context);
    }

    // Draws a frame, with the keys pressed during it.
    void Draw(std::initializer_list<ImGuiKey> keys = {}) {
        auto& io = ImGui::GetIO();
        for (const auto key : keys) {
            io.AddKeyEvent(key, true);
        }
        ImGui::NewFrame();
        std::vector<ImGui::Layer*> layers;
        {
            std::scoped_lock lock{ImGui::g_stub_layers_mutex};
            layers = ImGui::g_stub_layers;
        }
        for (auto* layer : layers) {
            layer->Draw();
        }
        ImGui::Render();
        for (const auto key : keys) {
            io.AddKeyEvent(key, false);
        }
    }

    // Whether a window with this name was drawn in the last frame.
    static bool Shown(const char* name) {
        const auto* window = ImGui::FindWindowByName(name);
        return window != nullptr && window->Active;
    }

private:
    ImGuiContext* context;
};

size_t NumLayers() {
    std::scoped_lock lock{ImGui::g_stub_layers_mutex};
    return ImGui::g_stub_layers.size();
}

// A user message as the game opens it: its base parameter and size, with a magic of its own.
struct UserMessage {
    MsgDialog::UserMessageParam user{};
    MsgDialog::ProsperoParam param{};

    UserMessage(MsgDialog::ButtonType type, const char* msg) {
        user.buttonType = type;
        user.msg = msg;
        param.baseParam.size = sizeof(Libraries::CommonDialog::BaseParam);
        param.baseParam.magic = 0xC0D1A109u + static_cast<u32>(reinterpret_cast<uintptr_t>(&param));
        param.size = sizeof(param);
        param.mode = MsgDialog::MsgDialogMode::USER_MSG;
        param.userMsgParam = &user;
    }
};

} // namespace

TEST_F(SystemTest, MessageDialogAsTheGameOpensIt) {
    const auto common_init =
        Hle<ErrorFn>("uoUpLGNkygk", "libSceCommonDialog", "libSceCommonDialog");
    const auto is_used =
        Hle<bool(PS5_SYSV_ABI*)()>("BQ3tey0JmQM", "libSceCommonDialog", "libSceCommonDialog");
    const auto init = Msg<ErrorFn>("lDqxaY1UbEo");
    const auto open = Msg<MsgOpenFn>("b06Hh0DPEaE");
    const auto update = Msg<StatusFn>("6fIC3XKt2k0");
    const auto result = Msg<MsgResultFn>("Lr8ovHH9l6A");
    const auto terminate = Msg<ErrorFn>("ePw-kqZmelo");
    const auto close = Msg<ErrorFn>("HTrcDKlFKuM");
    ASSERT_TRUE(common_init && is_used && init && open && update && result && terminate && close);
    EXPECT_NE(Hle<ErrorFn>("lDqxaY1UbEo", "libSceMsgDialog", "libSceMsgDialog"), nullptr);

    UserMessage message(MsgDialog::ButtonType::OK, "No save data was found.");
    EXPECT_EQ(init(), Error::NOT_SYSTEM_INITIALIZED);
    EXPECT_EQ(common_init(), Error::OK);
    EXPECT_EQ(common_init(), Error::ALREADY_SYSTEM_INITIALIZED);
    EXPECT_EQ(open(&message.param), Error::INVALID_STATE) << "not initialised";
    EXPECT_EQ(update(), Status::NONE);
    EXPECT_FALSE(is_used());
    EXPECT_EQ(init(), Error::OK);
    EXPECT_TRUE(is_used());
    EXPECT_EQ(init(), Error::ALREADY_INITIALIZED);
    EXPECT_EQ(update(), Status::INITIALIZED);
    EXPECT_EQ(open(nullptr), Error::ARG_NULL);
    MsgDialog::DialogResult got{};
    EXPECT_EQ(result(&got), Error::NOT_FINISHED);

    // It's drawn until its button is pressed.
    EXPECT_EQ(open(&message.param), Error::OK);
    EXPECT_EQ(update(), Status::RUNNING);
    EXPECT_EQ(NumLayers(), 1u);
    {
        Frames frames;
        frames.Draw();
        EXPECT_TRUE(Frames::Shown("Message Dialog##MessageDialog"));
        frames.Draw();
        EXPECT_EQ(update(), Status::RUNNING);
        frames.Draw({ImGuiKey_Enter});
        EXPECT_EQ(update(), Status::FINISHED);
        frames.Draw();
        EXPECT_FALSE(Frames::Shown("Message Dialog##MessageDialog")) << "gone once finished";
    }
    EXPECT_EQ(NumLayers(), 0u);
    EXPECT_EQ(result(nullptr), Error::ARG_NULL);
    EXPECT_EQ(result(&got), Error::OK);
    EXPECT_EQ(got.result, Libraries::CommonDialog::Result::OK);
    EXPECT_EQ(got.buttonId, MsgDialog::ButtonId::OK);

    // Yes or no, with no in focus.
    UserMessage question(MsgDialog::ButtonType::YESNO_FOCUS_NO, "Overwrite?");
    EXPECT_EQ(open(&question.param), Error::OK) << "again, once finished";
    {
        Frames frames;
        frames.Draw();
        frames.Draw({ImGuiKey_Enter});
    }
    EXPECT_EQ(result(&got), Error::OK);
    EXPECT_EQ(got.buttonId, MsgDialog::ButtonId::NO);

    // Closed by the game: no button.
    EXPECT_EQ(close(), Error::NOT_RUNNING);
    EXPECT_EQ(open(&message.param), Error::OK);
    EXPECT_EQ(close(), Error::OK);
    EXPECT_EQ(update(), Status::FINISHED);
    EXPECT_EQ(result(&got), Error::OK);
    EXPECT_EQ(got.buttonId, MsgDialog::ButtonId::INVALID);
    EXPECT_EQ(NumLayers(), 0u);

    // Terminating closes a running one and lets the dialogs be used again.
    EXPECT_EQ(open(&message.param), Error::OK);
    EXPECT_EQ(terminate(), Error::OK);
    EXPECT_EQ(update(), Status::NONE);
    EXPECT_EQ(NumLayers(), 0u);
    EXPECT_FALSE(is_used());
    EXPECT_EQ(terminate(), Error::NOT_INITIALIZED);
    EXPECT_EQ(init(), Error::OK);
    EXPECT_EQ(open(&message.param), Error::OK);
    MsgDialog::Reset();
    EXPECT_EQ(update(), Status::NONE);
    EXPECT_EQ(NumLayers(), 0u);
}

namespace {

using DialogOpenFn = Error(PS5_SYSV_ABI*)(const SaveDataDialog::ProsperoSaveDataDialogParam*);
using DialogResultFn = Error(PS5_SYSV_ABI*)(SaveDataDialog::ProsperoSaveDataDialogResult*);
using DialogCloseFn = Error(PS5_SYSV_ABI*)(const void*);
using DialogProgressFn = Error(PS5_SYSV_ABI*)(u32, u32);

template <typename F>
F SaveDialog(const char* nid) {
    return Hle<F>(nid, "libSceSaveDataDialog.native", "libSceSaveDataDialog");
}

} // namespace

TEST_F(SystemTest, SaveDataDialogFinishesWithOk) {
    const auto init = SaveDialog<ErrorFn>("s9e3+YpRnzw");
    const auto open = SaveDialog<DialogOpenFn>("4tPhsP6FpDI");
    const auto get_status = SaveDialog<StatusFn>("ERKzksauAJA");
    const auto update = SaveDialog<StatusFn>("KK3Bdg1RWK0");
    const auto result = SaveDialog<DialogResultFn>("yEiJ-qqr6Cg");
    const auto close = SaveDialog<DialogCloseFn>("fH46Lag88XY");
    const auto terminate = SaveDialog<ErrorFn>("YuH2FA7azqQ");
    const auto ready = SaveDialog<s32(PS5_SYSV_ABI*)()>("en7gNVnh878");
    const auto set_value = SaveDialog<DialogProgressFn>("hay1CfTmLyA");
    const auto inc = SaveDialog<DialogProgressFn>("V-uEeFKARJU");
    ASSERT_TRUE(init && open && get_status && update && result && close && terminate && ready &&
                set_value && inc);
    EXPECT_NE(Hle<StatusFn>("KK3Bdg1RWK0", "libSceSaveDataDialog", "libSceSaveDataDialog"),
              nullptr);

    // The game's every-frame polls, before any dialog.
    EXPECT_EQ(update(), Status::NONE);
    EXPECT_EQ(get_status(), Status::NONE);
    EXPECT_EQ(init(), Error::NOT_SYSTEM_INITIALIZED);
    Libraries::CommonDialog::sceCommonDialogInitialize();
    Libraries::CommonDialog::g_isUsed = true;
    EXPECT_EQ(init(), Error::BUSY) << "another dialog";
    Libraries::CommonDialog::g_isUsed = false;
    EXPECT_EQ(init(), Error::OK);
    EXPECT_EQ(init(), Error::ALREADY_INITIALIZED);
    EXPECT_EQ(ready(), 1);

    const char names[2][32] = {"", "SAVE01"};
    SaveDataDialog::ProsperoSaveDataDialogItems items{};
    items.dirNames = names;
    items.dirNamesNum = 2;
    int user_data = 0;
    SaveDataDialog::ProsperoSaveDataDialogParam param{};
    param.baseParam.size = sizeof(param.baseParam);
    param.size = sizeof(param);
    param.mode = 3;
    param.items = &items;
    param.userData = &user_data;
    EXPECT_EQ(open(nullptr), Error::ARG_NULL);
    EXPECT_EQ(set_value(0, 50), Error::NOT_RUNNING);
    EXPECT_EQ(open(&param), Error::OK);
    EXPECT_EQ(set_value(0, 50), Error::OK);
    EXPECT_EQ(inc(0, 5), Error::OK);
    EXPECT_EQ(inc(1, 5), Error::PARAM_INVALID);
    SaveDataDialog::ProsperoSaveDataDialogResult got{};
    EXPECT_EQ(result(&got), Error::NOT_FINISHED);
    // Running for one update, then finished.
    EXPECT_EQ(get_status(), Status::RUNNING);
    EXPECT_EQ(update(), Status::RUNNING);
    EXPECT_EQ(get_status(), Status::RUNNING);
    EXPECT_EQ(update(), Status::FINISHED);
    EXPECT_EQ(update(), Status::FINISHED);
    char dir_name[32] = "old";
    got.dirName = &dir_name;
    EXPECT_EQ(result(nullptr), Error::ARG_NULL);
    EXPECT_EQ(result(&got), Error::OK);
    EXPECT_EQ(got.mode, 3);
    EXPECT_EQ(got.result, 0);
    EXPECT_EQ(got.buttonId, SaveDataDialog::SAVE_DATA_DIALOG_BUTTON_ID_OK);
    EXPECT_EQ(got.userData, &user_data);
    EXPECT_STREQ(dir_name, "SAVE01") << "the first item named";

    // Closed by the game, and without items: the name is left alone.
    EXPECT_EQ(close(nullptr), Error::NOT_RUNNING);
    param.items = nullptr;
    EXPECT_EQ(open(&param), Error::OK);
    EXPECT_EQ(close(nullptr), Error::OK);
    EXPECT_EQ(get_status(), Status::FINISHED);
    std::strcpy(dir_name, "kept");
    EXPECT_EQ(result(&got), Error::OK);
    EXPECT_STREQ(dir_name, "kept");

    EXPECT_EQ(terminate(), Error::OK);
    EXPECT_EQ(get_status(), Status::NONE);
    EXPECT_FALSE(Libraries::CommonDialog::g_isUsed);
    EXPECT_EQ(terminate(), Error::NOT_INITIALIZED);
    EXPECT_EQ(open(&param), Error::INVALID_STATE);
}

TEST_F(SystemTest, RtcAndSystemService) {
    const auto tick = Hle<int(PS5_SYSV_ABI*)(Libraries::Rtc::ProsperoRtcTick*)>(
        "18B2NS1y9UU", "libSceRtc", "libSceRtc");
    const auto resolution = Hle<u32(PS5_SYSV_ABI*)()>("jMNwqYr4R-k", "libSceRtc", "libSceRtc");
    ASSERT_TRUE(tick && resolution);
    Libraries::Rtc::ProsperoRtcTick now{};
    const auto expected = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                               std::chrono::system_clock::now().time_since_epoch())
                                               .count() +
                                           Libraries::Rtc::UNIX_EPOCH_TICKS);
    EXPECT_EQ(tick(&now), PROSPERO_OK);
    EXPECT_NEAR(static_cast<double>(now.tick), static_cast<double>(expected), 2'000'000.0)
        << "microseconds since year 1";
    Libraries::Rtc::ProsperoRtcTick later{};
    EXPECT_EQ(tick(&later), PROSPERO_OK);
    EXPECT_GE(later.tick, now.tick);
    EXPECT_EQ(tick(nullptr), PROSPERO_RTC_ERROR_DATETIME_UNINITIALIZED);
    EXPECT_EQ(resolution(), 1'000'000u);

    const auto get_status = Hle<s32(PS5_SYSV_ABI*)(SystemService::ProsperoSystemServiceStatus*)>(
        "rPo6tV8D9bM", "libSceSystemService", "libSceSystemService");
    const auto param_int =
        Hle<s32(PS5_SYSV_ABI*)(SystemService::ProsperoSystemServiceParamId, int*)>(
            "fZo48un7LK4", "libSceSystemService", "libSceSystemService");
    const auto hide =
        Hle<s32(PS5_SYSV_ABI*)()>("Vo5V8KAwCmk", "libSceSystemService", "libSceSystemService");
    const auto receive = Hle<s32(PS5_SYSV_ABI*)(SystemService::ProsperoSystemServiceEvent*)>(
        "656LMQSrg6U", "libSceSystemService", "libSceSystemService");
    ASSERT_TRUE(get_status && param_int && hide && receive);

    // Nothing in front of the game, which runs normally.
    alignas(8) u8 buffer[64];
    std::memset(buffer, 0xFF, sizeof(buffer));
    struct Status {
        SystemService::ProsperoSystemServiceStatus& status;
    } status{*reinterpret_cast<SystemService::ProsperoSystemServiceStatus*>(buffer)};
    EXPECT_EQ(get_status(&status.status), PROSPERO_OK);
    EXPECT_EQ(status.status.event_num, 0);
    EXPECT_FALSE(status.status.is_system_ui_overlaid);
    EXPECT_FALSE(status.status.is_in_background_execution);
    EXPECT_TRUE(status.status.is_cpu_mode7_cpu_normal);
    EXPECT_FALSE(status.status.is_game_live_streaming_on_air);
    EXPECT_FALSE(status.status.is_out_of_vr_play_area);
    EXPECT_EQ(get_status(nullptr), PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);

    using Id = SystemService::ProsperoSystemServiceParamId;
    int value = -1;
    const auto language = EmulatorSettings.GetConsoleLanguage();
    EmulatorSettings.SetConsoleLanguage(4);
    EXPECT_EQ(param_int(Id::Lang, &value), PROSPERO_OK);
    EXPECT_EQ(value, 4) << "the settings' language, as it is";
    EmulatorSettings.SetConsoleLanguage(language);
    const bool circle = EmulatorSettings.IsCircleEnter();
    EmulatorSettings.SetCircleEnter(true);
    EXPECT_EQ(param_int(Id::EnterButtonAssign, &value), PROSPERO_OK);
    EXPECT_EQ(value, 0);
    EmulatorSettings.SetCircleEnter(false);
    EXPECT_EQ(param_int(Id::EnterButtonAssign, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);
    EmulatorSettings.SetCircleEnter(circle);
    EXPECT_EQ(param_int(Id::DateFormat, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);
    EXPECT_EQ(param_int(Id::TimeFormat, &value), PROSPERO_OK);
    EXPECT_EQ(value, 1);
    value = -1;
    EXPECT_EQ(param_int(Id::Summertime, &value), PROSPERO_OK);
    EXPECT_TRUE(value == 0 || value == 1);
    for (const auto id : {Id::GameParentalLevel, Id::ClosedCaptionEnabled, Id::AccessibilityZoom,
                          Id::CustomButtonAssignments, static_cast<Id>(999)}) {
        value = -1;
        EXPECT_EQ(param_int(id, &value), PROSPERO_OK);
        EXPECT_EQ(value, 0) << static_cast<int>(id);
    }
    EXPECT_EQ(param_int(Id::Lang, nullptr), PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);

    EXPECT_TRUE(SystemService::IsSplashVisible());
    EXPECT_EQ(hide(), PROSPERO_OK);
    EXPECT_FALSE(SystemService::IsSplashVisible());
    SystemService::Reset();
    EXPECT_TRUE(SystemService::IsSplashVisible());

    alignas(8) u8 event[8200]{};
    EXPECT_EQ(receive(reinterpret_cast<SystemService::ProsperoSystemServiceEvent*>(event)),
              PROSPERO_SYSTEM_SERVICE_ERROR_NO_EVENT);
    EXPECT_EQ(receive(nullptr), PROSPERO_SYSTEM_SERVICE_ERROR_PARAMETER);
}

namespace {

// The home folders in a new temporary folder until destroyed.
class TempHome {
public:
    explicit TempHome(const std::filesystem::path& dir)
        : saved{Common::FS::GetUserPath(Common::FS::PathType::HomeDir)} {
        std::filesystem::create_directories(dir);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, dir);
    }

    ~TempHome() {
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, saved);
    }

private:
    std::filesystem::path saved;
};

constexpr s32 USER = 0x10000001;

SaveData::ProsperoSaveDataDirName DirName(const char* name) {
    SaveData::ProsperoSaveDataDirName dir_name{};
    std::strncpy(dir_name.data, name, sizeof(dir_name.data) - 1);
    return dir_name;
}

struct Mount {
    SaveData::ProsperoSaveDataDirName dir_name;
    SaveData::ProsperoSaveDataMount3 mount{};

    Mount(const char* name, u32 mode, u64 blocks = 100) : dir_name{DirName(name)} {
        mount.user_id = USER;
        mount.dir_name = &dir_name;
        mount.blocks = blocks;
        mount.mount_mode = mode;
    }
};

SaveData::ProsperoSaveDataMountPoint Point(const char* name) {
    SaveData::ProsperoSaveDataMountPoint point{};
    std::strncpy(point.data, name, sizeof(point.data) - 1);
    return point;
}

using SearchFn = s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataDirNameSearchCond*,
                                    SaveData::ProsperoSaveDataDirNameSearchResult*);
using MountFn = s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataMount3*,
                                   SaveData::ProsperoSaveDataMountResult*);
using UmountFn = s32(PS5_SYSV_ABI*)(u32, const SaveData::ProsperoSaveDataMountPoint*);
using SetParamFn = s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataMountPoint*, u32, const void*,
                                      size_t);
using IconFn = s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataMountPoint*,
                                  const SaveData::ProsperoSaveDataIcon*);
using DeleteFn = s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataDelete*);

template <typename F>
F Save(const char* nid) {
    return Hle<F>(nid, "libSceSaveData_native", "libSceSaveData_native");
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

} // namespace

TEST_F(SystemTest, SaveDataAsTheGameUsesIt) {
    TempHome home(root / "home");
    const auto saves = SaveData::SaveUserDir("UNKNOWN", USER);
    const auto search = Save<SearchFn>("dyIhnXq-0SM");
    const auto mount = Save<MountFn>("ZP4e7rlzOUk");
    const auto umount = Save<UmountFn>("uW4vfTwMQVo");
    const auto set_param = Save<SetParamFn>("85zul--eGXs");
    const auto save_icon = Save<IconFn>("c88Yy54Mx0w");
    const auto del = Save<DeleteFn>("S1GkePI17zQ");
    const auto terminate = Save<s32(PS5_SYSV_ABI*)()>("yKDy8S5yLA0");
    const auto create_resource = Save<s32(PS5_SYSV_ABI*)(u32)>("gjRZNnw0JPE");
    ASSERT_TRUE(search && mount && umount && set_param && save_icon && del && terminate &&
                create_resource);
    EXPECT_NE(Hle<SearchFn>("dyIhnXq-0SM", "libSceSaveData", "libSceSaveData"), nullptr);
    EXPECT_EQ(Save<s32(PS5_SYSV_ABI*)(const void*)>("TywrFKCoLGY")(nullptr), PROSPERO_OK);

    // None yet: the game's first search.
    SaveData::ProsperoSaveDataDirNameSearchCond cond{};
    cond.user_id = USER;
    std::array<SaveData::ProsperoSaveDataDirName, 4> names{};
    std::array<SaveData::ProsperoSaveDataParam, 4> params{};
    std::array<SaveData::ProsperoSaveDataSearchInfo, 4> infos{};
    SaveData::ProsperoSaveDataDirNameSearchResult found{};
    found.hit_num = 99;
    found.set_num = 99;
    found.dir_names = names.data();
    found.dir_names_num = 4;
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_EQ(found.hit_num, 0u);
    EXPECT_EQ(found.set_num, 0u);

    // Opening one that isn't there, then making it.
    SaveData::ProsperoSaveDataMountResult result{};
    Mount data("SAVEDATA00", SaveData::SAVE_DATA_MOUNT_MODE_RDWR);
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
    data.mount.mount_mode |= SaveData::SAVE_DATA_MOUNT_MODE_CREATE;
    data.mount.blocks = SaveData::SAVE_DATA_BLOCKS_MIN - 1;
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_SAVE_DATA_ERROR_PARAMETER) << "too small";
    data.mount.blocks = SaveData::SAVE_DATA_BLOCKS_MAX + 1;
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_SAVE_DATA_ERROR_PARAMETER) << "too big";
    EXPECT_FALSE(std::filesystem::exists(saves / "SAVEDATA00"));
    data.mount.blocks = 200;
    std::memset(&result, 0xFF, sizeof(result));
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_OK);
    EXPECT_STREQ(result.mount_point.data, "/savedata0");
    EXPECT_EQ(result.mount_status, SaveData::SAVE_DATA_MOUNT_STATUS_CREATED);
    EXPECT_EQ(result.required_blocks, 0u);
    EXPECT_TRUE(std::filesystem::is_directory(saves / "SAVEDATA00" / "sce_sys"));
    // The game's files go in it.
    EXPECT_EQ(mnt()->GetHostPath("/savedata0/slot.bin"), saves / "SAVEDATA00" / "slot.bin");
    std::ofstream(saves / "SAVEDATA00" / "slot.bin") << "progress";
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_SAVE_DATA_ERROR_BUSY) << "mounted already";

    // Its parameters: all, then each.
    const auto point0 = Point("/savedata0");
    SaveData::ProsperoSaveDataParam param{};
    std::strcpy(param.title, "Title");
    std::strcpy(param.sub_title, "Sub");
    std::strcpy(param.detail, "Detail");
    param.user_param = 7;
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_ALL, &param, sizeof(param)),
              PROSPERO_OK);
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_SUB_TITLE, "Chapter 2", 32),
              PROSPERO_OK);
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_TITLE, "T", 2), PROSPERO_OK)
        << "shorter than before";
    const std::string long_detail(2000, 'x');
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_DETAIL, long_detail.data(),
                        long_detail.size()),
              PROSPERO_OK);
    const u32 user_param = 42;
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_USER_PARAM, &user_param,
                        sizeof(user_param)),
              PROSPERO_OK);
    EXPECT_EQ(set_param(&point0, 5, &user_param, sizeof(user_param)),
              PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_ALL, &param, sizeof(param) - 1),
              PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_USER_PARAM, &user_param, 3),
              PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(set_param(&point0, SaveData::SAVE_DATA_PARAM_TYPE_TITLE, "x", 0),
              PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    const auto point9 = Point("/savedata9");
    EXPECT_EQ(set_param(&point9, SaveData::SAVE_DATA_PARAM_TYPE_TITLE, "x", 2),
              PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED);

    // Its icon.
    std::string png = "\x89PNG icon";
    SaveData::ProsperoSaveDataIcon icon{};
    icon.buf = png.data();
    icon.buf_size = png.size() + 10;
    icon.data_size = png.size();
    EXPECT_EQ(save_icon(&point0, &icon), PROSPERO_OK);
    EXPECT_EQ(ReadFile(saves / "SAVEDATA00" / "sce_sys" / "icon0.png"), png);
    EXPECT_EQ(save_icon(&point9, &icon), PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED);
    icon.data_size = icon.buf_size + 1;
    EXPECT_EQ(save_icon(&point0, &icon), PROSPERO_SAVE_DATA_ERROR_PARAMETER);

    // Saving through a transaction, which commits at once.
    const s32 resource = create_resource(0x1000);
    EXPECT_GT(resource, 0);
    EXPECT_EQ(create_resource(0x1000), resource + 1);
    SaveData::ProsperoSaveDataPrepareParam prepare{};
    prepare.resource = resource;
    EXPECT_EQ(Save<s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataMountPoint*,
                                      const SaveData::ProsperoSaveDataPrepareParam*)>(
                  "sDCBrmc61XU")(&point0, &prepare),
              PROSPERO_OK);
    SaveData::ProsperoSaveDataCommitParam commit{};
    commit.resource = resource;
    EXPECT_EQ(Save<s32(PS5_SYSV_ABI*)(const SaveData::ProsperoSaveDataCommitParam*)>("ie7qhZ4X0Cc")(
                  &commit),
              PROSPERO_OK);
    EXPECT_EQ(Save<s32(PS5_SYSV_ABI*)(s32)>("lJUQuaKqoKY")(resource), PROSPERO_OK);

    // A second mounted at the next point, and unmounting.
    Mount other("savedata01",
                SaveData::SAVE_DATA_MOUNT_MODE_CREATE2 | SaveData::SAVE_DATA_MOUNT_MODE_RDWR, 50);
    EXPECT_EQ(mount(&other.mount, &result), PROSPERO_OK);
    EXPECT_STREQ(result.mount_point.data, "/savedata1");
    EXPECT_EQ(terminate(), PROSPERO_SAVE_DATA_ERROR_BUSY) << "still mounted";
    EXPECT_EQ(umount(0, &point0), PROSPERO_OK);
    EXPECT_EQ(umount(0, &point0), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
    EXPECT_NE(mnt()->GetHostPath("/savedata0/slot.bin"), saves / "SAVEDATA00" / "slot.bin");
    const auto point1 = Point("/savedata1");
    EXPECT_EQ(umount(0, &point1), PROSPERO_OK);
    EXPECT_EQ(terminate(), PROSPERO_OK);
    EXPECT_EQ(umount(0, nullptr), PROSPERO_SAVE_DATA_ERROR_PARAMETER);

    // Found again: sorted by name, with their parameters and sizes.
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_EQ(found.hit_num, 2u);
    EXPECT_EQ(found.set_num, 2u);
    EXPECT_STREQ(names[0].data, "SAVEDATA00");
    EXPECT_STREQ(names[1].data, "savedata01");
    found.params = params.data();
    found.infos = infos.data();
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_STREQ(params[0].title, "T");
    EXPECT_STREQ(params[0].sub_title, "Chapter 2");
    EXPECT_EQ(std::string(params[0].detail), long_detail.substr(0, 1023)) << "cut to fit";
    EXPECT_EQ(params[0].user_param, 42u);
    EXPECT_GT(params[0].mtime, 0);
    EXPECT_EQ(infos[0].blocks, 200u);
    EXPECT_EQ(infos[0].free_blocks, 200u);
    EXPECT_STREQ(params[1].title, "") << "made, never set";
    EXPECT_EQ(infos[1].blocks, 50u);
    // By size, largest first; only as many as asked for.
    cond.key = SaveData::ProsperoSaveDataSortKey::Blocks;
    cond.order = SaveData::ProsperoSaveDataSortOrder::Ascent;
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_STREQ(names[0].data, "savedata01");
    cond.order = SaveData::ProsperoSaveDataSortOrder::Descent;
    found.dir_names_num = 1;
    names = {};
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_EQ(found.hit_num, 2u);
    EXPECT_EQ(found.set_num, 1u);
    EXPECT_STREQ(names[0].data, "SAVEDATA00");
    EXPECT_STREQ(names[1].data, "") << "not set";
    cond.key = SaveData::ProsperoSaveDataSortKey::UserParam;
    cond.order = SaveData::ProsperoSaveDataSortOrder::Ascent;
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_STREQ(names[0].data, "savedata01") << "0 before 42";
    // Counting only.
    found.dir_names = nullptr;
    found.dir_names_num = 0;
    found.params = nullptr;
    found.infos = nullptr;
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_EQ(found.hit_num, 2u);
    EXPECT_EQ(found.set_num, 0u);
    found.dir_names = names.data();
    found.dir_names_num = 4;
    // By pattern, whatever its case: % for any run, _ for one.
    const auto matches = [&](const char* pattern) {
        const auto dir_name = DirName(pattern);
        cond.dir_name = &dir_name;
        EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
        cond.dir_name = nullptr;
        return found.hit_num;
    };
    EXPECT_EQ(matches("savedata%"), 2u);
    EXPECT_EQ(matches("SAVEDATA0_"), 2u);
    EXPECT_EQ(matches("%01"), 1u);
    EXPECT_EQ(matches("savedata00"), 1u);
    EXPECT_EQ(matches("savedata00%"), 1u) << "% matches nothing too";
    EXPECT_EQ(matches("savedata0"), 0u);
    EXPECT_EQ(matches("%x%"), 0u);
    EXPECT_EQ(matches("%"), 2u);
    EXPECT_EQ(matches(""), 2u);
    // A folder that isn't a save, or a system one, isn't found.
    std::filesystem::create_directories(saves / "notasave");
    std::filesystem::create_directories(saves / "sce_sdmemory" / "sce_sys");
    std::ofstream(saves / "sce_sdmemory" / "sce_sys" / "param.bin") << "x";
    EXPECT_EQ(matches("%"), 2u);
    // Another title's.
    SaveData::ProsperoSaveDataTitleId other_title{};
    std::strcpy(other_title.data, "PPSA00001");
    cond.title_id = &other_title;
    EXPECT_EQ(search(&cond, &found), PROSPERO_OK);
    EXPECT_EQ(found.hit_num, 0u);
    cond.title_id = nullptr;

    // Making one that's there; opening it, and making it if it isn't.
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_SAVE_DATA_ERROR_EXISTS);
    data.mount.mount_mode = SaveData::SAVE_DATA_MOUNT_MODE_RDONLY;
    EXPECT_EQ(mount(&data.mount, &result), PROSPERO_OK);
    EXPECT_STREQ(result.mount_point.data, "/savedata0");
    EXPECT_EQ(result.mount_status, 0u);
    EXPECT_EQ(ReadFile(saves / "SAVEDATA00" / "slot.bin"), "progress") << "kept";

    // Deleting: not while mounted.
    SaveData::ProsperoSaveDataDelete removal{};
    removal.user_id = USER;
    removal.dir_name = &data.dir_name;
    EXPECT_EQ(del(&removal), PROSPERO_SAVE_DATA_ERROR_BUSY);
    EXPECT_EQ(umount(0, &point0), PROSPERO_OK);
    EXPECT_EQ(del(&removal), PROSPERO_OK);
    EXPECT_FALSE(std::filesystem::exists(saves / "SAVEDATA00"));
    EXPECT_EQ(del(&removal), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
    removal.title_id = &other_title;
    removal.dir_name = &other.dir_name;
    EXPECT_EQ(del(&removal), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND) << "another title's";
    EXPECT_TRUE(std::filesystem::exists(saves / "savedata01"));

    // Bad arguments.
    const auto bad_name = DirName("../escape");
    Mount bad("x", SaveData::SAVE_DATA_MOUNT_MODE_CREATE);
    bad.mount.dir_name = &bad_name;
    EXPECT_EQ(mount(&bad.mount, &result), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    bad.mount.dir_name = nullptr;
    EXPECT_EQ(mount(&bad.mount, &result), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    Mount no_mode("SAVE", 0);
    EXPECT_EQ(mount(&no_mode.mount, &result), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    Mount nobody("SAVE", SaveData::SAVE_DATA_MOUNT_MODE_CREATE);
    nobody.mount.user_id = -1;
    EXPECT_EQ(mount(&nobody.mount, &result), PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER);
    EXPECT_EQ(mount(nullptr, &result), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(mount(&nobody.mount, nullptr), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    cond.user_id = -1;
    EXPECT_EQ(search(&cond, &found), PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER);
    cond.user_id = USER;
    cond.key = static_cast<SaveData::ProsperoSaveDataSortKey>(6);
    EXPECT_EQ(search(&cond, &found), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    cond.key = SaveData::ProsperoSaveDataSortKey::DirName;
    found.dir_names = nullptr;
    EXPECT_EQ(search(&cond, &found), PROSPERO_SAVE_DATA_ERROR_PARAMETER) << "no names to fill";
    EXPECT_EQ(search(nullptr, &found), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    removal.title_id = nullptr;
    removal.dir_name = &bad_name;
    EXPECT_EQ(del(&removal), PROSPERO_SAVE_DATA_ERROR_PARAMETER);

    // Every mount point is taken.
    std::vector<std::unique_ptr<Mount>> mounts;
    for (int i = 0; i < 16; i++) {
        mounts.push_back(std::make_unique<Mount>(fmt::format("SLOT{:02}", i).c_str(),
                                                 SaveData::SAVE_DATA_MOUNT_MODE_CREATE));
        EXPECT_EQ(mount(&mounts.back()->mount, &result), PROSPERO_OK) << i;
    }
    EXPECT_STREQ(result.mount_point.data, "/savedata15");
    Mount seventeenth("SLOT16", SaveData::SAVE_DATA_MOUNT_MODE_CREATE);
    EXPECT_EQ(mount(&seventeenth.mount, &result), PROSPERO_SAVE_DATA_ERROR_MOUNT_FULL);
    // A game's end unmounts them, and the resources are numbered again.
    SaveData::Reset();
    EXPECT_EQ(create_resource(0x1000), 1);
    EXPECT_EQ(mount(&seventeenth.mount, &result), PROSPERO_OK);
    EXPECT_STREQ(result.mount_point.data, "/savedata0");
}
