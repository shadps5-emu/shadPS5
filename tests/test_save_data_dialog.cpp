// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <gtest/gtest.h>

#include "common/path_util.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/save_data_dialog.h"
#include "core/libraries/libs.h"
#include "core/libraries/save_data/savedata.h"
#include "core/user_settings.h"

using namespace Libraries::SaveDataDialog;
using Libraries::CommonDialog::Error;
using Libraries::CommonDialog::Result;
using Libraries::CommonDialog::Status;
using Libraries::SaveData::ProsperoSaveDataDirName;
using Libraries::SaveData::ProsperoSaveDataParam;
using Libraries::SaveData::ProsperoSaveDataTitleId;
namespace CommonDialog = Libraries::CommonDialog;
namespace SaveData = Libraries::SaveData;
namespace fs = std::filesystem;

namespace {

template <typename T>
T Fixed(std::string_view text) {
    T value{};
    std::ranges::copy(text, value.data);
    return value;
}

std::vector<u8> Bytes(std::string_view text) {
    return {text.begin(), text.end()};
}

class SaveDataDialogTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = fs::temp_directory_path() / "shadps5_save_data_dialog_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        saved_home = Common::FS::GetUserPath(Common::FS::PathType::HomeDir);
        fs::create_directories(root / "home");
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "home");
        fs::create_directories(root / "game" / "sce_sys");
        std::ofstream(root / "game" / "sce_sys" / "save_data.png") << "the game's icon";
        mnt().Mount(root / "game", "/app0", true);
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
        items.user_id = UserManagement.GetUserByPlayerIndex(1)->user_id;
        Reset();
        CommonDialog::Reset();

        param.base_param.size = 0x30;
        param.size = 0x98;
        param.disp_type = Type::Load;
        param.items = &items;
        param.user_msg_param = &user_msg;
        param.sys_msg_param = &sys_msg;
        param.error_code_param = &error_code;
        param.prog_bar_param = &prog_bar;
        param.user_data = this;
        result.dir_name = &chosen;
        result.param = &chosen_param;
        std::memset(&chosen, 0x55, sizeof(chosen));
    }

    void TearDown() override {
        Reset();
        CommonDialog::Reset();
        mnt().Unmount("/app0");
        UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(1));
        UserSettingsImpl::SetInstance(nullptr);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, saved_home);
        fs::remove_all(root);
    }

    static Core::FileSys::MntPoints& mnt() {
        return *Common::Singleton<Core::FileSys::MntPoints>::Instance();
    }

    // A save whose files are from that many days ago.
    void MakeSave(const std::string& name, std::string_view title, int days,
                  std::string_view title_id = "UNKNOWN") {
        const auto save = SaveData::SaveUserDir(title_id, items.user_id) / name;
        fs::create_directories(save / "sce_sys");
        ProsperoSaveDataParam save_param{};
        std::ranges::copy(title, save_param.title);
        std::ranges::copy(std::string_view{"the subtitle"}, save_param.sub_title);
        save_param.user_param = 7;
        const u64 blocks = 100;
        std::ofstream(save / "sce_sys" / "param.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(&save_param), sizeof(save_param));
        std::ofstream(save / "sce_sys" / "blocks.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(&blocks), sizeof(blocks));
        std::ofstream(save / "sce_sys" / "icon0.png") << name << "'s icon";
        const auto time = fs::file_time_type::clock::now() - std::chrono::hours(24 * days);
        for (const auto& entry : fs::directory_iterator(save / "sce_sys")) {
            fs::last_write_time(entry.path(), time);
        }
    }

    void SetNames(std::vector<std::string_view> list) {
        names.clear();
        for (const auto name : list) {
            names.push_back(Fixed<ProsperoSaveDataDirName>(name));
        }
        items.dir_names = names.data();
        items.dir_names_num = static_cast<u32>(names.size());
    }

    void Initialize() {
        ASSERT_EQ(CommonDialog::sceCommonDialogInitialize(), Error::OK);
        ASSERT_EQ(sceSaveDataDialogInitialize(), Error::OK);
    }

    std::shared_ptr<const Dialog> Open(Mode mode) {
        param.mode = mode;
        EXPECT_EQ(sceSaveDataDialogOpen(&param), Error::OK);
        auto dialog = GetOpen();
        EXPECT_NE(dialog, nullptr);
        EXPECT_EQ(sceSaveDataDialogUpdateStatus(), Status::RUNNING);
        return dialog;
    }

    static std::string Labels(const Dialog& dialog) {
        std::string labels;
        for (const auto& button : dialog.buttons) {
            labels += std::string{button.label} + ' ';
        }
        if (!dialog.buttons.empty()) {
            labels += dialog.buttons.at(dialog.focused_button).label;
        }
        return labels;
    }

    // What the game gets, once the dialog is closed.
    void ExpectResult(Result expected, ButtonId button) {
        EXPECT_EQ(GetOpen(), nullptr);
        EXPECT_FALSE(CommonDialog::IsOpen());
        EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::FINISHED);
        EXPECT_EQ(sceSaveDataDialogGetResult(&result), Error::OK);
        EXPECT_EQ(result.mode, param.mode);
        EXPECT_EQ(result.result, expected);
        EXPECT_EQ(result.button_id, button);
        EXPECT_EQ(result.user_data, this);
    }

    fs::path root;
    fs::path saved_home;
    std::vector<ProsperoSaveDataDirName> names;
    ProsperoSaveDataDialogItems items{};
    ProsperoSaveDataDialogUserMessageParam user_msg{};
    ProsperoSaveDataDialogSystemMessageParam sys_msg{};
    ProsperoSaveDataDialogErrorCodeParam error_code{};
    ProsperoSaveDataDialogProgressBarParam prog_bar{};
    ProsperoSaveDataDialogOptionParam option{};
    ProsperoSaveDataDialogParam param{};
    ProsperoSaveDataDialogResult result{};
    ProsperoSaveDataDirName chosen{};
    ProsperoSaveDataParam chosen_param{};
};

} // namespace

