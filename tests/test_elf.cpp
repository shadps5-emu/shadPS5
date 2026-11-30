// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>
#include <thread>

#include "core/file_sys/fs.h"
#include "core/loader/elf.h"
#include "elf_builder.h"

namespace fs = std::filesystem;
using Core::Loader::Elf;

namespace {

// A read-only file in memory, so the damage sweeps don't touch the disk.
class MemoryFile final : public Core::FileSys::IFile {
public:
    explicit MemoryFile(std::vector<u8> data) : m_data(std::move(data)) {}

    s64 Read(void* dst, u64 size) override {
        const u64 count = std::min<u64>(size, m_data.size() - m_pos);
        if (count != 0) {
            std::memcpy(dst, m_data.data() + m_pos, count);
        }
        m_pos += count;
        return static_cast<s64>(count);
    }
    s64 Write(const void*, u64) override {
        return -1;
    }
    bool Seek(s64 offset, Common::FS::SeekOrigin origin) override {
        s64 base = 0;
        if (origin == Common::FS::SeekOrigin::CurrentPosition) {
            base = static_cast<s64>(m_pos);
        } else if (origin == Common::FS::SeekOrigin::End) {
            base = static_cast<s64>(m_data.size());
        }
        if (offset < -base || offset > static_cast<s64>(m_data.size()) - base) {
            return false;
        }
        m_pos = static_cast<u64>(base + offset);
        return true;
    }
    u64 Tell() const override {
        return m_pos;
    }
    u64 Size() const override {
        return m_data.size();
    }
    bool Flush() override {
        return true;
    }
    bool IsOpen() const override {
        return true;
    }

private:
    std::vector<u8> m_data;
    u64 m_pos = 0;
};

void Open(Elf& elf, std::vector<u8> bytes) {
    elf.Open(std::make_unique<MemoryFile>(std::move(bytes)));
}

std::vector<u8> Code() {
    std::vector<u8> code(TestElf::CODE_SIZE);
    for (u64 i = 0; i < code.size(); ++i) {
        code[i] = TestElf::CodeByte(i);
    }
    return code;
}

// The checks a game's eboot gets, for a module built from options.
void ExpectReadable(Elf& elf, const TestElf::Options& options = {}) {
    ASSERT_TRUE(elf.IsElfFile());
    EXPECT_FALSE(elf.IsEncrypted());
    EXPECT_EQ(elf.GetElfEntry(), TestElf::ENTRY);
    const auto phdrs = elf.GetProgramHeader();
    ASSERT_EQ(phdrs.size(), TestElf::SegmentCount(options));
    EXPECT_EQ(phdrs[0].p_type, PT_LOAD);
    EXPECT_EQ(phdrs[0].p_flags, PF_READ_EXEC);
    EXPECT_EQ(phdrs[0].p_offset, TestElf::CODE_OFFSET);

    std::vector<u8> code(TestElf::CODE_SIZE);
    ASSERT_TRUE(elf.TryLoadSegment(reinterpret_cast<u64>(code.data()), phdrs[0].p_offset,
                                   phdrs[0].p_filesz));
    EXPECT_EQ(code, Code());

    // Part of a segment, from its middle.
    std::array<u8, 4> part{};
    ASSERT_TRUE(elf.TryLoadSegment(reinterpret_cast<u64>(part.data()), TestElf::CODE_OFFSET + 8,
                                   part.size()));
    EXPECT_EQ(part[0], TestElf::CodeByte(8));
    EXPECT_EQ(part[3], TestElf::CodeByte(11));

    if (options.procparam) {
        EXPECT_EQ(phdrs[1].p_type, PT_SCE_PROCPARAM);
        std::array<u32, 6> param{};
        ASSERT_TRUE(elf.TryLoadSegment(reinterpret_cast<u64>(param.data()),
                                       TestElf::PROCPARAM_OFFSET, sizeof(param)));
        EXPECT_EQ(param[2], 0x4942524Fu); // "ORBI"
        EXPECT_EQ(param[4], options.ps4_sdk);
        EXPECT_EQ(param[5], options.ps5_sdk);
    }
}

// Everything the loader can be asked about a module. A damaged one may fail anywhere, but
// must not read out of bounds (run this under ASan).
void Probe(Elf& elf) {
    (void)elf.IsSelfFile();
    if (!elf.IsElfFile()) {
        return;
    }
    (void)elf.IsEncrypted();
    (void)elf.ElfHeaderStr();
    for (u16 i = 0; i < elf.GetProgramHeader().size(); ++i) {
        (void)elf.ElfPHeaderStr(i);
        const auto& phdr = elf.GetProgramHeader()[i];
        std::vector<u8> buffer(std::min<u64>(phdr.p_filesz, 0x1000));
        (void)elf.TryLoadSegment(reinterpret_cast<u64>(buffer.data()), phdr.p_offset,
                                 buffer.size());
    }
}

void Sweep(const std::vector<u8>& bytes) {
    for (std::size_t length = 0; length < bytes.size(); ++length) {
        Elf elf;
        Open(elf, {bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(length)});
        Probe(elf);
    }
    for (std::size_t offset = 0; offset < bytes.size(); ++offset) {
        for (const u8 flip : {0x01, 0x80, 0xFF}) {
            auto damaged = bytes;
            damaged[offset] ^= flip;
            Elf elf;
            Open(elf, std::move(damaged));
            Probe(elf);
        }
    }
}

} // namespace

