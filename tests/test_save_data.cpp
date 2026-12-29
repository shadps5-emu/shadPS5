// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <gtest/gtest.h>

#include "common/path_util.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/aio.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/save_data/savedata_error.h"
#include "core/user_settings.h"

using namespace Libraries::SaveData;
namespace fs = std::filesystem;

namespace {

// How Dreaming Sarah opens a file it saves, and one it loads.
constexpr s32 OPEN_WRITE = 0x602;
constexpr s32 OPEN_READ = 0;

std::string ReadHost(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

ProsperoSaveDataMountPoint Point(std::string_view name) {
    ProsperoSaveDataMountPoint point{};
    std::copy_n(name.data(), std::min(name.size(), sizeof(point.data)), point.data);
    return point;
}

ProsperoSaveDataDirName DirName(std::string_view name) {
    ProsperoSaveDataDirName dir_name{};
    std::copy_n(name.data(), std::min(name.size(), sizeof(dir_name.data)), dir_name.data);
    return dir_name;
}

s32 Prepare(s32 resource, u32 mode = 0, std::string_view name = "/savedata0") {
    const auto point = Point(name);
    const ProsperoSaveDataPrepareParam param{resource, mode, {}};
    return sceSaveDataPrepare(&point, &param);
}

s32 Commit(s32 resource, u32 mode = 0) {
    const ProsperoSaveDataCommitParam param{resource, mode, {}};
    return sceSaveDataCommit(&param);
}

s32 Umount(u32 mode = 0, std::string_view name = "/savedata0") {
    const auto point = Point(name);
    return sceSaveDataUmount2(mode, &point);
}

// As the game writes a file.
bool Write(const char* path, std::string_view text) {
    const s32 fd = Libraries::Kernel::sceKernelOpen(path, OPEN_WRITE, 0777);
    if (fd < 0) {
        return false;
    }
    const bool written = Libraries::Kernel::posix_write(fd, text.data(), text.size()) ==
                         static_cast<s64>(text.size());
    return Libraries::Kernel::sceKernelClose(fd) == PROSPERO_OK && written;
}

class SaveDataTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = fs::temp_directory_path() / "shadps5_save_data_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        saved_home = Common::FS::GetUserPath(Common::FS::PathType::HomeDir);
        fs::create_directories(root / "home");
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "home");
        fs::create_directories(root / "game" / "sce_sys");
        std::ofstream(root / "game" / "sce_sys" / "save_data.png") << "the game's icon";
        mnt().Mount(root / "game", "/app0", true);
        // The first descriptors are the standard ones, which the game can't close.
        handles().Reset();
        handles().CreateStdHandles();
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
        user = UserManagement.GetUserByPlayerIndex(1)->user_id;
        saves = SaveUserDir("UNKNOWN", user);
        Reset();
        ASSERT_EQ(sceSaveDataInitialize3(nullptr), PROSPERO_OK);
    }

    void TearDown() override {
        Reset();
        handles().Reset();
        mnt().Unmount("/app0");
        UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(1));
        UserSettingsImpl::SetInstance(nullptr);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, saved_home);
        fs::remove_all(root);
    }

    static Core::FileSys::MntPoints& mnt() {
        return *Common::Singleton<Core::FileSys::MntPoints>::Instance();
    }

    static Core::FileSys::HandleTable& handles() {
        return *Common::Singleton<Core::FileSys::HandleTable>::Instance();
    }

    s32 Mount(std::string_view name, u32 mode, u64 blocks = 100) {
        const auto dir_name = DirName(name);
        ProsperoSaveDataMount3 mount{};
        mount.user_id = user;
        mount.dir_name = &dir_name;
        mount.blocks = blocks;
        mount.mount_mode = mode;
        std::memset(&mounted, 0xFF, sizeof(mounted));
        return sceSaveDataMount3(&mount, &mounted);
    }

    // The names a search finds, or its error.
    std::vector<std::string> Search(std::string_view pattern = "") {
        const auto dir_name = DirName(pattern);
        cond.user_id = user;
        cond.dir_name = pattern.empty() ? nullptr : &dir_name;
        found = {};
        found.dir_names = names.data();
        found.dir_names_num = names_num;
        found.params = params.data();
        found.infos = infos.data();
        names = {};
        params = {};
        infos = {};
        const s32 error = sceSaveDataDirNameSearch(&cond, &found);
        cond.dir_name = nullptr;
        if (error != PROSPERO_OK) {
            return {"error"};
        }
        std::vector<std::string> list;
        for (u32 i = 0; i < found.set_num; i++) {
            list.emplace_back(names[i].data);
        }
        return list;
    }

    using Names = std::vector<std::string>;

    fs::path root;
    fs::path saved_home;
    fs::path saves;
    s32 user{};
    ProsperoSaveDataMountResult mounted{};
    ProsperoSaveDataDirNameSearchCond cond{};
    ProsperoSaveDataDirNameSearchResult found{};
    u32 names_num = 8;
    std::array<ProsperoSaveDataDirName, 8> names{};
    std::array<ProsperoSaveDataParam, 8> params{};
    std::array<ProsperoSaveDataSearchInfo, 8> infos{};
};

} // namespace