// Where the PS5's games have them.
TEST_F(SaveDataDialogTest, Structures) {
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogParam, mode), 0x34u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogParam, items), 0x48u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogParam, sys_msg_param), 0x58u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogParam, option_param), 0x78u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogItems, dir_names), 0x10u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogItems, new_item), 0x20u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogItems, item_style), 0x38u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogProgressBarParam, msg_type), 0x10u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogResult, dir_name), 0x10u);
    EXPECT_EQ(offsetof(ProsperoSaveDataDialogResult, user_data), 0x20u);
}

TEST_F(SaveDataDialogTest, FromInitializeToTerminate) {
    EXPECT_EQ(sceSaveDataDialogIsReadyToDisplay(), 1);
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::NONE);
    EXPECT_EQ(sceSaveDataDialogTerminate(), Error::NOT_INITIALIZED);
    EXPECT_EQ(sceSaveDataDialogInitialize(), Error::NOT_SYSTEM_INITIALIZED);
    EXPECT_EQ(CommonDialog::sceCommonDialogInitialize(), Error::OK);
    EXPECT_EQ(sceSaveDataDialogOpen(&param), Error::INVALID_STATE);
    // Another dialog is used.
    EXPECT_TRUE(CommonDialog::Use());
    EXPECT_EQ(sceSaveDataDialogInitialize(), Error::BUSY);
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::NONE);
    CommonDialog::StopUsing();
    EXPECT_EQ(sceSaveDataDialogInitialize(), Error::OK);
    EXPECT_TRUE(CommonDialog::sceCommonDialogIsUsed());
    EXPECT_EQ(sceSaveDataDialogInitialize(), Error::ALREADY_INITIALIZED);
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::INITIALIZED);
    EXPECT_EQ(sceSaveDataDialogClose(nullptr), Error::NOT_RUNNING);
    EXPECT_EQ(sceSaveDataDialogGetResult(&result), Error::NOT_FINISHED);
    EXPECT_EQ(sceSaveDataDialogOpen(nullptr), Error::ARG_NULL);

    param.mode = Mode::UserMessage;
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_EQ(sceSaveDataDialogOpen(&param), Error::OK);
    EXPECT_TRUE(CommonDialog::IsOpen());
    EXPECT_EQ(sceSaveDataDialogOpen(&param), Error::INVALID_STATE);
    // It waits for the player, however often the game asks.
    for (int i = 0; i < 10; i++) {
        EXPECT_EQ(sceSaveDataDialogUpdateStatus(), Status::RUNNING);
    }
    EXPECT_EQ(sceSaveDataDialogGetResult(&result), Error::NOT_FINISHED);
    // The game closes it.
    EXPECT_EQ(sceSaveDataDialogClose(nullptr), Error::OK);
    ExpectResult(Result::OK, ButtonId::Invalid);
    EXPECT_EQ(sceSaveDataDialogGetResult(nullptr), Error::ARG_NULL);

    // Another one, and it ends with it open.
    Open(Mode::UserMessage);
    EXPECT_EQ(sceSaveDataDialogTerminate(), Error::OK);
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::NONE);
    EXPECT_EQ(GetOpen(), nullptr);
    EXPECT_FALSE(CommonDialog::IsOpen());
    EXPECT_FALSE(CommonDialog::sceCommonDialogIsUsed());

    EXPECT_EQ(sceSaveDataDialogInitialize(), Error::OK);
    Open(Mode::UserMessage);
    Reset();
    EXPECT_EQ(GetOpen(), nullptr);
    EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::NONE);
}