TEST(ElfTest, Ps5Elf) {
    Elf elf;
    Open(elf, TestElf::MakeElf());
    EXPECT_FALSE(elf.IsSelfFile());
    EXPECT_TRUE(elf.IsNextGen());
    EXPECT_FALSE(elf.IsSharedLib());
    ExpectReadable(elf);
}

TEST(ElfTest, Ps5Self) {
    Elf elf;
    Open(elf, TestElf::MakeSelf());
    EXPECT_TRUE(elf.IsSelfFile());
    EXPECT_EQ(elf.GetSElfHeader().magic, self_header::signature_ps5);
    EXPECT_EQ(elf.GetSegmentHeader().size(), 2u);
    EXPECT_TRUE(elf.IsNextGen());
    ExpectReadable(elf);
}

TEST(ElfTest, Ps4Modules) {
    // Readable, so libraries can be; Run refuses them as games.
    TestElf::Options ps4;
    ps4.abi_version = 0;
    for (const auto& bytes : {TestElf::MakeElf(ps4), TestElf::MakeSelf(ps4, false)}) {
        Elf elf;
        Open(elf, bytes);
        EXPECT_FALSE(elf.IsNextGen());
        ExpectReadable(elf, ps4);
    }
    Elf self;
    Open(self, TestElf::MakeSelf(ps4, false));
    EXPECT_EQ(self.GetSElfHeader().magic, self_header::signature);
}

TEST(ElfTest, AbiVersion3) {
    TestElf::Options options;
    options.abi_version = 3;
    Elf elf;
    Open(elf, TestElf::MakeElf(options));
    EXPECT_TRUE(elf.IsNextGen());
    ExpectReadable(elf, options);
}

TEST(ElfTest, Library) {
    TestElf::Options options;
    options.type = 0xFE18;
    Elf elf;
    Open(elf, TestElf::MakeElf(options));
    EXPECT_TRUE(elf.IsSharedLib());
    ExpectReadable(elf, options);
}

TEST(ElfTest, EncryptedSelf) {
    Elf elf;
    Open(elf, TestElf::MakeSelf({}, true, true));
    // The headers are plain in a SELF, only the segments are encrypted.
    ASSERT_TRUE(elf.IsElfFile());
    EXPECT_TRUE(elf.IsEncrypted());
    std::array<u8, 8> buffer{};
    EXPECT_FALSE(elf.TryLoadSegment(reinterpret_cast<u64>(buffer.data()), TestElf::CODE_OFFSET,
                                    buffer.size()));
}

TEST(ElfTest, SectionHeaders) {
    TestElf::Options options;
    options.section_headers = true;
    Elf elf;
    Open(elf, TestElf::MakeElf(options));
    ExpectReadable(elf, options);

    // A broken section table doesn't stop the module from loading.
    auto bytes = TestElf::MakeElf(options);
    TestElf::Put(bytes, 0x28, 0x100000, 8);
    Open(elf, bytes);
    ExpectReadable(elf, options);
}

TEST(ElfTest, NotModules) {
    // Each is the PS5 executable with one field changed.
    const struct {
        u64 offset;
        u64 value;
        int size;
    } changes[] = {
        {0x00, 0x00, 1},   // magic
        {0x04, 1, 1},      // 32-bit
        {0x05, 2, 1},      // big-endian
        {0x06, 0, 1},      // ident version
        {0x07, 0, 1},      // not FreeBSD
        {0x08, 1, 1},      // ABI version 1
        {0x10, 0xFE00, 2}, // ET_SCE_EXEC: never a PS5 module
        {0x10, 2, 2},      // ET_EXEC
        {0x12, 3, 2},      // i386
        {0x14, 2, 4},      // version
        {0x36, 32, 2},     // program header size
        {0x3A, 40, 2},     // section header size
        {0x20, 0x170, 8},  // program headers past the end
        {0x38, 0xFFFF, 2}, // too many program headers
    };
    for (const auto& change : changes) {
        auto bytes = TestElf::MakeElf();
        TestElf::Put(bytes, change.offset, change.value, change.size);
        Elf elf;
        Open(elf, bytes);
        EXPECT_FALSE(elf.IsElfFile()) << std::hex << change.offset << " = " << change.value;
    }

    Elf empty;
    Open(empty, {});
    EXPECT_FALSE(empty.IsElfFile());
    Elf text;
    Open(text, {'h', 'e', 'l', 'l', 'o'});
    EXPECT_FALSE(text.IsElfFile());
}

