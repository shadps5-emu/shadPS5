// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <fmt/format.h>
#include <zarchive/zarchivereader.h>
#include <zarchive/zarchivewriter.h>

#include "common/elf_info.h"
#include "common/arch.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/file_sys/backends/host_fs.h"
#include "core/file_sys/backends/zarchive_fs.h"
#include "core/file_sys/fs.h"
#include "core/file_sys/ifile.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libs.h"
#include "core/linker.h"
#include "core/loader/symbols_resolver.h"
#include "core/memory.h"
#include "core/module.h"
#include "elf_builder.h"
#include "emulator.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "vulkan_window.h"

namespace fs = std::filesystem;
using namespace Core::FileSys;
using Common::FS::FileAccessMode;
using Common::FS::SeekOrigin;

namespace {

// Bytes that differ at every offset, so a read from the wrong place shows.
std::vector<u8> Pattern(std::size_t size, u8 seed) {
    std::vector<u8> data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<u8>((i * 31 + seed + (i >> 8)) & 0xFF);
    }
    return data;
}

std::string Text(const std::vector<u8>& data) {
    return {data.begin(), data.end()};
}

// The game every test uses. The level file is larger than ZArchive's 64 KiB blocks so reads
// cross block boundaries.
const std::string PARAM_JSON = R"({"titleId": "PPSA99901", "contentVersion": "01.000.000",)"
                               R"( "localizedParameters": {"defaultLanguage": "en-US",)"
                               R"( "en-US": {"titleName": "Test Game"}}})";
const std::vector<u8> EBOOT = TestElf::MakeElf();
const std::vector<u8> LEVEL = Pattern(300'000, 2);
const std::map<std::string, std::vector<u8>> FILES = {
    {"sce_sys/param.json", {PARAM_JSON.begin(), PARAM_JSON.end()}},
    {"eboot.bin", EBOOT},
    {"Data/Levels/Level1.bin", LEVEL},
    {"Data/Empty.txt", {}},
};

void WriteFile(const fs::path& path, const std::vector<u8>& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out{path, std::ios::binary};
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
}

void MakeFolderGame(const fs::path& root) {
    for (const auto& [name, data] : FILES) {
        WriteFile(root / name, data);
    }
    fs::create_directories(root / "Data" / "EmptyDir");
}

// Packs the same files into a .zar with ZArchive's own writer.
void MakeZarGame(const fs::path& zar) {
    std::ofstream out{zar, std::ios::binary};
    ZArchiveWriter writer([](int32_t, void*) {},
                          [](const void* data, size_t length, void* ctx) {
                              static_cast<std::ofstream*>(ctx)->write(
                                  static_cast<const char*>(data),
                                  static_cast<std::streamsize>(length));
                          },
                          &out);
    writer.MakeDir("sce_sys", false);
    writer.MakeDir("Data/Levels", true);
    writer.MakeDir("Data/EmptyDir", true);
    for (const auto& [name, data] : FILES) {
        ASSERT_TRUE(writer.StartNewFile(name.c_str())) << name;
        if (!data.empty()) {
            writer.AppendData(data.data(), data.size());
        }
    }
    writer.Finalize();
}

// Gives each test a fresh folder with the game unpacked (game/) and packed (game.zar).
class FileSysTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        std::string name = std::string(info->test_suite_name()) + "_" + info->name();
        std::replace(name.begin(), name.end(), '/', '_');
        root = fs::temp_directory_path() / "shadps5_file_sys_tests" / name;
        fs::remove_all(root);
        fs::create_directories(root);
        folder = root / "game";
        zar = root / "game.zar";
        MakeFolderGame(folder);
        MakeZarGame(zar);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    fs::path root;
    fs::path folder;
    fs::path zar;
};

// The same tests for both backends.
enum class Kind { Folder, Zar };

class BackendTest : public FileSysTest, public ::testing::WithParamInterface<Kind> {
protected:
    void SetUp() override {
        FileSysTest::SetUp();
        if (GetParam() == Kind::Folder) {
            backend = std::make_unique<HostFsBackend>(folder, /*read_only=*/true);
        } else {
            auto z = std::make_unique<ZArchiveBackend>(zar);
            ASSERT_TRUE(z->IsOpen());
            backend = std::move(z);
        }
    }

    std::vector<u8> ReadAll(IFile& file) {
        std::vector<u8> data(file.Size());
        const s64 got = file.Read(data.data(), data.size());
        EXPECT_EQ(got, static_cast<s64>(data.size()));
        return data;
    }

    std::unique_ptr<IBackend> backend;
};

std::string KindName(const ::testing::TestParamInfo<Kind>& info) {
    return info.param == Kind::Folder ? "Folder" : "Zar";
}

// Mount points on their own, not the shared instance Run uses.
class MountTest : public BackendTest {
protected:
    void SetUp() override {
        BackendTest::SetUp();
        mnt.Mount(GetParam() == Kind::Folder ? folder : zar, "/app0", true);
    }

    MntPoints mnt;
};

} // namespace

// --- Backends: folder and .zar behave the same --------------------------------

TEST_P(BackendTest, ExistsAndIsDirectory) {
    EXPECT_TRUE(backend->Exists("eboot.bin"));
    EXPECT_FALSE(backend->IsDirectory("eboot.bin"));
    EXPECT_TRUE(backend->Exists("Data/Levels"));
    EXPECT_TRUE(backend->IsDirectory("Data/Levels"));
    EXPECT_TRUE(backend->IsDirectory("Data/EmptyDir"));
    EXPECT_TRUE(backend->IsDirectory(""));
    EXPECT_FALSE(backend->Exists("missing.bin"));
    EXPECT_FALSE(backend->Exists("Data/missing/x"));
    EXPECT_FALSE(backend->IsDirectory("missing"));
}

TEST_P(BackendTest, ReadFile) {
    for (const auto& [name, data] : FILES) {
        const auto got = backend->ReadFile(name);
        ASSERT_TRUE(got.has_value()) << name;
        EXPECT_EQ(*got, data) << name;
    }
    EXPECT_FALSE(backend->ReadFile("missing.bin").has_value());
    EXPECT_FALSE(backend->ReadFile("Data").has_value());
}

TEST_P(BackendTest, OpenAndReadAll) {
    auto file = backend->Open("Data/Levels/Level1.bin", FileAccessMode::Read);
    ASSERT_NE(file, nullptr);
    EXPECT_TRUE(file->IsOpen());
    EXPECT_TRUE(file->IsReadOnly());
    EXPECT_EQ(file->Size(), LEVEL.size());
    EXPECT_EQ(ReadAll(*file), LEVEL);
    EXPECT_EQ(file->Tell(), LEVEL.size());
}

TEST_P(BackendTest, PartialReadsAndSeeks) {
    auto file = backend->Open("Data/Levels/Level1.bin", FileAccessMode::Read);
    ASSERT_NE(file, nullptr);

    // Across the 64 KiB block boundary of the archive.
    std::vector<u8> buf(5000);
    ASSERT_TRUE(file->Seek(65536 - 2000, SeekOrigin::SetOrigin));
    ASSERT_EQ(file->Read(buf.data(), buf.size()), 5000);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), LEVEL.begin() + 65536 - 2000));
    EXPECT_EQ(file->Tell(), 65536u + 3000u);

    // Relative to the current position.
    ASSERT_TRUE(file->Seek(-1000, SeekOrigin::CurrentPosition));
    ASSERT_EQ(file->Read(buf.data(), 100), 100);
    EXPECT_TRUE(std::equal(buf.begin(), buf.begin() + 100, LEVEL.begin() + 65536 + 2000));

    // From the end: only what is left is read.
    ASSERT_TRUE(file->Seek(-10, SeekOrigin::End));
    EXPECT_EQ(file->Read(buf.data(), buf.size()), 10);
    EXPECT_TRUE(std::equal(buf.begin(), buf.begin() + 10, LEVEL.end() - 10));
    EXPECT_EQ(file->Read(buf.data(), buf.size()), 0);

    // Back to the start.
    ASSERT_TRUE(file->Seek(0, SeekOrigin::SetOrigin));
    ASSERT_EQ(file->Read(buf.data(), 16), 16);
    EXPECT_TRUE(std::equal(buf.begin(), buf.begin() + 16, LEVEL.begin()));
}

TEST_P(BackendTest, EmptyFile) {
    auto file = backend->Open("Data/Empty.txt", FileAccessMode::Read);
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->Size(), 0u);
    u8 b{};
    EXPECT_EQ(file->Read(&b, 1), 0);
    const auto data = backend->ReadFile("Data/Empty.txt");
    ASSERT_TRUE(data.has_value());
    EXPECT_TRUE(data->empty());
}

TEST_P(BackendTest, OpenFailures) {
    EXPECT_EQ(backend->Open("missing.bin", FileAccessMode::Read), nullptr);
    EXPECT_EQ(backend->Open("Data", FileAccessMode::Read), nullptr);
    // Games are read-only.
    EXPECT_EQ(backend->Open("eboot.bin", FileAccessMode::Write), nullptr);
    EXPECT_EQ(backend->Open("eboot.bin", FileAccessMode::ReadWrite), nullptr);
    EXPECT_TRUE(backend->IsReadOnly());
}