TEST_F(SaveDataDialogTest, BadParameters) {
    Initialize();
    const auto open = [&](Mode mode) {
        param.mode = mode;
        const auto error = sceSaveDataDialogOpen(&param);
        EXPECT_EQ(GetOpen(), nullptr);
        EXPECT_FALSE(CommonDialog::IsOpen());
        EXPECT_EQ(sceSaveDataDialogGetStatus(), Status::INITIALIZED);
        return error;
    };
    param.size = 0x90;
    EXPECT_EQ(open(Mode::UserMessage), Error::PARAM_INVALID);
    param.size = 0x98;
    param.base_param.size = 0;
    EXPECT_EQ(open(Mode::UserMessage), Error::PARAM_INVALID);
    param.base_param.size = 0x30;
    EXPECT_EQ(open(Mode::Invalid), Error::PARAM_INVALID);
    EXPECT_EQ(open(Mode{8}), Error::PARAM_INVALID);
    EXPECT_EQ(open(Mode::WizardList), Error::NOT_SUPPORTED);
    EXPECT_EQ(open(Mode::WizardConfirm), Error::NOT_SUPPORTED);
    // No system message is 0, nor 9.
    EXPECT_EQ(open(Mode::SystemMessage), Error::PARAM_INVALID);
    sys_msg.msg_type = SystemMessageType{9};
    EXPECT_EQ(open(Mode::SystemMessage), Error::PARAM_INVALID);
    user_msg.button_type = ButtonType{4};
    EXPECT_EQ(open(Mode::UserMessage), Error::PARAM_INVALID);
    param.items = nullptr;
    param.user_msg_param = nullptr;
    param.sys_msg_param = nullptr;
    param.error_code_param = nullptr;
    param.prog_bar_param = nullptr;
    for (const auto mode :
         {Mode::List, Mode::UserMessage, Mode::SystemMessage, Mode::ErrorCode, Mode::ProgressBar}) {
        EXPECT_EQ(open(mode), Error::PARAM_INVALID) << static_cast<u32>(mode);
    }
}