// The calls Dreaming Sarah makes, in its order: its save is made when it starts, then saved to and
// loaded.
TEST_F(SaveDataTest, AsDreamingSarahSaves) {
    const s32 resource = sceSaveDataCreateTransactionResource(786432);
    ASSERT_GT(resource, 0);
    EXPECT_EQ(Search(), Names{});
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    EXPECT_STREQ(mounted.mount_point.data, "/savedata0");
    EXPECT_EQ(mounted.mount_status, SAVE_DATA_MOUNT_STATUS_CREATED);
    EXPECT_EQ(mounted.required_blocks, 0u);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    const auto point = Point("/savedata0");
    auto param = std::make_unique<ProsperoSaveDataParam>();
    std::strcpy(param->title, "Dreaming Sarah");
    param->user_param = 7;
    ASSERT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_ALL, param.get(), sizeof(*param)),
              PROSPERO_OK);
    std::string png = "png";
    const ProsperoSaveDataIcon icon{png.data(), png.size(), png.size(), {}};
    ASSERT_EQ(sceSaveDataSaveIcon(&point, &icon), PROSPERO_OK);
    ASSERT_EQ(Commit(resource), PROSPERO_OK);
    ASSERT_EQ(Umount(), PROSPERO_OK);

    // Saving: both files prepared, and one commit.
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    EXPECT_EQ(mounted.mount_status, 0u);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/localStorage.json", "{\"volume\": 1}"));
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/-saveindex", "localStorage.json"));
    ASSERT_EQ(Commit(resource), PROSPERO_OK);
    ASSERT_EQ(Umount(), PROSPERO_OK);
    EXPECT_LT(Libraries::Kernel::sceKernelOpen("/savedata0/-saveindex", OPEN_READ, 0), 0);

    // The next time the game runs.
    Reset();
    ASSERT_EQ(sceSaveDataInitialize3(nullptr), PROSPERO_OK);
    EXPECT_EQ(Search(), Names{"save"});
    EXPECT_STREQ(params[0].title, "Dreaming Sarah");
    EXPECT_EQ(params[0].user_param, 7u);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    const s32 fd = Libraries::Kernel::sceKernelOpen("/savedata0/localStorage.json", OPEN_READ, 0);
    ASSERT_GE(fd, 0);
    char text[32]{};
    EXPECT_EQ(Libraries::Kernel::sceKernelRead(fd, text, sizeof(text)), 13);
    EXPECT_STREQ(text, "{\"volume\": 1}");
    EXPECT_EQ(Libraries::Kernel::sceKernelClose(fd), PROSPERO_OK);
    ASSERT_EQ(Umount(), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "sce_sys" / "icon0.png"), "png");
    // Nothing is left beside it.
    EXPECT_EQ(std::distance(fs::directory_iterator(saves), fs::directory_iterator()), 1);
}

TEST_F(SaveDataTest, NothingBeforeInitialize) {
    EXPECT_EQ(sceSaveDataInitialize3(&mounted), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    ASSERT_EQ(sceSaveDataTerminate(), PROSPERO_OK);
    constexpr s32 NOT = PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED;
    const auto point = Point("/savedata0");
    EXPECT_EQ(sceSaveDataTerminate(), NOT);
    EXPECT_EQ(sceSaveDataCreateTransactionResource(0), NOT);
    EXPECT_EQ(sceSaveDataDeleteTransactionResource(1), NOT);
    EXPECT_EQ(sceSaveDataDirNameSearch(&cond, &found), NOT);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), NOT);
    EXPECT_EQ(Umount(), NOT);
    EXPECT_EQ(Prepare(1), NOT);
    EXPECT_EQ(Commit(1), NOT);
    EXPECT_EQ(sceSaveDataCancel(1), NOT);
    EXPECT_EQ(sceSaveDataDelete(nullptr), NOT);
    EXPECT_EQ(sceSaveDataSetParam(&point, 1, "x", 2), NOT);
    EXPECT_EQ(sceSaveDataSaveIcon(&point, nullptr), NOT);
    EXPECT_FALSE(fs::exists(saves));
}

TEST_F(SaveDataTest, TransactionResources) {
    std::vector<s32> resources;
    for (size_t i = 0; i < SAVE_DATA_TRANSACTION_RESOURCE_MAX_COUNT; i++) {
        resources.push_back(sceSaveDataCreateTransactionResource(786432));
        EXPECT_GT(resources.back(), 0);
        EXPECT_EQ(std::ranges::count(resources, resources.back()), 1);
    }
    EXPECT_EQ(sceSaveDataCreateTransactionResource(786432), PROSPERO_SAVE_DATA_ERROR_RESOURCE_FULL);
    EXPECT_EQ(sceSaveDataDeleteTransactionResource(resources[3]), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataDeleteTransactionResource(resources[3]),
              PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID);
    EXPECT_EQ(sceSaveDataCreateTransactionResource(786432), resources[3]);
    // One an update uses.
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    ASSERT_EQ(Prepare(resources[0]), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataDeleteTransactionResource(resources[0]),
              PROSPERO_SAVE_DATA_ERROR_RESOURCE_BUSY);
    ASSERT_EQ(Commit(resources[0]), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataDeleteTransactionResource(resources[0]), PROSPERO_OK);
    EXPECT_EQ(Prepare(resources[0]), PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID);
    EXPECT_EQ(Commit(resources[0]), PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID);
    EXPECT_EQ(sceSaveDataCancel(resources[0]), PROSPERO_SAVE_DATA_ERROR_RESOURCE_INVALID);
}

TEST_F(SaveDataTest, MountModes) {
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
    // They're cleared before anything can go wrong.
    EXPECT_EQ(mounted.required_blocks, 0u);
    EXPECT_EQ(mounted.mount_status, 0u);
    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    EXPECT_EQ(Mount("save", 0), BAD);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE | SAVE_DATA_MOUNT_MODE_CREATE2), BAD);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE | 8), BAD);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_RDONLY | SAVE_DATA_MOUNT_MODE_COPY_ICON), BAD);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE, SAVE_DATA_BLOCKS_MIN - 1), BAD);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2, SAVE_DATA_BLOCKS_MAX + 1), BAD);
    EXPECT_EQ(sceSaveDataMount3(nullptr, &mounted), BAD);
    EXPECT_FALSE(fs::exists(saves));

    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE | SAVE_DATA_MOUNT_MODE_COPY_ICON),
              PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "sce_sys" / "icon0.png"), "the game's icon");
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_SAVE_DATA_ERROR_BUSY);
    EXPECT_EQ(sceSaveDataTerminate(), PROSPERO_SAVE_DATA_ERROR_BUSY);
    // Another beside it.
    ASSERT_EQ(Mount("save2", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    EXPECT_STREQ(mounted.mount_point.data, "/savedata1");
    EXPECT_FALSE(fs::exists(saves / "save2" / "sce_sys" / "icon0.png"));
    ASSERT_EQ(Umount(), PROSPERO_OK);
    EXPECT_EQ(Umount(), PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED);
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_SAVE_DATA_ERROR_EXISTS);
    // The mode the console refuses, which isn't worth a game's save.
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_RDWR), PROSPERO_OK);
    EXPECT_STREQ(mounted.mount_point.data, "/savedata0");
    EXPECT_TRUE(Write("/savedata0/file", "x"));
}