TEST_P(BackendTest, OpenDir) {
    auto dir = backend->OpenDir("Data");
    ASSERT_NE(dir, nullptr);
    std::map<std::string, DirEntry> seen;
    DirEntry entry;
    while (dir->Next(entry)) {
        seen[entry.name] = entry;
    }
    ASSERT_EQ(seen.size(), 3u);
    EXPECT_TRUE(seen.at("Levels").is_directory);
    EXPECT_TRUE(seen.at("EmptyDir").is_directory);
    EXPECT_FALSE(seen.at("Empty.txt").is_directory);
    EXPECT_EQ(seen.at("Empty.txt").size, 0u);

    // Rewind lists them again.
    dir->Rewind();
    int again = 0;
    while (dir->Next(entry)) {
        ++again;
    }
    EXPECT_EQ(again, 3);

    auto levels = backend->OpenDir("Data/Levels");
    ASSERT_NE(levels, nullptr);
    ASSERT_TRUE(levels->Next(entry));
    EXPECT_EQ(entry.name, "Level1.bin");
    EXPECT_EQ(entry.size, LEVEL.size());
    EXPECT_FALSE(levels->Next(entry));

    auto empty = backend->OpenDir("Data/EmptyDir");
    ASSERT_NE(empty, nullptr);
    EXPECT_FALSE(empty->Next(entry));

    EXPECT_EQ(backend->OpenDir("eboot.bin"), nullptr);
    EXPECT_EQ(backend->OpenDir("missing"), nullptr);
}

TEST_P(BackendTest, Stat) {
    FileStat st{};
    ASSERT_TRUE(backend->Stat("Data/Levels/Level1.bin", st));
    EXPECT_EQ(st.size, LEVEL.size());
    EXPECT_FALSE(st.is_directory);
    EXPECT_NE(st.inode, 0u);

    // The same file keeps its inode; another file gets a different one.
    FileStat again{};
    ASSERT_TRUE(backend->Stat("Data/Levels/Level1.bin", again));
    EXPECT_EQ(again.inode, st.inode);
    FileStat other{};
    ASSERT_TRUE(backend->Stat("eboot.bin", other));
    EXPECT_NE(other.inode, st.inode);

    FileStat dir{};
    ASSERT_TRUE(backend->Stat("Data", dir));
    EXPECT_TRUE(dir.is_directory);

    FileStat missing{};
    EXPECT_FALSE(backend->Stat("missing.bin", missing));
}

TEST_P(BackendTest, WrongLetterCase) {
    // Games often use a different case than the files on disk. ZArchive ignores case, and the
    // folder backend searches for it where the host file system is case-sensitive.
    if (GetParam() == Kind::Folder && !NeedsCaseInsensitiveSearch) {
        GTEST_SKIP() << "Windows file systems ignore case themselves";
    }
    EXPECT_TRUE(backend->Exists("data/LEVELS/level1.BIN"));
    const auto data = backend->ReadFile("DATA/levels/LEVEL1.bin");
    if (GetParam() == Kind::Zar) {
        ASSERT_TRUE(data.has_value());
        EXPECT_EQ(*data, LEVEL);
    }
    auto file = backend->Open("data/levels/level1.bin", FileAccessMode::Read);
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->Size(), LEVEL.size());
}

INSTANTIATE_TEST_SUITE_P(Backends, BackendTest, ::testing::Values(Kind::Folder, Kind::Zar),
                         KindName);

// --- Mount points --------------------------------------------------------------

TEST_P(MountTest, ReadThroughApp0) {
    EXPECT_TRUE(mnt.Exists("/app0/eboot.bin"));
    EXPECT_TRUE(mnt.IsDirectory("/app0/Data"));
    EXPECT_TRUE(mnt.IsDirectory("/app0"));
    EXPECT_FALSE(mnt.Exists("/app0/missing.bin"));

    const auto param = mnt.ReadFile("/app0/sce_sys/param.json");
    ASSERT_TRUE(param.has_value());
    EXPECT_EQ(Text(*param), PARAM_JSON);

    auto file = mnt.Open("/app0/Data/Levels/Level1.bin");
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->Size(), LEVEL.size());

    FileStat st{};
    ASSERT_TRUE(mnt.Stat("/app0/eboot.bin", st));
    EXPECT_EQ(st.size, EBOOT.size());
}

TEST_P(MountTest, GuestPathsAreCleanedUp) {
    // Double slashes and dot-dot inside the mount still work.
    EXPECT_TRUE(mnt.Exists("/app0//eboot.bin"));
    EXPECT_TRUE(mnt.Exists("/app0/Data/../eboot.bin"));
    EXPECT_TRUE(mnt.Exists("/app0/./Data/Levels/../Levels/Level1.bin"));
    EXPECT_EQ(mnt.ReadFile("/app0/Data/Levels/../../eboot.bin"), EBOOT);

    EXPECT_EQ(MntPoints::SanitizeGuestPath("/app0//Data/./x/../y"), "/app0/Data/y");
    EXPECT_FALSE(MntPoints::SanitizeGuestPath("").has_value());
    EXPECT_FALSE(MntPoints::SanitizeGuestPath(std::string(1024, 'a')).has_value());
}

TEST_P(MountTest, CannotEscapeTheMount) {
    // A file next to the game, outside it.
    WriteFile(root / "secret.txt", {'x'});
    EXPECT_FALSE(mnt.Exists("/app0/../secret.txt"));
    EXPECT_FALSE(mnt.Exists("/app0/../../secret.txt"));
    EXPECT_EQ(mnt.Open("/app0/../secret.txt"), nullptr);
    EXPECT_FALSE(mnt.ReadFile("/app0/../game/../secret.txt").has_value());
    EXPECT_EQ(mnt.GetHostPath("/app0/../secret.txt"), fs::path{});
}

TEST_P(MountTest, ReadOnly) {
    EXPECT_EQ(mnt.Open("/app0/eboot.bin", /*writable=*/true), nullptr);
    EXPECT_EQ(mnt.Open("/app0/new.bin", FileAccessMode::Create), nullptr);
    bool read_only = false;
    mnt.GetHostPath("/app0/eboot.bin", &read_only);
    EXPECT_TRUE(read_only);
}

TEST_P(MountTest, UnmountedPaths) {
    EXPECT_FALSE(mnt.Exists("/data/x"));
    EXPECT_EQ(mnt.Open("/data/x"), nullptr);
    EXPECT_EQ(mnt.GetHostPath("/data/x"), fs::path{});
    // "/app00" is not inside "/app0".
    EXPECT_FALSE(mnt.Exists("/app00/eboot.bin"));
    EXPECT_EQ(mnt.Open("/"), nullptr);
}

TEST_P(MountTest, OpenDir) {
    auto dir = mnt.OpenDir("/app0/Data");
    ASSERT_NE(dir, nullptr);
    std::set<std::string> names;
    DirEntry entry;
    while (dir->Next(entry)) {
        names.insert(entry.name);
    }
    EXPECT_EQ(names, (std::set<std::string>{"Empty.txt", "EmptyDir", "Levels"}));
    EXPECT_EQ(mnt.OpenDir("/app0/eboot.bin"), nullptr);
    EXPECT_EQ(mnt.OpenDir("/app0/missing"), nullptr);
}

TEST_P(MountTest, RootListsTheMounts) {
    mnt.Mount(folder, "/hostapp", true);
    auto dir = mnt.OpenDir("/");
    ASSERT_NE(dir, nullptr);
    std::set<std::string> names;
    DirEntry entry;
    while (dir->Next(entry)) {
        EXPECT_TRUE(entry.is_directory);
        names.insert(entry.name);
    }
    EXPECT_EQ(names, (std::set<std::string>{"app0", "hostapp"}));
    EXPECT_TRUE(mnt.Exists("/"));
    EXPECT_TRUE(mnt.IsDirectory("/"));
}

TEST_P(MountTest, IterateDirectory) {
    std::map<std::string, bool> seen; // name -> is_file
    mnt.IterateDirectory("/app0/Data", [&](const fs::path& path, bool is_file) {
        seen[Common::FS::PathToUTF8String(path.filename())] = is_file;
    });
    // "." and ".." come first, as getdents shows them.
    EXPECT_EQ(seen.size(), 5u);
    EXPECT_TRUE(seen.contains("."));
    EXPECT_TRUE(seen.contains(".."));
    EXPECT_TRUE(seen.at("Empty.txt"));
    EXPECT_FALSE(seen.at("Levels"));
    EXPECT_FALSE(seen.at("EmptyDir"));
}

TEST_P(MountTest, HostPath) {
    const auto host = mnt.GetHostPath("/app0/Data/Levels/Level1.bin");
    if (GetParam() == Kind::Folder) {
        EXPECT_EQ(host, folder / "Data" / "Levels" / "Level1.bin");
        EXPECT_TRUE(fs::exists(host));
    } else {
        // Files inside an archive have no host path of their own.
        EXPECT_EQ(host, zar / "Data" / "Levels" / "Level1.bin");
        EXPECT_FALSE(fs::exists(host));
    }
    EXPECT_EQ(mnt.GetHostPath("/app0"), GetParam() == Kind::Folder ? folder : zar);
}

