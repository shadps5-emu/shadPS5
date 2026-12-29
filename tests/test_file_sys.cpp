// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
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

#include "common/assert.h"
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/file_sys/backends/host_fs.h"
#include "core/file_sys/backends/pkg_fs.h"
#include "core/file_sys/backends/zarchive_fs.h"
#include "core/file_sys/fs.h"
#include "core/file_sys/ifile.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/kernel.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/agc/shader_dump.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/libs.h"
#include "core/memory_patcher.h"
#include "core/play_time.h"
#include "core/user_settings.h"
#include "elf_builder.h"
#include "emulator.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "vulkan_window.h"

namespace fs = std::filesystem;
using namespace Core::FileSys;
using Common::FS::FileAccessMode;
using Common::FS::SeekOrigin;

namespace Libraries::Kernel {
s32 PS5_SYSV_ABI exit(s32 status);
}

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
// A PS5 eboot, with its tables in its loader segment, as the linker wants them.
TestElf::Ps5Module EbootModule() {
    TestElf::Ps5Module eboot;
    eboot.code.clear();
    for (u64 i = 0; i < TestElf::CODE_SIZE; ++i) {
        eboot.code.push_back(TestElf::CodeByte(i));
    }
    return eboot;
}
const std::vector<u8> EBOOT = EbootModule().Build();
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

// --- PS5 packages -------------------------------------------------------------------

// How often the backend went to the package's source.
struct PkgSourceCalls {
    int open_game_files = 0;
    int metadata_reads = 0;
    int game_reads = 0;
};

// A package's files kept in memory: param.json as the metadata container's entry, the rest as
// the inner image's game files. The image has its own sce_sys/param.json, which the metadata
// entry must win over, as the installer does.
class FakePkgSource final : public PkgSource {
public:
    explicit FakePkgSource(std::shared_ptr<PkgSourceCalls> calls, bool keys_work = true)
        : m_calls(std::move(calls)), m_keys_work(keys_work) {
        for (const auto& [name, data] : FILES) {
            if (name != "sce_sys/param.json") {
                m_game.emplace_back(name, data);
            }
        }
        const std::string inner = R"({"titleId": "WRONG0000"})";
        m_game.emplace_back("sce_sys/param.json", std::vector<u8>{inner.begin(), inner.end()});
        // Packages write their paths their own way; the backend cleans them up.
        m_game.emplace_back("/Data\\Levels//Level2.bin", Pattern(10, 4));
    }

    std::vector<Entry> MetadataFiles() override {
        return {{"sce_sys/param.json", PARAM_JSON.size()}};
    }

    std::optional<std::vector<u8>> ReadMetadataFile(size_t index, std::string*) override {
        ++m_calls->metadata_reads;
        EXPECT_EQ(index, 0u);
        return std::vector<u8>{PARAM_JSON.begin(), PARAM_JSON.end()};
    }

    bool OpenGameFiles(std::string* problem) override {
        ++m_calls->open_game_files;
        if (!m_keys_work) {
            *problem = "The package keys could not be verified.";
            return false;
        }
        return true;
    }

    std::vector<Entry> GameFiles() override {
        std::vector<Entry> files;
        for (const auto& [name, data] : m_game) {
            files.push_back({name, data.size()});
        }
        return files;
    }

    bool ReadGameFile(size_t index, u64 offset, std::span<u8> out, std::string* problem) override {
        ++m_calls->game_reads;
        const auto& data = m_game.at(index).second;
        if (offset > data.size() || out.size() > data.size() - offset) {
            *problem = "read past the end";
            return false;
        }
        std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(offset), out.size(), out.begin());
        return true;
    }

private:
    std::shared_ptr<PkgSourceCalls> m_calls;
    bool m_keys_work;
    std::vector<std::pair<std::string, std::vector<u8>>> m_game;
};

// A metadata container as PS5 packages hold it (big-endian), with an entry-name table and the
// given entries. On its own it is a metadata-only package; behind a finalized image header it is
// a debug package without a game image.
struct CntFile {
    u32 id;
    std::string name;
    std::vector<u8> data;
};

void PutBe32(std::vector<u8>& out, size_t at, u32 v) {
    out[at] = static_cast<u8>(v >> 24);
    out[at + 1] = static_cast<u8>(v >> 16);
    out[at + 2] = static_cast<u8>(v >> 8);
    out[at + 3] = static_cast<u8>(v);
}

void PutLe64(std::vector<u8>& out, size_t at, u64 v) {
    for (int i = 0; i < 8; ++i) {
        out[at + i] = static_cast<u8>(v >> (8 * i));
    }
}

std::vector<u8> MakeCnt(const std::vector<CntFile>& files, u32 content_type = 0) {
    constexpr size_t HEADER = 0x5A0;
    constexpr size_t ENTRY = 0x20;
    std::vector<u8> out(HEADER);
    const std::string magic = "\x7F"
                              "CNT";
    std::copy(magic.begin(), magic.end(), out.begin());
    const std::string content_id = "UP9000-PPSA99901_00-TESTGAME00000000";
    std::copy(content_id.begin(), content_id.end(), out.begin() + 0x40);
    PutBe32(out, 0x74, content_type);

    // Entry 0 is the name table; offset 0 in it means "no name".
    std::string names(1, '\0');
    std::vector<u32> name_offsets;
    for (const auto& file : files) {
        name_offsets.push_back(static_cast<u32>(names.size()));
        names += file.name;
        names += '\0';
    }
    const u32 count = static_cast<u32>(files.size() + 1);
    PutBe32(out, 0x10, count);
    PutBe32(out, 0x18, static_cast<u32>(HEADER));
    out.resize(HEADER + count * ENTRY);

    const auto add_data = [&](const void* data, size_t size) {
        out.resize((out.size() + 15) & ~size_t{15});
        const u32 at = static_cast<u32>(out.size());
        out.insert(out.end(), static_cast<const u8*>(data), static_cast<const u8*>(data) + size);
        return at;
    };
    const auto put_entry = [&](u32 index, u32 id, u32 name_offset, u32 offset, u32 size) {
        const size_t at = HEADER + index * ENTRY;
        PutBe32(out, at, id);
        PutBe32(out, at + 0x04, name_offset);
        PutBe32(out, at + 0x10, offset);
        PutBe32(out, at + 0x14, size);
    };
    put_entry(0, 0x0200, 0, add_data(names.data(), names.size()), static_cast<u32>(names.size()));
    for (u32 i = 0; i < files.size(); ++i) {
        put_entry(i + 1, files[i].id, name_offsets[i],
                  add_data(files[i].data.data(), files[i].data.size()),
                  static_cast<u32>(files[i].data.size()));
    }
    return out;
}

// A finalized image header (debug kind) in front of the container, and no game image.
std::vector<u8> MakeDebugPkg(const std::vector<u8>& cnt) {
    std::vector<u8> out(0x1000);
    const std::string magic = "\x7F"
                              "FIH";
    std::copy(magic.begin(), magic.end(), out.begin());
    out[0x05] = 0x00; // debug
    PutLe64(out, 0x58, out.size());
    out.insert(out.end(), cnt.begin(), cnt.end());
    return out;
}

// A homebrew package, as the SharpEmu demo's is: an unsigned, unencrypted outer filesystem
// whose superblock starts it and whose root holds pfs_image.dat and naps_pkg_layout.dat
// directly, a stored layout (compression type 0), and an inner image with the files under
// uroot. Its blocks are 4 KiB; pfs_image.dat is big enough for an indirect block.
std::vector<u8> MakeHomebrewPkg(const std::vector<u8>& cnt,
                                const std::vector<std::pair<std::string, std::vector<u8>>>& files) {
    constexpr u32 bs = 0x1000;
    const auto put32 = [](std::vector<u8>& out, size_t at, u32 v) {
        for (int i = 0; i < 4; i++) {
            out[at + i] = static_cast<u8>(v >> (8 * i));
        }
    };
    const auto align = [](size_t v, size_t a) { return (v + a - 1) / a * a; };
    const auto dirent = [&](std::vector<u8>& out, u32 ino, u32 type, const std::string& name) {
        const size_t at = out.size();
        const size_t size = align(16 + name.size() + 1, 8);
        out.resize(at + size);
        put32(out, at, ino);
        put32(out, at + 4, type);
        put32(out, at + 8, static_cast<u32>(name.size()));
        put32(out, at + 12, static_cast<u32>(size));
        std::copy(name.begin(), name.end(), out.begin() + at + 16);
    };

    // The inner image: each file's data in a region, then the metadata region, a PFS whose
    // inodes give their data's offset in the image.
    std::vector<u8> image;
    std::vector<u64> marks;
    std::vector<std::pair<u64, u64>> placed; // offset, size
    for (const auto& [name, data] : files) {
        marks.push_back(image.size());
        placed.emplace_back(image.size(), data.size());
        image.insert(image.end(), data.begin(), data.end());
        image.resize(align(image.size(), bs));
    }
    const u64 meta = image.size();
    marks.push_back(meta);
    const u32 inner_inodes = 2 + static_cast<u32>(files.size());
    std::vector<u8> m(0x10000); // at least 64 KiB, as real images have
    PutLe64(m, 0x00, 2);
    PutLe64(m, 0x08, 20130315);
    put32(m, 0x20, bs);
    PutLe64(m, 0x30, inner_inodes);
    std::vector<u8> super_root, uroot;
    dirent(super_root, 0, 4, ".");
    dirent(super_root, 0, 5, "..");
    dirent(super_root, 1, 3, "uroot");
    dirent(uroot, 1, 4, ".");
    dirent(uroot, 0, 5, "..");
    for (size_t i = 0; i < files.size(); i++) {
        dirent(uroot, static_cast<u32>(2 + i), 2, files[i].first);
    }
    const auto inner_inode = [&](u32 n, u16 mode, u64 size, u64 offset) {
        const size_t at = bs + n * 0xA8;
        m[at] = static_cast<u8>(mode);
        m[at + 1] = static_cast<u8>(mode >> 8);
        PutLe64(m, at + 8, size);
        PutLe64(m, at + 0x60, offset);
    };
    std::copy(super_root.begin(), super_root.end(), m.begin() + 2 * bs);
    std::copy(uroot.begin(), uroot.end(), m.begin() + 3 * bs);
    inner_inode(0, 0x41ED, super_root.size(), meta + 2 * bs);
    inner_inode(1, 0x41ED, uroot.size(), meta + 3 * bs);
    for (size_t i = 0; i < files.size(); i++) {
        inner_inode(static_cast<u32>(2 + i), 0x81A4, placed[i].second, placed[i].first);
    }
    image.insert(image.end(), m.begin(), m.end());
    marks.push_back(image.size());

    // The stored layout: its header, no outer block table or shuffles, and the regions.
    std::vector<u8> layout(16);
    PutLe64(layout, 0, (marks.size() - 1) | (u64{0} << 24));
    PutLe64(layout, 8, 0);
    for (size_t i = 0; i < marks.size(); i++) {
        const size_t at = layout.size();
        layout.resize(at + 6);
        for (int b = 0; b < 5; b++) {
            layout[at + b] = static_cast<u8>(marks[i] >> (8 * b));
        }
        layout[at + 5] = i + 1 == marks.size() ? 0x40 : 0;
    }

    // The outer filesystem: superblock, inode table, root, the image, its indirect block and
    // the layout.
    const u32 image_blocks = static_cast<u32>(align(image.size(), bs) / bs);
    const u32 image_first = 3;
    const u32 indirect = image_first + image_blocks;
    const u32 layout_block = indirect + 1;
    std::vector<u8> pfs((layout_block + 1) * size_t{bs});
    PutLe64(pfs, 0x00, 2);
    PutLe64(pfs, 0x08, 20130315);
    pfs[0x1C] = 0x04; // marked encrypted, as the demo's is, but stored plain
    put32(pfs, 0x20, bs);
    PutLe64(pfs, 0x28, layout_block + 1);
    PutLe64(pfs, 0x30, 3);
    PutLe64(pfs, 0x40, 1);
    PutLe64(pfs, 0xD8, 1); // the inode table's block
    const auto outer_inode = [&](u32 n, u16 mode, u64 size, const std::vector<u32>& direct,
                                 u32 single) {
        const size_t at = bs + n * 0xA8;
        pfs[at] = static_cast<u8>(mode);
        pfs[at + 1] = static_cast<u8>(mode >> 8);
        PutLe64(pfs, at + 8, size);
        for (size_t i = 0; i < direct.size() && i < 12; i++) {
            put32(pfs, at + 0x64 + i * 4, direct[i]);
        }
        put32(pfs, at + 0x94, single);
    };
    std::vector<u8> root_dir;
    dirent(root_dir, 0, 4, ".");
    dirent(root_dir, 0, 5, "..");
    dirent(root_dir, 1, 2, "pfs_image.dat");
    dirent(root_dir, 2, 2, "naps_pkg_layout.dat");
    std::copy(root_dir.begin(), root_dir.end(), pfs.begin() + 2 * bs);
    std::vector<u32> image_direct;
    for (u32 i = 0; i < image_blocks; i++) {
        image_direct.push_back(image_first + i);
        if (i >= 12) {
            put32(pfs, size_t{indirect} * bs + (i - 12) * 4, image_first + i);
        }
    }
    // Unsigned inodes leave the block count 0, as the demo's do.
    outer_inode(0, 0x41ED, bs, {2}, 0);
    outer_inode(1, 0x81A4, image.size(), image_direct, image_blocks > 12 ? indirect : 0);
    outer_inode(2, 0x81A4, layout.size(), {layout_block}, 0);
    std::copy(image.begin(), image.end(), pfs.begin() + size_t{image_first} * bs);
    std::copy(layout.begin(), layout.end(), pfs.begin() + size_t{layout_block} * bs);

    // The finalized image header, the filesystem, then the metadata container.
    std::vector<u8> out(0x1000);
    const std::string magic = "\x7F"
                              "FIH";
    std::copy(magic.begin(), magic.end(), out.begin());
    out[0x05] = 0x00; // debug
    PutLe64(out, 0x10, out.size());
    PutLe64(out, 0x18, pfs.size());
    PutLe64(out, 0x20, out.size()); // the superblock starts the filesystem
    PutLe64(out, 0x58, out.size() + pfs.size());
    out.insert(out.end(), pfs.begin(), pfs.end());
    out.insert(out.end(), cnt.begin(), cnt.end());
    return out;
}

const std::vector<u8> ICON = Pattern(3000, 7);
const std::vector<u8> TROPHY = Pattern(100, 8);

std::vector<CntFile> SceSysFiles() {
    return {
        {0x2000, "param.json", {PARAM_JSON.begin(), PARAM_JSON.end()}},
        {0x1200, "icon0.png", ICON},
        {0x1400, "trophy2/trophy00.ucp", TROPHY},
    };
}

// Gives each test a fresh folder with the game unpacked (game/) and packed (game.zar).
class FileSysTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        std::string name = std::string(info->test_suite_name()) + "_" + info->name();
        std::replace(name.begin(), name.end(), '/', '_');
        root = fs::temp_directory_path() / "shadps5_file_sys_tests" / name;
        std::error_code ec;
        fs::remove_all(root, ec);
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

// The same tests for every backend. Pkg is the package backend over files kept in memory: a real
// package with game files needs the console's packaging tools.
enum class Kind { Folder, Zar, Pkg };

class BackendTest : public FileSysTest, public ::testing::WithParamInterface<Kind> {
protected:
    void SetUp() override {
        FileSysTest::SetUp();
        if (GetParam() == Kind::Folder) {
            backend = std::make_unique<HostFsBackend>(folder, /*read_only=*/true);
        } else if (GetParam() == Kind::Zar) {
            auto z = std::make_unique<ZArchiveBackend>(zar);
            ASSERT_TRUE(z->IsOpen());
            backend = std::move(z);
        } else {
            // The file only gives the package its identity and times.
            WriteFile(root / "game.pkg", {'p', 'k', 'g'});
            auto p = std::make_unique<PkgBackend>(root / "game.pkg",
                                                  std::make_unique<FakePkgSource>(pkg_calls));
            ASSERT_TRUE(p->IsOpen());
            backend = std::move(p);
        }
    }

    std::vector<u8> ReadAll(IFile& file) {
        std::vector<u8> data(file.Size());
        const s64 got = file.Read(data.data(), data.size());
        EXPECT_EQ(got, static_cast<s64>(data.size()));
        return data;
    }

    // A package can't hold an empty folder: its file list only names files.
    bool HasEmptyFolders() const {
        return GetParam() != Kind::Pkg;
    }

    std::shared_ptr<PkgSourceCalls> pkg_calls = std::make_shared<PkgSourceCalls>();
    std::unique_ptr<IBackend> backend;
};

std::string KindName(const ::testing::TestParamInfo<Kind>& info) {
    switch (info.param) {
    case Kind::Folder:
        return "Folder";
    case Kind::Zar:
        return "Zar";
    case Kind::Pkg:
        return "Pkg";
    }
    return "Unknown";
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
    if (HasEmptyFolders()) {
        EXPECT_TRUE(backend->IsDirectory("Data/EmptyDir"));
    }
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
    const size_t expected = HasEmptyFolders() ? 3 : 2;
    ASSERT_EQ(seen.size(), expected);
    EXPECT_TRUE(seen.at("Levels").is_directory);
    if (HasEmptyFolders()) {
        EXPECT_TRUE(seen.at("EmptyDir").is_directory);
    }
    EXPECT_FALSE(seen.at("Empty.txt").is_directory);
    EXPECT_EQ(seen.at("Empty.txt").size, 0u);

    // Rewind lists them again.
    dir->Rewind();
    size_t again = 0;
    while (dir->Next(entry)) {
        ++again;
    }
    EXPECT_EQ(again, expected);

    auto levels = backend->OpenDir("Data/Levels");
    ASSERT_NE(levels, nullptr);
    ASSERT_TRUE(levels->Next(entry));
    EXPECT_EQ(entry.name, "Level1.bin");
    EXPECT_EQ(entry.size, LEVEL.size());
    if (GetParam() == Kind::Pkg) {
        // The package also has Level2.bin, written with a messy path.
        ASSERT_TRUE(levels->Next(entry));
        EXPECT_EQ(entry.name, "Level2.bin");
    }
    EXPECT_FALSE(levels->Next(entry));

    if (HasEmptyFolders()) {
        auto empty = backend->OpenDir("Data/EmptyDir");
        ASSERT_NE(empty, nullptr);
        EXPECT_FALSE(empty->Next(entry));
    }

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

INSTANTIATE_TEST_SUITE_P(Backends, BackendTest,
                         ::testing::Values(Kind::Folder, Kind::Zar, Kind::Pkg), KindName);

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

// --- PS5 packages -----------------------------------------------------------------

namespace {

std::unique_ptr<PkgBackend> FakePkg(const fs::path& path, std::shared_ptr<PkgSourceCalls> calls,
                                    bool keys_work = true) {
    WriteFile(path, {'p', 'k', 'g'});
    return std::make_unique<PkgBackend>(path, std::make_unique<FakePkgSource>(calls, keys_work));
}

} // namespace

TEST_F(FileSysTest, PkgOpensTheGameImageOnlyWhenNeeded) {
    auto calls = std::make_shared<PkgSourceCalls>();
    auto pkg = FakePkg(root / "game.pkg", calls);

    // sce_sys entries come from the metadata container, in any letter case.
    EXPECT_EQ(Text(*pkg->ReadFile("sce_sys/param.json")), PARAM_JSON);
    EXPECT_TRUE(pkg->Exists("SCE_SYS/Param.json"));
    FileStat st{};
    EXPECT_TRUE(pkg->Stat("sce_sys/param.json", st));
    EXPECT_EQ(st.size, PARAM_JSON.size());
    EXPECT_EQ(calls->open_game_files, 0);

    // Anything else opens the image, once.
    EXPECT_TRUE(pkg->Exists("eboot.bin"));
    EXPECT_FALSE(pkg->Exists("missing.bin"));
    EXPECT_TRUE(pkg->HasGameFiles());
    EXPECT_TRUE(pkg->GameFilesProblem().empty());
    EXPECT_EQ(calls->open_game_files, 1);

    // The metadata entry wins over the image's own copy, also once the image is open.
    EXPECT_EQ(Text(*pkg->ReadFile("sce_sys/param.json")), PARAM_JSON);
    auto file = pkg->Open("sce_sys/param.json", FileAccessMode::Read);
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->Size(), PARAM_JSON.size());
}