TEST_F(SaveDataTest, MountNames) {
    for (const std::string_view name :
         {"", ".", "..", "a/b", "a\\b", "a_b", "a b", "a%", "sce_sdmemory", "sce_other",
          "12345678901234567890123456789012"}) {
        EXPECT_EQ(Mount(name, SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_SAVE_DATA_ERROR_PARAMETER)
            << name;
    }
    // The save data memory's can be read, though there are none here.
    EXPECT_EQ(Mount("sce_sdmemory1", SAVE_DATA_MOUNT_MODE_RDONLY),
              PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
    EXPECT_FALSE(fs::exists(saves));
    for (const std::string_view name :
         {"SAVEDATA00", "a-b.c@d", "1234567890123456789012345678901"}) {
        ASSERT_EQ(Mount(name, SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK) << name;
        EXPECT_EQ(Umount(), PROSPERO_OK);
        EXPECT_TRUE(fs::is_directory(saves / name));
    }
    user = 0x10000001;
    EXPECT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2),
              PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER);
    EXPECT_EQ(sceSaveDataDirNameSearch(&cond, &found), PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER);
}

TEST_F(SaveDataTest, SixteenMounts) {
    for (size_t i = 0; i < SAVE_DATA_MOUNT_MAX_COUNT; i++) {
        ASSERT_EQ(Mount("save" + std::to_string(i), SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
        EXPECT_EQ(mounted.mount_point.data, "/savedata" + std::to_string(i));
    }
    EXPECT_EQ(Mount("more", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_SAVE_DATA_ERROR_MOUNT_FULL);
    EXPECT_FALSE(fs::exists(saves / "more"));
    ASSERT_EQ(Umount(0, "/savedata15"), PROSPERO_OK);
    ASSERT_EQ(Umount(0, "/savedata1"), PROSPERO_OK);
    // The next save at a mount point has its own files.
    ASSERT_TRUE(Write("/savedata0/file", "0"));
    ASSERT_EQ(Mount("save15", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    EXPECT_STREQ(mounted.mount_point.data, "/savedata1");
    ASSERT_TRUE(Write("/savedata1/file", "15"));
    ASSERT_EQ(Umount(0, "/savedata1"), PROSPERO_OK);
    ASSERT_EQ(Mount("save1", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata1/file", "1"));
    EXPECT_EQ(ReadHost(saves / "save1" / "file"), "1");
    EXPECT_EQ(ReadHost(saves / "save15" / "file"), "15");
    // They're all unmounted when the game ends.
    Reset();
    EXPECT_FALSE(Write("/savedata0/file", "x"));
}

TEST_F(SaveDataTest, ReadOnly) {
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/file", "saved"));
    ASSERT_EQ(Umount(), PROSPERO_OK);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    EXPECT_FALSE(Write("/savedata0/file", "x"));
    EXPECT_FALSE(Write("/savedata0/new", "x"));
    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_BAD_MOUNTED;
    const auto point = Point("/savedata0");
    EXPECT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_TITLE, "x", 2), BAD);
    char png[4] = "png";
    const ProsperoSaveDataIcon icon{png, 3, 3, {}};
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), BAD);
    EXPECT_EQ(ReadHost(saves / "save" / "file"), "saved");
    EXPECT_FALSE(fs::exists(saves / "save" / "sce_sys" / "icon0.png"));
}

// //Void Terrarium++ mounts every save read-only, a new one too, and then prepares it.
TEST_F(SaveDataTest, PrepareMakesAReadOnlySaveWritable) {
    const s32 resource = sceSaveDataCreateTransactionResource(0);
    const auto point = Point("/savedata0");
    char png[4] = "png";
    const ProsperoSaveDataIcon icon{png, 3, 3, {}};
    const auto set_title = [&](const char* title) {
        return sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_TITLE, title,
                                   std::strlen(title) + 1);
    };
    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_BAD_MOUNTED;
    ASSERT_EQ(Mount("System", SAVE_DATA_MOUNT_MODE_RDONLY | SAVE_DATA_MOUNT_MODE_CREATE2, 96),
              PROSPERO_OK);
    EXPECT_FALSE(Write("/savedata0/file", "early"));
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK) << "for another file";
    EXPECT_TRUE(Write("/savedata0/file", "first"));
    EXPECT_EQ(set_title("System data"), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), PROSPERO_OK);
    ASSERT_EQ(Commit(resource), PROSPERO_OK);

    // Read-only again.
    EXPECT_FALSE(Write("/savedata0/file", "late"));
    EXPECT_EQ(set_title("Late"), BAD);
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), BAD);
    ASSERT_EQ(Umount(), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "System" / "file"), "first");
    EXPECT_EQ(ReadHost(saves / "System" / "sce_sys" / "icon0.png"), "png");

    // The next time it's there. An update that's cancelled ends too.
    ASSERT_EQ(Mount("System", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource, SAVE_DATA_PREPARE_MODE_ENABLE_CANCEL), PROSPERO_OK);
    EXPECT_TRUE(Write("/savedata0/file", "second"));
    ASSERT_EQ(sceSaveDataCancel(resource), PROSPERO_OK);
    EXPECT_FALSE(Write("/savedata0/file", "late"));
    EXPECT_EQ(ReadHost(saves / "System" / "file"), "first");
    // And one that ends with the save's unmounting.
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    EXPECT_TRUE(Write("/savedata0/file", "third"));
    ASSERT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_COMMIT), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "System" / "file"), "third");
    EXPECT_FALSE(Write("/savedata0/file", "late"));

    // One that's mounted to write stays so.
    ASSERT_EQ(Mount("System", SAVE_DATA_MOUNT_MODE_CREATE2, 96), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_EQ(Commit(resource), PROSPERO_OK);
    EXPECT_TRUE(Write("/savedata0/file", "fourth"));
    ASSERT_EQ(Umount(), PROSPERO_OK);

    // The save data memory's are only read.
    fs::create_directories(saves / "sce_sdmemory" / "sce_sys");
    ASSERT_EQ(Mount("sce_sdmemory", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    EXPECT_EQ(Prepare(resource), BAD);
    EXPECT_FALSE(Write("/savedata0/file", "x"));
}

// An update that's never committed: the emulator closed, or the game did.
TEST_F(SaveDataTest, GoesBackWithoutACommit) {
    const s32 resource = sceSaveDataCreateTransactionResource(0);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/kept", "old"));
    ASSERT_TRUE(Write("/savedata0/gone", "old"));
    ASSERT_EQ(Commit(resource), PROSPERO_OK);

    const auto update = [&] {
        ASSERT_TRUE(Write("/savedata0/kept", "new and longer"));
        ASSERT_TRUE(Write("/savedata0/added", "new"));
        ASSERT_EQ(Libraries::Kernel::posix_unlink("/savedata0/gone"), 0);
    };
    const auto expect_old = [&] {
        EXPECT_EQ(ReadHost(saves / "save" / "kept"), "old");
        EXPECT_EQ(ReadHost(saves / "save" / "gone"), "old");
        EXPECT_FALSE(fs::exists(saves / "save" / "added"));
        EXPECT_EQ(std::distance(fs::directory_iterator(saves), fs::directory_iterator()), 1);
    };
    const auto again = [&] {
        Reset();
        ASSERT_EQ(sceSaveDataInitialize3(nullptr), PROSPERO_OK);
        ASSERT_EQ(sceSaveDataCreateTransactionResource(0), resource);
    };

    // Found by a mount.
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    update();
    again();
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    EXPECT_EQ(mounted.mount_status, 0u);
    expect_old();

    // And by a search, though it closed while the save was going back.
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    update();
    again();
    fs::remove_all(saves / "save");
    EXPECT_EQ(Search(), Names{"save"});
    expect_old();

    // One that closed while the copy was made: the save wasn't touched yet.
    fs::create_directories(saves / "sce_tmp_save");
    EXPECT_EQ(Search(), Names{"save"});
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_EQ(Commit(resource), PROSPERO_OK);
    expect_old();

    // What's committed stays.
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    update();
    ASSERT_EQ(Commit(resource), PROSPERO_OK);
    again();
    EXPECT_EQ(Search(), Names{"save"});
    EXPECT_EQ(ReadHost(saves / "save" / "kept"), "new and longer");
    EXPECT_FALSE(fs::exists(saves / "save" / "gone"));

    // So does an update the game means to stay either way.
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource, SAVE_DATA_PREPARE_MODE_DESTRUCT_OFF), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/kept", "either way"));
    again();
    EXPECT_EQ(Search(), Names{"save"});
    EXPECT_EQ(ReadHost(saves / "save" / "kept"), "either way");
}

// An update that isn't finished is left alone by what looks at the other saves.
TEST_F(SaveDataTest, SearchesDuringAnUpdate) {
    const s32 resource = sceSaveDataCreateTransactionResource(0);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/file", "new"));
    EXPECT_EQ(Search(), Names{"save"});
    ASSERT_EQ(Mount("other", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "file"), "new");
    ASSERT_EQ(Commit(resource), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "file"), "new");
}