TEST_P(MountTest, HostPathFindsWrongLetterCase) {
    if (GetParam() == Kind::Zar || !NeedsCaseInsensitiveSearch) {
        GTEST_SKIP() << "only for folders where the case search is built in";
    }
    const auto host = mnt.GetHostPath("/app0/data/levels/LEVEL1.BIN");
    const auto expected = folder / "Data" / "Levels" / "Level1.bin";
    std::error_code ec;
    EXPECT_TRUE(fs::equivalent(host, expected, ec)) << host;
    // macOS file systems usually ignore case, like Windows: the path is found as given and
    // returned unchanged, as in shadPS4. Only a case-sensitive one needs the spelling fixed.
    if (!fs::exists(folder / "data")) {
        EXPECT_EQ(host, expected);
    }
}

TEST_P(MountTest, RemountAndUnmount) {
    // Mounting the same thing again is a no-op; a different game replaces it.
    mnt.Mount(GetParam() == Kind::Folder ? folder : zar, "/app0", true);
    EXPECT_TRUE(mnt.Exists("/app0/eboot.bin"));
    const auto other = root / "other";
    WriteFile(other / "other.bin", {'o'});
    mnt.Mount(other, "/app0", true);
    EXPECT_TRUE(mnt.Exists("/app0/other.bin"));
    EXPECT_FALSE(mnt.Exists("/app0/eboot.bin"));

    mnt.Unmount("/app0/");
    EXPECT_FALSE(mnt.Exists("/app0/other.bin"));
    mnt.Mount(folder, "/app0", true);
    mnt.UnmountAll();
    EXPECT_FALSE(mnt.Exists("/app0/eboot.bin"));
}

TEST_P(MountTest, LongestMountWins) {
    const auto saves = root / "saves";
    WriteFile(saves / "slot.dat", {'s'});
    mnt.Mount(saves, "/app0/saves", false);
    EXPECT_TRUE(mnt.Exists("/app0/saves/slot.dat"));
    EXPECT_TRUE(mnt.Exists("/app0/eboot.bin"));
    // The inner mount is writable even though /app0 isn't.
    bool read_only = true;
    mnt.GetHostPath("/app0/saves/slot.dat", &read_only);
    EXPECT_FALSE(read_only);
}

INSTANTIATE_TEST_SUITE_P(Mounts, MountTest, ::testing::Values(Kind::Folder, Kind::Zar), KindName);

// --- Helpers in ifile.h ----------------------------------------------------------

TEST_F(FileSysTest, IsZArchiveFile) {
    EXPECT_TRUE(IsZArchiveFile(zar));
    EXPECT_FALSE(IsZArchiveFile(folder));
    EXPECT_FALSE(IsZArchiveFile(root / "missing.zar"));
    WriteFile(root / "not_zar.bin", {'x'});
    EXPECT_FALSE(IsZArchiveFile(root / "not_zar.bin"));
    EXPECT_EQ(StripZArchiveExtension(zar), root / "game");
    EXPECT_EQ(StripZArchiveExtension(folder), folder);
}

TEST_F(FileSysTest, ResolveGameRoot) {
    EXPECT_EQ(ResolveGameRoot(folder), folder);
    EXPECT_EQ(ResolveGameRoot(zar), zar);
    fs::remove_all(folder);
    // Without the folder, "game" finds "game.zar".
    EXPECT_EQ(ResolveGameRoot(root / "game"), zar);
    EXPECT_FALSE(ResolveGameRoot(root / "missing").has_value());
}

TEST_F(FileSysTest, ReadGameFile) {
    EXPECT_EQ(Text(*ReadGameFile(folder, "sce_sys/param.json")), PARAM_JSON);
    EXPECT_EQ(Text(*ReadGameFile(zar, "sce_sys/param.json")), PARAM_JSON);
    EXPECT_EQ(*ReadGameFile(zar, "Data/Levels/Level1.bin"), LEVEL);
    EXPECT_FALSE(ReadGameFile(zar, "missing").has_value());
    EXPECT_FALSE(ReadGameFile(root / "missing", "eboot.bin").has_value());
}

TEST_F(FileSysTest, BrokenArchive) {
    WriteFile(root / "broken.zar", Pattern(5000, 9));
    EXPECT_TRUE(IsZArchiveFile(root / "broken.zar"));
    EXPECT_EQ(OpenGameBackend(root / "broken.zar"), nullptr);
    EXPECT_FALSE(ReadGameFile(root / "broken.zar", "eboot.bin").has_value());
    MntPoints mnt;
    EXPECT_EQ(mnt.CreateBackend(root / "broken.zar", true), nullptr);
}

// --- ZArchive reader fixes (shadexternals/ZArchive) ------------------------------

namespace {

using ZarFiles = std::vector<std::pair<std::string, std::vector<u8>>>;

std::vector<u8> PackZar(const ZarFiles& files) {
    std::vector<u8> bytes;
    ZArchiveWriter writer([](int32_t, void*) {},
                          [](const void* data, size_t length, void* ctx) {
                              const auto* p = static_cast<const u8*>(data);
                              auto* out = static_cast<std::vector<u8>*>(ctx);
                              out->insert(out->end(), p, p + length);
                          },
                          &bytes);
    for (const auto& [name, data] : files) {
        const auto slash = name.rfind('/');
        if (slash != std::string::npos) {
            writer.MakeDir(name.substr(0, slash).c_str(), true);
        }
        EXPECT_TRUE(writer.StartNewFile(name.c_str())) << name;
        if (!data.empty()) {
            writer.AppendData(data.data(), data.size());
        }
    }
    writer.Finalize();
    return bytes;
}

std::unique_ptr<ZArchiveReader> OpenZar(const std::vector<u8>& bytes) {
    auto stream = std::make_unique<std::istringstream>(std::string(bytes.begin(), bytes.end()),
                                                       std::ios::binary);
    return std::unique_ptr<ZArchiveReader>(ZArchiveReader::OpenFromStream(std::move(stream)));
}

// Touches everything a game could: every entry, every name, every file's bytes. A damaged
// archive may fail anywhere here, but must not read out of bounds (run this under ASan).
// There is no depth limit: the reader rejects trees that loop.
void WalkZar(ZArchiveReader& reader, const std::string& dir) {
    const ZArchiveNodeHandle node = reader.LookUp(dir, false, true);
    if (node == ZARCHIVE_INVALID_NODE) {
        return;
    }
    const u32 count = std::min<u32>(reader.GetDirEntryCount(node), 64);
    for (u32 i = 0; i < count; ++i) {
        ZArchiveReader::DirEntry entry{};
        if (!reader.GetDirEntry(node, i, entry)) {
            continue;
        }
        const std::string path =
            dir.empty() ? std::string(entry.name) : dir + "/" + std::string(entry.name);
        if (entry.isDirectory) {
            WalkZar(reader, path);
            continue;
        }
        const ZArchiveNodeHandle file = reader.LookUp(path, true, false);
        if (file == ZARCHIVE_INVALID_NODE) {
            continue;
        }
        const u64 size = std::min<u64>(reader.GetFileSize(file), 1 << 20);
        std::vector<u8> buffer(size);
        EXPECT_LE(reader.ReadFromFile(file, 0, size, buffer.data()), size);
    }
}

// Small enough to damage every byte, with a long name and a nested folder.
const ZarFiles SMALL_GAME = {
    {"sce_sys/param.json", {PARAM_JSON.begin(), PARAM_JSON.end()}},
    {"eboot.bin", Pattern(700, 3)},
    {"Data/" + std::string(150, 'n') + ".bin", Pattern(40, 4)},
};

} // namespace

TEST_F(FileSysTest, LongFileNames) {
    // Names over 127 bytes use a two-byte length; unpatched ZArchive read them as empty.
    const std::string dir = "Data/" + std::string(140, 'd');
    const std::string name = dir + "/" + std::string(200, 'f') + ".bin";
    const std::vector<u8> data = Pattern(5000, 5);
    WriteFile(root / "long.zar", PackZar({{name, data}, {"eboot.bin", EBOOT}}));

    ZArchiveBackend backend(root / "long.zar");
    ASSERT_TRUE(backend.IsOpen());
    EXPECT_TRUE(backend.IsDirectory(dir));
    ASSERT_TRUE(backend.ReadFile(name).has_value());
    EXPECT_EQ(*backend.ReadFile(name), data);

    auto listing = backend.OpenDir(dir);
    ASSERT_NE(listing, nullptr);
    DirEntry entry;
    ASSERT_TRUE(listing->Next(entry));
    EXPECT_EQ(entry.name, std::string(200, 'f') + ".bin");
    EXPECT_EQ(entry.size, data.size());
    EXPECT_FALSE(listing->Next(entry));

    MntPoints mnt;
    mnt.Mount(root / "long.zar", "/app0", true);
    const auto through_mount = mnt.ReadFile("/app0/" + name);
    ASSERT_TRUE(through_mount.has_value());
    EXPECT_EQ(*through_mount, data);
}