TEST_F(FileSysTest, PkgWithoutUsableKeysStillHasSceSys) {
    auto calls = std::make_shared<PkgSourceCalls>();
    auto pkg = FakePkg(root / "game.pkg", calls, /*keys_work=*/false);
    EXPECT_EQ(Text(*pkg->ReadFile("sce_sys/param.json")), PARAM_JSON);
    EXPECT_FALSE(pkg->Exists("eboot.bin"));
    EXPECT_EQ(pkg->Open("eboot.bin", FileAccessMode::Read), nullptr);
    EXPECT_FALSE(pkg->HasGameFiles());
    EXPECT_EQ(pkg->GameFilesProblem(), "The package keys could not be verified.");
    // The root lists what there is.
    auto dir = pkg->OpenDir("");
    ASSERT_NE(dir, nullptr);
    DirEntry entry;
    ASSERT_TRUE(dir->Next(entry));
    EXPECT_EQ(entry.name, "sce_sys");
    EXPECT_FALSE(dir->Next(entry));
    // It doesn't try again for every lookup.
    EXPECT_FALSE(pkg->Exists("Data"));
    EXPECT_EQ(calls->open_game_files, 1);
}

namespace {

// A package with empty files at these paths.
class PathsPkgSource final : public PkgSource {
public:
    explicit PathsPkgSource(std::vector<std::string> paths) : m_paths(std::move(paths)) {}

    std::vector<Entry> MetadataFiles() override {
        return {};
    }
    std::optional<std::vector<u8>> ReadMetadataFile(size_t, std::string*) override {
        return std::nullopt;
    }
    bool OpenGameFiles(std::string*) override {
        return true;
    }
    std::vector<Entry> GameFiles() override {
        std::vector<Entry> files;
        for (const auto& path : m_paths) {
            files.push_back({path, 0});
        }
        return files;
    }
    bool ReadGameFile(size_t, u64, std::span<u8>, std::string*) override {
        return true;
    }

private:
    std::vector<std::string> m_paths;
};

} // namespace

// Folders with nothing but folders in them, as Unreal Engine's games have.
TEST_F(FileSysTest, PkgFoldersOfFolders) {
    WriteFile(root / "game.pkg", {'p', 'k', 'g'});
    PkgBackend pkg{root / "game.pkg", std::make_unique<PathsPkgSource>(std::vector<std::string>{
                                          "Game/Content/Paks/game.pak", "Game/Content/Movies/a.mp4",
                                          "Engine/Content/Data/x.res", "Engine/version.txt"})};
    const auto names = [&](std::string_view dir) {
        std::string out;
        auto listing = pkg.OpenDir(dir);
        if (listing == nullptr) {
            return std::string{"none"};
        }
        for (DirEntry entry; listing->Next(entry);) {
            out += entry.name + (entry.is_directory ? "/ " : " ");
        }
        return out;
    };
    EXPECT_EQ(names(""), "Engine/ Game/ ");
    EXPECT_EQ(names("game"), "Content/ ");
    EXPECT_EQ(names("Game/Content"), "Movies/ Paks/ ");
    EXPECT_EQ(names("Engine"), "Content/ version.txt ");
    std::set<u32> inodes;
    for (const auto* dir : {"Game", "Game/Content", "game/content/paks", "Engine", "engine/content",
                            "Engine/Content/Data"}) {
        EXPECT_TRUE(pkg.Exists(dir)) << dir;
        EXPECT_TRUE(pkg.IsDirectory(dir)) << dir;
        FileStat st{};
        EXPECT_TRUE(pkg.Stat(dir, st)) << dir;
        EXPECT_TRUE(st.is_directory) << dir;
        inodes.insert(st.inode);
    }
    EXPECT_EQ(inodes.size(), 6u);
}

TEST_F(FileSysTest, PkgFilesShareTheMetadataEntry) {
    auto calls = std::make_shared<PkgSourceCalls>();
    auto pkg = FakePkg(root / "game.pkg", calls);
    auto a = pkg->Open("sce_sys/param.json", FileAccessMode::Read);
    auto b = pkg->Open("sce_sys/param.json", FileAccessMode::Read);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(calls->metadata_reads, 1);
    // Each file has its own position.
    std::vector<u8> buf(4);
    ASSERT_EQ(a->Read(buf.data(), 4), 4);
    EXPECT_EQ(b->Tell(), 0u);
    // Once nothing has it open, it is read again.
    a.reset();
    b.reset();
    EXPECT_TRUE(pkg->ReadFile("sce_sys/param.json").has_value());
    EXPECT_EQ(calls->metadata_reads, 2);
}

TEST_F(FileSysTest, PkgMapCopiesTheFile) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    auto pkg = FakePkg(root / "game.pkg", std::make_shared<PkgSourceCalls>());
    auto file = pkg->Open("Data/Levels/Level1.bin", FileAccessMode::Read);
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->GetMmapPolicy(), MmapPolicy::Copy);
    EXPECT_EQ(file->GetMetadataHostPath(), root / "game.pkg");

    // A free page of the guest's: mapped, then unmapped, so the address space has nothing there.
    auto* memory = Core::Memory::Instance();
    ASSERT_TRUE(memory->SetupMemoryRegions({}));
    VAddr addr = 0;
    ASSERT_EQ(memory->MapMemory(&addr, 16_KB, Core::MemoryProt::CpuReadWrite,
                                Core::MemoryMapFlags::Anon, -1, 0, ""),
              Core::KernelError::Ok);
    ASSERT_EQ(memory->UnmapMemory(addr, 16_KB), Core::KernelError::Ok);

    // Anonymous pages, which start zeroed, filled from the package, then the protection.
    ASSERT_TRUE(file->Map(addr, 16_KB, LEVEL.size() - 4000, Core::MemoryMapFlags::Private,
                          Core::MemoryProt::CpuRead));
    const auto* pages = reinterpret_cast<const u8*>(addr);
    EXPECT_TRUE(std::equal(pages, pages + 4000, LEVEL.end() - 4000));
    EXPECT_TRUE(std::all_of(pages + 4000, pages + 16_KB, [](u8 b) { return b == 0; }))
        << "past the end of the file";
    u64 size = 16_KB;
    memory->GetAddressSpace().Unmap(addr, &size);
}

TEST_F(FileSysTest, PkgReadsFromManyThreads) {
    auto pkg = FakePkg(root / "game.pkg", std::make_shared<PkgSourceCalls>());
    std::vector<std::thread> threads;
    std::atomic<int> good{0};
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            auto file = pkg->Open("Data/Levels/Level1.bin", FileAccessMode::Read);
            if (!file) {
                return;
            }
            std::vector<u8> buf(1000);
            bool ok = true;
            for (u64 pos = static_cast<u64>(t) * 997; pos + buf.size() <= LEVEL.size();
                 pos += 7919) {
                file->Seek(static_cast<s64>(pos), SeekOrigin::SetOrigin);
                ok &= file->Read(buf.data(), buf.size()) == static_cast<s64>(buf.size()) &&
                      std::equal(buf.begin(), buf.end(), LEVEL.begin() + pos);
            }
            good += ok;
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(good, 8);
}

TEST_F(FileSysTest, IsPkgFile) {
    const auto pkg = root / "game.pkg";
    WriteFile(pkg, MakeCnt(SceSysFiles()));
    EXPECT_TRUE(IsPkgFile(pkg));
    EXPECT_TRUE(IsGameArchiveFile(pkg));
    WriteFile(root / "upper.PKG", MakeCnt(SceSysFiles()));
    EXPECT_TRUE(IsPkgFile(root / "upper.PKG"));
    // Named like one, but not a package.
    WriteFile(root / "fake.pkg", Pattern(5000, 9));
    EXPECT_FALSE(IsPkgFile(root / "fake.pkg"));
    EXPECT_FALSE(IsPkgFile(root / "missing.pkg"));
    EXPECT_FALSE(IsPkgFile(zar));
    EXPECT_TRUE(IsGameArchiveFile(zar));
    EXPECT_FALSE(IsGameArchiveFile(folder));

    EXPECT_TRUE(HasGameArchiveExtension("a/game.zar"));
    EXPECT_TRUE(HasGameArchiveExtension("game.Pkg"));
    EXPECT_FALSE(HasGameArchiveExtension("game.bin"));
    EXPECT_EQ(StripGameArchiveExtension(pkg), root / "game");
    EXPECT_EQ(StripGameArchiveExtension(zar), root / "game");
    EXPECT_EQ(StripGameArchiveExtension(folder), folder);
}

TEST_F(FileSysTest, MetadataOnlyPkg) {
    const auto pkg = root / "meta.pkg";
    WriteFile(pkg, MakeCnt(SceSysFiles()));
    auto backend = OpenGameBackend(pkg);
    ASSERT_NE(backend, nullptr);
    EXPECT_EQ(Text(*backend->ReadFile("sce_sys/param.json")), PARAM_JSON);
    EXPECT_EQ(*backend->ReadFile("sce_sys/icon0.png"), ICON);
    EXPECT_EQ(*backend->ReadFile("sce_sys/trophy2/trophy00.ucp"), TROPHY);
    EXPECT_TRUE(backend->IsDirectory("sce_sys/trophy2"));
    EXPECT_FALSE(backend->Exists("eboot.bin"));
    auto* pkg_backend = dynamic_cast<PkgBackend*>(backend.get());
    ASSERT_NE(pkg_backend, nullptr);
    EXPECT_FALSE(pkg_backend->HasGameFiles());
    EXPECT_EQ(pkg_backend->GameFilesProblem(), "The package holds metadata only.");

    // Read through a mount, as a game does.
    MntPoints mnt;
    mnt.Mount(pkg, "/app0", true);
    EXPECT_EQ(Text(*mnt.ReadFile("/app0/sce_sys/param.json")), PARAM_JSON);
    auto file = mnt.Open("/app0/sce_sys/icon0.png");
    ASSERT_NE(file, nullptr);
    std::vector<u8> buf(100);
    ASSERT_TRUE(file->Seek(1000, SeekOrigin::SetOrigin));
    ASSERT_EQ(file->Read(buf.data(), buf.size()), 100);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), ICON.begin() + 1000));
    std::set<std::string> listed;
    auto dir = mnt.OpenDir("/app0/sce_sys");
    ASSERT_NE(dir, nullptr);
    DirEntry entry;
    while (dir->Next(entry)) {
        listed.insert(entry.name);
    }
    EXPECT_EQ(listed, (std::set<std::string>{"icon0.png", "param.json", "trophy2"}));
}

TEST_F(FileSysTest, DebugPkgWithoutGameImage) {
    const auto pkg = root / "debug.pkg";
    WriteFile(pkg, MakeDebugPkg(MakeCnt(SceSysFiles())));
    auto backend = OpenGameBackend(pkg);
    ASSERT_NE(backend, nullptr);
    EXPECT_EQ(Text(*backend->ReadFile("sce_sys/param.json")), PARAM_JSON);
    auto* pkg_backend = dynamic_cast<PkgBackend*>(backend.get());
    ASSERT_NE(pkg_backend, nullptr);
    EXPECT_FALSE(pkg_backend->HasGameFiles());
    EXPECT_FALSE(pkg_backend->GameFilesProblem().empty());
}

// A homebrew package, as the SharpEmu demo's: unsigned and unencrypted, with a stored layout.
TEST_F(FileSysTest, HomebrewPkg) {
    const auto pkg = root / "homebrew.pkg";
    const std::vector<u8> eboot = Pattern(80000, 11);
    const std::vector<u8> data = Pattern(5000, 12);
    WriteFile(pkg,
              MakeHomebrewPkg(MakeCnt(SceSysFiles()), {{"eboot.bin", eboot}, {"data.bin", data}}));
    auto backend = OpenGameBackend(pkg);
    ASSERT_NE(backend, nullptr);
    auto* pkg_backend = dynamic_cast<PkgBackend*>(backend.get());
    ASSERT_NE(pkg_backend, nullptr);
    EXPECT_EQ(*backend->ReadFile("eboot.bin"), eboot) << pkg_backend->GameFilesProblem();
    EXPECT_TRUE(pkg_backend->HasGameFiles());
    EXPECT_EQ(*backend->ReadFile("data.bin"), data);
    EXPECT_EQ(Text(*backend->ReadFile("sce_sys/param.json")), PARAM_JSON);

    // Part of a file, across the outer filesystem's direct and indirect blocks.
    auto file = backend->Open("eboot.bin", Common::FS::FileAccessMode::Read);
    ASSERT_NE(file, nullptr);
    std::vector<u8> part(20000);
    EXPECT_EQ(file->Seek(40000, Common::FS::SeekOrigin::SetOrigin), true);
    EXPECT_EQ(file->Read(part.data(), part.size()), static_cast<s64>(part.size()));
    EXPECT_TRUE(std::equal(part.begin(), part.end(), eboot.begin() + 40000));
}

TEST_F(FileSysTest, PkgsThatCantBeOpened) {
    // A PS4 package.
    WriteFile(root / "ps4.pkg", MakeCnt(SceSysFiles(), /*content_type=*/0x1A));
    EXPECT_EQ(OpenGameBackend(root / "ps4.pkg"), nullptr);
    // Damaged headers.
    auto cnt = MakeCnt(SceSysFiles());
    cnt.resize(0x100);
    WriteFile(root / "short.pkg", cnt);
    EXPECT_EQ(OpenGameBackend(root / "short.pkg"), nullptr);
    auto bad_table = MakeCnt(SceSysFiles());
    PutBe32(bad_table, 0x10, 0x5000); // more entries than the file holds
    WriteFile(root / "table.pkg", bad_table);
    EXPECT_EQ(OpenGameBackend(root / "table.pkg"), nullptr);
    MntPoints mnt;
    EXPECT_EQ(mnt.CreateBackend(root / "table.pkg", true), nullptr);
    // Every entry pointing past the end: the package opens, the entries don't read.
    auto past = MakeCnt(SceSysFiles());
    for (u32 i = 1; i <= 3; ++i) {
        PutBe32(past, 0x5A0 + i * 0x20 + 0x10, 0x7FFFFFF0);
    }
    WriteFile(root / "past.pkg", past);
    auto backend = OpenGameBackend(root / "past.pkg");
    ASSERT_NE(backend, nullptr);
    EXPECT_FALSE(backend->ReadFile("sce_sys/param.json").has_value());
    EXPECT_EQ(backend->Open("sce_sys/param.json", FileAccessMode::Read), nullptr);
}

TEST_F(FileSysTest, PkgGameRoots) {
    fs::remove_all(folder);
    fs::remove(zar);
    const auto pkg = root / "game.pkg";
    WriteFile(pkg, MakeCnt(SceSysFiles()));
    // "game" finds "game.pkg" once there is no folder or .zar.
    EXPECT_EQ(ResolveGameRoot(root / "game"), pkg);
    EXPECT_EQ(ResolveGameRoot(pkg), pkg);
    EXPECT_EQ(Text(*ReadGameFile(root / "game", "sce_sys/param.json")), PARAM_JSON);
    EXPECT_EQ(GetGameRootSize(pkg), fs::file_size(pkg));
    MntPoints mnt;
    EXPECT_NE(mnt.CreateBackend(root / "game", true), nullptr);

    // A .zar of the same name comes first.
    MakeZarGame(zar);
    EXPECT_EQ(ResolveGameRoot(root / "game"), zar);

    const auto games = root / "games";
    fs::create_directories(games);
    fs::rename(pkg, games / "PPSA99901.pkg");
    const auto found = Common::FS::FindGameByID(games, "PPSA99901", 0);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, games / "PPSA99901.pkg");

    const auto saved = Common::FS::GetUserPath(Common::FS::PathType::CacheDir);
    fs::create_directories(root / "cache");
    Common::FS::SetUserPath(Common::FS::PathType::CacheDir, root / "cache");
    const auto extracted = ResolveGameFilePath(games / "PPSA99901.pkg", "sce_sys/icon0.png");
    Common::FS::SetUserPath(Common::FS::PathType::CacheDir, saved);
    ASSERT_TRUE(extracted.has_value());
    std::ifstream in{*extracted, std::ios::binary};
    EXPECT_EQ(std::vector<u8>(std::istreambuf_iterator<char>(in), {}), ICON);
}

// --- Mount points inside other mount points (shadPS4 #5784) ----------------------

TEST_F(FileSysTest, NestedMountsAreListed) {
    MntPoints mnt;
    mnt.Mount(folder, "/app0", true);
    fs::create_directories(root / "lib");
    WriteFile(root / "lib" / "libc.prx", {'x'});
    mnt.Mount(root / "lib", "/system/common/lib", true);
    mnt.Mount(root / "lib", "/app0/extra", true);

    const auto names = [&](std::string_view guest) {
        std::set<std::string> out;
        auto dir = mnt.OpenDir(guest);
        if (!dir) {
            return out;
        }
        DirEntry entry;
        while (dir->Next(entry)) {
            out.insert(entry.name + (entry.is_directory ? "/" : ""));
        }
        return out;
    };

    // The root shows the first part of each mount, not the whole path.
    EXPECT_EQ(names("/"), (std::set<std::string>{"app0/", "system/"}));
    // A folder that only exists on the way to a mount point.
    EXPECT_EQ(names("/system"), (std::set<std::string>{"common/"}));
    EXPECT_EQ(names("/system/common"), (std::set<std::string>{"lib/"}));
    EXPECT_EQ(names("/system/common/lib"), (std::set<std::string>{"libc.prx"}));
    // A mount point inside a mounted game shows up next to the game's own files.
    EXPECT_EQ(names("/app0"), (std::set<std::string>{"Data/", "eboot.bin", "extra/", "sce_sys/"}));
    EXPECT_EQ(mnt.OpenDir("/nothing"), nullptr);

    std::set<std::string> iterated;
    mnt.IterateDirectory("/system", [&](const fs::path& path, bool is_file) {
        iterated.insert(path.generic_string() + (is_file ? "" : "/"));
    });
    EXPECT_EQ(iterated, (std::set<std::string>{"/system/./", "/system/../", "/system/common/"}));
}

// --- Update, patch and mod overlays ----------------------------------------------

namespace {

// Leaves ignore_game_patches as it found it.
struct IgnoreGamePatches {
    explicit IgnoreGamePatches(bool ignore) {
        MntPoints::ignore_game_patches = ignore;
    }
    ~IgnoreGamePatches() {
        MntPoints::ignore_game_patches = false;
    }
};

std::vector<u8> Bytes(std::string_view text) {
    return {text.begin(), text.end()};
}

} // namespace