// As Little Nightmares II loads its save: a file written and read back with libkernel's AIO.
TEST_F(SaveDataTest, AsynchronousIo) {
    using namespace Libraries::Kernel;
    const s32 resource = sceSaveDataCreateTransactionResource(786432);
    ASSERT_GT(resource, 0);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/file", "0123456789"));
    const s32 fd = sceKernelOpen("/savedata0/file", 2, 0);
    ASSERT_GE(fd, 0);

    std::array<char, 4> first{}, second{};
    std::array<ProsperoKernelAioResult, 2> results{};
    std::array<ProsperoKernelAioRWRequest, 2> requests{
        {{.offset = 2, .nbyte = 4, .buf = first.data(), .result = &results[0], .fd = fd},
         {.offset = 8, .nbyte = 4, .buf = second.data(), .result = &results[1], .fd = fd}}};
    s32 id = 0, state = 0, deleted = -1;
    ASSERT_EQ(sceKernelAioSubmitReadCommands(requests.data(), 2, 2, &id), PROSPERO_OK);
    EXPECT_GT(id, 0);
    ASSERT_EQ(sceKernelAioWaitRequest(id, &state, nullptr), PROSPERO_OK);
    EXPECT_EQ(state, PROSPERO_KERNEL_AIO_STATE_COMPLETED);
    EXPECT_EQ(std::string_view(first.data(), 4), "2345");
    EXPECT_EQ(results[0].return_value, 4);
    EXPECT_EQ(results[0].state, PROSPERO_KERNEL_AIO_STATE_COMPLETED);
    EXPECT_EQ(results[1].return_value, 2) << "to the file's end";
    EXPECT_EQ(sceKernelAioDeleteRequest(id, &deleted), PROSPERO_OK);
    EXPECT_EQ(deleted, PROSPERO_OK);
    EXPECT_NE(sceKernelAioPollRequest(id, &state), PROSPERO_OK) << "it's gone";

    // An id each: a write, and one to no file.
    requests[0].buf = const_cast<char*>("abcd");
    requests[1].fd = 0x7000;
    std::array<s32, 2> ids{}, states{};
    ASSERT_EQ(sceKernelAioSubmitWriteCommandsMultiple(requests.data(), 2, 2, ids.data()),
              PROSPERO_OK);
    EXPECT_NE(ids[0], ids[1]);
    ASSERT_EQ(sceKernelAioWaitRequests(ids.data(), 2, states.data(), PROSPERO_KERNEL_AIO_WAIT_AND,
                                       nullptr),
              PROSPERO_OK);
    EXPECT_EQ(states[0], PROSPERO_KERNEL_AIO_STATE_COMPLETED);
    EXPECT_EQ(states[1], PROSPERO_KERNEL_AIO_STATE_ABORTED);
    EXPECT_LT(results[1].return_value, 0);
    std::array<char, 10> all{};
    EXPECT_EQ(sceKernelPread(fd, all.data(), all.size(), 0), 10);
    EXPECT_EQ(std::string_view(all.data(), all.size()), "01abcd6789");
    EXPECT_EQ(sceKernelClose(fd), PROSPERO_OK);
    EXPECT_EQ(Commit(resource), PROSPERO_OK);
    EXPECT_EQ(Umount(), PROSPERO_OK);
}