TEST_F(SaveDataDialogTest, UserMessages) {
    Initialize();
    param.items = nullptr;
    user_msg.msg = "Shall we?";
    const auto open = [&](ButtonType type) {
        user_msg.button_type = type;
        return Open(Mode::UserMessage);
    };
    auto dialog = open(ButtonType::Ok);
    EXPECT_EQ(dialog->message, "Shall we?");
    EXPECT_FALSE(dialog->is_error);
    EXPECT_TRUE(dialog->items.empty());
    EXPECT_EQ(Labels(*dialog), "OK OK");
    Press(*dialog, dialog->buttons[0]);
    ExpectResult(Result::OK, ButtonId::Ok);
    EXPECT_EQ(chosen.data[0], '\0');
    // Too late: another is open.
    user_msg.msg_type = UserMessageType::Error;
    auto next = open(ButtonType::YesNo);
    Press(*dialog, dialog->buttons[0]);
    GoBack(*dialog);
    Choose(*dialog, {});
    EXPECT_EQ(GetOpen(), next);
    EXPECT_TRUE(next->is_error);
    EXPECT_EQ(Labels(*next), "Yes No No");
    Press(*next, next->buttons[1]);
    ExpectResult(Result::OK, ButtonId::No);
    dialog = open(ButtonType::YesNo);
    Press(*dialog, dialog->buttons[0]);
    ExpectResult(Result::OK, ButtonId::Yes);
    dialog = open(ButtonType::OkCancel);
    EXPECT_EQ(Labels(*dialog), "OK Cancel OK");
    Press(*dialog, dialog->buttons[1]);
    ExpectResult(Result::USER_CANCELED, ButtonId::Invalid);
    user_msg.msg = nullptr;
    dialog = open(ButtonType::None);
    EXPECT_EQ(dialog->message, "");
    EXPECT_EQ(Labels(*dialog), "");
}

TEST_F(SaveDataDialogTest, SystemMessages) {
    Initialize();
    MakeSave("SAVEDATA00", "The save", 0);
    SetNames({"SAVEDATA00"});
    const auto open = [&](u32 message, Type type) {
        sys_msg.msg_type = SystemMessageType{message};
        param.disp_type = type;
        const auto dialog = Open(Mode::SystemMessage);
        EXPECT_EQ(dialog->type, type);
        auto text = dialog->message + '|' + Labels(*dialog);
        sceSaveDataDialogClose(nullptr);
        return text;
    };
    EXPECT_EQ(open(1, Type::Load), "There is no saved data.|OK OK");
    EXPECT_EQ(open(2, Type::Save), "Do you want to save?|Yes No No");
    EXPECT_EQ(open(2, Type::Load), "Do you want to load this saved data?|Yes No No");
    EXPECT_EQ(open(2, Type::Delete), "Do you want to delete this saved data?|Yes No No");
    EXPECT_EQ(open(3, Type::Save), "Do you want to overwrite the existing saved data?|Yes No No");
    // Dreaming Sarah's two: 56 blocks are missing, or the save is broken.
    sys_msg.value = 56;
    EXPECT_EQ(open(4, Type::Save), "There is not enough space to save the data. To continue, "
                                   "1.75 MB of free space is required.|OK OK");
    EXPECT_EQ(open(6, Type::Load), "The saved data is corrupted.|OK OK");
    EXPECT_EQ(open(5, Type::Save), "Saving...|");
    EXPECT_EQ(open(7, Type::Delete), "Deletion complete.|OK OK");
    sys_msg.value = 1;
    EXPECT_EQ(open(8, Type::Save), "There is not enough space to save the data. 32.00 KB of free "
                                   "space is required.|OK OK");
    sys_msg.value = 0x18000;
    EXPECT_NE(open(8, Type::Save).find("3.00 GB"), std::string::npos);
    EXPECT_EQ(open(14, Type::Save), "Cannot create more saved data.|OK OK");
    // The player may stop it if the game says so.
    param.option_param = &option;
    EXPECT_EQ(open(5, Type::Load), "Loading...|Cancel Cancel");
    option.back = OptionBack::Disable;
    EXPECT_EQ(open(5, Type::Delete), "Deleting...|");

    // The save it's about is shown, and named in the result.
    sys_msg.msg_type = SystemMessageType::FileCorrupted;
    const auto dialog = Open(Mode::SystemMessage);
    ASSERT_EQ(dialog->items.size(), 1u);
    EXPECT_EQ(dialog->items[0].title, "The save");
    Press(*dialog, dialog->buttons[0]);
    std::memset(&chosen_param, 0x55, sizeof(chosen_param));
    ExpectResult(Result::OK, ButtonId::Ok);
    EXPECT_STREQ(chosen.data, "SAVEDATA00");
    EXPECT_EQ(chosen_param.user_param, 0x55555555u) << "only a list gives them";
}