TEST_F(FileSysTest, OverlayNames) {
    using Core::FileSys::BaseGameFromOverlay;
    using Core::FileSys::OverlayPath;
    EXPECT_EQ(OverlayPath(root / "game", "-UPDATE"), root / "game-UPDATE");
    EXPECT_EQ(OverlayPath(root / "game.zar", "-mods"), root / "game-mods");
    EXPECT_EQ(OverlayPath(root / "game.PKG", "-patch"), root / "game-patch") << "packages too";
    EXPECT_EQ(BaseGameFromOverlay(root / "game-UPDATE"), root / "game");
    EXPECT_EQ(BaseGameFromOverlay(root / "game-patch.zar"), root / "game");
    EXPECT_EQ(BaseGameFromOverlay(root / "game-mods.pkg"), root / "game");
    EXPECT_EQ(BaseGameFromOverlay(root / "game"), std::nullopt);
    EXPECT_EQ(BaseGameFromOverlay(root / "-UPDATE"), std::nullopt) << "no base name";
}

TEST_F(FileSysTest, OverlaysComeBeforeTheGame) {
    WriteFile(root / "game-UPDATE" / "eboot.bin", Bytes("update"));
    WriteFile(root / "game-patch" / "eboot.bin", Bytes("patch"));
    WriteFile(root / "game-patch" / "Data" / "Empty.txt", Bytes("patch"));
    WriteFile(root / "game-mods" / "Data" / "Levels" / "Level1.bin", Bytes("mod"));
    MntPoints mnt;
    mnt.Mount(folder, "/app0", true);

    // Mods first, then the update (-UPDATE before -patch), then the game.
    EXPECT_EQ(mnt.ReadFile("/app0/Data/Levels/Level1.bin"), Bytes("mod"));
    EXPECT_EQ(mnt.ReadFile("/app0/eboot.bin"), Bytes("update"));
    EXPECT_EQ(mnt.ReadFile("/app0/Data/Empty.txt"), std::vector<u8>{}) << "not -patch's";
    EXPECT_EQ(mnt.ReadFile("/app0/sce_sys/param.json"), Bytes(PARAM_JSON));

    // Host paths: the first overlay with the file, or the one asked for.
    using Type = MntPoints::HostPathType;
    EXPECT_EQ(mnt.GetHostPath("/app0/eboot.bin"), root / "game-UPDATE" / "eboot.bin");
    EXPECT_EQ(mnt.GetHostPath("/app0/eboot.bin", nullptr, Type::Base), folder / "eboot.bin");
    EXPECT_EQ(mnt.GetHostPath("/app0/eboot.bin", nullptr, Type::Patch),
              root / "game-UPDATE" / "eboot.bin");
    EXPECT_EQ(mnt.GetHostPath("/app0", nullptr, Type::Mod), root / "game-mods");
    EXPECT_EQ(mnt.GetHostPath("/app0/Data/Levels/Level1.bin"),
              root / "game-mods" / "Data" / "Levels" / "Level1.bin");

    // Without -UPDATE, -patch is the update.
    fs::remove_all(root / "game-UPDATE");
    MntPoints again;
    again.Mount(folder, "/app0", true);
    EXPECT_EQ(again.ReadFile("/app0/eboot.bin"), Bytes("patch"));
    EXPECT_EQ(again.GetHostPath("/app0/eboot.bin", nullptr, Type::Patch),
              root / "game-patch" / "eboot.bin");
}

TEST_F(FileSysTest, IgnoringGamePatches) {
    WriteFile(root / "game-UPDATE" / "eboot.bin", Bytes("update"));
    WriteFile(root / "game-mods" / "Data" / "Levels" / "Level1.bin", Bytes("mod"));
    IgnoreGamePatches ignore{true};
    MntPoints mnt;
    mnt.Mount(folder, "/app0", true);
    EXPECT_EQ(mnt.ReadFile("/app0/eboot.bin"), EBOOT);
    EXPECT_EQ(mnt.GetHostPath("/app0/eboot.bin"), folder / "eboot.bin");
    EXPECT_EQ(mnt.ReadFile("/app0/Data/Levels/Level1.bin"), Bytes("mod")) << "mods still";
}

TEST_F(FileSysTest, OverlaysOnlyForTheGame) {
    WriteFile(root / "game-UPDATE" / "eboot.bin", Bytes("update"));
    MntPoints mnt;
    mnt.Mount(folder, "/data", true);
    EXPECT_EQ(mnt.ReadFile("/data/eboot.bin"), EBOOT);
    mnt.Mount(folder, "/hostapp", true);
    EXPECT_EQ(mnt.ReadFile("/hostapp/eboot.bin"), Bytes("update"));
}

TEST_F(FileSysTest, ArchivedGamesHaveOverlays) {
    WriteFile(root / "game-UPDATE" / "eboot.bin", Bytes("update"));
    MntPoints mnt;
    mnt.Mount(zar, "/app0", true);
    EXPECT_EQ(mnt.ReadFile("/app0/eboot.bin"), Bytes("update"));
    EXPECT_EQ(mnt.ReadFile("/app0/Data/Levels/Level1.bin"), LEVEL);
    std::set<std::string> names;
    mnt.IterateDirectory(
        "/app0", [&](const fs::path& path, bool) { names.insert(path.filename().string()); });
    EXPECT_TRUE(names.contains("eboot.bin") && names.contains("Data") && names.contains("sce_sys"));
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
    ASSERT_TRUE(emulator->Run(folder, {}));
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
    ASSERT_TRUE(emulator->Run(zar, {}));
    EXPECT_EQ(emulator->GetParam().GameId(), "PPSA99901");
    EXPECT_EQ(Common::Singleton<MntPoints>::Instance()->ReadFile("/app0/Data/Levels/Level1.bin"),
              LEVEL);
    EXPECT_NE(GameLog().find("Game id: PPSA99901 Title: Test Game"), std::string::npos);
}

TEST_F(RunTest, EbootInsideArchive) {
    ASSERT_TRUE(emulator->Run(zar / "eboot.bin", {}));
    EXPECT_NE(GameLog().find("Eboot: eboot.bin"), std::string::npos);
}

TEST_F(RunTest, MissingEbootInsideArchive) {
    EXPECT_FALSE(emulator->Run(zar / "missing.bin", {}));
    EXPECT_NE(GameLog().find("/app0/missing.bin does not exist"), std::string::npos);
}

TEST_F(RunTest, BrokenArchive) {
    WriteFile(root / "broken.zar", Pattern(5000, 9));
    EXPECT_FALSE(emulator->Run(root / "broken.zar", {}));
}

TEST_F(RunTest, MemoryFromParamJson) {
    // 1 GiB of flexible memory and a 128 MiB CPU page table.
    const std::string json = R"({"titleId": "PPSA99901", "kernel": {"flexibleMemorySize":)"
                             R"( 1073741824, "cpuPageTableSize": 134217728}})";
    WriteFile(folder / "sce_sys" / "param.json", {json.begin(), json.end()});
    ASSERT_TRUE(emulator->Run(folder, {}));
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
    EXPECT_FALSE(emulator->Run(folder, {}));
    EXPECT_NE(GameLog().find("more flexible memory and page tables than a PS5 game has"),
              std::string::npos);
}

TEST_F(RunTest, EbootDetails) {
    ASSERT_TRUE(emulator->Run(folder, {}));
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

// A game starts with player 1 logged in, as on shadPS4 with no controller; the other players
// log in with their controllers.
TEST_F(RunTest, OnlyPlayerOneIsLoggedIn) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run here";
    }
    UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
    UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
    ASSERT_TRUE(emulator->Run(folder, {}));
    const auto users = UserManagement.GetLoggedInUsers();
    ASSERT_NE(users[0], nullptr);
    EXPECT_EQ(users[0]->player_index, 1);
    for (int i = 1; i < 4; i++) {
        EXPECT_EQ(users[i], nullptr) << "player " << i + 1;
    }
    UserSettingsImpl::SetInstance(nullptr);
}

TEST_F(RunTest, PlayTimeFile) {
    const auto file = root / "play_time.txt";
    const auto text = [&] {
        std::ifstream in{file};
        return std::string{std::istreambuf_iterator<char>(in), {}};
    };
    using Core::PlayTime::Add;
    ASSERT_TRUE(Add(file, "PPSA00001", 59, 100)) << "makes the file";
    EXPECT_EQ(text(), "PPSA00001 0:00:59 100\n");
    ASSERT_TRUE(Add(file, "PPSA00002", 0, 200));
    ASSERT_TRUE(Add(file, "PPSA00001", 100 * 3600 + 61, 300));
    EXPECT_EQ(text(), "PPSA00001 100:02:00 300\nPPSA00002 0:00:00 200\n");
    // Lines that aren't its own stay, and one that is but can't be read starts again.
    const std::string broken = "what is this\r\nPPSA00001 soon 1\n\nPPSA00001X 0:00:01 5";
    WriteFile(file, {broken.begin(), broken.end()});
    ASSERT_TRUE(Add(file, "PPSA00001", 5, 400));
    EXPECT_EQ(text(), "what is this\nPPSA00001 0:00:05 400\n\nPPSA00001X 0:00:01 5\n");
    EXPECT_FALSE(Add(root / "missing" / "play_time.txt", "PPSA00001", 5, 400));
}

// The launcher's patches, before the eboot is loaded and after.
TEST_F(RunTest, MemoryPatches) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't be loaded in this build";
    }
    using Core::MemoryPatch;
    using Mask = MemoryPatch::Mask;
    using Bytes8 = std::vector<u8>;
    auto eboot = EbootModule();
    eboot.code.assign(0x100, 0xCC);
    const auto put = [&](u64 at, const Bytes8& bytes) {
        std::ranges::copy(bytes, eboot.code.begin() + at);
    };
    put(0x20, {0x48, 0x89, 0xC8, 0x48, 0xFF, 0xC0});
    // rdtsc, shl rdx, 32, or rax, rdx, ret: patched for the host.
    const Bytes8 rdtsc{0x0F, 0x31, 0x48, 0xC1, 0xE2, 0x20, 0x48, 0x09, 0xD0, 0xC3};
    put(0x40, rdtsc);
    put(0x70, {0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47});
    WriteFile(folder / "eboot.bin", eboot.Build());

    u64 base = 0;
    const auto run = [&] {
        ASSERT_TRUE(emulator->Run(folder, {}));
        base = Core::CurProc().p_dynlib.libprogram->image_base;
    };
    const auto at = [&](u64 offset, size_t size) {
        const auto* const memory = reinterpret_cast<const u8*>(base + offset);
        return Bytes8(memory, memory + size);
    };
    const auto offset = [](const char* name, const char* address, const char* value) {
        return MemoryPatch{.name = name, .address = address, .value = value, .is_offset = true};
    };
    using Core::MemoryPatcher::Add;
    using TestElf::Ps5Module;

    Add(offset("offset", "0x60", "112233"));
    Add({.name = "address", .address = "400064", .value = "01020304", .little_endian = true});
    Add({.name = "pattern",
         .address = "48 89 ?? 48 FF",
         .value = "4831C0",
         .mask = Mask::Pattern,
         .mask_offset = 3});
    Add({.name = "jump",
         .address = "41 42 43",
         .value = "9091",
         .target = "CC CC CC CC CC CC CC",
         .size = "6",
         .mask = Mask::PatternJump});
    Add(offset("read-only data", "4080", "ABCD"));
    Add(offset("RELRO", "8010", "56"));
    Add(offset("memory without file data", "D000", "77"));
    Add(offset("the code's last page", "3FF0", "92"));
    // These are left out.
    Add(offset("odd", "0x20", "123"));
    Add(offset("text", "0x20", "zz"));
    Add(offset("empty", "0x20", ""));
    Add(offset("no address", "", "90"));
    Add(offset("across the code's end", "0x3FFF", "9090"));
    Add(offset("far", "FFFFFFFFFFFFFF00", "90"));
    Add({.name = "below", .address = "20", .value = "90"});
    Add({.name = "not there", .address = "12 34 56", .value = "90", .mask = Mask::Pattern});
    Add({.name = "any", .address = "?? ??", .value = "90", .mask = Mask::Pattern});
    Add({.name = "short jump",
         .address = "48 89",
         .value = "90",
         .target = "CC CC",
         .size = "4",
         .mask = Mask::PatternJump});
    run();
    EXPECT_EQ(at(0x60, 8), (Bytes8{0x11, 0x22, 0x33, 0xCC, 0x04, 0x03, 0x02, 0x01}));
    EXPECT_EQ(at(0x20, 6), (Bytes8{0x48, 0x89, 0xC8, 0x48, 0x31, 0xC0}));
    // To the start, which is free, and back after the 6 bytes.
    EXPECT_EQ(at(0x70, 7), (Bytes8{0xE9, 0x8B, 0xFF, 0xFF, 0xFF, 0x90, 0x47}));
    EXPECT_EQ(at(0, 8), (Bytes8{0x90, 0x91, 0xE9, 0x6F, 0x00, 0x00, 0x00, 0xCC}));
    EXPECT_EQ(at(0x4080, 2), (Bytes8{0xAB, 0xCD}));
    EXPECT_EQ(at(0x8010, 2), (Bytes8{0x56, 0xAA}));
    EXPECT_EQ(at(0xD000, 2), (Bytes8{0x77, 0x00}));
    EXPECT_EQ(at(0x3FFF, 1), Bytes8{0x00});
    EXPECT_EQ(at(0x3FF0, 1), Bytes8{0x92});
    auto log = GameLog();
    for (const char* name : {"odd", "text", "empty", "no address", "across the code's end", "far",
                             "below", "not there", "any", "short jump"}) {
        EXPECT_NE(log.find("Patch \"" + std::string{name} + "\" isn't applied"), std::string::npos)
            << name;
    }

    // Loaded: the code and some of the data are read-only now.
    Add(offset("live code", "60", "445566"));
    EXPECT_EQ(at(0x60, 4), (Bytes8{0x44, 0x55, 0x66, 0xCC}));
    Add(offset("live read-only data", "4080", "EF"));
    EXPECT_EQ(at(0x4080, 2), (Bytes8{0xEF, 0xCD}));
    Add(offset("live RELRO", "8000", "12"));
    EXPECT_EQ(at(0x8000, 2), (Bytes8{0x12, 0xAA}));
    Add(offset("live data", "C000", "34"));
    EXPECT_EQ(at(0xC000, 2), (Bytes8{0x34, 0xAA}));

    // What was patched for the host is replaced as a whole or not at all.
    const auto patched = at(0x40, 10);
    ASSERT_EQ(patched[0], 0xE9);
    Add(offset("its end", "42", "90"));
    Add(offset("its start", "3E", "909090"));
    EXPECT_EQ(at(0x40, 10), patched);
    EXPECT_EQ(at(0x3E, 2), (Bytes8{0xCC, 0xCC}));
    Add(offset("all of it", "40", "90909090909090909090"));
    EXPECT_EQ(at(0x40, 10), Bytes8(10, 0x90));
    Add(offset("a part, now", "42", "91"));
    EXPECT_EQ(at(0x42, 1), Bytes8{0x91});

    // One for the next game waits for it, and it doesn't get the last one's.
    NewEmulator();
    Add(offset("next", "62", "99"));
    run();
    EXPECT_EQ(at(0x60, 4), (Bytes8{0xCC, 0xCC, 0x99, 0xCC}));
}

// The game's own settings are read before its log starts, and the next game doesn't keep them.
TEST_F(RunTest, GamesOwnSettings) {
    const auto saved_custom = Common::FS::GetUserPath(Common::FS::PathType::CustomConfigs);
    fs::create_directories(root / "custom_configs");
    Common::FS::SetUserPath(Common::FS::PathType::CustomConfigs, root / "custom_configs");
    const auto own = root / "custom_configs" / "PPSA99901.json";
    const std::string json = R"({"Log": {"separate": true}, "GPU": {"window_width": 1920}})";
    WriteFile(own, {json.begin(), json.end()});

    ASSERT_TRUE(emulator->Run(folder, {}));
    EXPECT_EQ(EmulatorSettings.GetWindowWidth(), 1920u);
    Common::Log::Flush();
    std::ifstream in{root / "log" / "PPSA99901.log"};
    const std::string log{std::istreambuf_iterator<char>(in), {}};
    EXPECT_NE(log.find("Game's own settings: true"), std::string::npos) << log;

    fs::remove(own);
    NewEmulator();
    ASSERT_TRUE(emulator->Run(folder, {}));
    EXPECT_EQ(EmulatorSettings.GetWindowWidth(), 1280u);
    EXPECT_NE(GameLog().find("Game's own settings: false"), std::string::npos);
    Common::FS::SetUserPath(Common::FS::PathType::CustomConfigs, saved_custom);
}

// The shaders a game creates are dumped in a folder named for its title ID.
TEST_F(RunTest, ShaderDumpsGoInTheGamesFolder) {
    ASSERT_TRUE(emulator->Run(folder, {}));
    const auto saved_shader_dir = Common::FS::GetUserPath(Common::FS::PathType::ShaderDir);
    fs::create_directories(root / "shader");
    Common::FS::SetUserPath(Common::FS::PathType::ShaderDir, root / "shader");

    EmulatorSettings.SetDumpShaders(true);
    alignas(256) u32 code[16]{0xBE8003FF, 1, 2, 3};
    Libraries::Agc::Shader shader{};
    shader.type = static_cast<u8>(Libraries::Agc::ShaderType::Ps);
    shader.code = code;
    shader.shader_size = sizeof(code);
    Libraries::Agc::OnShaderCreated(shader);
    EmulatorSettings.SetDumpShaders(false);
    Common::FS::SetUserPath(Common::FS::PathType::ShaderDir, saved_shader_dir);

    const auto name = Libraries::Agc::ShaderName(
        shader.type,
        Libraries::Agc::ShaderProgramHash({reinterpret_cast<const u8*>(code), sizeof(code)}));
    EXPECT_TRUE(fs::exists(root / "shader" / "dumps" / "PPSA99901" / (name + ".bin")));
    EXPECT_TRUE(fs::exists(root / "shader" / "dumps" / "PPSA99901" / (name + ".txt")));
    EXPECT_FALSE(fs::exists(root / "shader" / "dumps" / (name + ".bin"))) << "not beside it";
}

TEST_F(RunTest, EbootWithoutProcParam) {
    auto eboot = EbootModule();
    eboot.options.procparam = false;
    WriteFile(folder / "eboot.bin", eboot.Build());
    ASSERT_TRUE(emulator->Run(folder, {}));
    EXPECT_EQ(Common::ElfInfo::Instance().CompiledSdkVer(), 0u);
}

TEST_F(RunTest, DecryptedSelfEboot) {
    WriteFile(folder / "eboot.bin", TestElf::WrapInSelf(EBOOT));
    ASSERT_TRUE(emulator->Run(folder, {}));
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
        ASSERT_TRUE(emulator->Run(folder, {}));
        ASSERT_TRUE(Common::ElfInfo::Instance().IsInitialized());

        NewEmulator();
        WriteFile(folder / "eboot.bin", test.eboot);
        EXPECT_FALSE(emulator->Run(folder, {})) << test.message;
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
        ASSERT_TRUE(emulator->Run(folder, {})) << run;
        const Core::LibraryInfo* eboot = emulator->GetEboot();
        ASSERT_NE(eboot, nullptr);
        ASSERT_TRUE(eboot->IsValid());
        const VAddr base = eboot->image_base;
        EXPECT_EQ(eboot->GetEntryAddr(), base + TestElf::ENTRY);
        EXPECT_EQ(*reinterpret_cast<const u8*>(base + 1), TestElf::CodeByte(1));
        EXPECT_EQ(eboot->proc_param_virtual_addr, base + 0x4000);
        EXPECT_EQ(*reinterpret_cast<const u32*>(base + 0x4000 + 0x14), 0x02000009u);
        EXPECT_NE(GameLog().find(fmt::format("Loaded /app0/eboot.bin at {:#x}", base)),
                  std::string::npos);
        EXPECT_NE(GameLog().find("It needs 0 modules"), std::string::npos);
        EXPECT_NE(GameLog().find("Initializing HLE libraries"), std::string::npos);
        // execve loaded libkernel too.
        ASSERT_NE(emulator->GetProcess(), nullptr);
        EXPECT_NE(emulator->GetProcess()->p_dynlib.libkernel, nullptr);
    }
}