// The paths found for one save's files, whatever their case, aren't the next one's.
TEST_F(SaveDataTest, NextSaveAtAMountPoint) {
    for (const char* name : {"one", "two"}) {
        ASSERT_EQ(Mount(name, SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
        ASSERT_EQ(Umount(), PROSPERO_OK);
        std::ofstream(saves / name / "FILE") << name;
    }
    for (const char* name : {"one", "two"}) {
        ASSERT_EQ(Mount(name, SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
        const s32 fd = Libraries::Kernel::sceKernelOpen("/savedata0/file", OPEN_READ, 0);
        ASSERT_GE(fd, 0);
        char text[8]{};
        EXPECT_EQ(Libraries::Kernel::sceKernelRead(fd, text, sizeof(text)), 3);
        EXPECT_STREQ(text, name);
        EXPECT_EQ(Libraries::Kernel::sceKernelClose(fd), PROSPERO_OK);
        ASSERT_EQ(Umount(), PROSPERO_OK);
    }
}

TEST_F(SaveDataTest, Cancel) {
    const s32 resource = sceSaveDataCreateTransactionResource(0);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/file", "old"));
    ASSERT_EQ(Prepare(resource,
                      SAVE_DATA_PREPARE_MODE_DESTRUCT_OFF | SAVE_DATA_PREPARE_MODE_ENABLE_CANCEL),
              PROSPERO_OK);
    ASSERT_TRUE(Write("/savedata0/file", "new"));
    ASSERT_TRUE(Write("/savedata0/added", "new"));
    ASSERT_EQ(sceSaveDataCancel(resource), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "file"), "old");
    EXPECT_LT(Libraries::Kernel::sceKernelOpen("/savedata0/added", OPEN_READ, 0), 0);
    // It's still mounted, with nothing to commit.
    EXPECT_TRUE(Write("/savedata0/file", "newer"));
    EXPECT_EQ(Commit(resource), PROSPERO_OK);
    EXPECT_EQ(Umount(), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "file"), "newer");
}

TEST_F(SaveDataTest, UnmountingAnUpdate) {
    const s32 resource = sceSaveDataCreateTransactionResource(0);
    const s32 other = sceSaveDataCreateTransactionResource(0);
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    EXPECT_EQ(Prepare(resource, 0, "/savedata1"), PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED);
    EXPECT_EQ(Prepare(resource, 8), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    EXPECT_EQ(Prepare(other), PROSPERO_SAVE_DATA_ERROR_BUSY);
    ASSERT_TRUE(Write("/savedata0/file", "new"));
    EXPECT_EQ(Umount(), PROSPERO_SAVE_DATA_ERROR_BUSY);
    EXPECT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC), PROSPERO_SAVE_DATA_ERROR_BUSY);
    EXPECT_EQ(Umount(3), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(Umount(4), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    // Another's commit isn't its own.
    EXPECT_EQ(Commit(other), PROSPERO_OK);
    EXPECT_EQ(Umount(), PROSPERO_SAVE_DATA_ERROR_BUSY);
    EXPECT_EQ(Commit(resource, 2), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_COMMIT), PROSPERO_OK);
    EXPECT_EQ(Search(), Names{"save"});
    EXPECT_EQ(ReadHost(saves / "save" / "file"), "new");
}

// Dead Cells unmounts its save with a backup and waits for the backup's end.
TEST_F(SaveDataTest, BackupEvents) {
    ProsperoSaveDataEvent event{};
    EXPECT_EQ(sceSaveDataGetEventResult(nullptr, nullptr), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(sceSaveDataGetEventResult(&event, &event), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    EXPECT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);

    const s32 resource = sceSaveDataCreateTransactionResource(0);
    ASSERT_EQ(Mount("SAVEDATA00", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    ASSERT_EQ(Commit(resource, SAVE_DATA_COMMIT_MODE_BACKUP_ASYNC), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    // One that fails has no backup.
    EXPECT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC), PROSPERO_SAVE_DATA_ERROR_BUSY);
    ASSERT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_COMMIT | SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC),
              PROSPERO_OK);
    for (const auto type :
         {ProsperoSaveDataEventType::CommitBackupEnd, ProsperoSaveDataEventType::UmountBackupEnd}) {
        std::memset(&event, 0x55, sizeof(event));
        ASSERT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_OK);
        EXPECT_EQ(event.type, type);
        EXPECT_EQ(event.error_code, PROSPERO_OK);
        EXPECT_EQ(event.user_id, user);
        EXPECT_LE(std::strlen(event.title_id.data), 9u);
        EXPECT_STREQ(event.dir_name.data, "SAVEDATA00");
    }
    EXPECT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);

    // Without a backup there's no event, and only the last 20 are kept.
    ASSERT_EQ(Mount("SAVEDATA00", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    ASSERT_EQ(Umount(), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
    for (int i = 0; i < 25; ++i) {
        ASSERT_EQ(Mount("SAVEDATA00", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
        ASSERT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC), PROSPERO_OK);
    }
    int count = 0;
    while (sceSaveDataGetEventResult(nullptr, &event) == PROSPERO_OK) {
        ++count;
    }
    EXPECT_EQ(count, 20);

    // The next game starts without them.
    ASSERT_EQ(Mount("SAVEDATA00", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    ASSERT_EQ(Umount(SAVE_DATA_UMOUNT_MODE_BACKUP_ASYNC), PROSPERO_OK);
    Reset();
    EXPECT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_SAVE_DATA_ERROR_NOT_INITIALIZED);
    ASSERT_EQ(sceSaveDataInitialize3(nullptr), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_SAVE_DATA_ERROR_NOT_FOUND);
}

TEST_F(SaveDataTest, Params) {
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    const auto point = Point("/savedata0");
    const auto set = [&](u32 type, std::string_view text) {
        return sceSaveDataSetParam(&point, type, text.data(), text.size());
    };
    using namespace std::string_view_literals;
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_TITLE, "A longer title\0"sv), PROSPERO_OK);
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_TITLE, "Title\0garbage"sv), PROSPERO_OK);
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_SUB_TITLE, "Sub\0"sv), PROSPERO_OK);
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_DETAIL, std::string(1023, 'd') + '\0'), PROSPERO_OK);
    const u32 user_param = 42;
    EXPECT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_USER_PARAM, &user_param, 4),
              PROSPERO_OK);
    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_TITLE, std::string(128, 't')), BAD);
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_DETAIL, std::string(2000, 'd')), BAD);
    EXPECT_EQ(set(SAVE_DATA_PARAM_TYPE_TITLE, ""), BAD);
    EXPECT_EQ(set(5, "x\0"sv), BAD);
    EXPECT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_USER_PARAM, &user_param, 3), BAD);
    EXPECT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_TITLE, nullptr, 3), BAD);
    ProsperoSaveDataParam param{};
    EXPECT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_ALL, &param, sizeof(param) - 1),
              BAD);
    std::memset(param.sub_title, 's', sizeof(param.sub_title));
    EXPECT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_ALL, &param, sizeof(param)), BAD);
    const auto none = Point("/savedata1");
    EXPECT_EQ(sceSaveDataSetParam(&none, SAVE_DATA_PARAM_TYPE_TITLE, "x", 2),
              PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED);

    ASSERT_EQ(Search(), Names{"save"});
    EXPECT_STREQ(params[0].title, "Title");
    EXPECT_STREQ(params[0].sub_title, "Sub");
    EXPECT_EQ(std::string(params[0].detail), std::string(1023, 'd'));
    EXPECT_EQ(params[0].user_param, 42u);
    EXPECT_GT(params[0].mtime, 0);
}