TEST_F(FileSysTest, LoopingTree) {
    // A folder that lists its parent's children, itself included. The archive is otherwise
    // valid, and a recursive walk over it would never end.
    auto bytes = PackZar(SMALL_GAME);
    const auto be32 = [&](std::size_t at) {
        return u32{bytes[at]} << 24 | u32{bytes[at + 1]} << 16 | u32{bytes[at + 2]} << 8 |
               u32{bytes[at + 3]};
    };
    const auto set_be32 = [&](std::size_t at, u32 value) {
        for (int i = 0; i < 4; ++i) {
            bytes[at + i] = static_cast<u8>(value >> (24 - 8 * i));
        }
    };
    // The footer is the last 144 bytes, big-endian; the file tree is its fourth section.
    // Tree entries are 16 bytes: name offset with the file flag in the top bit, then a
    // folder's first child and child count.
    const std::size_t footer = bytes.size() - 144;
    const std::size_t tree = (std::size_t{be32(footer + 48)} << 32) | be32(footer + 52);
    const u32 root_start = be32(tree + 4);
    const u32 root_count = be32(tree + 8);
    std::size_t folder = 0;
    for (u32 i = root_start; i < root_start + root_count; ++i) {
        if ((be32(tree + i * 16) & 0x80000000) == 0) {
            folder = tree + i * 16;
            break;
        }
    }
    ASSERT_NE(folder, 0u);
    set_be32(folder + 4, root_start);
    set_be32(folder + 8, root_count);

    EXPECT_EQ(OpenZar(bytes), nullptr);
}

TEST_F(FileSysTest, TruncatedArchives) {
    const auto bytes = PackZar(SMALL_GAME);
    ASSERT_NE(OpenZar(bytes), nullptr);
    for (std::size_t length = 0; length < bytes.size(); ++length) {
        const std::vector<u8> cut(bytes.begin(),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(length));
        // The footer is at the end, so every cut loses it.
        EXPECT_EQ(OpenZar(cut), nullptr) << "length " << length;
    }
}

TEST_F(FileSysTest, DamagedArchives) {
    const auto bytes = PackZar(SMALL_GAME);
    {
        auto reader = OpenZar(bytes);
        ASSERT_NE(reader, nullptr);
        WalkZar(*reader, "");
    }
    int opened = 0;
    for (std::size_t offset = 0; offset < bytes.size(); ++offset) {
        for (const u8 flip : {0x01, 0x80, 0xFF}) {
            auto damaged = bytes;
            damaged[offset] ^= flip;
            if (auto reader = OpenZar(damaged)) {
                ++opened;
                WalkZar(*reader, "");
            }
        }
    }
    // Damage to file contents is only caught by zstd, so some archives still open.
    EXPECT_GT(opened, 0);

    // The same through the backend: a damaged footer is rejected.
    auto damaged = bytes;
    damaged.back() ^= 0xFF;
    WriteFile(root / "damaged.zar", damaged);
    EXPECT_EQ(OpenGameBackend(root / "damaged.zar"), nullptr);
}

TEST_F(FileSysTest, ResolveGameFilePath) {
    // A folder game gives the real file; an archive extracts it into the cache folder.
    EXPECT_EQ(ResolveGameFilePath(folder, "eboot.bin"), folder / "eboot.bin");
    EXPECT_FALSE(ResolveGameFilePath(folder, "missing").has_value());

    const auto saved = Common::FS::GetUserPath(Common::FS::PathType::CacheDir);
    fs::create_directories(root / "cache");
    Common::FS::SetUserPath(Common::FS::PathType::CacheDir, root / "cache");
    const auto extracted = ResolveGameFilePath(zar, "sce_sys/param.json");
    Common::FS::SetUserPath(Common::FS::PathType::CacheDir, saved);
    ASSERT_TRUE(extracted.has_value());
    EXPECT_TRUE(extracted->string().starts_with((root / "cache").string()));
    std::ifstream in{*extracted, std::ios::binary};
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), PARAM_JSON);
}

TEST_F(FileSysTest, GameRootSize) {
    std::size_t total = 0;
    for (const auto& [name, data] : FILES) {
        total += data.size();
    }
    EXPECT_EQ(GetGameRootSize(folder), total);
    EXPECT_EQ(GetGameRootSize(zar), fs::file_size(zar));
    EXPECT_EQ(GetGameRootSize(root / "missing"), 0u);
}

TEST_F(FileSysTest, FindGameByIdFindsArchives) {
    const auto games = root / "games";
    fs::create_directories(games);
    fs::rename(zar, games / "PPSA99901.zar");
    const auto found = Common::FS::FindGameByID(games, "PPSA99901", 0);
    ASSERT_TRUE(found.has_value());
    // The archive itself; Run adds eboot.bin.
    EXPECT_EQ(*found, games / "PPSA99901.zar");
}

// --- Emulator::Run ---------------------------------------------------------------

namespace {

class RunTest : public FileSysTest {
protected:
    void SetUp() override {
        FileSysTest::SetUp();
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        fs::create_directories(root / "log");
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("run_test.txt");
    }

    void TearDown() override {
        emulator.reset();
        Common::Singleton<MntPoints>::Instance()->UnmountAll();
        Common::Log::Shutdown();
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
        FileSysTest::TearDown();
    }

    std::string GameLog() const {
        Common::Log::Flush();
        std::ifstream in{root / "log" / Common::FS::LOG_FILE};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    // A new emulator, which closes the last game's eboot: Windows can't change or delete a file
    // that is open.
    void NewEmulator() {
        emulator.emplace();
    }

    fs::path saved_log;
    std::optional<Core::Emulator> emulator{std::in_place};
};

} // namespace

TEST_F(RunTest, FolderGame) {
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_EQ(emulator->GetParam().GameId(), "PPSA99901");
    EXPECT_EQ(emulator->GetParam().title, "Test Game");
    auto* mnt = Common::Singleton<MntPoints>::Instance();
    EXPECT_TRUE(mnt->Exists("/app0/eboot.bin"));
    if constexpr (Core::CAN_RESERVE_GUEST_RANGES) {
        // The default split: 448 MiB of the 12736 MiB is flexible memory.
        auto* memory = Core::Memory::Instance();
        EXPECT_EQ(memory->GetTotalFlexibleSize(), 448_MB);
        EXPECT_EQ(memory->GetTotalDirectSize(), 12736_MB - 448_MB);
    }
}

TEST_F(RunTest, PackedGame) {
    ASSERT_TRUE(emulator->Load(zar, {}));
    EXPECT_EQ(emulator->GetParam().GameId(), "PPSA99901");
    EXPECT_EQ(Common::Singleton<MntPoints>::Instance()->ReadFile("/app0/Data/Levels/Level1.bin"),
              LEVEL);
    EXPECT_NE(GameLog().find("Game id: PPSA99901 Title: Test Game"), std::string::npos);
}

TEST_F(RunTest, EbootInsideArchive) {
    ASSERT_TRUE(emulator->Load(zar / "eboot.bin", {}));
    EXPECT_NE(GameLog().find("Eboot: eboot.bin"), std::string::npos);
}

TEST_F(RunTest, MissingEbootInsideArchive) {
    EXPECT_FALSE(emulator->Load(zar / "missing.bin", {}));
    EXPECT_NE(GameLog().find("/app0/missing.bin does not exist"), std::string::npos);
}

TEST_F(RunTest, BrokenArchive) {
    WriteFile(root / "broken.zar", Pattern(5000, 9));
    EXPECT_FALSE(emulator->Load(root / "broken.zar", {}));
}

TEST_F(RunTest, MemoryFromParamJson) {
    // 1 GiB of flexible memory and a 128 MiB CPU page table.
    const std::string json = R"({"titleId": "PPSA99901", "kernel": {"flexibleMemorySize":)"
                             R"( 1073741824, "cpuPageTableSize": 134217728}})";
    WriteFile(folder / "sce_sys" / "param.json", {json.begin(), json.end()});
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_NE(GameLog().find("Flexible memory: 1024 MiB, direct memory: 11648 MiB"),
              std::string::npos);
    if constexpr (Core::CAN_RESERVE_GUEST_RANGES) {
        auto* memory = Core::Memory::Instance();
        EXPECT_EQ(memory->GetTotalFlexibleSize(), 1024_MB);
        EXPECT_EQ(memory->GetTotalDirectSize(), 11648_MB);
    }
}

TEST_F(RunTest, TooMuchMemoryInParamJson) {
    const std::string json =
        R"({"titleId": "PPSA99901", "kernel": {"flexibleMemorySize": 13421772800}})";
    WriteFile(folder / "sce_sys" / "param.json", {json.begin(), json.end()});
    EXPECT_FALSE(emulator->Load(folder, {}));
    EXPECT_NE(GameLog().find("more flexible memory and page tables than a PS5 game has"),
              std::string::npos);
}

TEST_F(RunTest, EbootDetails) {
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_NE(GameLog().find("eboot SDK version: 0x2000009"), std::string::npos);
    EXPECT_NE(GameLog().find("PS4 SDK version: 0x8050001"), std::string::npos);

    const auto& info = Common::ElfInfo::Instance();
    ASSERT_TRUE(info.IsInitialized());
    EXPECT_EQ(info.GameSerial(), "PPSA99901");
    EXPECT_EQ(info.Title(), "Test Game");
    EXPECT_EQ(info.AppVer(), "01.000.000");
    EXPECT_EQ(info.CompiledSdkVer(), 0x02000009u);
    EXPECT_EQ(info.CompiledPs4SdkVer(), 0x08050001u);
    EXPECT_EQ(info.GetGameFolder(), folder);
}

TEST_F(RunTest, EbootWithoutProcParam) {
    TestElf::Options options;
    options.procparam = false;
    WriteFile(folder / "eboot.bin", TestElf::MakeElf(options));
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_EQ(Common::ElfInfo::Instance().CompiledSdkVer(), 0u);
}

TEST_F(RunTest, DecryptedSelfEboot) {
    WriteFile(folder / "eboot.bin", TestElf::MakeSelf());
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_EQ(Common::ElfInfo::Instance().CompiledSdkVer(), 0x02000009u);
}

TEST_F(RunTest, EbootsThatCantRun) {
    TestElf::Options ps4;
    ps4.abi_version = 0;
    TestElf::Options library;
    library.type = 0xFE18;
    const struct {
        std::vector<u8> eboot;
        std::string message;
    } cases[] = {
        {Pattern(1000, 1), "is not a PS5 executable"},
        {TestElf::MakeSelf({}, true, true), "is encrypted, shadPS5 needs a decrypted dump"},
        {TestElf::MakeSelf(ps4, false), "is a PS4 executable"},
        {TestElf::MakeElf(library), "is a library, not an executable"},
    };
    for (const auto& test : cases) {
        // A game that ran leaves nothing behind when the next one fails.
        WriteFile(folder / "eboot.bin", EBOOT);
        ASSERT_TRUE(emulator->Load(folder, {}));
        ASSERT_TRUE(Common::ElfInfo::Instance().IsInitialized());

        NewEmulator();
        WriteFile(folder / "eboot.bin", test.eboot);
        EXPECT_FALSE(emulator->Load(folder, {})) << test.message;
        EXPECT_NE(GameLog().find(test.message), std::string::npos) << test.message;
        EXPECT_FALSE(Common::ElfInfo::Instance().IsInitialized()) << test.message;
    }
}

TEST_F(RunTest, EbootIsLoaded) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    for (int run = 0; run < 2; ++run) {
        // The second run gives back the first one's eboot before loading it again.
        ASSERT_TRUE(emulator->Load(folder, {})) << run;
        const Core::Module* eboot = emulator->GetEboot();
        ASSERT_NE(eboot, nullptr);
        ASSERT_TRUE(eboot->IsValid());
        const VAddr base = eboot->GetBaseAddress();
        EXPECT_EQ(eboot->GetEntryAddress(), base + TestElf::ENTRY);
        EXPECT_EQ(*reinterpret_cast<const u8*>(base + 1), TestElf::CodeByte(1));
        EXPECT_EQ(eboot->GetProcParam(), base + 0x4000);
        EXPECT_EQ(*reinterpret_cast<const u32*>(base + 0x4000 + 0x14), 0x02000009u);
        EXPECT_NE(GameLog().find(fmt::format("Loaded /app0/eboot.bin at {:#x}", base)),
                  std::string::npos);
        EXPECT_NE(GameLog().find("It imports 0 symbols and exports 0"), std::string::npos);
        EXPECT_NE(GameLog().find("Initializing HLE libraries"), std::string::npos);
    }
}

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
namespace {
void PS5_SYSV_ABI VerifyEmulatorArguments(const Core::EntryParams* params) {
    std::_Exit(params && params->argc == 2 && std::string_view(params->argv[0]) == "eboot.bin" &&
                       std::string_view(params->argv[1]) == "argument"
                   ? 0
                   : 41);
}
} // namespace