TEST_F(RunTest, EbootThatCantBeLoaded) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    ASSERT_TRUE(emulator->Run(folder, {}));
    auto eboot = EbootModule();
    eboot.drop = {6}; // DT_SYMTAB
    NewEmulator();
    WriteFile(folder / "eboot.bin", eboot.Build());
    EXPECT_FALSE(emulator->Run(folder, {}));
    EXPECT_EQ(emulator->GetEboot(), nullptr);
    EXPECT_NE(GameLog().find("Can't load /app0/eboot.bin"), std::string::npos);
    EXPECT_EQ(Core::Memory::Instance()->GetAvailableFlexibleSize(),
              Core::Memory::Instance()->GetTotalFlexibleSize());
}

// The game's modules are loaded and linked when it starts, by libkernel's process entry: here,
// as it does it first.
TEST_F(RunTest, NeededModules) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    auto module = EbootModule();
    module.needed = {"libGame.prx", "libSceSystem.prx"};
    const auto eboot = module.Build();
    TestElf::Ps5Module library;
    library.options.type = 0xFE18;
    library.name = "libGame";
    const auto game_lib = library.Build();

    // From a folder and from an archive, with the name's letter case as the folder has it.
    WriteFile(folder / "eboot.bin", eboot);
    WriteFile(folder / "sce_module" / "LIBGAME.PRX", game_lib);
    WriteFile(root / "modules.zar",
              PackZar({{"eboot.bin", eboot}, {"sce_module/libGame.prx", game_lib}}));
    for (const auto& game : {folder, root / "modules.zar"}) {
        ASSERT_TRUE(emulator->Run(game, {})) << game;
        auto* process = emulator->GetProcess();
        ASSERT_NE(process, nullptr);
        ASSERT_EQ(Core::SysDynlibProcessNeededAndRelocate(*process), Core::KernelError::Ok);
        const auto& objects = process->p_dynlib.objects;
        const auto lib = std::ranges::find(objects, "libGame.prx", &Core::LibraryInfo::name);
        ASSERT_NE(lib, objects.end()) << game;
        EXPECT_EQ(lib->lib_path, "/app0/sce_module/libGame.prx");
        EXPECT_NE(GameLog().find("It needs 2 modules: libGame.prx, libSceSystem.prx"),
                  std::string::npos);
        EXPECT_NE(GameLog().find("Loaded /app0/sce_module/libGame.prx at 0x"), std::string::npos);
        EXPECT_NE(GameLog().find("Left to HLE: libSceSystem.prx"), std::string::npos);
        NewEmulator();
    }
}

TEST_F(RunTest, TheGameIsLetGo) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
    }
    auto* memory = Core::Memory::Instance();
    auto module = EbootModule();
    module.needed = {"libGame.prx"};
    TestElf::Ps5Module library;
    library.options.type = 0xFE18;
    library.name = "libGame";
    WriteFile(folder / "eboot.bin", module.Build());
    WriteFile(folder / "sce_module" / "libGame.prx", library.Build());
    const auto count = [](const Core::Proc& process) {
        return std::ranges::distance(process.p_dynlib.objects);
    };
    ASSERT_TRUE(emulator->Run(folder, {}));
    auto* process = emulator->GetProcess();
    ASSERT_EQ(process, &Core::CurProc()) << "the emulator's process";
    ASSERT_EQ(Core::SysDynlibProcessNeededAndRelocate(*process), Core::KernelError::Ok);
    EXPECT_EQ(count(*process), 4) << "the eboot, libkernel, libSceLibcInternal and libGame";

    // Running again starts from nothing.
    ASSERT_TRUE(emulator->Run(folder, {}));
    EXPECT_EQ(count(*process), 3) << "the first run's modules are gone";

    emulator.reset();
    EXPECT_EQ(count(Core::CurProc()), 0);
    EXPECT_EQ(memory->GetAvailableFlexibleSize(), memory->GetTotalFlexibleSize());
}

TEST_F(RunTest, NoParamJson) {
    fs::remove(folder / "sce_sys" / "param.json");
    ASSERT_TRUE(emulator->Run(folder, {}));
    EXPECT_EQ(emulator->GetParam().GameId(), "");
}

TEST_F(RunTest, PkgWithoutGameFiles) {
    const auto pkg = root / "PPSA99901.pkg";
    WriteFile(pkg, MakeCnt(SceSysFiles()));
    EXPECT_FALSE(emulator->Run(pkg, {}));
    const auto log = GameLog();
    EXPECT_NE(log.find("only sce_sys is readable"), std::string::npos) << log;
    EXPECT_NE(log.find("/app0/eboot.bin does not exist"), std::string::npos) << log;
}

TEST_F(RunTest, TheGameGetsStandardHandles) {
    auto* handles = Common::Singleton<HandleTable>::Instance();
    handles->Reset();
    ASSERT_TRUE(emulator->Run(folder, {}));
    for (s32 fd = 0; fd < 3; ++fd) {
        ASSERT_NE(handles->GetFile(fd), nullptr) << fd;
        EXPECT_EQ(handles->GetFile(fd)->type, FileType::Device) << fd;
    }
    EXPECT_EQ(handles->GetFile(0)->m_guest_name, "/dev/stdin");
    EXPECT_EQ(handles->GetFile(2)->m_guest_name, "/dev/stderr");
    EXPECT_EQ(handles->GetFile(3), nullptr);

    // Running again starts over, and so does letting the game go.
    ASSERT_TRUE(emulator->Run(folder, {}));
    EXPECT_EQ(handles->GetFile(3), nullptr) << "no second set of standard handles";
    emulator.reset();
    EXPECT_EQ(handles->GetFile(0), nullptr);
}

// --- The kernel's file functions, through their NIDs -----------------------------

namespace {

using OpenFn = s32(PS5_SYSV_ABI*)(const char*, s32, u16);
using CloseFn = s32(PS5_SYSV_ABI*)(s32);
using ReadFn = s64(PS5_SYSV_ABI*)(s32, void*, u64);
using WriteFn = s64(PS5_SYSV_ABI*)(s32, const void*, u64);
using PreadFn = s64(PS5_SYSV_ABI*)(s32, void*, u64, s64);
using IovFn = s64(PS5_SYSV_ABI*)(s32, const Libraries::Kernel::ProsperoKernelIovec*, s32);
using PIovFn = s64(PS5_SYSV_ABI*)(s32, const Libraries::Kernel::ProsperoKernelIovec*, s32, s64);
using LseekFn = s64(PS5_SYSV_ABI*)(s32, s64, s32);
using StatFn = s32(PS5_SYSV_ABI*)(const char*, Libraries::Kernel::ProsperoKernelStat*);
using FstatFn = s32(PS5_SYSV_ABI*)(s32, Libraries::Kernel::ProsperoKernelStat*);
using TruncateFn = s32(PS5_SYSV_ABI*)(const char*, s64);
using FtruncateFn = s32(PS5_SYSV_ABI*)(s32, s64);
using FdFn = s32(PS5_SYSV_ABI*)(s32);
using PathFn = s32(PS5_SYSV_ABI*)(const char*);
using MkdirFn = s32(PS5_SYSV_ABI*)(const char*, u16);
using RenameFn = s32(PS5_SYSV_ABI*)(const char*, const char*);
using AccessFn = s32(PS5_SYSV_ABI*)(const char*, s32);

constexpr s32 O_RDONLY = 0;
constexpr s32 O_WRONLY = 1;
constexpr s32 O_RDWR = 2;
constexpr s32 O_APPEND = 0x8;
constexpr s32 O_CREAT = 0x200;
constexpr s32 O_TRUNC = 0x400;
constexpr s32 O_EXCL = 0x800;
constexpr s32 O_DIRECTORY = 0x20000;
constexpr s32 SEEK_SET_ = 0;
constexpr s32 SEEK_CUR_ = 1;
constexpr s32 SEEK_END_ = 2;

// The PROSPERO error sce* functions give for a POSIX one.
constexpr s32 Prospero(s32 posix) {
    return static_cast<s32>(0x80020000u + static_cast<u32>(posix));
}

// /app0 is the game, read-only; /data a writable folder.
class KernelFileTest : public FileSysTest {
protected:
    void SetUp() override {
        FileSysTest::SetUp();
        saved_log = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        fs::create_directories(root / "log");
        Common::FS::SetUserPath(Common::FS::PathType::LogDir, root / "log");
        // Before a game: no switch to the game's log.
        Common::Log::Setup("kernel_file_test.txt");
        data = root / "data";
        fs::create_directories(data);
        mnt->Mount(folder, "/app0", true);
        mnt->Mount(data, "/data", false);
        handles->Reset();
        handles->CreateStdHandles();
        Libraries::InitHLELibs(hle);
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
        const auto* module = hle.FindModule("libkernel");
        if (module != nullptr) {
            for (const auto& lib : module->libraries) {
                if (lib.name != library) {
                    continue;
                }
                for (const auto& entry : lib.exports) {
                    if (std::strcmp(entry.nid, nid) == 0) {
                        return reinterpret_cast<F>(entry.address);
                    }
                }
            }
        }
        ADD_FAILURE() << nid << " isn't in " << library;
        return nullptr;
    }

    static s32 Errno() {
        return *Libraries::Kernel::__Error();
    }

    // -1 and this errno, which is cleared.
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

    static std::vector<u8> HostFile(const fs::path& path) {
        std::ifstream in{path, std::ios::binary};
        return {std::istreambuf_iterator<char>(in), {}};
    }

    // sceKernel*: PROSPERO errors.
    OpenFn Open() {
        return Fn<OpenFn>("1G3lF1Gg1k8");
    }
    CloseFn Close() {
        return Fn<CloseFn>("UK2Tl2DWUns");
    }
    ReadFn Read() {
        return Fn<ReadFn>("Cg4srZ6TKbU");
    }
    WriteFn Write() {
        return Fn<WriteFn>("4wSze92BhLI");
    }
    LseekFn Lseek() {
        return Fn<LseekFn>("oib76F-12fk");
    }
    PreadFn Pread() {
        return Fn<PreadFn>("+r3rMFwItV4");
    }
    PreadFn Pwrite() {
        return Fn<PreadFn>("nKWi-N2HBV4");
    }
    IovFn Readv() {
        return Fn<IovFn>("QqxBetgJH+g");
    }
    IovFn Writev() {
        return Fn<IovFn>("kAt6VDbHmro");
    }
    PIovFn Preadv() {
        return Fn<PIovFn>("yTj62I7kw4s");
    }
    PIovFn Pwritev() {
        return Fn<PIovFn>("mBd4AfLP+u8");
    }
    StatFn Stat() {
        return Fn<StatFn>("eV9wAD2riIA");
    }
    FstatFn Fstat() {
        return Fn<FstatFn>("kBwCPsYX-m4");
    }
    TruncateFn Truncate() {
        return Fn<TruncateFn>("WlyEA-sLDf0");
    }
    FtruncateFn Ftruncate() {
        return Fn<FtruncateFn>("VW3TVZiM4-E");
    }
    FdFn Fsync() {
        return Fn<FdFn>("fTx66l5iWIA");
    }
    MkdirFn Mkdir() {
        return Fn<MkdirFn>("1-LFLmRFxxM");
    }
    PathFn Rmdir() {
        return Fn<PathFn>("naInUjYt3so");
    }
    PathFn Unlink() {
        return Fn<PathFn>("AUXVxWeJU-A");
    }
    RenameFn Rename() {
        return Fn<RenameFn>("52NcYU9+lEo");
    }
    PathFn CheckReachability() {
        return Fn<PathFn>("uWyW3v98sU4");
    }

    // POSIX: -1 and errno.
    OpenFn PosixOpen() {
        return Fn<OpenFn>("wuCroIGjt2g", "libScePosix");
    }
    OpenFn UnderscoreOpen() {
        return Fn<OpenFn>("6c3rCVE-fTU");
    }
    CloseFn PosixClose() {
        return Fn<CloseFn>("bY-PO6JhzhQ", "libScePosix");
    }
    ReadFn PosixRead() {
        return Fn<ReadFn>("AqBioC2vF3I", "libScePosix");
    }
    WriteFn PosixWrite() {
        return Fn<WriteFn>("FN4gaPmuFV8", "libScePosix");
    }
    WriteFn UnderscoreWrite() {
        return Fn<WriteFn>("FxVZqBAA7ks");
    }
    IovFn PosixWritev() {
        return Fn<IovFn>("Z2aKdxzS4KE");
    }
    LseekFn PosixLseek() {
        return Fn<LseekFn>("Oy6IpwgtYOk", "libScePosix");
    }
    StatFn PosixStat() {
        return Fn<StatFn>("E6ao34wPw+U", "libScePosix");
    }
    StatFn PosixLstat() {
        return Fn<StatFn>("DRGXpDDh8Ng");
    }
    FstatFn PosixFstat() {
        return Fn<FstatFn>("mqQMh1zPPT8", "libScePosix");
    }
    PathFn PosixRmdir() {
        return Fn<PathFn>("c7ZnT7V1B98", "libScePosix");
    }
    MkdirFn PosixMkdir() {
        return Fn<MkdirFn>("JGMio+21L4c", "libScePosix");
    }
    PathFn PosixUnlink() {
        return Fn<PathFn>("VAzswvTOCzI", "libScePosix");
    }
    RenameFn PosixRename() {
        return Fn<RenameFn>("NN01qLRhiqU", "libScePosix");
    }
    TruncateFn PosixTruncate() {
        return Fn<TruncateFn>("ayrtszI7GBg", "libScePosix");
    }
    FdFn PosixFsync() {
        return Fn<FdFn>("juWbTNM+8hw", "libScePosix");
    }
    AccessFn Access(const char* library = "libkernel") {
        return Fn<AccessFn>("8vE6Z6VEYyk", library);
    }

    Core::FileSys::MntPoints* mnt = Common::Singleton<MntPoints>::Instance();
    Core::FileSys::HandleTable* handles = Common::Singleton<HandleTable>::Instance();
    Libraries::HleModuleRegistry hle;
    fs::path data;
    fs::path saved_log;
};

} // namespace