TEST_F(SaveDataTest, Icon) {
    ASSERT_EQ(Mount("save", SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
    const auto point = Point("/savedata0");
    std::string data(SAVE_DATA_ICON_MAX_SIZE + 1, 'i');
    ProsperoSaveDataIcon icon{data.data(), data.size(), 5, {}};
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), PROSPERO_OK);
    EXPECT_EQ(ReadHost(saves / "save" / "sce_sys" / "icon0.png"), "iiiii");
    icon.data_size = SAVE_DATA_ICON_MAX_SIZE;
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), PROSPERO_OK);
    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    icon.data_size++;
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), BAD);
    icon.data_size = 0;
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), BAD);
    icon = {data.data(), 4, 5, {}};
    EXPECT_EQ(sceSaveDataSaveIcon(&point, &icon), BAD);
    const auto none = Point("/savedata1");
    icon.buf_size = 5;
    EXPECT_EQ(sceSaveDataSaveIcon(&none, &icon), PROSPERO_SAVE_DATA_ERROR_NOT_MOUNTED);
}

TEST_F(SaveDataTest, Search) {
    const auto make = [&](std::string_view name, u64 blocks, u32 user_param, size_t file_blocks) {
        ASSERT_EQ(Mount(name, SAVE_DATA_MOUNT_MODE_CREATE, blocks), PROSPERO_OK);
        const auto point = Point("/savedata0");
        ASSERT_EQ(sceSaveDataSetParam(&point, SAVE_DATA_PARAM_TYPE_USER_PARAM, &user_param, 4),
                  PROSPERO_OK);
        ASSERT_TRUE(Write("/savedata0/file", std::string(file_blocks * SAVE_DATA_BLOCK_SIZE, 'x')));
        ASSERT_EQ(Umount(), PROSPERO_OK);
    };
    // Two blocks are sce_sys's files.
    make("SAVE00", 200, 3, 180);
    make("save01", 100, 1, 1);
    make("other", 150, 2, 0);
    const auto age = [&](const char* name, int hours) {
        for (const auto& entry : fs::recursive_directory_iterator(saves / name)) {
            if (entry.is_regular_file()) {
                fs::last_write_time(entry.path(),
                                    fs::file_time_type::clock::now() - std::chrono::hours(hours));
            }
        }
    };
    age("SAVE00", 2);
    age("save01", 3);
    // Neither of these is one.
    fs::create_directories(saves / "notasave");
    std::ofstream(saves / "file") << "x";

    EXPECT_EQ(Search(), (Names{"SAVE00", "other", "save01"}));
    EXPECT_EQ(found.hit_num, 3u);
    EXPECT_EQ(infos[0].blocks, 200u);
    EXPECT_EQ(infos[0].free_blocks, 18u);
    EXPECT_EQ(infos[2].free_blocks, 97u);
    cond.order = ProsperoSaveDataSortOrder::Descent;
    EXPECT_EQ(Search(), (Names{"save01", "other", "SAVE00"}));
    cond.order = ProsperoSaveDataSortOrder::Ascent;
    const auto by = [&](ProsperoSaveDataSortKey key) {
        cond.key = key;
        return Search();
    };
    EXPECT_EQ(by(ProsperoSaveDataSortKey::UserParam), (Names{"save01", "other", "SAVE00"}));
    EXPECT_EQ(by(ProsperoSaveDataSortKey::Blocks), (Names{"save01", "other", "SAVE00"}));
    EXPECT_EQ(by(ProsperoSaveDataSortKey::Mtime), (Names{"save01", "SAVE00", "other"}));
    EXPECT_EQ(by(ProsperoSaveDataSortKey::FreeBlocks), (Names{"SAVE00", "save01", "other"}));
    // As many as there's room for, of all there are.
    cond.key = ProsperoSaveDataSortKey::DirName;
    names_num = 2;
    EXPECT_EQ(Search(), (Names{"SAVE00", "other"}));
    EXPECT_EQ(found.hit_num, 3u);
    EXPECT_STREQ(names[2].data, "");
    names_num = 8;

    EXPECT_EQ(Search("save%"), (Names{"SAVE00", "save01"}));
    EXPECT_EQ(Search("SAVE0_"), (Names{"SAVE00", "save01"}));
    EXPECT_EQ(Search("%01"), Names{"save01"});
    EXPECT_EQ(Search("save00%"), Names{"SAVE00"});
    EXPECT_EQ(Search("%e%"), (Names{"SAVE00", "other", "save01"}));
    EXPECT_EQ(Search("save0"), Names{});
    EXPECT_EQ(Search("_"), Names{});

    // Another title's.
    ProsperoSaveDataTitleId title{};
    std::memcpy(title.data, "PPSA02929", 9);
    cond.title_id = &title;
    EXPECT_EQ(Search(), Names{});
    fs::create_directories(SaveUserDir("PPSA02929", user) / "theirs" / "sce_sys");
    EXPECT_EQ(Search(), Names{"theirs"});
    title.data[0] = '.';
    EXPECT_EQ(Search(), Names{"error"});
    cond.title_id = nullptr;

    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    names_num = 0;
    EXPECT_EQ(Search(), Names{"error"});
    names_num = 1025;
    EXPECT_EQ(Search(), Names{"error"});
    names_num = 8;
    cond.key = static_cast<ProsperoSaveDataSortKey>(6);
    EXPECT_EQ(Search(), Names{"error"});
    cond.key = ProsperoSaveDataSortKey::DirName;
    cond.order = static_cast<ProsperoSaveDataSortOrder>(2);
    EXPECT_EQ(Search(), Names{"error"});
    cond.order = ProsperoSaveDataSortOrder::Ascent;
    found.dir_names = nullptr;
    EXPECT_EQ(sceSaveDataDirNameSearch(&cond, &found), BAD);
    EXPECT_EQ(sceSaveDataDirNameSearch(nullptr, &found), BAD);
    EXPECT_EQ(sceSaveDataDirNameSearch(&cond, nullptr), BAD);
}