TEST_F(SaveDataDialogTest, ErrorCodes) {
    Initialize();
    const auto open = [&](u32 code) {
        error_code.error_code = static_cast<s32>(code);
        const auto dialog = Open(Mode::ErrorCode);
        Press(*dialog, dialog->buttons.at(0));
        ExpectResult(Result::OK, ButtonId::Ok);
        return dialog->message;
    };
    EXPECT_EQ(open(0x809F0008), "There is no saved data.");
    EXPECT_EQ(open(0x809F000F), "The saved data is corrupted.");
    EXPECT_EQ(open(0x809F000B), "An error has occurred. (809F000B)");
}

TEST_F(SaveDataDialogTest, ProgressBar) {
    Initialize();
    EXPECT_EQ(sceSaveDataDialogProgressBarInc(ProgressBarTarget::Default, 1), Error::NOT_RUNNING);
    EXPECT_EQ(sceSaveDataDialogProgressBarSetValue(ProgressBarTarget::Default, 1),
              Error::NOT_RUNNING);
    prog_bar.msg_type = ProgressSystemMessageType::Progress;
    auto dialog = Open(Mode::ProgressBar);
    EXPECT_EQ(dialog->message, "Loading...");
    EXPECT_TRUE(dialog->buttons.empty());
    EXPECT_EQ(dialog->progress, 0u);
    EXPECT_EQ(sceSaveDataDialogProgressBarSetValue(ProgressBarTarget::Default, 40), Error::OK);
    EXPECT_EQ(sceSaveDataDialogProgressBarInc(ProgressBarTarget::Default, 5), Error::OK);
    EXPECT_EQ(dialog->progress, 45u);
    EXPECT_EQ(sceSaveDataDialogProgressBarSetValue(ProgressBarTarget::Default, 20), Error::OK);
    EXPECT_EQ(dialog->progress, 20u);
    EXPECT_EQ(sceSaveDataDialogProgressBarInc(ProgressBarTarget{1}, 5), Error::PARAM_INVALID);
    EXPECT_EQ(sceSaveDataDialogProgressBarInc(ProgressBarTarget::Default, 0xFFFFFFFF), Error::OK);
    EXPECT_EQ(dialog->progress, 100u);
    sceSaveDataDialogClose(nullptr);
    prog_bar.msg_type = ProgressSystemMessageType::Restore;
    EXPECT_EQ(Open(Mode::ProgressBar)->message, "Restoring saved data...");
    sceSaveDataDialogClose(nullptr);
    prog_bar.msg = "The game's";
    EXPECT_EQ(Open(Mode::ProgressBar)->message, "The game's");
    sceSaveDataDialogClose(nullptr);
    Open(Mode::UserMessage);
    EXPECT_EQ(sceSaveDataDialogProgressBarInc(ProgressBarTarget::Default, 5), Error::NOT_SUPPORTED);
}

TEST_F(SaveDataDialogTest, List) {
    Initialize();
    MakeSave("B", "Second", 1);
    MakeSave("A", "First", 2);
    MakeSave("C", "", 3);
    MakeSave("../OUTSIDE", "Not one of them", 1);
    SetNames({"B", "", "A", "GONE", "../OUTSIDE", "C"});
    items.item_style = ItemStyle::TitleDateSize;
    auto dialog = Open(Mode::List);
    EXPECT_EQ(dialog->style, ItemStyle::TitleDateSize);
    ASSERT_EQ(dialog->items.size(), 3u) << "those that are there, in the game's order";
    const auto& second = dialog->items[0];
    EXPECT_EQ(second.dir_name, "B");
    EXPECT_EQ(second.title, "Second");
    EXPECT_EQ(second.subtitle, "the subtitle");
    EXPECT_EQ(second.icon, Bytes("B's icon"));
    EXPECT_EQ(second.size, "96.00 KB") << "a block for each of its three files";
    EXPECT_FALSE(second.date.empty());
    EXPECT_FALSE(second.is_corrupted);
    EXPECT_EQ(dialog->items[1].dir_name, "A");
    EXPECT_EQ(dialog->items[2].title, "C") << "one without a title";
    EXPECT_TRUE(dialog->has_back);

    Choose(*dialog, dialog->items[1]);
    ExpectResult(Result::OK, ButtonId::Invalid);
    EXPECT_STREQ(chosen.data, "A");
    EXPECT_EQ(chosen.data[31], '\0');
    EXPECT_STREQ(chosen_param.title, "First");
    EXPECT_EQ(chosen_param.user_param, 7u);
    EXPECT_NE(chosen_param.mtime, 0);
    // The game may not want them.
    result.dir_name = nullptr;
    result.param = nullptr;
    EXPECT_EQ(sceSaveDataDialogGetResult(&result), Error::OK);
    result.dir_name = &chosen;
    result.param = &chosen_param;

    chosen_param = {};
    param.option_param = &option;
    dialog = Open(Mode::List);
    EXPECT_TRUE(dialog->has_back);
    GoBack(*dialog);
    ExpectResult(Result::USER_CANCELED, ButtonId::Invalid);
    EXPECT_EQ(chosen.data[0], '\0') << "not the last one's";
    EXPECT_EQ(chosen_param.user_param, 0u);
    option.back = OptionBack::Disable;
    EXPECT_FALSE(Open(Mode::List)->has_back);
}