TEST(EmulatorExecution, ExecutesLoadedEbootWithArguments) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    const auto game = fs::temp_directory_path() / "shadps5_emulator_execute_test";
    if (fs::exists(game)) {
        GTEST_SKIP() << "execution test directory already exists";
    }
    EXPECT_EXIT(
        ([&] {
            fs::create_directories(game);
            MakeFolderGame(game);
            fs::create_directories(game / "log");
            Common::FS::SetUserPath(Common::FS::PathType::LogDir, game / "log");
            Common::Log::Setup("run_test.txt");
            std::vector<u8> code(0x10, 0xCC);
            const std::vector<u8> entry = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
            code.insert(code.end(), entry.begin(), entry.end());
            const u64 callback = reinterpret_cast<u64>(&VerifyEmulatorArguments);
            std::memcpy(code.data() + 0x12, &callback, sizeof(callback));
            WriteFile(game / "eboot.bin", TestElf::MakeModule({{1, 5, 0, code}}));
            Core::Emulator emulator;
            if (!emulator.Run(game, {"eboot.bin", "argument"})) {
                std::_Exit(42);
            }
            std::_Exit(43);
        }()),
        ::testing::ExitedWithCode(0), "");
    std::error_code ec;
    fs::remove_all(game, ec);
}

TEST_F(RunTest, ModuleStartupFailureReleasesGame) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    WriteFile(folder / "eboot.bin", TestElf::MakeModuleNeeding({"libBad.prx"}));
    fs::create_directories(folder / "sce_module");
    TestElf::Options library;
    library.type = 0xFE18;
    WriteFile(folder / "sce_module" / "libBad.prx",
              TestElf::MakeModuleNeeding({}, library, {0xC3}, 0x4000));
    EXPECT_FALSE(emulator->Run(folder, {}));
    EXPECT_EQ(emulator->GetLinker(), nullptr);
    EXPECT_FALSE(Common::ElfInfo::Instance().IsInitialized());
    auto* memory = Core::Memory::Instance();
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
}
#endif

TEST_F(RunTest, EbootThatCantBeLoaded) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    ASSERT_TRUE(emulator->Load(folder, {}));
    auto eboot = EBOOT;
    TestElf::Put(eboot, 0x18, 0x100000, 8); // the entry point, far outside
    NewEmulator();
    WriteFile(folder / "eboot.bin", eboot);
    EXPECT_FALSE(emulator->Load(folder, {}));
    EXPECT_EQ(emulator->GetEboot(), nullptr);
    EXPECT_NE(GameLog().find("Can't load /app0/eboot.bin"), std::string::npos);
    EXPECT_EQ(Core::Memory::Instance()->GetAvailableFlexibleSize(),
              Core::Memory::Instance()->GetTotalFlexibleSize());
}

TEST_F(RunTest, NeededModules) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    TestElf::Options library;
    library.type = 0xFE18;
    const auto eboot = TestElf::MakeModuleNeeding({"libGame.prx", "libSceSystem.prx"});
    const auto game_lib = TestElf::MakeModuleNeeding({}, library);

    // From a folder and from an archive, with the name's letter case as the folder has it.
    WriteFile(folder / "eboot.bin", eboot);
    WriteFile(folder / "sce_module" / "LIBGAME.PRX", game_lib);
    WriteFile(root / "modules.zar",
              PackZar({{"eboot.bin", eboot}, {"sce_module/libGame.prx", game_lib}}));
    for (const auto& game : {folder, root / "modules.zar"}) {
        ASSERT_TRUE(emulator->Load(game, {})) << game;
        const Core::Linker* linker = emulator->GetLinker();
        ASSERT_NE(linker, nullptr);
        ASSERT_NE(linker->GetModule(1), nullptr) << game;
        EXPECT_EQ(linker->GetModule(1)->file, "/app0/sce_module/libGame.prx");
        EXPECT_EQ(linker->GetModule(2), nullptr);
        EXPECT_NE(GameLog().find("Loaded /app0/sce_module/libGame.prx at 0x"), std::string::npos);
        EXPECT_NE(GameLog().find("Left to HLE: libSceSystem.prx"), std::string::npos);
        NewEmulator();
    }
}

TEST_F(RunTest, TheGameIsLetGo) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    auto* memory = Core::Memory::Instance();
    WriteFile(folder / "eboot.bin", TestElf::MakeModuleNeeding({"libGame.prx"}));
    WriteFile(folder / "sce_module" / "libGame.prx", TestElf::MakeModuleNeeding({}));
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_EQ(emulator->GetLinker(), linker) << "the emulator's linker";
    ASSERT_NE(linker->GetModule(1), nullptr);

    // Running again starts from nothing.
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_NE(linker->GetModule(1), nullptr);
    EXPECT_EQ(linker->GetModule(2), nullptr) << "the first run's modules are gone";

    emulator.reset();
    EXPECT_EQ(linker->GetModule(0), nullptr);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
}

TEST_F(RunTest, NeededModuleThatCantBeLoaded) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    WriteFile(folder / "eboot.bin", TestElf::MakeModuleNeeding({"libGame.prx"}));
    WriteFile(folder / "sce_module" / "libGame.prx", {1, 2, 3});
    EXPECT_FALSE(emulator->Load(folder, {}));
    EXPECT_EQ(emulator->GetLinker(), nullptr);
    EXPECT_NE(GameLog().find("Can't load /app0/sce_module/libGame.prx"), std::string::npos);
    auto* memory = Core::Memory::Instance();
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
}