TEST_F(SaveDataTest, Deleting) {
    ProsperoSaveDataDelete del{};
    const auto remove = [&](std::string_view name) {
        const auto dir_name = DirName(name);
        del.dir_name = &dir_name;
        const s32 error = sceSaveDataDelete(&del);
        del.dir_name = nullptr;
        return error;
    };
    constexpr s32 BAD = PROSPERO_SAVE_DATA_ERROR_PARAMETER;
    for (const char* name : {"one", "two"}) {
        ASSERT_EQ(Mount(name, SAVE_DATA_MOUNT_MODE_CREATE), PROSPERO_OK);
        ASSERT_EQ(Umount(), PROSPERO_OK);
    }
    EXPECT_EQ(sceSaveDataDelete(nullptr), BAD);
    del.user_id = user + 1;
    EXPECT_EQ(remove("one"), PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER);
    del.user_id = user;
    EXPECT_EQ(sceSaveDataDelete(&del), BAD) << "no name";
    for (const char* name : {"", "..", "a/b", "o_e", "sce_sdmemory", "sce_prepare_one"}) {
        EXPECT_EQ(remove(name), BAD) << name;
    }
    const ProsperoSaveDataTitleId title_id{};
    del.title_id = &title_id;
    EXPECT_EQ(remove("one"), BAD);
    del.title_id = nullptr;
    del.unused = 1;
    EXPECT_EQ(remove("one"), BAD);
    del.unused = 0;
    del.reserved[31] = 1;
    EXPECT_EQ(remove("one"), BAD);
    del.reserved[31] = 0;
    EXPECT_EQ(Search(), (Names{"one", "two"}));

    // Not while it's mounted.
    ASSERT_EQ(Mount("one", SAVE_DATA_MOUNT_MODE_RDONLY), PROSPERO_OK);
    EXPECT_EQ(remove("one"), PROSPERO_SAVE_DATA_ERROR_BUSY);
    ASSERT_EQ(Umount(), PROSPERO_OK);
    EXPECT_EQ(remove("one"), PROSPERO_OK);
    EXPECT_EQ(Search(), Names{"two"});
    EXPECT_EQ(remove("one"), PROSPERO_OK) << "it's as deleted";

    // One whose update wasn't committed doesn't come back.
    const s32 resource = sceSaveDataCreateTransactionResource(0);
    ASSERT_EQ(Mount("two", SAVE_DATA_MOUNT_MODE_CREATE2), PROSPERO_OK);
    ASSERT_EQ(Prepare(resource), PROSPERO_OK);
    Reset();
    ASSERT_EQ(sceSaveDataInitialize3(nullptr), PROSPERO_OK);
    ASSERT_TRUE(fs::exists(saves / "sce_prepare_two"));
    EXPECT_EQ(remove("two"), PROSPERO_OK);
    EXPECT_EQ(Search(), Names{});
    EXPECT_TRUE(fs::is_empty(saves));
}