TEST(ElfTest, UnknownSelf) {
    // A SELF magic with a header that isn't a known SELF is read as a (broken) ELF.
    auto bytes = TestElf::MakeSelf();
    TestElf::Put(bytes, 0x04, 0x00, 1); // PS5 magic, PS4 version
    Elf elf;
    Open(elf, bytes);
    EXPECT_FALSE(elf.IsSelfFile());
    EXPECT_FALSE(elf.IsElfFile());
}

TEST(ElfTest, SegmentsOutsideTheFile) {
    std::array<u8, 0x100> buffer{};
    const u64 dst = reinterpret_cast<u64>(buffer.data());

    Elf elf;
    Open(elf, TestElf::MakeElf());
    ASSERT_TRUE(elf.IsElfFile());
    EXPECT_TRUE(elf.TryLoadSegment(dst, 0x170, 0x10));
    EXPECT_FALSE(elf.TryLoadSegment(dst, 0x170, 0x11));
    EXPECT_FALSE(elf.TryLoadSegment(dst, 0x1000, 1));
    EXPECT_FALSE(elf.TryLoadSegment(dst, ~u64{0}, 2));
    EXPECT_TRUE(elf.TryLoadSegment(dst, 0x1000, 0)) << "nothing to read";

    Elf self;
    Open(self, TestElf::MakeSelf());
    ASSERT_TRUE(self.IsElfFile());
    // Past the end of the code segment, and in no segment at all.
    EXPECT_FALSE(self.TryLoadSegment(dst, TestElf::CODE_OFFSET + 8, TestElf::CODE_SIZE));
    EXPECT_FALSE(self.TryLoadSegment(dst, 0x40, 8));

    // A SELF segment for a program header that doesn't exist.
    auto bytes = TestElf::MakeSelf();
    TestElf::Put(bytes, 0x20, 0x800 | (u64{100} << 20), 8);
    Open(self, bytes);
    ASSERT_TRUE(self.IsElfFile());
    EXPECT_FALSE(self.TryLoadSegment(dst, TestElf::CODE_OFFSET, 8));
}

TEST(ElfTest, DamagedElf) {
    TestElf::Options options;
    options.section_headers = true;
    Sweep(TestElf::MakeElf(options));
}

TEST(ElfTest, DamagedSelf) {
    Sweep(TestElf::MakeSelf());
}

namespace {

// Windows won't delete a file anything has open, and a virus scanner may hold one that was
// just written for a moment. A file of ours left open stays open, so after two seconds of
// retries it is ours.
bool RemoveAllRetrying(const fs::path& dir) {
    for (int attempt = 0; attempt < 40; attempt++) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        if (!ec) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

} // namespace

TEST(ElfTest, FromHostFileAndMount) {
    const fs::path dir = fs::temp_directory_path() / "shadps5_elf_test";
    ASSERT_TRUE(RemoveAllRetrying(dir)) << "a folder left by an earlier run can't be deleted";
    fs::create_directories(dir);
    const auto bytes = TestElf::MakeSelf();
    std::ofstream(dir / "eboot.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));

    Elf elf;
    elf.Open(dir / "eboot.bin");
    ExpectReadable(elf);

    Core::FileSys::MntPoints mnt;
    mnt.Mount(dir, "/app0", true);
    Elf mounted;
    mounted.Open(mnt.Open("/app0/eboot.bin"));
    ExpectReadable(mounted);

    Elf missing;
    missing.Open(dir / "missing.bin");
    EXPECT_FALSE(missing.IsElfFile());
    Elf missing_mounted;
    missing_mounted.Open(mnt.Open("/app0/missing.bin"));
    EXPECT_FALSE(missing_mounted.IsElfFile());

    mnt.UnmountAll();
    EXPECT_TRUE(RemoveAllRetrying(dir)) << "a file in " << dir.string() << " is still open";
}