TEST_F(RunTest, Relocations) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    using TestElf::Rela;
    WriteFile(folder / "eboot.bin", TestElf::RelocModule({{0x4000, TestElf::R_RELATIVE, 0, 0x10},
                                                          {0x4008, TestElf::R_64, TestElf::IMPORT}},
                                                         {}));
    ASSERT_TRUE(emulator->Load(folder, {}));
    const VAddr base = emulator->GetEboot()->GetBaseAddress();
    EXPECT_EQ(*reinterpret_cast<const u64*>(base + 0x4000), base + 0x10);
    EXPECT_NE(GameLog().find("eboot.bin: 1 relocations applied, 0 imports resolved (0 HLE, 0 "
                             "from modules), 1 stubbed, 0 not resolved"),
              std::string::npos);

    NewEmulator();
    WriteFile(folder / "eboot.bin",
              TestElf::RelocModule({{0x4000, 18 /*R_X86_64_TPOFF64*/, 0}}, {}));
    EXPECT_FALSE(emulator->Load(folder, {}));
    EXPECT_EQ(emulator->GetLinker(), nullptr);
    EXPECT_NE(GameLog().find("relocation type 0x12 isn't handled"), std::string::npos);
    EXPECT_NE(GameLog().find("Can't relocate the game's modules"), std::string::npos);
}

TEST_F(RunTest, ImportsFromGameModules) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    using TestElf::R_64;
    using TestElf::R_JUMP_SLOT;
    TestElf::Options library;
    library.type = 0xFE18;
    WriteFile(folder / "sce_module" / "libGame.prx",
              TestElf::LinkModule({{"libGame", 1, 0, true}}, {{"libGame", 0, true}},
                                  {{"funcA#A#A", 1, 2, 0x10}}, {}, {}, library));
    // funcA twice, and two symbols nothing has.
    WriteFile(folder / "eboot.bin",
              TestElf::LinkModule({{"libGame", 1, 1}}, {{"libGame", 1}},
                                  {{"funcA#B#B", 1, 2}, {"nope#B#B", 1, 2}, {"nah#B#B", 1, 2}},
                                  {{0x4000, R_64, 1}, {0x4008, R_64, 2}},
                                  {{0x4010, R_JUMP_SLOT, 1}, {0x4018, R_JUMP_SLOT, 3}}, {},
                                  {"libGame.prx"}));
    ASSERT_TRUE(emulator->Load(folder, {}));
    const VAddr lib = emulator->GetLinker()->GetModule(1)->GetBaseAddress();
    const VAddr data = emulator->GetEboot()->GetBaseAddress() + 0x4000;
    EXPECT_EQ(*reinterpret_cast<const u64*>(data), lib + 0x10);
    EXPECT_EQ(*reinterpret_cast<const u64*>(data + 0x10), lib + 0x10);
    EXPECT_NE(GameLog().find("eboot.bin: 2 relocations applied, 1 imports resolved (0 HLE, 1 from "
                             "modules), 2 stubbed, 0 not resolved"),
              std::string::npos);
}

TEST_F(RunTest, NoParamJson) {
    fs::remove(folder / "sce_sys" / "param.json");
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_EQ(emulator->GetParam().GameId(), "");
}

TEST_F(RunTest, TheGameGetsStandardHandles) {
    auto* handles = Common::Singleton<HandleTable>::Instance();
    handles->Reset();
    ASSERT_TRUE(emulator->Load(folder, {}));
    for (s32 fd = 0; fd < 3; ++fd) {
        ASSERT_NE(handles->GetFile(fd), nullptr) << fd;
        EXPECT_EQ(handles->GetFile(fd)->type, FileType::Device) << fd;
    }
    EXPECT_EQ(handles->GetFile(0)->m_guest_name, "/dev/stdin");
    EXPECT_EQ(handles->GetFile(2)->m_guest_name, "/dev/stderr");
    EXPECT_EQ(handles->GetFile(3), nullptr);

    // Loading again starts over, and so does letting the game go.
    ASSERT_TRUE(emulator->Load(folder, {}));
    EXPECT_EQ(handles->GetFile(3), nullptr) << "no second set of standard handles";
    emulator.reset();
    EXPECT_EQ(handles->GetFile(0), nullptr);
}

// --- Running in a window -----------------------------------------------------------

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
namespace {

void PS5_SYSV_ABI ExitThread() {
    Libraries::Kernel::posix_pthread_exit(nullptr);
}

void* PS5_SYSV_ABI NeverEnds(void*) {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

void PS5_SYSV_ABI StartAnotherThreadAndExit() {
    Libraries::Kernel::PthreadT thread = nullptr;
    Libraries::Kernel::posix_pthread_create_name_np(&thread, nullptr, NeverEnds, nullptr,
                                                    "NeverEnds");
    Libraries::Kernel::posix_pthread_exit(nullptr);
}

// An eboot whose entry point calls `function`: sub rsp, 8; mov rax, function; call rax; int3.
std::vector<u8> CallingEboot(void(PS5_SYSV_ABI* function)()) {
    std::vector<u8> code(0x10, 0xCC);
    const std::vector<u8> entry = {0x48, 0x83, 0xEC, 0x08, 0x48, 0xB8, 0,    0,   0,
                                   0,    0,    0,    0,    0,    0xFF, 0xD0, 0xCC};
    code.insert(code.end(), entry.begin(), entry.end());
    const u64 callback = reinterpret_cast<u64>(function);
    std::memcpy(code.data() + 0x16, &callback, sizeof(callback));
    return TestElf::MakeModule({{1, 5, 0, code}});
}

// The game's first thread exits, and the game ends with it.
std::vector<u8> FirstThreadExits() {
    return CallingEboot(ExitThread);
}

// The game's first thread starts another, which never ends, and exits.
std::vector<u8> SecondThreadOutlivesTheFirst() {
    return CallingEboot(StartAnotherThreadAndExit);
}

// A game in a folder of its own for each process: a death test's child process makes its
// own while the parent's files are open, which Windows doesn't let it delete.
class RunGameTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "games can't run in this build";
        }
        GTEST_FLAG_SET(death_test_style, "threadsafe");
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        tests = fs::temp_directory_path() / "shadps5_run_game_tests" / info->name();
        root = tests / std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        fs::remove_all(root);
        MakeFolderGame(root / "game");
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        fs::create_directories(root / "log");
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("run_game_test.txt");
    }

    void TearDown() override {
        if constexpr (Core::CAN_RESERVE_GUEST_RANGES) {
            emulator.reset();
            Common::Singleton<MntPoints>::Instance()->UnmountAll();
            Common::Log::Shutdown();
            Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
            // With the folders the death tests' children left.
            std::error_code ec;
            fs::remove_all(tests, ec);
        }
    }

    void Write(const fs::path& name, const std::vector<u8>& bytes) {
        WriteFile(root / "game" / name, bytes);
    }

    std::string GameLog() const {
        Common::Log::Flush();
        std::ifstream in{root / "log" / Common::FS::LOG_FILE};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    fs::path tests;
    fs::path root;
    fs::path saved_log;
    std::optional<Core::Emulator> emulator{std::in_place};
};

} // namespace

TEST_F(RunGameTest, WindowedRunEndsWithTheGame) {
    Write("eboot.bin", FirstThreadExits());
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!CanMakeVulkanWindows()) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
    }
    emulator->SetWindowed(true);
    EXPECT_TRUE(emulator->Run(root / "game", {}));
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    const auto log = GameLog();
    const auto window = log.find("Window 1280x720, video driver offscreen");
    EXPECT_NE(window, std::string::npos) << log;
    const bool presented = log.find("Running without a window") == std::string::npos;
    if (!presented) {
        std::cout << "No Vulkan device presents to SDL's offscreen windows\n";
    }
    EXPECT_NE(log.find("The game ended", window), std::string::npos);
    EXPECT_EQ(Libraries::Kernel::ThrState::Instance()->active_threads, 0);
}

TEST_F(RunGameTest, WindowedRunReturns) {
    // The emulator goes on after the game's end, which a test can't see once the process ended.
    Write("eboot.bin", FirstThreadExits());
    EXPECT_EXIT(
        {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            emulator->SetWindowed(true);
            // Without the static destructors, which a game that's still loaded doesn't survive.
            std::_Exit(emulator->Run(root / "game", {}) ? 7 : 1);
        },
        ::testing::ExitedWithCode(7), "");
}

TEST_F(RunGameTest, NoWindowRunsWithoutOne) {
    Write("eboot.bin", FirstThreadExits());
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "no such driver");
    emulator->SetWindowed(true);
    EXPECT_TRUE(emulator->Run(root / "game", {}));
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    const auto log = GameLog();
    const auto fallback = log.find("Running without a window");
    EXPECT_NE(fallback, std::string::npos) << log;
    EXPECT_NE(log.find("The game ended", fallback), std::string::npos);
}

TEST_F(RunGameTest, NoPresenterRunsWithoutAWindow) {
    Write("eboot.bin", FirstThreadExits());
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!CanMakeVulkanWindows()) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        GTEST_SKIP() << "SDL can't load Vulkan, which the emulator's windows need";
    }
    const s32 saved = EmulatorSettings.GetGpuId();
    EmulatorSettings.SetGpuId(1000);
    emulator->SetWindowed(true);
    EXPECT_TRUE(emulator->Run(root / "game", {}));
    EmulatorSettings.SetGpuId(saved);
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    const auto log = GameLog();
    const auto window = log.find("Window 1280x720");
    EXPECT_NE(window, std::string::npos) << log;
    const auto fallback = log.find("Running without a window", window);
    EXPECT_NE(fallback, std::string::npos) << "no device 1000";
    EXPECT_NE(log.find("The game ended", fallback), std::string::npos);
}