// By the NIDs Dreaming Sarah asks for them by, from the module it names.
// As Unity keeps its settings: it reads them, and sets the memory up when it isn't ready.
TEST_F(SaveDataTest, Memory) {
    std::array<char, 16> text{};
    ProsperoSaveDataMemoryData data{text.data(), text.size(), 0, {}};
    ProsperoSaveDataMemoryGet2 get{};
    get.user_id = user;
    get.data = &data;
    EXPECT_EQ(sceSaveDataGetSaveDataMemory2(&get), PROSPERO_SAVE_DATA_ERROR_MEMORY_NOT_READY);
    EXPECT_EQ(sceSaveDataGetSaveDataMemory2(nullptr), PROSPERO_SAVE_DATA_ERROR_PARAMETER);

    ProsperoSaveDataParam param{};
    std::strcpy(param.title, "Settings");
    ProsperoSaveDataMemorySetup2 setup{};
    setup.user_id = user;
    setup.memory_size = 0x10000;
    setup.init_param = &param;
    ProsperoSaveDataMemorySetupResult result{};
    result.existed_memory_size = 5;
    ASSERT_EQ(sceSaveDataSetupSaveDataMemory2(&setup, &result), PROSPERO_OK);
    EXPECT_EQ(result.existed_memory_size, 0u);
    text.fill('x');
    ASSERT_EQ(sceSaveDataGetSaveDataMemory2(&get), PROSPERO_OK);
    EXPECT_EQ(text[0], 0) << "a new one is clear";

    // Two parts at once.
    char volume[] = "volume=7";
    char last[] = "end";
    std::array<ProsperoSaveDataMemoryData, 2> parts{};
    parts[0] = {volume, sizeof(volume), 4, {}};
    parts[1] = {last, sizeof(last), 0x10000 - sizeof(last), {}};
    ProsperoSaveDataMemorySet2 set{};
    set.user_id = user;
    set.data = parts.data();
    set.data_num = 2;
    ASSERT_EQ(sceSaveDataSetSaveDataMemory2(&set), PROSPERO_OK);
    parts[1].offset++;
    volume[7] = '9';
    EXPECT_EQ(sceSaveDataSetSaveDataMemory2(&set), PROSPERO_SAVE_DATA_ERROR_PARAMETER)
        << "past the end, and nothing of it is written";
    const ProsperoSaveDataMemorySync sync{user, 0, 0, {}};
    ASSERT_EQ(sceSaveDataSyncSaveDataMemory(&sync), PROSPERO_OK);
    ProsperoSaveDataEvent event{};
    ASSERT_EQ(sceSaveDataGetEventResult(nullptr, &event), PROSPERO_OK);
    EXPECT_EQ(event.type, ProsperoSaveDataEventType::MemorySyncEnd);
    EXPECT_STREQ(event.dir_name.data, "sce_sdmemory");

    // The next run has it.
    Reset();
    ASSERT_EQ(sceSaveDataInitialize3(nullptr), PROSPERO_OK);
    EXPECT_EQ(sceSaveDataGetSaveDataMemory2(&get), PROSPERO_SAVE_DATA_ERROR_MEMORY_NOT_READY);
    ASSERT_EQ(sceSaveDataSetupSaveDataMemory2(&setup, &result), PROSPERO_OK);
    EXPECT_EQ(result.existed_memory_size, 0x10000u);
    ProsperoSaveDataParam read_param{};
    std::array<char, 64> icon_data{};
    ProsperoSaveDataIcon icon{icon_data.data(), icon_data.size(), 0, {}};
    data.offset = 4;
    get.param = &read_param;
    get.icon = &icon;
    ASSERT_EQ(sceSaveDataGetSaveDataMemory2(&get), PROSPERO_OK);
    EXPECT_STREQ(text.data(), "volume=7");
    EXPECT_STREQ(read_param.title, "Settings");
    EXPECT_EQ(std::string_view(icon_data.data(), icon.data_size), "the game's icon");

    // The slots are apart, a search doesn't find them, and there are four.
    get.slot_id = 1;
    EXPECT_EQ(sceSaveDataGetSaveDataMemory2(&get), PROSPERO_SAVE_DATA_ERROR_MEMORY_NOT_READY);
    EXPECT_EQ(Search(), Names{});
    setup.slot_id = SAVE_DATA_MEMORY_SLOTS;
    EXPECT_EQ(sceSaveDataSetupSaveDataMemory2(&setup, nullptr), PROSPERO_SAVE_DATA_ERROR_PARAMETER);
    setup.slot_id = 1;
    setup.user_id = user + 1;
    EXPECT_EQ(sceSaveDataSetupSaveDataMemory2(&setup, nullptr),
              PROSPERO_SAVE_DATA_ERROR_INVALID_LOGIN_USER);
}

TEST_F(SaveDataTest, Exports) {
    Libraries::HleModuleRegistry registry;
    Libraries::InitHLELibs(registry);
    const auto* module = registry.FindModule("libSceSaveData.native.prx");
    ASSERT_NE(module, nullptr);
    EXPECT_EQ(registry.FindModule("libSceSaveData.native"), module);
    EXPECT_EQ(registry.FindModule("libSceSaveData.sprx"), nullptr);
    ASSERT_EQ(module->libraries.size(), 1u);
    const auto& lib = module->libraries.front();
    EXPECT_EQ(lib.name, "libSceSaveData_native");
    EXPECT_EQ(lib.module, "libSceSaveData_native");
    const auto find = [&](std::string_view nid) -> u64 {
        const auto it = std::ranges::find_if(
            lib.exports, [&](const auto& entry) { return std::string_view{entry.nid} == nid; });
        return it != lib.exports.end() ? it->address : 0;
    };
    EXPECT_EQ(find("TywrFKCoLGY"), HleFunctionAddress<&sceSaveDataInitialize3>());
    EXPECT_EQ(find("gjRZNnw0JPE"), HleFunctionAddress<&sceSaveDataCreateTransactionResource>());
    EXPECT_EQ(find("dyIhnXq-0SM"), HleFunctionAddress<&sceSaveDataDirNameSearch>());
    EXPECT_EQ(find("ZP4e7rlzOUk"), HleFunctionAddress<&sceSaveDataMount3>());
    EXPECT_EQ(find("uW4vfTwMQVo"), HleFunctionAddress<&sceSaveDataUmount2>());
    EXPECT_EQ(find("sDCBrmc61XU"), HleFunctionAddress<&sceSaveDataPrepare>());
    EXPECT_EQ(find("85zul--eGXs"), HleFunctionAddress<&sceSaveDataSetParam>());
    EXPECT_EQ(find("c88Yy54Mx0w"), HleFunctionAddress<&sceSaveDataSaveIcon>());
    EXPECT_EQ(find("S1GkePI17zQ"), HleFunctionAddress<&sceSaveDataDelete>());
    EXPECT_EQ(find("j8xKtiFj0SY"), HleFunctionAddress<&sceSaveDataGetEventResult>());
    EXPECT_EQ(find("ie7qhZ4X0Cc"), HleFunctionAddress<&sceSaveDataCommit>());
}