TEST_F(SaveDataDialogTest, ListWithANewSave) {
    Initialize();
    MakeSave("B", "Second", 1);
    MakeSave("C", "Third", 3);
    MakeSave("A", "First", 2);
    SetNames({"B", "C", "A"});
    ProsperoSaveDataDialogNewItem new_item{};
    items.new_item = &new_item;
    // Only to save.
    EXPECT_EQ(Open(Mode::List)->items.size(), 3u);
    sceSaveDataDialogClose(nullptr);
    param.disp_type = Type::Save;
    auto dialog = Open(Mode::List);
    ASSERT_EQ(dialog->items.size(), 4u);
    EXPECT_EQ(dialog->items[0].title, "New Save");
    EXPECT_EQ(dialog->items[0].icon, Bytes("the game's icon"));
    Choose(*dialog, dialog->items[0]);
    ExpectResult(Result::OK, ButtonId::Invalid);
    EXPECT_EQ(chosen.data[0], '\0');

    char icon[] = "its own";
    new_item.title = "Slot 4";
    new_item.icon_buf = icon;
    new_item.icon_size = 7;
    const auto focus_name = Fixed<ProsperoSaveDataDirName>("A");
    const auto focus = [&](FocusPos pos) {
        items.focus_pos = pos;
        dialog = Open(Mode::List);
        sceSaveDataDialogClose(nullptr);
        return dialog->focused_item;
    };
    EXPECT_EQ(focus(FocusPos::ListHead), 0u);
    EXPECT_EQ(dialog->items[0].title, "Slot 4");
    EXPECT_EQ(dialog->items[0].icon, Bytes("its own"));
    EXPECT_EQ(focus(FocusPos::ListTail), 3u);
    EXPECT_EQ(focus(FocusPos::DataHead), 1u);
    EXPECT_EQ(focus(FocusPos::DataTail), 3u);
    EXPECT_EQ(focus(FocusPos::DataLatest), 1u);
    EXPECT_EQ(focus(FocusPos::DataOldest), 2u);
    EXPECT_EQ(focus(FocusPos::DirName), 0u) << "which?";
    items.focus_pos_dir_name = &focus_name;
    EXPECT_EQ(focus(FocusPos::DirName), 3u);
    SetNames({"B"});
    EXPECT_EQ(focus(FocusPos::DirName), 0u) << "it isn't there";
    SetNames({});
    EXPECT_EQ(focus(FocusPos::DataHead), 0u);
    items.new_item = nullptr;
    for (u32 pos = 0; pos <= 6; pos++) {
        EXPECT_EQ(focus(FocusPos{pos}), 0u) << pos;
        EXPECT_TRUE(dialog->items.empty());
    }

    // A message is about the save, or the new one if there's none.
    items.new_item = &new_item;
    dialog = Open(Mode::UserMessage);
    ASSERT_EQ(dialog->items.size(), 1u);
    EXPECT_EQ(dialog->items[0].title, "Slot 4");
    sceSaveDataDialogClose(nullptr);
    SetNames({"C", "A"});
    dialog = Open(Mode::UserMessage);
    ASSERT_EQ(dialog->items.size(), 1u);
    EXPECT_EQ(dialog->items[0].dir_name, "C");
}