TEST(WindowTitleTest, AsShadPS4s) {
    const std::string title = Core::Emulator::WindowTitle("PPSA99901", "Test Game", "01.000.000");
    // The game, as "<id> - <title> <<app version>>".
    EXPECT_TRUE(title.ends_with(" | PPSA99901 - Test Game <01.000.000>")) << title;
    EXPECT_TRUE(title.starts_with("shadPS5 ")) << title;
    EXPECT_NE(title.find(fmt::format("v{}", Common::g_version)), std::string::npos) << title;
    if (!Common::g_is_release) {
        // Which build it is: the branch and git description.
        EXPECT_NE(title.find(fmt::format(" {} | ", Common::g_scm_desc)), std::string::npos)
            << title;
        EXPECT_NE(title.find(Common::g_scm_branch), std::string::npos) << title;
    }
    const std::string remote = Common::GetRemoteNameFromLink();
    if (remote != "shadps5-emu" && std::string_view(Common::g_scm_remote_url) != "") {
        EXPECT_NE(title.find(remote + "/"), std::string::npos) << "a fork's owner: " << title;
    }
}

TEST_F(RunGameTest, HeadlessRunHasNoWindow) {
    Write("eboot.bin", FirstThreadExits());
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    EXPECT_TRUE(emulator->Run(root / "game", {}));
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    const auto log = GameLog();
    EXPECT_EQ(log.find("Window "), std::string::npos) << "not windowed by default";
    EXPECT_EQ(log.find("Running without a window"), std::string::npos);
    EXPECT_NE(log.find("The game ended"), std::string::npos);
}

TEST_F(RunGameTest, ClosingTheWindowEndsTheEmulator) {
    // Only with a window to close, which needs a Vulkan device that presents without a display.
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    {
        auto window = Frontend::WindowSDL::Create(640, 360, "shadPS5 test");
        if (!window || !Vulkan::Presenter::Create(*window)) {
            SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
            GTEST_SKIP() << "no Vulkan device presents to SDL's offscreen windows";
        }
    }
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    // The game's second thread never ends: only the window's closing ends the emulator.
    Write("eboot.bin", SecondThreadOutlivesTheFirst());
    EXPECT_EXIT(
        {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            emulator->SetWindowed(true);
            std::thread closer([this] {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (std::chrono::steady_clock::now() < until &&
                       GameLog().find("waiting for its other 1 threads") == std::string::npos) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                SDL_Event event{};
                event.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&event);
            });
            closer.detach();
            emulator->Run(root / "game", {});
            std::exit(1);
        },
        ::testing::ExitedWithCode(0), "");
    // The child's log, in its own folder.
    std::string log;
    for (const auto& entry : fs::directory_iterator(tests)) {
        if (entry.path() != root) {
            std::ifstream in{entry.path() / "log" / Common::FS::LOG_FILE};
            log = {std::istreambuf_iterator<char>(in), {}};
        }
    }
    const auto closed = log.find("The window was closed");
    EXPECT_NE(closed, std::string::npos) << log;
    EXPECT_EQ(log.find("The game ended"), std::string::npos);
}
#endif

// --- The kernel's file functions, through their NIDs -----------------------------

namespace {

using OpenFn = s32(PS5_SYSV_ABI*)(const char*, s32, u16);
using CloseFn = s32(PS5_SYSV_ABI*)(s32);
using WriteFn = s64(PS5_SYSV_ABI*)(s32, const void*, u64);
using ReadFn = s64(PS5_SYSV_ABI*)(s32, void*, u64);
using LseekFn = s64(PS5_SYSV_ABI*)(s32, s64, s32);

// The open flags are the kernel's PROSPERO_KERNEL_O_*: O_RDONLY and the rest are macros of the
// host's <fcntl.h> on some hosts (macOS), with other values.
using Libraries::Kernel::PROSPERO_KERNEL_O_APPEND;
using Libraries::Kernel::PROSPERO_KERNEL_O_CREAT;
using Libraries::Kernel::PROSPERO_KERNEL_O_DIRECTORY;
using Libraries::Kernel::PROSPERO_KERNEL_O_EXCL;
using Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY;
using Libraries::Kernel::PROSPERO_KERNEL_O_RDWR;
using Libraries::Kernel::PROSPERO_KERNEL_O_TRUNC;
using Libraries::Kernel::PROSPERO_KERNEL_O_WRONLY;
constexpr s32 SEEK_SET_ = 0;
constexpr s32 SEEK_CUR_ = 1;
constexpr s32 SEEK_END_ = 2;

// /app0 is the game, read-only; /data a writable folder.
class KernelFileTest : public FileSysTest {
protected:
    void SetUp() override {
        FileSysTest::SetUp();
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        fs::create_directories(root / "log");
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        Common::Log::Setup("kernel_file_test.txt");
        data = root / "data";
        fs::create_directories(data);
        mnt->Mount(folder, "/app0", true);
        mnt->Mount(data, "/data", false);
        handles->Reset();
        handles->CreateStdHandles();
        Libraries::InitHLELibs(&hle);
        *Libraries::Kernel::__Error() = 0;
    }

    void TearDown() override {
        handles->Reset();
        mnt->UnmountAll();
        Common::Log::Shutdown();
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, saved_log);
        FileSysTest::TearDown();
    }

    // The function with this NID, as the game gets it.
    template <typename F>
    F Fn(const char* nid, const char* library = "libkernel") {
        Core::Loader::SymbolResolver wanted{};
        wanted.name = nid;
        wanted.library = library;
        wanted.module = "libkernel";
        wanted.library_version = 1;
        const auto* symbol = hle.FindSymbol(wanted);
        EXPECT_NE(symbol, nullptr) << nid << " in " << library;
        return symbol ? reinterpret_cast<F>(symbol->virtual_address) : nullptr;
    }

    // -1 and this errno.
    static ::testing::AssertionResult Fails(s64 result, s32 error) {
        const s32 got = *Libraries::Kernel::__Error();
        *Libraries::Kernel::__Error() = 0;
        if (result == -1 && got == error) {
            return ::testing::AssertionSuccess();
        }
        return ::testing::AssertionFailure()
               << "got " << result << " with errno " << got << ", wanted -1 with " << error;
    }

    std::string GameLog() const {
        Common::Log::Flush();
        std::ifstream in{root / "log" / "kernel_file_test.txt"};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    // The log line with this text, or nothing.
    static std::string Line(const std::string& log, std::string_view text) {
        const auto at = log.find(text);
        if (at == std::string::npos) {
            return {};
        }
        const auto start = log.rfind('\n', at);
        const auto end = log.find('\n', at);
        return log.substr(start == std::string::npos ? 0 : start + 1,
                          end == std::string::npos ? std::string::npos : end - start - 1);
    }

    static std::string HostFile(const fs::path& path) {
        std::ifstream in{path, std::ios::binary};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    OpenFn Open() {
        return Fn<OpenFn>("6c3rCVE-fTU");
    }
    CloseFn Close() {
        return Fn<CloseFn>("NNtFaKJbPt0");
    }
    ReadFn Read() {
        return Fn<ReadFn>("DRuBt2pvICk");
    }
    WriteFn Write() {
        return Fn<WriteFn>("FxVZqBAA7ks");
    }
    LseekFn Lseek(const char* library = "libkernel") {
        return Fn<LseekFn>("Oy6IpwgtYOk", library);
    }

    MntPoints* mnt = Common::Singleton<MntPoints>::Instance();
    HandleTable* handles = Common::Singleton<HandleTable>::Instance();
    Core::Loader::SymbolsResolver hle;
    fs::path data;
    fs::path saved_log;
};

} // namespace

TEST_F(KernelFileTest, OpensReadsAndSeeksAGameFile) {
    const s32 fd = Open()("/app0/Data/Levels/Level1.bin", PROSPERO_KERNEL_O_RDONLY, 0);
    ASSERT_EQ(fd, 3) << "the first after stdin, stdout and stderr";
    EXPECT_EQ(handles->GetFile(fd)->GetSize(), LEVEL.size());

    std::vector<u8> buf(16);
    EXPECT_EQ(Read()(fd, buf.data(), buf.size()), 16);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), LEVEL.begin()));
    EXPECT_EQ(Read()(fd, nullptr, 0), 0);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_CUR_), 16) << "a read moves the position";

    EXPECT_EQ(Lseek()(fd, 100'000, SEEK_SET_), 100'000);
    EXPECT_EQ(Lseek()(fd, -10, SEEK_CUR_), 99'990);
    EXPECT_EQ(Read()(fd, buf.data(), buf.size()), 16);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), LEVEL.begin() + 99'990));
    EXPECT_EQ(Lseek("libScePosix")(fd, -4, SEEK_END_), static_cast<s64>(LEVEL.size()) - 4);
    EXPECT_EQ(Read()(fd, buf.data(), buf.size()), 4) << "up to the end";
    EXPECT_TRUE(std::equal(buf.begin(), buf.begin() + 4, LEVEL.end() - 4));
    EXPECT_EQ(Read()(fd, buf.data(), buf.size()), 0) << "at the end";
    EXPECT_TRUE(Fails(Lseek()(fd, 0, 3), POSIX_EINVAL)) << "no SEEK_DATA";
    EXPECT_TRUE(Fails(Lseek()(fd, 0, 5), POSIX_EINVAL));
    EXPECT_TRUE(Fails(Write()(fd, "x", 1), POSIX_EBADF)) << "opened read-only";

    EXPECT_EQ(Close()(fd), 0);
    EXPECT_TRUE(Fails(Close()(fd), POSIX_EBADF)) << "closed already";
    EXPECT_TRUE(Fails(Lseek()(fd, 0, SEEK_SET_), POSIX_EBADF));
    EXPECT_TRUE(Fails(Read()(fd, buf.data(), 1), POSIX_EBADF));
}