TEST_F(KernelFileTest, ReadsAGameFile) {
    const s32 fd = Open()("/app0/Data/Levels/Level1.bin", O_RDONLY, 0);
    ASSERT_EQ(fd, 3) << "the first after stdin, stdout and stderr";

    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Fstat()(fd, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_size, static_cast<s64>(LEVEL.size()));
    EXPECT_EQ(st.st_mode & 0170000, 0100000) << "a regular file";

    std::vector<u8> got(1000);
    ASSERT_EQ(Read()(fd, got.data(), got.size()), 1000);
    EXPECT_TRUE(std::equal(got.begin(), got.end(), LEVEL.begin()));

    EXPECT_EQ(Lseek()(fd, 100'000, SEEK_SET_), 100'000);
    ASSERT_EQ(Read()(fd, got.data(), got.size()), 1000);
    EXPECT_TRUE(std::equal(got.begin(), got.end(), LEVEL.begin() + 100'000));
    EXPECT_EQ(Lseek()(fd, -10, SEEK_CUR_), 100'990);

    // pread and preadv leave the position alone.
    ASSERT_EQ(Pread()(fd, got.data(), 10, 5), 10);
    EXPECT_TRUE(std::equal(got.begin(), got.begin() + 10, LEVEL.begin() + 5));
    u8 a[3]{}, b[4]{};
    Libraries::Kernel::ProsperoKernelIovec two[] = {{a, sizeof(a)}, {b, sizeof(b)}};
    ASSERT_EQ(Preadv()(fd, two, 2, 20), 7);
    EXPECT_EQ(a[0], LEVEL[20]);
    EXPECT_EQ(b[3], LEVEL[26]);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_CUR_), 100'990);

    // readv fills one buffer after the other.
    ASSERT_EQ(Readv()(fd, two, 2), 7);
    EXPECT_EQ(a[0], LEVEL[100'990]);
    EXPECT_EQ(b[0], LEVEL[100'993]);

    // Reads stop at the end.
    EXPECT_EQ(Lseek()(fd, -4, SEEK_END_), static_cast<s64>(LEVEL.size()) - 4);
    EXPECT_EQ(Read()(fd, got.data(), got.size()), 4);
    EXPECT_EQ(Read()(fd, got.data(), got.size()), 0);

    EXPECT_EQ(Close()(fd), PROSPERO_OK);
    EXPECT_EQ(Close()(fd), Prospero(POSIX_EBADF)) << "closed already";
    EXPECT_EQ(Read()(fd, got.data(), 1), Prospero(POSIX_EBADF));
}

TEST_F(KernelFileTest, WritesInAWritableMount) {
    // As Dreaming Sarah does: read and write, create and truncate.
    const s32 fd = Open()("/data/save.bin", O_RDWR | O_CREAT | O_TRUNC, 0777);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(Write()(fd, "hello world", 11), 11);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    char got[16]{};
    EXPECT_EQ(Read()(fd, got, sizeof(got)), 11);
    EXPECT_STREQ(got, "hello world");

    // pwrite and pwritev don't move the position.
    char upper[] = "HELLO";
    EXPECT_EQ(Pwrite()(fd, upper, 5, 0), 5);
    char comma[] = ",", space[] = " ";
    Libraries::Kernel::ProsperoKernelIovec parts[] = {{comma, 1}, {space, 1}};
    EXPECT_EQ(Pwritev()(fd, parts, 2, 5), 2);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_CUR_), 11);
    char more[] = "!!";
    Libraries::Kernel::ProsperoKernelIovec bang[] = {{more, 1}, {more + 1, 1}};
    EXPECT_EQ(Writev()(fd, bang, 2), 2);
    EXPECT_EQ(Fsync()(fd), PROSPERO_OK);
    EXPECT_EQ(Text(HostFile(data / "save.bin")), "HELLO, orld!!");

    EXPECT_EQ(Ftruncate()(fd, 5), PROSPERO_OK);
    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Fstat()(fd, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_size, 5);
    EXPECT_EQ(Close()(fd), PROSPERO_OK);

    ASSERT_EQ(Stat()("/data/save.bin", &st), PROSPERO_OK);
    EXPECT_EQ(st.st_size, 5);
    EXPECT_EQ(Truncate()("/data/save.bin", 2), PROSPERO_OK);
    EXPECT_EQ(Text(HostFile(data / "save.bin")), "HE");

    // Opening again with O_TRUNC empties it; without, it's kept.
    const s32 again = Open()("/data/save.bin", O_WRONLY | O_TRUNC, 0);
    ASSERT_GE(again, 3);
    EXPECT_EQ(Close()(again), PROSPERO_OK);
    EXPECT_EQ(fs::file_size(data / "save.bin"), 0u);

    EXPECT_EQ(Unlink()("/data/save.bin"), PROSPERO_OK);
    EXPECT_FALSE(fs::exists(data / "save.bin"));
    EXPECT_EQ(Stat()("/data/save.bin", &st), Prospero(POSIX_ENOENT));
}

TEST_F(KernelFileTest, AppendWritesAtTheEnd) {
    WriteFile(data / "log.txt", {'a', 'b'});
    const s32 fd = Open()("/data/log.txt", O_RDWR | O_APPEND, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    EXPECT_EQ(Write()(fd, "c", 1), 1);
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
    EXPECT_EQ(Text(HostFile(data / "log.txt")), "abc");
}

TEST_F(KernelFileTest, Directories) {
    EXPECT_EQ(Mkdir()("/data/saves", 0777), PROSPERO_OK);
    EXPECT_TRUE(fs::is_directory(data / "saves"));
    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Stat()("/data/saves", &st), PROSPERO_OK);
    EXPECT_EQ(st.st_mode & 0170000, 0040000);
    ASSERT_EQ(Stat()("/app0/Data/Levels/Level1.bin", &st), PROSPERO_OK);
    EXPECT_EQ(st.st_mode & 0170000, 0100000);
    EXPECT_EQ(st.st_size, static_cast<s64>(LEVEL.size()));

    // A directory opens, with or without O_DIRECTORY, reads its entries and closes.
    const s32 fd = Open()("/app0/Data", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    ASSERT_EQ(Fstat()(fd, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_mode & 0170000, 0040000);
    char c;
    EXPECT_EQ(Read()(fd, &c, 1), 1);
    EXPECT_EQ(Write()(fd, &c, 1), Prospero(POSIX_EISDIR));
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
    const s32 dir = Open()("/data/saves", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_GE(dir, 3);
    EXPECT_EQ(Close()(dir), PROSPERO_OK);

    // Renames, of files and directories.
    WriteFile(data / "saves" / "a.bin", {1, 2, 3});
    EXPECT_EQ(Rename()("/data/saves/a.bin", "/data/b.bin"), PROSPERO_OK);
    EXPECT_EQ(HostFile(data / "b.bin"), (std::vector<u8>{1, 2, 3}));
    EXPECT_EQ(Rename()("/data/saves", "/data/old"), PROSPERO_OK);
    EXPECT_TRUE(fs::is_directory(data / "old"));
    EXPECT_EQ(Rename()("/data/old", "/data/old/inside"), Prospero(POSIX_EINVAL));

    EXPECT_EQ(Rmdir()("/data/old"), PROSPERO_OK);
    EXPECT_FALSE(fs::exists(data / "old"));
}

TEST_F(KernelFileTest, Errors) {
    Libraries::Kernel::ProsperoKernelStat st{};
    char c = 0;
    EXPECT_EQ(Open()("/app0/missing.bin", O_RDONLY, 0), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Open()(nullptr, O_RDONLY, 0), Prospero(POSIX_EFAULT));
    EXPECT_EQ(Open()("", O_RDONLY, 0), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Open()(std::string(1100, 'a').c_str(), O_RDONLY, 0), Prospero(POSIX_ENAMETOOLONG));
    EXPECT_EQ(Open()("/app0/eboot.bin", 3, 0), Prospero(POSIX_EINVAL)) << "no such access mode";
    EXPECT_EQ(Open()("/app0/eboot.bin", O_RDONLY | O_TRUNC, 0), Prospero(POSIX_EINVAL));

    // /app0 is read-only.
    EXPECT_EQ(Open()("/app0/eboot.bin", O_WRONLY, 0), Prospero(POSIX_EROFS));
    EXPECT_EQ(Open()("/app0/eboot.bin", O_RDWR, 0), Prospero(POSIX_EROFS));
    EXPECT_EQ(Open()("/app0/new.bin", O_WRONLY | O_CREAT, 0), Prospero(POSIX_EROFS));
    EXPECT_EQ(Mkdir()("/app0/new", 0777), Prospero(POSIX_EROFS));
    EXPECT_EQ(Unlink()("/app0/eboot.bin"), Prospero(POSIX_EROFS));
    EXPECT_EQ(Truncate()("/app0/eboot.bin", 0), Prospero(POSIX_EROFS));
    EXPECT_EQ(Rename()("/app0/eboot.bin", "/data/eboot.bin"), Prospero(POSIX_EROFS));
    WriteFile(data / "file.bin", {1});
    EXPECT_EQ(Rename()("/data/file.bin", "/app0/file.bin"), Prospero(POSIX_EROFS));
    EXPECT_EQ(Access()("/app0/eboot.bin", Libraries::Kernel::PROSPERO_KERNEL_W_OK), -1);
    EXPECT_EQ(Errno(), POSIX_EROFS);

    // What's there already, and what isn't.
    EXPECT_EQ(Open()("/data/file.bin", O_RDWR | O_CREAT | O_EXCL, 0), Prospero(POSIX_EEXIST));
    EXPECT_EQ(Mkdir()("/data", 0777), Prospero(POSIX_EEXIST));
    EXPECT_EQ(Open()("/data/none/file.bin", O_RDWR | O_CREAT, 0), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Open()("/data/file.bin/x", O_RDWR | O_CREAT, 0), Prospero(POSIX_ENOTDIR));
    EXPECT_EQ(Mkdir()("/data/none/dir", 0777), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Stat()("/data/none", &st), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Unlink()("/data/none"), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Rmdir()("/data/none"), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Rename()("/data/none", "/data/other"), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Truncate()("/data/none", 0), Prospero(POSIX_ENOENT));

    // Files and directories in each other's place.
    EXPECT_EQ(Open()("/app0/Data", O_RDWR, 0), Prospero(POSIX_EISDIR));
    EXPECT_EQ(Open()("/app0/eboot.bin", O_RDONLY | O_DIRECTORY, 0), Prospero(POSIX_ENOTDIR));
    EXPECT_EQ(Rmdir()("/data/file.bin"), Prospero(POSIX_ENOTDIR));
    fs::create_directories(data / "dir" / "sub");
    EXPECT_EQ(Unlink()("/data/dir"), Prospero(POSIX_EPERM));
    EXPECT_EQ(Truncate()("/data/dir", 0), Prospero(POSIX_EISDIR));
    EXPECT_EQ(Rmdir()("/data/dir"), Prospero(POSIX_ENOTEMPTY));
    EXPECT_EQ(Rmdir()("/data"), Prospero(POSIX_EBUSY)) << "a mount point";
    EXPECT_EQ(Rename()("/data/file.bin", "/data/dir"), Prospero(POSIX_EISDIR));
    EXPECT_EQ(Rename()("/data/dir", "/data/file.bin"), Prospero(POSIX_ENOTDIR));

    // Descriptors.
    EXPECT_EQ(Read()(99, &c, 1), Prospero(POSIX_EBADF));
    EXPECT_EQ(Read()(-1, &c, 1), Prospero(POSIX_EBADF));
    EXPECT_EQ(Close()(1), Prospero(POSIX_EPERM)) << "stdout stays";
    EXPECT_EQ(Fstat()(99, &st), Prospero(POSIX_EBADF));
    const s32 ro = Open()("/data/file.bin", O_RDONLY, 0);
    const s32 wo = Open()("/data/file.bin", O_WRONLY, 0);
    ASSERT_GE(ro, 3);
    ASSERT_GE(wo, 3);
    EXPECT_EQ(Write()(ro, &c, 1), Prospero(POSIX_EBADF));
    EXPECT_EQ(Read()(wo, &c, 1), Prospero(POSIX_EBADF));
    EXPECT_EQ(Ftruncate()(ro, 0), Prospero(POSIX_EINVAL));
    EXPECT_EQ(Ftruncate()(wo, -1), Prospero(POSIX_EINVAL));
    EXPECT_EQ(Lseek()(ro, 0, 5), Prospero(POSIX_EINVAL));
    EXPECT_EQ(Read()(ro, nullptr, 1), Prospero(POSIX_EFAULT));
    EXPECT_EQ(Readv()(ro, nullptr, 1), Prospero(POSIX_EFAULT));
    EXPECT_EQ(Pread()(ro, &c, 1, -1), Prospero(POSIX_EINVAL));
    EXPECT_EQ(Close()(ro), PROSPERO_OK);
    EXPECT_EQ(Close()(wo), PROSPERO_OK);
}

TEST_F(KernelFileTest, ProsperoAndPosixErrors) {
    // sce*: the PROSPERO error. POSIX: -1, with the error in errno.
    EXPECT_EQ(Open()("/app0/missing", O_RDONLY, 0), Prospero(POSIX_ENOENT));
    *Libraries::Kernel::__Error() = 0;
    EXPECT_EQ(PosixOpen()("/app0/missing", O_RDONLY, 0), -1);
    EXPECT_EQ(Errno(), POSIX_ENOENT);
    *Libraries::Kernel::__Error() = 0;
    EXPECT_EQ(UnderscoreOpen()("/app0/eboot.bin", O_WRONLY, 0), -1);
    EXPECT_EQ(Errno(), POSIX_EROFS);
    char c = 0;
    EXPECT_EQ(PosixRead()(42, &c, 1), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(PosixWrite()(42, &c, 1), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(PosixLseek()(42, 0, SEEK_SET_), -1);
    EXPECT_EQ(PosixClose()(1), -1);
    EXPECT_EQ(Errno(), POSIX_EPERM);
    Libraries::Kernel::ProsperoKernelStat st{};
    EXPECT_EQ(PosixStat()("/app0/missing", &st), -1);
    EXPECT_EQ(Errno(), POSIX_ENOENT);
    EXPECT_EQ(PosixLstat()("/app0/eboot.bin", &st), 0);
    EXPECT_EQ(PosixFstat()(42, &st), -1);
    EXPECT_EQ(PosixRmdir()("/app0/Data"), -1);
    EXPECT_EQ(Errno(), POSIX_EROFS);
    EXPECT_EQ(PosixMkdir()("/data/x", 0777), 0);
    EXPECT_EQ(PosixRename()("/data/x", "/data/y"), 0);
    EXPECT_EQ(PosixRmdir()("/data/y"), 0);
    EXPECT_EQ(PosixUnlink()("/data/y"), -1);
    EXPECT_EQ(Errno(), POSIX_ENOENT);
    EXPECT_EQ(PosixTruncate()("/data/y", 0), -1);
    EXPECT_EQ(PosixFsync()(42), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);

    // The POSIX open gives a descriptor like the sce one.
    const s32 fd = PosixOpen()("/app0/eboot.bin", O_RDONLY, 0);
    EXPECT_GE(fd, 3);
    EXPECT_EQ(PosixClose()(fd), 0);

    // access, in each library that has it.
    for (const char* library : {"libkernel", "libScePosix", "libkernel_psmkit"}) {
        EXPECT_EQ(Access(library)("/app0/eboot.bin", Libraries::Kernel::PROSPERO_KERNEL_R_OK), 0)
            << library;
        EXPECT_EQ(Access(library)("/app0/missing", 0), -1) << library;
        EXPECT_EQ(Errno(), POSIX_ENOENT) << library;
    }
    EXPECT_EQ(Access()("/data", Libraries::Kernel::PROSPERO_KERNEL_W_OK), 0);

    EXPECT_EQ(CheckReachability()("/app0/eboot.bin"), PROSPERO_OK);
    EXPECT_EQ(CheckReachability()("/dev/null"), PROSPERO_OK);
    EXPECT_EQ(CheckReachability()("/app0/missing"), Prospero(POSIX_ENOENT));
}

TEST_F(KernelFileTest, DescriptorsAreReused) {
    const s32 a = Open()("/app0/eboot.bin", O_RDONLY, 0);
    const s32 b = Open()("/app0/sce_sys/param.json", O_RDONLY, 0);
    EXPECT_EQ(a, 3);
    EXPECT_EQ(b, 4);
    EXPECT_EQ(Close()(a), PROSPERO_OK);
    EXPECT_EQ(Open()("/app0/Data/Empty.txt", O_RDONLY, 0), 3) << "the lowest free one";
    EXPECT_EQ(Open()("/app0/Data/Empty.txt", O_RDONLY, 0), 5);

    // Reset closes them all, the standard ones too.
    handles->Reset();
    for (s32 fd = 0; fd < 6; ++fd) {
        EXPECT_EQ(handles->GetFile(fd), nullptr) << fd;
    }
    handles->CreateStdHandles();
    EXPECT_EQ(Open()("/app0/eboot.bin", O_RDONLY, 0), 3);
}

TEST_F(KernelFileTest, StdoutAndStderrReachTheLog) {
    const std::string out = "hello from the game\n";
    EXPECT_EQ(Write()(1, out.data(), out.size()), static_cast<s64>(out.size()));
    EXPECT_EQ(UnderscoreWrite()(2, "something failed\r\n", 18), 18);
    // The device names reach the same descriptors.
    const s32 fd = Open()("/dev/stdout", O_WRONLY, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(Write()(fd, "by name\n", 8), 8);
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
    char first[] = "two ", second[] = "parts\nand a rest";
    Libraries::Kernel::ProsperoKernelIovec parts[] = {{first, 4}, {second, 16}};
    EXPECT_EQ(PosixWritev()(1, parts, 2), 20);

    const auto log = GameLog();
    EXPECT_NE(log.find("[stdout] hello from the game"), std::string::npos) << log;
    EXPECT_NE(log.find("[stdout] two parts"), std::string::npos) << log;
    EXPECT_NE(log.find("[stdout] by name"), std::string::npos) << log;
    EXPECT_NE(Line(log, "[stdout] hello").find("<Info>"), std::string::npos) << log;
    EXPECT_NE(Line(log, "[stderr] something failed").find("<Error>"), std::string::npos)
        << "stderr is logged as an error: " << log;
    EXPECT_EQ(log.find("something failed\r"), std::string::npos) << "without the carriage return";
    EXPECT_EQ(log.find("and a rest"), std::string::npos) << "a line is logged once it ends";

    // fsync, or closing the game's files, logs the rest.
    EXPECT_EQ(Fsync()(1), PROSPERO_OK);
    EXPECT_NE(GameLog().find("[stdout] and a rest"), std::string::npos);
    EXPECT_EQ(Write()(1, "last words", 10), 10);
    handles->Reset();
    EXPECT_NE(GameLog().find("[stdout] last words"), std::string::npos);
    handles->CreateStdHandles();
}

TEST_F(KernelFileTest, Devices) {
    const s32 null = Open()("/dev/null", O_RDWR, 0);
    ASSERT_GE(null, 3);
    char buf[64];
    std::memset(buf, 7, sizeof(buf));
    EXPECT_EQ(Write()(null, buf, sizeof(buf)), 64);
    EXPECT_EQ(Read()(null, buf, sizeof(buf)), 0);
    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Fstat()(null, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_mode & 0170000, 0020000) << "a character device";
    EXPECT_EQ(Close()(null), PROSPERO_OK);

    const s32 zero = Open()("/dev/zero", O_RDONLY, 0);
    ASSERT_GE(zero, 3);
    EXPECT_EQ(Read()(zero, buf, sizeof(buf)), 64);
    EXPECT_TRUE(std::all_of(std::begin(buf), std::end(buf), [](char b) { return b == 0; }));
    EXPECT_EQ(Close()(zero), PROSPERO_OK);

    for (const char* name : {"/dev/random", "/dev/urandom", "/dev/srandom"}) {
        const s32 fd = Open()(name, O_RDONLY, 0);
        ASSERT_GE(fd, 3) << name;
        std::memset(buf, 0, sizeof(buf));
        EXPECT_EQ(Read()(fd, buf, sizeof(buf)), 64) << name;
        EXPECT_FALSE(std::all_of(std::begin(buf), std::end(buf), [](char b) { return b == 0; }))
            << name;
        EXPECT_EQ(Close()(fd), PROSPERO_OK) << name;
    }

    // Devices this port doesn't have are no files.
    EXPECT_EQ(Open()("/dev/rng", O_RDONLY, 0), Prospero(POSIX_ENOENT));
    EXPECT_EQ(Open()("/dev/stdout", O_WRONLY, 0), 3) << "the descriptor /dev/rng didn't take";
}

// --- Directory listings ----------------------------------------------------------

namespace {

using GetdentsFn = s64(PS5_SYSV_ABI*)(s32, char*, u64);
using GetdirentriesFn = s64(PS5_SYSV_ABI*)(s32, char*, u64, s64*);

struct Dirent {
    std::string name;
    u32 fileno;
    u8 type;
};

// The entries in a getdents buffer: 4-byte number, 2-byte length, type, name length, name.
std::vector<Dirent> Dirents(const std::vector<char>& buf, s64 size) {
    std::vector<Dirent> out;
    for (s64 at = 0; at + 8 <= size;) {
        u32 fileno;
        u16 reclen;
        std::memcpy(&fileno, buf.data() + at, 4);
        std::memcpy(&reclen, buf.data() + at + 4, 2);
        const u8 type = static_cast<u8>(buf[at + 6]);
        const u8 namlen = static_cast<u8>(buf[at + 7]);
        if (reclen == 0) {
            ADD_FAILURE() << "an empty record at " << at;
            break;
        }
        out.push_back({std::string(buf.data() + at + 8, namlen), fileno, type});
        at += reclen;
    }
    return out;
}

std::map<std::string, u8> Types(const std::vector<Dirent>& entries) {
    std::map<std::string, u8> out;
    for (const auto& entry : entries) {
        out[entry.name] = entry.type;
    }
    return out;
}

constexpr u8 DT_DIR_ = 4;
constexpr u8 DT_REG_ = 8;

} // namespace

TEST_F(KernelFileTest, NormalDirectoryListing) {
    WriteFile(data / "a.bin", {1});
    WriteFile(data / "b.txt", {2});
    fs::create_directories(data / "sub");
    const auto getdents = Fn<GetdentsFn>("j2AIqSqJP0w");
    const auto getdirentries = Fn<GetdirentriesFn>("taRWhTJFTgE");

    const s32 fd = Open()("/data", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_GE(fd, 3);
    std::vector<char> buf(4096, 0x55);
    s64 base = -1;
    const s64 got = getdirentries(fd, buf.data(), buf.size(), &base);
    EXPECT_EQ(got, 512) << "whole blocks";
    EXPECT_EQ(base, 0);
    const auto types = Types(Dirents(buf, got));
    EXPECT_EQ(types, (std::map<std::string, u8>{{".", DT_DIR_},
                                                {"..", DT_DIR_},
                                                {"a.bin", DT_REG_},
                                                {"b.txt", DT_REG_},
                                                {"sub", DT_DIR_}}));
    EXPECT_EQ(getdirentries(fd, buf.data(), buf.size(), &base), 0) << "the end";
    EXPECT_EQ(base, 512);

    // A directory is a block long, and its block size is 64 KiB, as libkernel has it.
    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Fstat()(fd, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_size, 512);
    EXPECT_EQ(st.st_blksize, 0x10000);
    EXPECT_EQ(st.st_nlink, 2u);

    // Seeks: back to the start, and the end.
    EXPECT_EQ(Lseek()(fd, 0, SEEK_END_), 512);
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    EXPECT_EQ(getdents(fd, buf.data(), 512), 512);
    EXPECT_EQ(Lseek()(fd, -1, SEEK_SET_), Prospero(POSIX_EINVAL));

    // libkernel's checks: a block at least, from a block's start, into a buffer, of a directory.
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    EXPECT_EQ(getdents(fd, buf.data(), 511), Prospero(POSIX_EINVAL));
    EXPECT_EQ(getdents(fd, nullptr, 512), Prospero(POSIX_EFAULT));
    EXPECT_EQ(Lseek()(fd, 4, SEEK_SET_), 4);
    EXPECT_EQ(getdents(fd, buf.data(), 512), Prospero(POSIX_EINVAL));
    EXPECT_EQ(getdents(1000, buf.data(), 512), Prospero(POSIX_EBADF));
    const s32 file = Open()("/data/a.bin", O_RDONLY, 0);
    ASSERT_GE(file, 3);
    EXPECT_EQ(getdents(file, buf.data(), 512), Prospero(POSIX_EINVAL)) << "not a directory";
    EXPECT_EQ(Close()(file), PROSPERO_OK);

    // read, readv and preadv give the same bytes as a listing.
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    std::vector<char> raw(4096, 0);
    EXPECT_EQ(Read()(fd, raw.data(), raw.size()), 512);
    EXPECT_EQ(Types(Dirents(raw, 512)), types);
    std::vector<char> first(100), rest(1000);
    Libraries::Kernel::ProsperoKernelIovec iov[2]{{first.data(), first.size()},
                                                  {rest.data(), rest.size()}};
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    EXPECT_EQ(Readv()(fd, iov, 2), 512);
    EXPECT_TRUE(std::equal(first.begin(), first.end(), raw.begin()));
    EXPECT_TRUE(std::equal(rest.begin(), rest.begin() + 412, raw.begin() + 100));
    std::fill(first.begin(), first.end(), 0);
    EXPECT_EQ(Preadv()(fd, iov, 1, 0), 100);
    EXPECT_TRUE(std::equal(first.begin(), first.end(), raw.begin()));
    EXPECT_EQ(Lseek()(fd, 0, SEEK_CUR_), 512) << "preadv leaves the offset";
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
}

TEST_F(KernelFileTest, LongListingsFillBlocks) {
    std::set<std::string> names{".", ".."};
    for (int i = 0; i < 40; ++i) {
        const std::string name = fmt::format("a_rather_long_file_name_{:02}.bin", i);
        WriteFile(data / name, {});
        names.insert(name);
    }
    const auto getdents = Fn<GetdentsFn>("j2AIqSqJP0w");
    const s32 fd = Open()("/data", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_GE(fd, 3);
    std::set<std::string> seen;
    std::vector<char> buf(1000);
    int calls = 0;
    for (s64 got; (got = getdents(fd, buf.data(), buf.size())) > 0; ++calls) {
        EXPECT_EQ(got, 512) << "one block fits in 1000 bytes";
        for (const auto& entry : Dirents(buf, got)) {
            EXPECT_TRUE(seen.insert(entry.name).second) << entry.name;
        }
    }
    EXPECT_EQ(seen, names);
    EXPECT_GT(calls, 2);
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
}

TEST_F(KernelFileTest, GameDirectoryListing) {
    const auto getdents = Fn<GetdentsFn>("j2AIqSqJP0w");
    const s32 fd = Open()("/app0/Data", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_GE(fd, 3);

    // The game's directories are PFS ones: 64 KiB long.
    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Fstat()(fd, &st), PROSPERO_OK);
    EXPECT_EQ(st.st_size, 0x10000);
    EXPECT_EQ(st.st_blksize, 0x10000);

    // getdents gives the usual entries.
    std::vector<char> buf(0x10000);
    const s64 got = getdents(fd, buf.data(), buf.size());
    ASSERT_GT(got, 0);
    EXPECT_EQ(Types(Dirents(buf, got)), (std::map<std::string, u8>{{".", DT_DIR_},
                                                                   {"..", DT_DIR_},
                                                                   {"Empty.txt", DT_REG_},
                                                                   {"EmptyDir", DT_DIR_},
                                                                   {"Levels", DT_DIR_}}));
    EXPECT_EQ(getdents(fd, buf.data(), buf.size()), 0);

    // read gives the PFS records: number, type (2 a file, 4 a directory), name length and record
    // length, 4 bytes each, then zeros to the directory's end.
    EXPECT_EQ(Lseek()(fd, 0, SEEK_SET_), 0);
    std::vector<char> raw(0x10000, 0x55);
    EXPECT_EQ(Read()(fd, raw.data(), raw.size()), 0x10000);
    std::map<std::string, u32> pfs;
    s64 at = 0;
    for (;;) {
        u32 fields[4];
        std::memcpy(fields, raw.data() + at, sizeof(fields));
        if (fields[2] == 0) {
            break;
        }
        pfs[std::string(raw.data() + at + 16, fields[2])] = fields[1];
        EXPECT_EQ(fields[3] % 8, 0u);
        at += fields[3];
    }
    EXPECT_EQ(pfs, (std::map<std::string, u32>{
                       {".", 4}, {"..", 4}, {"Empty.txt", 2}, {"EmptyDir", 4}, {"Levels", 4}}));
    EXPECT_TRUE(std::all_of(raw.begin() + at, raw.end(), [](char b) { return b == 0; }));
    EXPECT_EQ(Read()(fd, raw.data(), raw.size()), 0) << "the end";
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
}

// --- dup, dup2 and fcntl ---------------------------------------------------------

namespace {

using FcntlFn = s32(PS5_SYSV_ABI*)(s32, s32, s64);
using Dup2Fn = s32(PS5_SYSV_ABI*)(s32, s32);

constexpr s32 F_DUPFD = 0;
constexpr s32 F_GETFD = 1;
constexpr s32 F_SETFD = 2;
constexpr s32 F_GETFL = 3;
constexpr s32 F_SETFL = 4;
constexpr s32 F_GETLK = 11;
constexpr s32 F_SETLK = 12;
constexpr s32 F_DUP2FD = 10;
constexpr s32 F_DUP2FD_CLOEXEC = 18;
constexpr s32 F_DUPFD_CLOEXEC = 17;

} // namespace

TEST_F(KernelFileTest, DupSharesTheFile) {
    const auto dup = Fn<FdFn>("iiQjzvfWDq0");
    const auto dup2 = Fn<Dup2Fn>("wdUufa9g-D8");
    const s32 fd = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    const s32 copy = dup(fd);
    ASSERT_GE(copy, 3);
    EXPECT_NE(copy, fd);

    // One file, one offset.
    u8 bytes[4];
    ASSERT_EQ(Read()(fd, bytes, 2), 2);
    ASSERT_EQ(Read()(copy, bytes + 2, 2), 2);
    EXPECT_TRUE(std::equal(bytes, bytes + 4, EBOOT.begin()));

    // Closing one leaves the other.
    EXPECT_EQ(Close()(fd), PROSPERO_OK);
    ASSERT_EQ(Read()(copy, bytes, 1), 1);
    EXPECT_EQ(bytes[0], EBOOT[4]);

    // dup2 picks the number, and replaces what was there.
    EXPECT_EQ(dup2(copy, 40), 40);
    ASSERT_EQ(Read()(40, bytes, 1), 1);
    EXPECT_EQ(bytes[0], EBOOT[5]);
    const s32 other = Open()("/app0/sce_sys/param.json", O_RDONLY, 0);
    ASSERT_GE(other, 3);
    EXPECT_EQ(dup2(copy, other), other);
    ASSERT_EQ(Read()(other, bytes, 1), 1);
    EXPECT_EQ(bytes[0], EBOOT[6]) << "eboot.bin, not param.json";
    EXPECT_EQ(dup2(copy, copy), copy);

    // Errors.
    EXPECT_EQ(dup(1000), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(dup2(1000, 41), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(dup2(copy, 1024), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(dup(1), -1) << "the standard descriptors, as libkernel has it";
    EXPECT_EQ(Errno(), POSIX_EBADF);

    EXPECT_EQ(Close()(copy), PROSPERO_OK);
    EXPECT_EQ(Close()(40), PROSPERO_OK);
    EXPECT_EQ(Close()(other), PROSPERO_OK);
    EXPECT_EQ(Read()(40, bytes, 1), Prospero(POSIX_EBADF));
}

TEST_F(KernelFileTest, Fcntl) {
    const auto fcntl = Fn<FcntlFn>("8nY19bKoiZk");
    const auto sce_fcntl = Fn<FcntlFn>("SoZkxZkCHaw");
    WriteFile(data / "log.txt", {'a'});
    const s32 fd = Open()("/data/log.txt", O_RDWR, 0);
    ASSERT_GE(fd, 3);

    // The descriptor's close-on-exec flag.
    EXPECT_EQ(fcntl(fd, F_GETFD, 0), 0);
    EXPECT_EQ(fcntl(fd, F_SETFD, 1), 0);
    EXPECT_EQ(fcntl(fd, F_GETFD, 0), 1);
    const s32 copy = fcntl(fd, F_DUPFD_CLOEXEC, 30);
    EXPECT_GE(copy, 30);
    EXPECT_EQ(fcntl(copy, F_GETFD, 0), 1);
    const s32 plain = fcntl(fd, F_DUPFD, 0);
    EXPECT_GE(plain, 3);
    EXPECT_EQ(fcntl(plain, F_GETFD, 0), 0);
    EXPECT_EQ(fcntl(fd, F_DUP2FD, 50), 50);
    EXPECT_EQ(fcntl(50, F_GETFD, 0), 0) << "dup2 doesn't keep close-on-exec";
    EXPECT_EQ(fcntl(fd, F_DUP2FD_CLOEXEC, 51), 51);
    EXPECT_EQ(fcntl(51, F_GETFD, 0), 1);
    EXPECT_EQ(fcntl(fd, F_DUPFD, 1024), -1);
    EXPECT_EQ(Errno(), POSIX_EINVAL);

    // The file's status flags: O_APPEND can be turned on.
    EXPECT_EQ(fcntl(fd, F_GETFL, 0) & O_APPEND, 0);
    EXPECT_EQ(fcntl(fd, F_SETFL, O_APPEND), 0);
    EXPECT_EQ(fcntl(copy, F_GETFL, 0) & O_APPEND, O_APPEND) << "the file's, not the descriptor's";
    EXPECT_EQ(Write()(fd, "b", 1), 1);
    EXPECT_EQ(Write()(fd, "c", 1), 1);
    EXPECT_EQ(HostFile(data / "log.txt"), (std::vector<u8>{'a', 'b', 'c'}));

    // Locks always succeed, and nothing is locked.
    Libraries::Kernel::ProsperoKernelFlock lock{};
    lock.l_type = 3;
    EXPECT_EQ(fcntl(fd, F_GETLK, reinterpret_cast<s64>(&lock)), 0);
    EXPECT_EQ(lock.l_type, 2);
    EXPECT_EQ(fcntl(fd, F_SETLK, reinterpret_cast<s64>(&lock)), 0);

    // Errors: the standard descriptors (as libkernel has it), unknown ones and unknown commands.
    EXPECT_EQ(fcntl(1, F_GETFD, 0), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(fcntl(1000, F_GETFD, 0), -1);
    EXPECT_EQ(Errno(), POSIX_EBADF);
    EXPECT_EQ(fcntl(fd, 99, 0), -1);
    EXPECT_EQ(Errno(), POSIX_EINVAL);
    EXPECT_EQ(sce_fcntl(fd, 99, 0), Prospero(POSIX_EINVAL));
    EXPECT_EQ(sce_fcntl(fd, F_GETFD, 0), 1);

    for (const s32 d : {fd, copy, plain, 50, 51}) {
        EXPECT_EQ(Close()(d), PROSPERO_OK);
    }

    // A reused number doesn't keep the closed descriptor's flags.
    const s32 again = Open()("/data/log.txt", O_RDONLY, 0);
    EXPECT_EQ(again, fd);
    EXPECT_EQ(fcntl(again, F_GETFD, 0), 0);
    const s32 again_copy = fcntl(again, F_DUPFD, 30);
    EXPECT_EQ(again_copy, copy);
    EXPECT_EQ(fcntl(again_copy, F_GETFD, 0), 0);
    EXPECT_EQ(Close()(again_copy), PROSPERO_OK);
    EXPECT_EQ(Close()(again), PROSPERO_OK);
}

// The POSIX functions: -1 and errno.
TEST_F(KernelFileTest, OpensReadsAndSeeksAGameFile) {
    const s32 fd = UnderscoreOpen()("/app0/Data/Levels/Level1.bin", O_RDONLY, 0);
    ASSERT_EQ(fd, 3) << "the first after stdin, stdout and stderr";
    EXPECT_EQ(handles->GetFile(fd)->GetSize(), LEVEL.size());

    std::vector<u8> buf(16);
    EXPECT_EQ(PosixRead()(fd, buf.data(), buf.size()), 16);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), LEVEL.begin()));
    EXPECT_EQ(PosixRead()(fd, nullptr, 0), 0);
    EXPECT_EQ(PosixLseek()(fd, 0, SEEK_CUR_), 16) << "a read moves the position";

    EXPECT_EQ(PosixLseek()(fd, 100'000, SEEK_SET_), 100'000);
    EXPECT_EQ(PosixLseek()(fd, -10, SEEK_CUR_), 99'990);
    EXPECT_EQ(PosixRead()(fd, buf.data(), buf.size()), 16);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), LEVEL.begin() + 99'990));
    EXPECT_EQ(PosixLseek()(fd, -4, SEEK_END_), static_cast<s64>(LEVEL.size()) - 4);
    EXPECT_EQ(PosixRead()(fd, buf.data(), buf.size()), 4) << "up to the end";
    EXPECT_TRUE(std::equal(buf.begin(), buf.begin() + 4, LEVEL.end() - 4));
    EXPECT_EQ(PosixRead()(fd, buf.data(), buf.size()), 0) << "at the end";
    EXPECT_TRUE(Fails(PosixLseek()(fd, 0, 3), POSIX_ENOTTY)) << "no SEEK_DATA";
    EXPECT_TRUE(Fails(PosixLseek()(fd, 0, 4), POSIX_ENOTTY)) << "no SEEK_HOLE";
    EXPECT_TRUE(Fails(PosixLseek()(fd, 0, 5), POSIX_EINVAL));
    EXPECT_TRUE(Fails(UnderscoreWrite()(fd, "x", 1), POSIX_EBADF)) << "opened read-only";

    EXPECT_EQ(PosixClose()(fd), 0);
    EXPECT_TRUE(Fails(PosixClose()(fd), POSIX_EBADF)) << "closed already";
    EXPECT_TRUE(Fails(PosixLseek()(fd, 0, SEEK_SET_), POSIX_EBADF));
    EXPECT_TRUE(Fails(PosixRead()(fd, buf.data(), 1), POSIX_EBADF));
}

TEST_F(KernelFileTest, WritesInAWritableMountPosix) {
    const s32 fd = UnderscoreOpen()("/data/save.bin",
                                    Libraries::Kernel::PROSPERO_KERNEL_O_RDWR |
                                        Libraries::Kernel::PROSPERO_KERNEL_O_CREAT |
                                        Libraries::Kernel::PROSPERO_KERNEL_O_TRUNC,
                                    0777);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(UnderscoreWrite()(fd, "hello world", 11), 11);
    EXPECT_EQ(PosixLseek()(fd, 0, SEEK_CUR_), 11);
    EXPECT_EQ(PosixLseek()(fd, 0, SEEK_SET_), 0);
    EXPECT_EQ(UnderscoreWrite()(fd, "HELLO", 5), 5);
    EXPECT_EQ(PosixLseek()(fd, 0, SEEK_SET_), 0);
    char back[12] = {};
    EXPECT_EQ(PosixRead()(fd, back, 11), 11) << "O_RDWR reads too";
    EXPECT_STREQ(back, "HELLO world");
    EXPECT_EQ(PosixClose()(fd), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), Bytes("HELLO world"));

    // O_APPEND writes at the end, wherever the position is.
    const s32 append = UnderscoreOpen()("/data/save.bin",
                                        Libraries::Kernel::PROSPERO_KERNEL_O_WRONLY |
                                            Libraries::Kernel::PROSPERO_KERNEL_O_APPEND,
                                        0);
    ASSERT_GE(append, 3);
    EXPECT_EQ(PosixLseek()(append, 0, SEEK_SET_), 0);
    EXPECT_EQ(UnderscoreWrite()(append, "!", 1), 1);
    EXPECT_TRUE(Fails(PosixRead()(append, back, 1), POSIX_EBADF)) << "opened write-only";
    EXPECT_EQ(PosixClose()(append), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), Bytes("HELLO world!"));

    // O_TRUNC empties it.
    const s32 again = UnderscoreOpen()("/data/save.bin",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_WRONLY |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_TRUNC,
                                       0);
    ASSERT_GE(again, 3);
    EXPECT_EQ(PosixLseek()(again, 0, SEEK_END_), 0);
    EXPECT_EQ(PosixClose()(again), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), Bytes(""));
}

TEST_F(KernelFileTest, ErrorsPosix) {
    EXPECT_TRUE(Fails(UnderscoreOpen()(nullptr, Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0),
                      POSIX_EFAULT));
    EXPECT_TRUE(
        Fails(UnderscoreOpen()("", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0), POSIX_ENOENT));
    const std::string long_path = "/app0/" + std::string(Libraries::Kernel::PROSPERO_MAX_PATH, 'a');
    EXPECT_TRUE(
        Fails(UnderscoreOpen()(long_path.c_str(), Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0),
              POSIX_ENAMETOOLONG));
    EXPECT_TRUE(Fails(UnderscoreOpen()("/app0/eboot.bin", 3, 0), POSIX_EINVAL))
        << "no such access mode";
    EXPECT_TRUE(Fails(UnderscoreOpen()("/app0/eboot.bin",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_TRUNC,
                                       0),
                      POSIX_EINVAL));
    EXPECT_TRUE(
        Fails(UnderscoreOpen()("/app0/missing", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0),
              POSIX_ENOENT));

    // /app0 is read-only.
    EXPECT_TRUE(
        Fails(UnderscoreOpen()("/app0/eboot.bin", Libraries::Kernel::PROSPERO_KERNEL_O_WRONLY, 0),
              POSIX_EROFS));
    EXPECT_TRUE(
        Fails(UnderscoreOpen()("/app0/eboot.bin", Libraries::Kernel::PROSPERO_KERNEL_O_RDWR, 0),
              POSIX_EROFS));
    EXPECT_TRUE(Fails(UnderscoreOpen()("/app0/new.bin",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_WRONLY |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_CREAT,
                                       0),
                      POSIX_EROFS));

    // What's there already, and what isn't.
    WriteFile(data / "file.bin", {1});
    EXPECT_TRUE(Fails(UnderscoreOpen()("/data/file.bin",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_RDWR |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_CREAT |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_EXCL,
                                       0),
                      POSIX_EEXIST));
    EXPECT_TRUE(Fails(UnderscoreOpen()("/data/none/file.bin",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_RDWR |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_CREAT,
                                       0),
                      POSIX_ENOENT));
    EXPECT_TRUE(Fails(UnderscoreOpen()("/data/file.bin/x",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_RDWR |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_CREAT,
                                       0),
                      POSIX_ENOTDIR));

    // Directories open read-only, and nothing reads, seeks or writes in them.
    EXPECT_TRUE(Fails(UnderscoreOpen()("/app0/Data", Libraries::Kernel::PROSPERO_KERNEL_O_RDWR, 0),
                      POSIX_EISDIR));
    EXPECT_TRUE(Fails(UnderscoreOpen()("/app0/eboot.bin",
                                       Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY |
                                           Libraries::Kernel::PROSPERO_KERNEL_O_DIRECTORY,
                                       0),
                      POSIX_ENOTDIR));
    const s32 dir = UnderscoreOpen()("/app0/Data", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0);
    ASSERT_GE(dir, 3);
    // A directory reads and seeks as its listing (NormalDirectoryListing), but isn't written.
    char c = 0;
    EXPECT_TRUE(Fails(UnderscoreWrite()(dir, "x", 1), POSIX_EISDIR));
    EXPECT_EQ(PosixClose()(dir), 0);

    // Descriptors.
    EXPECT_TRUE(Fails(PosixRead()(99, &c, 1), POSIX_EBADF));
    EXPECT_TRUE(Fails(PosixRead()(3, nullptr, 1), POSIX_EFAULT));
    EXPECT_TRUE(Fails(PosixRead()(0, &c, 1), POSIX_EBADF)) << "nothing to read from stdin";
    EXPECT_TRUE(Fails(UnderscoreWrite()(99, &c, 1), POSIX_EBADF));
    EXPECT_TRUE(Fails(UnderscoreWrite()(-1, &c, 1), POSIX_EBADF));
    EXPECT_TRUE(Fails(UnderscoreWrite()(1, nullptr, 1), POSIX_EFAULT));
    EXPECT_TRUE(Fails(PosixClose()(99), POSIX_EBADF));
    EXPECT_TRUE(Fails(PosixClose()(1), POSIX_EPERM)) << "stdout stays";
}

TEST_F(KernelFileTest, DescriptorsAreReusedPosix) {
    const s32 a =
        UnderscoreOpen()("/app0/eboot.bin", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0);
    const s32 b = UnderscoreOpen()("/app0/sce_sys/param.json",
                                   Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0);
    EXPECT_EQ(a, 3);
    EXPECT_EQ(b, 4);
    EXPECT_EQ(PosixClose()(a), 0);
    EXPECT_EQ(
        UnderscoreOpen()("/app0/Data/Empty.txt", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0), 3)
        << "the lowest free one";
    EXPECT_EQ(
        UnderscoreOpen()("/app0/Data/Empty.txt", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0),
        5);

    // Reset closes them all, the standard ones too.
    handles->Reset();
    for (s32 fd = 0; fd < 6; ++fd) {
        EXPECT_EQ(handles->GetFile(fd), nullptr) << fd;
    }
    handles->CreateStdHandles();
    EXPECT_EQ(UnderscoreOpen()("/app0/eboot.bin", Libraries::Kernel::PROSPERO_KERNEL_O_RDONLY, 0),
              3);
}

TEST_F(KernelFileTest, StdoutAndStderrReachTheLogPosix) {
    const std::string out = "hello from the game\n";
    EXPECT_EQ(UnderscoreWrite()(1, out.data(), out.size()), static_cast<s64>(out.size()));
    EXPECT_EQ(UnderscoreWrite()(2, "something failed\r\n", 18), 18);
    // The device names reach the same descriptors.
    const s32 fd = UnderscoreOpen()("/dev/stdout", Libraries::Kernel::PROSPERO_KERNEL_O_WRONLY, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(UnderscoreWrite()(fd, "by name\n", 8), 8);
    EXPECT_TRUE(Fails(PosixLseek()(fd, 0, SEEK_SET_), POSIX_EBADF)) << "no seeking in the log";
    EXPECT_EQ(PosixClose()(fd), 0);
    EXPECT_EQ(UnderscoreWrite()(1, "last words", 10), 10);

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

// --- shadPS4's other file functions ------------------------------------------------

namespace {

using ChmodFn = s32(PS5_SYSV_ABI*)(const char*, u32);
using FchmodFn = s32(PS5_SYSV_ABI*)(s32, u32);
using UtimesFn = s32(PS5_SYSV_ABI*)(const char*, const Libraries::Kernel::ProsperoKernelTimeval*);
using FutimesFn = s32(PS5_SYSV_ABI*)(s32, const Libraries::Kernel::ProsperoKernelTimeval*);
using StatfsFn = s32(PS5_SYSV_ABI*)(const char*, Libraries::Kernel::ProsperoKernelStatfs*);
using FstatfsFn = s32(PS5_SYSV_ABI*)(s32, Libraries::Kernel::ProsperoKernelStatfs*);
using PathconfFn = s64(PS5_SYSV_ABI*)(const char*, s32);
using FpathconfFn = s64(PS5_SYSV_ABI*)(s32, s32);
using FlockFn = s32(PS5_SYSV_ABI*)(s32, s32);
using OpenatFn = s32(PS5_SYSV_ABI*)(s32, const char*, s32, u16);
using CreatFn = s32(PS5_SYSV_ABI*)(const char*, u16);
using SyncFn = void(PS5_SYSV_ABI*)();
using MmapFn = void*(PS5_SYSV_ABI*)(void*, u64, s32, s32, s32, s64);
using MunmapFn = s32(PS5_SYSV_ABI*)(void*, u64);

constexpr s32 LOCK_SH_ = 0x01;
constexpr s32 LOCK_EX_ = 0x02;
constexpr s32 LOCK_NB_ = 0x04;
constexpr s32 LOCK_UN_ = 0x08;
constexpr s32 AT_FDCWD_ = -100;
constexpr s32 SEEK_DATA_ = 3;

} // namespace

TEST_F(KernelFileTest, StatModesFollowTheMount) {
    // The game's files are read-only, with the game disc's block size; /data's are writable.
    WriteFile(data / "save.bin", Pattern(100, 1));
    Libraries::Kernel::ProsperoKernelStat sb{};
    ASSERT_EQ(Stat()("/app0/eboot.bin", &sb), 0);
    EXPECT_EQ(sb.st_mode, 0100555u);
    EXPECT_EQ(sb.st_blksize, 65536u);
    ASSERT_EQ(Stat()("/data/save.bin", &sb), 0);
    EXPECT_EQ(sb.st_mode, 0100666u);
    EXPECT_EQ(sb.st_blksize, 32768u);

    // fstat says the same.
    const s32 game = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(game, 3);
    ASSERT_EQ(Fstat()(game, &sb), 0);
    EXPECT_EQ(sb.st_mode, 0100555u);
    EXPECT_EQ(sb.st_blksize, 65536u);
    const s32 save = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(save, 3);
    ASSERT_EQ(Fstat()(save, &sb), 0);
    EXPECT_EQ(sb.st_mode, 0100666u);
    EXPECT_EQ(sb.st_blksize, 32768u);
    EXPECT_EQ(Close()(game), 0);
    EXPECT_EQ(Close()(save), 0);
}

TEST_F(KernelFileTest, SeekDataIsNotSupported) {
    const auto lseek = Fn<LseekFn>("Oy6IpwgtYOk");
    const s32 fd = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    EXPECT_TRUE(Fails(lseek(fd, 0, SEEK_DATA_), POSIX_ENOTTY));
    EXPECT_EQ(Close()(fd), 0);
}

TEST_F(KernelFileTest, Chmod) {
    const auto chmod = Fn<ChmodFn>("z0dtnPxYgtg");
    const auto sce_chmod = Fn<ChmodFn>("fgIsQ10xYVA");
    const auto fchmod = Fn<FchmodFn>("n01yNbQO5W4");
    const auto sce_fchmod = Fn<FchmodFn>("UtszJWHrDcA");
    WriteFile(data / "save.bin", Pattern(10, 1));
    const auto perms = [&] { return fs::status(data / "save.bin").permissions(); };
    // Windows only has a read-only attribute, which the owner's write access keeps clear, so it
    // shows every file as readable and writable by all: the rest of the mode is POSIX's.
    const auto others = [&](fs::perms bits) {
#ifdef _WIN32
        return bits;
#else
        return perms() & bits;
#endif
    };

    // The owner keeps reading and writing, whatever the game asks.
    EXPECT_EQ(sce_chmod("/data/save.bin", 0444), 0);
    EXPECT_EQ(perms() & fs::perms::owner_all & ~fs::perms::owner_exec,
              fs::perms::owner_read | fs::perms::owner_write);
#ifndef _WIN32
    EXPECT_EQ(perms() & fs::perms::others_write, fs::perms::none);
#endif
    EXPECT_EQ(chmod("/data/save.bin", 0666), 0);
    EXPECT_EQ(others(fs::perms::others_write), fs::perms::others_write);

    const s32 fd = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(sce_fchmod(fd, 0400), 0);
    EXPECT_EQ(perms() & fs::perms::owner_write, fs::perms::owner_write) << "still writable";
#ifndef _WIN32
    EXPECT_EQ(perms() & fs::perms::others_write, fs::perms::none);
#endif
    EXPECT_EQ(fchmod(fd, 0644), 0);
    EXPECT_EQ(others(fs::perms::others_read), fs::perms::others_read);
    EXPECT_EQ(Write()(fd, "x", 1), 1) << "the game's descriptor still writes";
    EXPECT_EQ(Close()(fd), 0);

    // The game is read-only, and what isn't there can't change.
    EXPECT_TRUE(Fails(chmod("/app0/eboot.bin", 0666), POSIX_EROFS));
    EXPECT_EQ(sce_chmod("/app0/eboot.bin", 0666), Prospero(POSIX_EROFS));
    EXPECT_TRUE(Fails(chmod("/data/missing.bin", 0666), POSIX_ENOENT));
    EXPECT_TRUE(Fails(chmod(nullptr, 0666), POSIX_EFAULT));
    const s32 game = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(game, 3);
    EXPECT_TRUE(Fails(fchmod(game, 0666), POSIX_EROFS));
    EXPECT_EQ(Close()(game), 0);
    EXPECT_TRUE(Fails(fchmod(100, 0666), POSIX_EBADF));
    EXPECT_EQ(sce_fchmod(100, 0666), Prospero(POSIX_EBADF));
    // stdout is a device.
    EXPECT_TRUE(Fails(fchmod(1, 0666), POSIX_EINVAL));
}

TEST_F(KernelFileTest, Utimes) {
    const auto utimes = Fn<UtimesFn>("GDuV00CHrUg");
    const auto sce_utimes = Fn<UtimesFn>("0Cq8ipKr9n0");
    const auto futimes = Fn<FutimesFn>("+0EDo7YzcoU");
    const auto sce_futimes = Fn<FutimesFn>("NLq2b1jOaN0");
    WriteFile(data / "save.bin", Pattern(10, 1));
    // The file clock's epoch differs between hosts, and macOS has no clock_cast: times are
    // compared with each other, and with the file clock's now.
    const auto mtime = [&] { return fs::last_write_time(data / "save.bin"); };
    const auto seconds = [](fs::file_time_type::duration d) {
        return std::chrono::duration_cast<std::chrono::seconds>(d).count();
    };

    // Access, then modification time.
    const Libraries::Kernel::ProsperoKernelTimeval times[2] = {{1'000'000'000, 0},
                                                               {1'100'000'000, 0}};
    EXPECT_EQ(sce_utimes("/data/save.bin", times), 0);
    const auto first = mtime();
    EXPECT_GT(seconds(fs::file_time_type::clock::now() - first), 100'000'000) << "in 2004";
    const Libraries::Kernel::ProsperoKernelTimeval later[2] = {{1'200'000'000, 0},
                                                               {1'300'000'000, 0}};
    EXPECT_EQ(utimes("/data/save.bin", later), 0);
    EXPECT_EQ(seconds(mtime() - first), 200'000'000);

    const s32 fd = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(sce_futimes(fd, times), 0);
    EXPECT_EQ(seconds(mtime() - first), 0);
    EXPECT_EQ(futimes(fd, later), 0);
    EXPECT_EQ(seconds(mtime() - first), 200'000'000);
    EXPECT_EQ(Close()(fd), 0);

    // No times: now.
    EXPECT_EQ(utimes("/data/save.bin", nullptr), 0);
    EXPECT_LT(std::abs(seconds(fs::file_time_type::clock::now() - mtime())), 60);

    const Libraries::Kernel::ProsperoKernelTimeval bad[2] = {{1, 0}, {1, 1'000'000}};
    EXPECT_TRUE(Fails(utimes("/data/save.bin", bad), POSIX_EINVAL)) << "a microsecond too many";
    EXPECT_TRUE(Fails(utimes("/app0/eboot.bin", bad), POSIX_EINVAL)) << "checked first";
    EXPECT_TRUE(Fails(utimes("/app0/eboot.bin", times), POSIX_EROFS));
    EXPECT_TRUE(Fails(utimes("/data/missing.bin", times), POSIX_ENOENT));
    EXPECT_TRUE(Fails(futimes(100, times), POSIX_EBADF));
}

TEST_F(KernelFileTest, Statfs) {
    const auto statfs = Fn<StatfsFn>("ngZnQWyUvGI");
    const auto fstatfs = Fn<FstatfsFn>("17Mfe1B3X6U");
    Libraries::Kernel::ProsperoKernelStatfs buf{};
    ASSERT_EQ(statfs("/app0/eboot.bin", &buf), 0);
    EXPECT_EQ(std::string(buf.f_fstypename), "pfs");
    EXPECT_EQ(std::string(buf.f_mntonname), "/app0");
    EXPECT_EQ(buf.f_flags & 1, 1u) << "read-only";
    EXPECT_EQ(buf.f_bsize, 4096u);
    EXPECT_EQ(buf.f_namemax, 255u);

    WriteFile(data / "save.bin", Pattern(10, 1));
    const s32 fd = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(fd, 3);
    ASSERT_EQ(fstatfs(fd, &buf), 0);
    EXPECT_EQ(std::string(buf.f_fstypename), "ufs");
    EXPECT_EQ(std::string(buf.f_mntonname), "/data");
    EXPECT_EQ(buf.f_flags & 1, 0u);
    EXPECT_GT(buf.f_blocks, 0u) << "the host folder's disk";
    EXPECT_EQ(Close()(fd), 0);

    // A path in a mount is asked about its mount, as shadPS4 has it.
    EXPECT_EQ(statfs("/data/missing.bin", &buf), 0);
    EXPECT_TRUE(Fails(statfs("/nowhere/x", &buf), POSIX_ENOENT));
    EXPECT_TRUE(Fails(statfs("", &buf), POSIX_ENOENT));
    EXPECT_TRUE(Fails(statfs("/app0", nullptr), POSIX_EFAULT));
    EXPECT_TRUE(Fails(fstatfs(100, &buf), POSIX_EBADF));
    EXPECT_TRUE(Fails(fstatfs(fd, nullptr), POSIX_EFAULT));
}

TEST_F(KernelFileTest, Pathconf) {
    const auto pathconf = Fn<PathconfFn>("oc98+zOImus");
    const auto fpathconf = Fn<FpathconfFn>("cZq1zIzFN7s");
    constexpr s32 PC_LINK_MAX = 1;
    constexpr s32 PC_NAME_MAX = 4;
    constexpr s32 PC_PATH_MAX = 5;
    constexpr s32 PC_PIPE_BUF = 6;
    constexpr s32 PC_FILESIZEBITS = 11;
    constexpr s32 PC_MIN_HOLE_SIZE = 21;
    EXPECT_EQ(pathconf("/app0/eboot.bin", PC_LINK_MAX), 32767);
    EXPECT_EQ(pathconf("/app0/eboot.bin", PC_NAME_MAX), 255);
    EXPECT_EQ(pathconf("/app0", PC_PATH_MAX), 1024);
    EXPECT_EQ(pathconf("/app0", PC_PIPE_BUF), 512);
    EXPECT_EQ(pathconf("/app0", PC_FILESIZEBITS), 64);
    EXPECT_EQ(pathconf("/app0", PC_MIN_HOLE_SIZE), 512);
    EXPECT_TRUE(Fails(pathconf("/app0", 999), POSIX_EINVAL));
    // A path in a mount is asked about its mount, as shadPS4 has it.
    EXPECT_EQ(pathconf("/app0/missing.bin", PC_NAME_MAX), 255);
    EXPECT_TRUE(Fails(pathconf("/nowhere/x", PC_NAME_MAX), POSIX_ENOENT));
    EXPECT_TRUE(Fails(pathconf("", PC_NAME_MAX), POSIX_ENOENT));
    EXPECT_TRUE(Fails(pathconf(nullptr, PC_NAME_MAX), POSIX_EFAULT));

    EXPECT_EQ(fpathconf(1, PC_NAME_MAX), 255);
    EXPECT_TRUE(Fails(fpathconf(100, PC_NAME_MAX), POSIX_EBADF));
}

TEST_F(KernelFileTest, Flock) {
    const auto flock = Fn<FlockFn>("9eMlfusH4sU");
    const auto sce_flock = Fn<FlockFn>("YDg-SQj66AQ");
    WriteFile(data / "save.bin", Pattern(10, 1));
    const s32 a = Open()("/data/save.bin", O_RDWR, 0);
    const s32 b = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(a, 3);
    ASSERT_GE(b, 3);

    // An exclusive lock keeps the other descriptor out, until it's let go.
    EXPECT_EQ(flock(a, LOCK_EX_), 0);
    EXPECT_TRUE(Fails(flock(b, LOCK_EX_ | LOCK_NB_), POSIX_EWOULDBLOCK));
    EXPECT_TRUE(Fails(flock(b, LOCK_SH_ | LOCK_NB_), POSIX_EWOULDBLOCK));
    EXPECT_EQ(sce_flock(b, LOCK_SH_ | LOCK_NB_), Prospero(POSIX_EWOULDBLOCK));
    EXPECT_EQ(flock(a, LOCK_UN_), 0);

    // Shared locks share.
    EXPECT_EQ(flock(a, LOCK_SH_), 0);
    EXPECT_EQ(sce_flock(b, LOCK_SH_ | LOCK_NB_), 0);
    EXPECT_TRUE(Fails(flock(a, LOCK_EX_ | LOCK_NB_), POSIX_EWOULDBLOCK)) << "b shares it";
    EXPECT_EQ(flock(b, LOCK_UN_), 0);
    EXPECT_EQ(flock(a, LOCK_EX_ | LOCK_NB_), 0) << "a alone can take it over";

    // A blocked locker gets the lock once it's free.
    std::atomic<bool> locked{false};
    std::thread waiter{[&] {
        EXPECT_EQ(flock(b, LOCK_EX_), 0);
        locked = true;
    }};
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(locked);
    EXPECT_EQ(flock(a, LOCK_UN_), 0);
    waiter.join();
    EXPECT_TRUE(locked);

    // Closing a descriptor lets its lock go.
    EXPECT_EQ(Close()(b), 0);
    EXPECT_EQ(flock(a, LOCK_EX_ | LOCK_NB_), 0);
    EXPECT_EQ(Close()(a), 0);

    EXPECT_TRUE(Fails(flock(100, LOCK_EX_), POSIX_EBADF));
    const s32 c = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(c, 3);
    EXPECT_TRUE(Fails(flock(c, LOCK_SH_ | LOCK_EX_), POSIX_EINVAL));
    EXPECT_TRUE(Fails(flock(c, 0x40), POSIX_EINVAL));
    EXPECT_EQ(Close()(c), 0);
}

TEST_F(KernelFileTest, OpenatAndCreat) {
    const auto openat = Fn<OpenatFn>("bGVEgWXy6dg");
    const auto creat = Fn<CreatFn>("5AMS0IntU8I");

    // Relative to a directory's descriptor, the current directory or none.
    const s32 dir = Open()("/app0/Data/Levels", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_GE(dir, 3);
    const s32 level = openat(dir, "Level1.bin", O_RDONLY, 0);
    ASSERT_GE(level, 3);
    std::vector<u8> buf(10);
    EXPECT_EQ(Read()(level, buf.data(), buf.size()), 10);
    EXPECT_TRUE(std::equal(buf.begin(), buf.end(), LEVEL.begin()));
    EXPECT_EQ(Close()(level), 0);
    const s32 absolute = openat(dir, "/app0/eboot.bin", O_RDONLY, 0);
    EXPECT_GE(absolute, 3);
    EXPECT_EQ(Close()(absolute), 0);
    const s32 cwd = openat(AT_FDCWD_, "/app0/eboot.bin", O_RDONLY, 0);
    EXPECT_GE(cwd, 3);
    EXPECT_EQ(Close()(cwd), 0);
    // A relative path from the current directory is opened as it is, so it isn't found: the
    // descriptor isn't refused.
    EXPECT_EQ(openat(AT_FDCWD_, "app0/eboot.bin", O_RDONLY, 0), -1);
    EXPECT_NE(Errno(), POSIX_EBADF);
    *Libraries::Kernel::__Error() = 0;

    const s32 file = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(file, 3);
    EXPECT_TRUE(Fails(openat(file, "x", O_RDONLY, 0), POSIX_ENOTDIR));
    EXPECT_EQ(Close()(file), 0);
    EXPECT_TRUE(Fails(openat(100, "x", O_RDONLY, 0), POSIX_EBADF));
    EXPECT_TRUE(Fails(openat(-5, "x", O_RDONLY, 0), POSIX_EBADF));
    EXPECT_TRUE(Fails(openat(dir, "", O_RDONLY, 0), POSIX_ENOENT));
    EXPECT_TRUE(Fails(openat(dir, nullptr, O_RDONLY, 0), POSIX_EFAULT));
    EXPECT_EQ(Close()(dir), 0);

    // creat makes the file write-only and empties it.
    WriteFile(data / "save.bin", Pattern(100, 1));
    const s32 created = creat("/data/save.bin", 0666);
    ASSERT_GE(created, 3);
    EXPECT_EQ(fs::file_size(data / "save.bin"), 0u);
    EXPECT_TRUE(Fails(Fn<ReadFn>("DRuBt2pvICk")(created, buf.data(), buf.size()), POSIX_EBADF));
    EXPECT_EQ(Write()(created, "hi", 2), 2);
    EXPECT_EQ(Close()(created), 0);
    EXPECT_EQ(HostFile(data / "save.bin"), (std::vector<u8>{'h', 'i'}));
    const s32 fresh = creat("/data/new.bin", 0666);
    EXPECT_GE(fresh, 3);
    EXPECT_EQ(Close()(fresh), 0);
    EXPECT_TRUE(fs::exists(data / "new.bin"));
}

TEST_F(KernelFileTest, SyncAndChdir) {
    const auto fdatasync = Fn<FdFn>("KIbJFQ0I1Cg");
    const auto sce_fdatasync = Fn<FdFn>("30Rh4ixbKy4");
    const auto chdir = Fn<PathFn>("6mMQ1MSPW-Q");
    WriteFile(data / "save.bin", Pattern(10, 1));
    const s32 fd = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(fd, 3);
    EXPECT_EQ(Write()(fd, "abc", 3), 3);
    EXPECT_EQ(sce_fdatasync(fd), 0);
    EXPECT_EQ(HostFile(data / "save.bin")[0], 'a') << "on the host";
    EXPECT_EQ(fdatasync(fd), 0);
    EXPECT_EQ(Close()(fd), 0);
    EXPECT_TRUE(Fails(fdatasync(100), POSIX_EBADF));
    EXPECT_EQ(sce_fdatasync(100), Prospero(POSIX_EBADF));
    Fn<SyncFn>("Y2OqwJQ3lr8")();
    Fn<SyncFn>("uvT2iYBBnkY")();

    // A sandboxed game can't change its directory.
    EXPECT_TRUE(Fails(chdir("/data"), POSIX_EPERM));
    EXPECT_TRUE(Fails(chdir(nullptr), POSIX_EFAULT));
}

TEST_F(KernelFileTest, CheckReachability) {
    const auto reachable = Fn<PathFn>("uWyW3v98sU4");
    EXPECT_EQ(reachable("/app0/Data/Levels/Level1.bin"), 0);
    EXPECT_EQ(reachable("/app0/Data/Levels"), 0);
    EXPECT_EQ(reachable("/app0/Data/./Levels/../Levels/Level1.bin"), 0);
    // A single match in another case is found, as the console's case-insensitive disc does.
    EXPECT_EQ(reachable("/app0/data/levels/level1.bin"), 0);
    EXPECT_EQ(reachable("/dev/null"), 0);
    EXPECT_EQ(reachable("/dev"), 0) << "the devices' folder";
    EXPECT_EQ(reachable("/"), 0);
    EXPECT_EQ(reachable("/app0/Data/Levels/Level9.bin"), Prospero(POSIX_ENOENT));
    EXPECT_EQ(reachable("/app0/eboot.bin/x"), Prospero(POSIX_ENOENT)) << "a file isn't a folder";
    EXPECT_EQ(reachable("app0/eboot.bin"), Prospero(POSIX_ENOENT)) << "relative";
    EXPECT_EQ(reachable(nullptr), Prospero(POSIX_ENOENT));
    EXPECT_EQ(reachable(("/app0/" + std::string(256, 'a')).c_str()), Prospero(POSIX_ENOENT));
}

// --- Mapping files -------------------------------------------------------------------

namespace {

constexpr s32 PROT_READ_ = 1;
constexpr s32 PROT_WRITE_ = 2;
constexpr s32 MAP_SHARED_ = 1;
constexpr s32 MAP_PRIVATE_ = 2;

class FileMapTest : public KernelFileTest {
protected:
    void SetUp() override {
        if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        KernelFileTest::SetUp();
        memory = Core::Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        mmap = Fn<MmapFn>("BPE9s9vQQXo");
        munmap = Fn<MunmapFn>("cQke9UuBQOk");
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        auto& map = memory->GetVmMap();
        EXPECT_EQ(memory->UnmapMemory(map.MinOffset(), map.MaxOffset() - map.MinOffset()),
                  Core::KernelError::Ok);
        KernelFileTest::TearDown();
    }

    // The bytes mapped at addr.
    static std::vector<u8> Bytes(void* addr, u64 size) {
        const auto* p = static_cast<const u8*>(addr);
        return {p, p + size};
    }

    Core::MemoryManager* memory{};
    MmapFn mmap{};
    MunmapFn munmap{};
};

} // namespace

TEST_F(FileMapTest, GameFile) {
    const s32 fd = Open()("/app0/Data/Levels/Level1.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    void* addr = mmap(nullptr, 0x8000, PROT_READ_, MAP_PRIVATE_, fd, 0x4000);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    EXPECT_EQ(Bytes(addr, 0x8000), std::vector<u8>(LEVEL.begin() + 0x4000, LEVEL.begin() + 0xC000));
    EXPECT_EQ(munmap(addr, 0x8000), 0);

    // The last page: the file, then zeros.
    const u64 last = LEVEL.size() & ~u64{0x3FFF};
    addr = mmap(nullptr, 0x4000, PROT_READ_, MAP_PRIVATE_, fd, static_cast<s64>(last));
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    const auto bytes = Bytes(addr, 0x4000);
    const u64 tail = LEVEL.size() - last;
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.begin() + tail, LEVEL.begin() + last));
    EXPECT_TRUE(std::all_of(bytes.begin() + tail, bytes.end(), [](u8 b) { return b == 0; }));
    EXPECT_EQ(munmap(addr, 0x4000), 0);

    // A private writable copy: the game's file stays as it is.
    addr = mmap(nullptr, 0x4000, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_, fd, 0);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    static_cast<u8*>(addr)[0] = static_cast<u8>(LEVEL[0] ^ 0xFF);
    EXPECT_EQ(munmap(addr, 0x4000), 0);
    EXPECT_EQ(HostFile(folder / "Data" / "Levels" / "Level1.bin"), LEVEL);
    EXPECT_EQ(Close()(fd), 0);
}

TEST_F(FileMapTest, SharedWritesReachTheFile) {
    WriteFile(data / "save.bin", Pattern(0x4000, 3));
    const s32 fd = Open()("/data/save.bin", O_RDWR, 0);
    ASSERT_GE(fd, 3);
    void* addr = mmap(nullptr, 0x4000, PROT_READ_ | PROT_WRITE_, MAP_SHARED_, fd, 0);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    EXPECT_EQ(Bytes(addr, 0x4000), Pattern(0x4000, 3));
    std::memcpy(addr, "saved", 5);
    EXPECT_EQ(munmap(addr, 0x4000), 0);
    EXPECT_EQ(Close()(fd), 0);
    const auto host = HostFile(data / "save.bin");
    ASSERT_EQ(host.size(), 0x4000u);
    EXPECT_EQ(std::string(host.begin(), host.begin() + 5), "saved");
}

TEST_F(FileMapTest, SharedMapOfAReadOnlyFileIsReadOnly) {
    // It maps, but without write access, as the console has it.
    WriteFile(data / "save.bin", Pattern(0x4000, 3));
    const s32 fd = Open()("/data/save.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    void* addr = mmap(nullptr, 0x4000, PROT_READ_ | PROT_WRITE_, MAP_SHARED_, fd, 0);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    EXPECT_EQ(Bytes(addr, 0x4000), Pattern(0x4000, 3));
    void* start{};
    void* end{};
    s32 prot{};
    ASSERT_EQ(Libraries::Kernel::sceKernelQueryMemoryProtection(addr, &start, &end, &prot), 0);
    EXPECT_EQ(prot & PROT_WRITE_, 0);
    EXPECT_EQ(prot & PROT_READ_, PROT_READ_);
    EXPECT_EQ(munmap(addr, 0x4000), 0);
    EXPECT_EQ(Close()(fd), 0);
}

TEST_F(FileMapTest, ArchivedGameFile) {
    mnt->Unmount("/app0");
    mnt->Mount(zar, "/app0", true);
    const s32 fd = Open()("/app0/Data/Levels/Level1.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    // Across the archive's 64 KiB blocks.
    void* addr = mmap(nullptr, 0x14000, PROT_READ_, MAP_PRIVATE_, fd, 0xC000);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    EXPECT_EQ(Bytes(addr, 0x14000),
              std::vector<u8>(LEVEL.begin() + 0xC000, LEVEL.begin() + 0x20000));
    EXPECT_EQ(munmap(addr, 0x14000), 0);
    EXPECT_EQ(Close()(fd), 0);
}

TEST_F(FileMapTest, PackagedGameFile) {
    const std::vector<u8> eboot = Pattern(80000, 11);
    WriteFile(root / "homebrew.pkg",
              MakeHomebrewPkg(MakeCnt(SceSysFiles()), {{"eboot.bin", eboot}}));
    mnt->Unmount("/app0");
    mnt->Mount(root / "homebrew.pkg", "/app0", true);
    const s32 fd = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    void* addr = mmap(nullptr, 0x8000, PROT_READ_, MAP_PRIVATE_, fd, 0x8000);
    ASSERT_NE(addr, reinterpret_cast<void*>(-1)) << Errno();
    EXPECT_EQ(Bytes(addr, 0x8000),
              std::vector<u8>(eboot.begin() + 0x8000, eboot.begin() + 0x10000));
    EXPECT_EQ(munmap(addr, 0x8000), 0);
    EXPECT_EQ(Close()(fd), 0);
}

TEST_F(FileMapTest, Errors) {
    EXPECT_TRUE(
        Fails(reinterpret_cast<s64>(mmap(nullptr, 0x4000, PROT_READ_, MAP_PRIVATE_, 100, 0)),
              POSIX_EBADF));
    const s32 dir = Open()("/app0/Data", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_GE(dir, 3);
    EXPECT_TRUE(
        Fails(reinterpret_cast<s64>(mmap(nullptr, 0x4000, PROT_READ_, MAP_PRIVATE_, dir, 0)),
              POSIX_EINVAL));
    EXPECT_EQ(Close()(dir), 0);
    // Past the file's last page.
    const s32 fd = Open()("/app0/eboot.bin", O_RDONLY, 0);
    ASSERT_GE(fd, 3);
    const u64 pages = (EBOOT.size() + 0x3FFF) & ~u64{0x3FFF};
    EXPECT_TRUE(
        Fails(reinterpret_cast<s64>(mmap(nullptr, pages + 0x4000, PROT_READ_, MAP_PRIVATE_, fd, 0)),
              POSIX_EACCES));
    EXPECT_EQ(Close()(fd), 0);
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

// --- Starting in a window --------------------------------------------------------------------

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
namespace {

// The game ends the process with 7, as its exit does, once its log is written.
void PS5_SYSV_ABI ExitGame() {
    Common::Log::Flush();
    std::_Exit(7);
}

// The game ends itself.
template <s32 status>
void PS5_SYSV_ABI CallExit() {
    Libraries::Kernel::exit(status);
}

void PS5_SYSV_ABI FailAnAssert() {
    ASSERT_MSG(false, "No {}", "luck");
}

void PS5_SYSV_ABI WriteToNull() {
    *reinterpret_cast<volatile int*>(8) = 1;
}

// Writes what the launcher is told to stderr, where the death tests look.
void ListenForErrors() {
    Common::SetFatalErrorListener(
        [](std::string_view error) { std::cerr << "reported: " << error << std::endl; });
}

// An eboot whose entry calls `function`: sub rsp, 8; mov rax, function; call rax; int3. Or,
// without one, spins: jmp $.
std::vector<u8> StartingEboot(void(PS5_SYSV_ABI* function)()) {
    auto eboot = EbootModule();
    eboot.code.assign(TestElf::ENTRY, 0xCC);
    if (function == nullptr) {
        eboot.code.insert(eboot.code.end(), {0xEB, 0xFE});
    } else {
        const std::vector<u8> entry = {0x48, 0x83, 0xEC, 0x08, 0x48, 0xB8, 0,    0,   0,
                                       0,    0,    0,    0,    0,    0xFF, 0xD0, 0xCC};
        eboot.code.insert(eboot.code.end(), entry.begin(), entry.end());
        const u64 address = reinterpret_cast<u64>(function);
        std::memcpy(eboot.code.data() + TestElf::ENTRY + 6, &address, sizeof(address));
    }
    eboot.code.resize(TestElf::CODE_SIZE, 0xCC);
    return eboot.Build();
}

// Whether SDL's offscreen windows can have a presenter here.
bool CanPresentOffscreen() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    bool can = CanMakeVulkanWindows();
    if (can) {
        auto window = Frontend::WindowSDL::Create(640, 360, "shadPS5 test");
        can = window && Vulkan::Presenter::Create(*window);
    }
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
    return can;
}

} // namespace

// Start runs the game: these end in a child process, whose log the parent reads after.
TEST_F(RunTest, StartIsHeadlessByDefault) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(ExitGame));
    EXPECT_EXIT(
        {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(1);
        },
        ::testing::ExitedWithCode(7), "");
    const auto log = GameLog();
    EXPECT_NE(log.find("Starting shadPS5"), std::string::npos) << log;
    EXPECT_EQ(log.find("Window "), std::string::npos) << "not windowed by default";
    EXPECT_EQ(log.find("Running without a window"), std::string::npos);
}

// As the launcher's STOP does, also while the game is paused, with or without a window.
TEST_F(RunTest, RequestStopEndsTheEmulator) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    // The game never ends by itself.
    WriteFile(folder / "eboot.bin", StartingEboot(nullptr));
    EXPECT_EXIT(
        {
            if (!emulator->Run(folder, {})) {
                std::_Exit(1);
            }
            std::thread{[this] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                DebugState.PauseGuestThreads();
                emulator->RequestStop();
            }}.detach();
            emulator->Start();
        },
        ::testing::ExitedWithCode(0), "");
    EXPECT_NE(GameLog().find("The launcher stopped the emulator"), std::string::npos) << GameLog();
}

TEST_F(RunTest, StartRunsWithoutAWindowItCantMake) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(ExitGame));
    EXPECT_EXIT(
        {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "no such driver");
            emulator->SetWindowed(true);
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(1);
        },
        ::testing::ExitedWithCode(7), "");
    EXPECT_NE(GameLog().find("Running without a window"), std::string::npos) << GameLog();
}

TEST_F(RunTest, StartRunsWithoutAWindowWithoutAPresenter) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    if (!CanPresentOffscreen()) {
        GTEST_SKIP() << "no Vulkan device presents to SDL's offscreen windows";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(ExitGame));
    EXPECT_EXIT(
        {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            // A device that isn't there.
            EmulatorSettings.SetGpuId(1000);
            emulator->SetWindowed(true);
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(1);
        },
        ::testing::ExitedWithCode(7), "");
    const auto log = GameLog();
    const auto window = log.find("Window 1280x720");
    EXPECT_NE(window, std::string::npos) << log;
    EXPECT_NE(log.find("Running without a window", window), std::string::npos) << log;
}

TEST_F(RunTest, TheGameEndsTheEmulator) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(CallExit<0>));
    EXPECT_EXIT(
        {
            ListenForErrors();
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(3);
        },
        ::testing::ExitedWithCode(0), "^$");
}

TEST_F(RunTest, TheGamesStatusIsReported) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(CallExit<5>));
    EXPECT_EXIT(
        {
            ListenForErrors();
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(3);
        },
        ::testing::ExitedWithCode(1), "reported: The game ended with the status code 5");
}

TEST_F(RunTest, AFailedAssertIsReported) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(FailAnAssert));
    EXPECT_EXIT(
        {
            ListenForErrors();
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(3);
        },
        [](int status) { return !::testing::ExitedWithCode(0)(status); },
        "reported: Assertion Failed!\nNo luck");
}

TEST_F(RunTest, ACrashIsReported) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(WriteToNull));
    EXPECT_EXIT(
        {
            ListenForErrors();
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(3);
        },
        [](int status) { return !::testing::ExitedWithCode(0)(status); },
        "reported: Unhandled access violation: write to 0x0*8");
}

TEST_F(RunTest, ANeededWindowIsReported) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(ExitGame));
    EXPECT_EXIT(
        {
            ListenForErrors();
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "no such driver");
            emulator->SetWindowed(true, true);
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(3);
        },
        ::testing::ExitedWithCode(1),
        "reported: The game's window can't be opened: Failed to initialize SDL video");
}

TEST_F(RunTest, ANeededDeviceIsReported) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    if (!CanPresentOffscreen()) {
        GTEST_SKIP() << "no Vulkan device presents to SDL's offscreen windows";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    WriteFile(folder / "eboot.bin", StartingEboot(ExitGame));
    EXPECT_EXIT(
        {
            ListenForErrors();
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            EmulatorSettings.SetGpuId(1000);
            emulator->SetWindowed(true, true);
            if (emulator->Run(folder, {})) {
                emulator->Start();
            }
            std::_Exit(3);
        },
        ::testing::ExitedWithCode(1), "window can't be opened: Invalid physical device index 1000");
}

TEST_F(RunTest, ClosingTheWindowEndsTheEmulator) {
    if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
        GTEST_SKIP() << "games can't run in this build";
    }
    if (!CanPresentOffscreen()) {
        GTEST_SKIP() << "no Vulkan device presents to SDL's offscreen windows";
    }
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    // The game never ends: only the window's closing ends the emulator.
    WriteFile(folder / "eboot.bin", StartingEboot(nullptr));
    EXPECT_EXIT(
        {
            SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
            emulator->SetWindowed(true);
            if (!emulator->Run(folder, {})) {
                std::_Exit(1);
            }
            std::thread closer([this] {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (std::chrono::steady_clock::now() < until &&
                       GameLog().find("Window ") == std::string::npos) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                // The game has started by now, and the presenter has shown frames.
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                SDL_Event event{};
                event.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&event);
            });
            closer.detach();
            emulator->Start();
        },
        ::testing::ExitedWithCode(0), "");
    const auto log = GameLog();
    const auto window = log.find("Window 1280x720, video driver offscreen");
    EXPECT_NE(window, std::string::npos) << log;
    EXPECT_EQ(log.find("Running without a window"), std::string::npos) << log;
    EXPECT_NE(log.find("The window was closed", window), std::string::npos) << log;
}
#endif