TEST_F(SaveDataDialogTest, BrokenSavesAndOtherTitles) {
    Initialize();
    MakeSave("A", "First", 1);
    MakeSave("B", "Second", 1);
    MakeSave("C", "Another game's", 1, "PPSA02929");
    const auto saves = SaveData::SaveUserDir("UNKNOWN", items.user_id);
    fs::resize_file(saves / "A" / "sce_sys" / "param.bin", 5);
    // One with a copy that waits to be brought back.
    fs::create_directories(saves / "sce_prepare_B");
    // And one of which only that is left.
    fs::create_directories(saves / "sce_prepare_D");
    SetNames({"A", "B", "C", "D"});
    auto dialog = Open(Mode::List);
    ASSERT_EQ(dialog->items.size(), 3u);
    for (const auto& item : dialog->items) {
        EXPECT_TRUE(item.is_corrupted) << item.dir_name;
    }
    sceSaveDataDialogClose(nullptr);

    auto title_id = Fixed<ProsperoSaveDataTitleId>("PPSA02929");
    items.title_id = &title_id;
    dialog = Open(Mode::List);
    ASSERT_EQ(dialog->items.size(), 1u);
    EXPECT_EQ(dialog->items[0].title, "Another game's");
    EXPECT_FALSE(dialog->items[0].is_corrupted);
    sceSaveDataDialogClose(nullptr);
    MakeSave("C", "Not a title's", 1, "../UNKNO");
    title_id = Fixed<ProsperoSaveDataTitleId>("../UNKNO");
    EXPECT_TRUE(Open(Mode::List)->items.empty());
}

// It has a copy, but only until the update ends.
TEST_F(SaveDataDialogTest, ASaveThatIsBeingWrittenIsNotBroken) {
    Initialize();
    MakeSave("A", "First", 1);
    SetNames({"A"});
    SaveData::Reset();
    ASSERT_EQ(SaveData::sceSaveDataInitialize3(nullptr), PROSPERO_OK);
    SaveData::ProsperoSaveDataMount3 mount{};
    mount.user_id = items.user_id;
    mount.dir_name = names.data();
    mount.mount_mode = SaveData::SAVE_DATA_MOUNT_MODE_RDWR;
    SaveData::ProsperoSaveDataMountResult mounted{};
    ASSERT_EQ(SaveData::sceSaveDataMount3(&mount, &mounted), PROSPERO_OK);
    const s32 resource = SaveData::sceSaveDataCreateTransactionResource(0x10000);
    ASSERT_GT(resource, 0);
    const SaveData::ProsperoSaveDataPrepareParam prepare{resource, 0, {}};
    ASSERT_EQ(SaveData::sceSaveDataPrepare(&mounted.mount_point, &prepare), PROSPERO_OK);
    const auto dialog = Open(Mode::List);
    ASSERT_EQ(dialog->items.size(), 1u);
    EXPECT_FALSE(dialog->items[0].is_corrupted);
    SaveData::Reset();
    EXPECT_TRUE(fs::exists(SaveData::SaveUserDir("UNKNOWN", items.user_id) / "sce_prepare_A"));
}

// The names and the address of a function are the ones Dreaming Sarah asks for.
TEST_F(SaveDataDialogTest, Exports) {
    Libraries::HleModuleRegistry registry;
    Libraries::InitHLELibs(registry);
    const auto* module = registry.FindModule("libSceSaveDataDialog.native");
    ASSERT_NE(module, nullptr);
    ASSERT_EQ(module->libraries.size(), 1u);
    const auto& lib = module->libraries.front();
    EXPECT_EQ(lib.name, "libSceSaveDataDialog.native");
    EXPECT_EQ(lib.exports.size(), 10u);
    const auto open = std::ranges::find_if(
        lib.exports, [](const auto& entry) { return entry.nid == "4tPhsP6FpDI"; });
    ASSERT_NE(open, lib.exports.end());
    EXPECT_EQ(open->address, HleFunctionAddress<&sceSaveDataDialogOpen>());
}