TEST_F(KernelFileTest, WritesInAWritableMount) {
    const s32 fd =
        Open()("/data/save.bin",
               PROSPERO_KERNEL_O_RDWR | PROSPERO_KERNEL_O_CREAT | PROSPERO_KERNEL_O_TRUNC, 0777);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(Write()(fd, "hello world", 11), 11);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_CUR_), 11);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    EXPECT_EQ(Write()(fd, "HELLO", 5), 5);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    char back[12] = {};
    EXPECT_EQ(Read()(fd, back, 11), 11) << "O_RDWR reads too";
    EXPECT_STREQ(back, "HELLO world");
    EXPECT_EQ(Close()(fd), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), "HELLO world");

    // O_APPEND writes at the end, wherever the position is.
    const s32 append =
        Open()("/data/save.bin", PROSPERO_KERNEL_O_WRONLY | PROSPERO_KERNEL_O_APPEND, 0);
    ASSERT_GE(append, 3);
    EXPECT_EQ(Lseek()(append, 0, SEEK_SET_), 0);
    EXPECT_EQ(Write()(append, "!", 1), 1);
    EXPECT_TRUE(Fails(Read()(append, back, 1), POSIX_EBADF)) << "opened write-only";
    EXPECT_EQ(Close()(append), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), "HELLO world!");

    // O_TRUNC empties it.
    const s32 again =
        Open()("/data/save.bin", PROSPERO_KERNEL_O_WRONLY | PROSPERO_KERNEL_O_TRUNC, 0);
    ASSERT_GE(again, 3);
    EXPECT_EQ(Lseek()(again, 0, SEEK_END_), 0);
    EXPECT_EQ(Close()(again), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), "");
}

TEST_F(KernelFileTest, Errors) {
    EXPECT_TRUE(Fails(Open()(nullptr, PROSPERO_KERNEL_O_RDONLY, 0), POSIX_EFAULT));
    EXPECT_TRUE(Fails(Open()("", PROSPERO_KERNEL_O_RDONLY, 0), POSIX_ENOENT));
    const std::string long_path = "/app0/" + std::string(Libraries::Kernel::PROSPERO_MAX_PATH, 'a');
    EXPECT_TRUE(Fails(Open()(long_path.c_str(), PROSPERO_KERNEL_O_RDONLY, 0), POSIX_ENAMETOOLONG));
    EXPECT_TRUE(Fails(Open()("/app0/eboot.bin", 3, 0), POSIX_EINVAL)) << "no such access mode";
    EXPECT_TRUE(
        Fails(Open()("/app0/eboot.bin", PROSPERO_KERNEL_O_RDONLY | PROSPERO_KERNEL_O_TRUNC, 0),
              POSIX_EINVAL));
    EXPECT_TRUE(Fails(Open()("/app0/missing", PROSPERO_KERNEL_O_RDONLY, 0), POSIX_ENOENT));

    // /app0 is read-only.
    EXPECT_TRUE(Fails(Open()("/app0/eboot.bin", PROSPERO_KERNEL_O_WRONLY, 0), POSIX_EROFS));
    EXPECT_TRUE(Fails(Open()("/app0/eboot.bin", PROSPERO_KERNEL_O_RDWR, 0), POSIX_EROFS));
    EXPECT_TRUE(
        Fails(Open()("/app0/new.bin", PROSPERO_KERNEL_O_WRONLY | PROSPERO_KERNEL_O_CREAT, 0),
              POSIX_EROFS));

    // What's there already, and what isn't.
    WriteFile(data / "file.bin", {1});
    EXPECT_TRUE(
        Fails(Open()("/data/file.bin",
                     PROSPERO_KERNEL_O_RDWR | PROSPERO_KERNEL_O_CREAT | PROSPERO_KERNEL_O_EXCL, 0),
              POSIX_EEXIST));
    EXPECT_TRUE(
        Fails(Open()("/data/none/file.bin", PROSPERO_KERNEL_O_RDWR | PROSPERO_KERNEL_O_CREAT, 0),
              POSIX_ENOENT));
    EXPECT_TRUE(
        Fails(Open()("/data/file.bin/x", PROSPERO_KERNEL_O_RDWR | PROSPERO_KERNEL_O_CREAT, 0),
              POSIX_ENOTDIR));

    // Directories open read-only, and nothing reads, seeks or writes in them.
    EXPECT_TRUE(Fails(Open()("/app0/Data", PROSPERO_KERNEL_O_RDWR, 0), POSIX_EISDIR));
    EXPECT_TRUE(
        Fails(Open()("/app0/eboot.bin", PROSPERO_KERNEL_O_RDONLY | PROSPERO_KERNEL_O_DIRECTORY, 0),
              POSIX_ENOTDIR));
    const s32 dir = Open()("/app0/Data", PROSPERO_KERNEL_O_RDONLY, 0);
    ASSERT_GE(dir, 3);
    char c = 0;
    EXPECT_TRUE(Fails(Read()(dir, &c, 1), POSIX_EISDIR));
    EXPECT_TRUE(Fails(Lseek()(dir, 0, SEEK_SET_), POSIX_EISDIR));
    EXPECT_TRUE(Fails(Write()(dir, "x", 1), POSIX_EISDIR));
    EXPECT_EQ(Close()(dir), 0);

    // Descriptors.
    EXPECT_TRUE(Fails(Read()(99, &c, 1), POSIX_EBADF));
    EXPECT_TRUE(Fails(Read()(3, nullptr, 1), POSIX_EFAULT));
    EXPECT_TRUE(Fails(Read()(0, &c, 1), POSIX_EBADF)) << "nothing to read from stdin";
    EXPECT_TRUE(Fails(Write()(99, &c, 1), POSIX_EBADF));
    EXPECT_TRUE(Fails(Write()(-1, &c, 1), POSIX_EBADF));
    EXPECT_TRUE(Fails(Write()(1, nullptr, 1), POSIX_EFAULT));
    EXPECT_TRUE(Fails(Close()(99), POSIX_EBADF));
    EXPECT_TRUE(Fails(Close()(1), POSIX_EPERM)) << "stdout stays";
}

TEST_F(KernelFileTest, DescriptorsAreReused) {
    const s32 a = Open()("/app0/eboot.bin", PROSPERO_KERNEL_O_RDONLY, 0);
    const s32 b = Open()("/app0/sce_sys/param.json", PROSPERO_KERNEL_O_RDONLY, 0);
    EXPECT_EQ(a, 3);
    EXPECT_EQ(b, 4);
    EXPECT_EQ(Close()(a), 0);
    EXPECT_EQ(Open()("/app0/Data/Empty.txt", PROSPERO_KERNEL_O_RDONLY, 0), 3)
        << "the lowest free one";
    EXPECT_EQ(Open()("/app0/Data/Empty.txt", PROSPERO_KERNEL_O_RDONLY, 0), 5);

    // Reset closes them all, the standard ones too.
    handles->Reset();
    for (s32 fd = 0; fd < 6; ++fd) {
        EXPECT_EQ(handles->GetFile(fd), nullptr) << fd;
    }
    handles->CreateStdHandles();
    EXPECT_EQ(Open()("/app0/eboot.bin", PROSPERO_KERNEL_O_RDONLY, 0), 3);
}

TEST_F(KernelFileTest, StdoutAndStderrReachTheLog) {
    const std::string out = "hello from the game\n";
    EXPECT_EQ(Write()(1, out.data(), out.size()), static_cast<s64>(out.size()));
    EXPECT_EQ(Write()(2, "something failed\r\n", 18), 18);
    // The device names reach the same descriptors.
    const s32 fd = Open()("/dev/stdout", PROSPERO_KERNEL_O_WRONLY, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(Write()(fd, "by name\n", 8), 8);
    EXPECT_TRUE(Fails(Lseek()(fd, 0, SEEK_SET_), POSIX_EBADF)) << "no seeking in the log";
    EXPECT_EQ(Close()(fd), 0);
    EXPECT_EQ(Write()(1, "last words", 10), 10);

    auto log = GameLog();
    EXPECT_NE(log.find("[stdout] hello from the game"), std::string::npos) << log;
    EXPECT_NE(log.find("[stdout] by name"), std::string::npos) << log;
    EXPECT_NE(Line(log, "[stdout] hello").find("<Info>"), std::string::npos) << log;
    EXPECT_NE(Line(log, "[stderr] something failed").find("<Error>"), std::string::npos)
        << "stderr is logged as an error: " << log;
    EXPECT_EQ(log.find("something failed\r"), std::string::npos) << "without the carriage return";
    EXPECT_EQ(log.find("last words"), std::string::npos) << "a line is logged once it ends";

    // Closing the game's files logs the rest.
    handles->Reset();
    EXPECT_NE(GameLog().find("[stdout] last words"), std::string::npos);
    handles->CreateStdHandles();
}