// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <vector>

#include "core/file_sys/fs.h"
#include "core/loader/dwarf.h"
#include "core/loader/elf.h"
#include "elf_builder.h"
#include "memory_file.h"

namespace fs = std::filesystem;
using Core::Loader::Elf;

namespace {

void Open(Elf& elf, std::vector<u8> bytes) {
    elf.Open(std::make_unique<TestElf::MemoryFile>(std::move(bytes)));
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
    EXPECT_EQ(elf.GetSegmentHeader().size(), 3u);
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
    TestElf::Put(bytes, 0x04, 0x20, 1); // PS5 magic, a version neither has
    Elf elf;
    Open(elf, bytes);
    EXPECT_FALSE(elf.IsSelfFile());
    EXPECT_FALSE(elf.IsElfFile());
}

TEST(ElfTest, Ps5SelfOfThePs4Version) {
    // The PS5 magic with the PS4's version 0x00
    auto bytes = TestElf::MakeSelf();
    TestElf::Put(bytes, 0x04, 0x00, 1);
    Elf elf;
    Open(elf, bytes);
    EXPECT_TRUE(elf.IsSelfFile());
    EXPECT_TRUE(elf.IsElfFile());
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

TEST(ElfTest, FromHostFileAndMount) {
    const fs::path dir = fs::temp_directory_path() / "shadps5_elf_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto bytes = TestElf::MakeSelf();
    std::ofstream(dir / "eboot.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));

    // The modules keep their files open, and Windows can't delete open files: they go first.
    {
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
    }
    fs::remove_all(dir);
}

// --- The EH frame header (Dwarf) --------------------------------------------------

namespace {

// A header: version, the three encodings, then the frame pointer and the FDE count.
std::vector<u8> EhHeader(u8 version, u8 ptr_enc, u8 count_enc, std::vector<u8> rest) {
    std::vector<u8> bytes = {version, ptr_enc, count_enc, 0x3B};
    bytes.insert(bytes.end(), rest.begin(), rest.end());
    return bytes;
}

std::optional<Dwarf::EHHeaderInfo> Decode(const std::vector<u8>& bytes) {
    Dwarf::EHHeaderInfo info;
    const auto start = reinterpret_cast<uintptr_t>(bytes.data());
    if (!Dwarf::DecodeEHHdr(start, start + bytes.size(), info)) {
        return std::nullopt;
    }
    return info;
}

} // namespace

TEST(DwarfTest, EHFrameHeader) {
    using namespace Dwarf;
    // The usual one: the frame relative to the pointer, and 4-byte count.
    auto bytes = EhHeader(1, DW_EH_PE_pcrel | DW_EH_PE_sdata4, DW_EH_PE_udata4,
                          {0xFC, 0xFF, 0xFF, 0xFF, 2, 0, 0, 0});
    auto info = Decode(bytes);
    ASSERT_TRUE(info);
    const auto start = reinterpret_cast<uintptr_t>(bytes.data());
    EXPECT_EQ(info->eh_frame_ptr, start + 4 - 4) << "-4 from where the pointer is";
    EXPECT_EQ(info->fde_count, 2u);
    EXPECT_EQ(info->table, start + 12);
    EXPECT_EQ(info->table_enc, 0x3B);

    // Each format, absolute.
    const struct {
        u8 format;
        std::vector<u8> value;
        uintptr_t expected;
    } formats[] = {
        {DW_EH_PE_udata2, {0x34, 0x12}, 0x1234},
        {DW_EH_PE_sdata2, {0xFE, 0xFF}, ~uintptr_t{1}},
        {DW_EH_PE_udata4, {0x78, 0x56, 0x34, 0x12}, 0x12345678},
        {DW_EH_PE_sdata4, {0xFF, 0xFF, 0xFF, 0xFF}, ~uintptr_t{0}},
        {DW_EH_PE_udata8, {1, 2, 3, 4, 5, 6, 7, 8}, 0x0807060504030201},
        {DW_EH_PE_sdata8, {1, 2, 3, 4, 5, 6, 7, 0x88}, 0x8807060504030201},
        {DW_EH_PE_ptr, {1, 2, 3, 4, 5, 6, 7, 8}, 0x0807060504030201},
    };
    for (const auto& f : formats) {
        bytes = EhHeader(1, f.format, DW_EH_PE_omit, f.value);
        info = Decode(bytes);
        ASSERT_TRUE(info) << int(f.format);
        EXPECT_EQ(info->eh_frame_ptr, f.expected) << int(f.format);
        EXPECT_EQ(info->fde_count, 0u) << "omitted";
        EXPECT_EQ(info->table, reinterpret_cast<uintptr_t>(bytes.data()) + bytes.size());
        // One byte short.
        bytes.pop_back();
        EXPECT_FALSE(Decode(bytes)) << int(f.format);
    }

    // Relative to the header.
    bytes = EhHeader(1, DW_EH_PE_datarel | DW_EH_PE_udata2, DW_EH_PE_udata2, {0x10, 0, 3, 0});
    info = Decode(bytes);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->eh_frame_ptr, reinterpret_cast<uintptr_t>(bytes.data()) + 0x10);
    EXPECT_EQ(info->fde_count, 3u);

    // What isn't read.
    EXPECT_FALSE(Decode({})) << "empty";
    EXPECT_FALSE(Decode({1, 0x1B, 3})) << "short";
    EXPECT_FALSE(Decode(EhHeader(2, DW_EH_PE_udata4, DW_EH_PE_omit, {0, 0, 0, 0}))) << "version";
    for (const u8 encoding :
         {u8(DW_EH_PE_textrel | DW_EH_PE_udata4), u8(DW_EH_PE_funcrel | DW_EH_PE_udata4),
          u8(DW_EH_PE_aligned | DW_EH_PE_udata4), u8(DW_EH_PE_indirect | DW_EH_PE_udata4),
          u8(DW_EH_PE_uleb128), u8(0x7F)}) {
        EXPECT_FALSE(Decode(EhHeader(1, encoding, DW_EH_PE_omit, {0, 0, 0, 0}))) << int(encoding);
    }
    EXPECT_FALSE(Decode(EhHeader(1, DW_EH_PE_udata4, DW_EH_PE_udata4, {0, 0, 0, 0, 1, 0})))
        << "a count past the end";
    EXPECT_FALSE(Decode(
        EhHeader(1, DW_EH_PE_udata4, DW_EH_PE_textrel | DW_EH_PE_udata4, {0, 0, 0, 0, 1, 0, 0, 0})))
        << "a count that can't be read";
}
