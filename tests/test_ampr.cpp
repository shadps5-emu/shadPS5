// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/libraries/ampr/ampr.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "guest_test.h"

using namespace Guest;
using Libraries::Ampr::AmprCommandBuffer;
using Libraries::Ampr::AprResult;

namespace {

// A game's APR command buffer: libSceAmpr's header and the two words APR keeps after it.
struct AprCommandBuffer {
    AmprCommandBuffer header;
    std::array<u64, 2> state;
};

using ConstructorFn = s32(PS5_SYSV_ABI*)(AmprCommandBuffer*);
using AprConstructorFn = s32(PS5_SYSV_ABI*)(AmprCommandBuffer*, u64*, u64*);
using SetBufferFn = s32(PS5_SYSV_ABI*)(AmprCommandBuffer*, void*, u32);
using ReadFileFn = s32(PS5_SYSV_ABI*)(AmprCommandBuffer*, u64*, u64*, u32, void*, u64, u64);
using MeasureReadFileFn = u64(PS5_SYSV_ABI*)(u32, void*, u64, u64);
using ResolveFn = s32(PS5_SYSV_ABI*)(const char* const*, u32, u32*, u32*);
using ResolveSizesFn = s32(PS5_SYSV_ABI*)(const char* const*, u32, u32*, u64*, u32*);
using FileSizeFn = s32(PS5_SYSV_ABI*)(u32, u64*);
using FileStatFn = s32(PS5_SYSV_ABI*)(u32, Libraries::Kernel::ProsperoKernelStat*);
using SubmitFn = s32(PS5_SYSV_ABI*)(AmprCommandBuffer*, u32, AprResult*, u32*);
using WaitFn = s32(PS5_SYSV_ABI*)(u32);

template <typename F>
F Ampr(const char* nid) {
    return Hle<F>(nid, "libSceAmpr", "libSceAmpr");
}

class AmprTest : public GameTest {
protected:
    void SetUp() override {
        GameTest::SetUp();
        if (IsSkipped()) {
            return;
        }
        Libraries::Ampr::Reset();
        *Libraries::Kernel::__Error() = 0;
        file_a.resize(100'000);
        for (size_t i = 0; i < file_a.size(); i++) {
            file_a[i] = static_cast<u8>(i * 7 + i / 256);
        }
        WriteFile("Data/a.bin", file_a);
        WriteFile("Data/b.bin", {'b', 'b', 'b'});
    }

    void TearDown() override {
        Libraries::Ampr::Reset();
        GameTest::TearDown();
    }

    void WriteFile(const std::string& name, const std::vector<u8>& bytes) const {
        std::filesystem::create_directories((root / name).parent_path());
        std::ofstream(root / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }

    // The game's set up: libSceAmpr's constructor, APR's, and the buffer.
    static void Construct(AprCommandBuffer& cb, std::vector<u32>& buffer) {
        EXPECT_EQ(Ampr<ConstructorFn>("8aI7R7WaOlc")(&cb.header), PROSPERO_OK);
        EXPECT_EQ(Ampr<AprConstructorFn>("a8uLzYY--tM")(&cb.header, &cb.state[0], &cb.state[1]),
                  PROSPERO_OK);
        EXPECT_EQ(Ampr<SetBufferFn>("N-FSPA4S3nI")(&cb.header, buffer.data(),
                                                   static_cast<u32>(buffer.size() * 4)),
                  PROSPERO_OK);
    }

    static s32 Read(AprCommandBuffer& cb, u32 id, void* destination, u64 size, u64 offset) {
        return Ampr<ReadFileFn>("mQ16-QdKv7k")(&cb.header, &cb.state[0], &cb.state[1], id,
                                               destination, size, offset);
    }

    static s32 Errno() {
        const s32 error = *Libraries::Kernel::__Error();
        *Libraries::Kernel::__Error() = 0;
        return error;
    }

    std::vector<u8> file_a;
};

} // namespace

// As the game loads a file: paths to IDs, reads recorded, submitted with a result and an ID,
// waited on, and the buffer reset for the next.
TEST_F(AmprTest, ReadsFilesAsTheGameDoes) {
    const std::array<const char*, 2> paths = {"/app0/Data/a.bin", "/app0/Data/b.bin"};
    std::array<u32, 2> ids{};
    u32 error_index = 99;
    const auto resolve = Libkernel<ResolveFn>("WT-5NKy42fw");
    ASSERT_EQ(resolve(paths.data(), 2, ids.data(), &error_index), 0);
    EXPECT_NE(ids[0], ids[1]);
    EXPECT_NE(ids[0], 0u);
    EXPECT_EQ(error_index, 99u) << "untouched without an error";
    std::array<u32, 1> again{};
    ASSERT_EQ(resolve(paths.data() + 1, 1, again.data(), nullptr), 0);
    EXPECT_EQ(again[0], ids[1]) << "a path keeps its ID";
    std::filesystem::rename(root / "Data/b.bin", root / "Data/b.moved");
    ASSERT_EQ(resolve(paths.data() + 1, 1, again.data(), nullptr), 0)
        << "even once its file is gone";
    EXPECT_EQ(again[0], ids[1]);
    std::filesystem::rename(root / "Data/b.moved", root / "Data/b.bin");
    std::array<u64, 2> sizes{};
    ASSERT_EQ(Libkernel<ResolveSizesFn>("gEpBkcwxUjw")(paths.data(), 2, ids.data(), sizes.data(),
                                                       nullptr),
              0);
    EXPECT_EQ(sizes[0], file_a.size());
    EXPECT_EQ(sizes[1], 3u);
    u64 size = 0;
    EXPECT_EQ(Libkernel<FileSizeFn>("WvEu7yl3Ivg")(ids[0], &size), 0);
    EXPECT_EQ(size, file_a.size());
    // A file's stat, as the game sizes its buffer from it.
    Libraries::Kernel::ProsperoKernelStat st{};
    ASSERT_EQ(Libkernel<FileStatFn>("ApkYaHb8Sek")(ids[0], &st), 0);
    EXPECT_EQ(st.st_size, static_cast<s64>(file_a.size()));
    EXPECT_EQ(st.st_mode & 0170000u, 0100000u) << "a regular file";

    AprCommandBuffer cb{};
    cb.state = {1, 2};
    std::vector<u32> buffer(64, 0xFFFFFFFFu);
    Construct(cb, buffer);
    EXPECT_EQ(cb.state, (std::array<u64, 2>{0, 0})) << "APR's words are cleared";
    EXPECT_EQ(cb.header.buffer, reinterpret_cast<u64>(buffer.data()));
    EXPECT_EQ(cb.header.size, 256u);

    std::vector<u8> first(0x8000, 0xEE);
    std::vector<u8> second(8, 0xEE);
    ASSERT_EQ(Read(cb, ids[0], first.data(), first.size(), 0x1000), PROSPERO_OK);
    ASSERT_EQ(Read(cb, ids[1], second.data(), second.size(), 0), PROSPERO_OK);
    EXPECT_EQ(cb.header.offset, 0x28u) << "two 20-byte records";
    EXPECT_EQ(cb.header.num_commands, 2);
    EXPECT_EQ(buffer[0] & 0xFF, 0x17u) << "the read's opcode";
    EXPECT_EQ(buffer[5] & 0xFF, 0x17u);
    EXPECT_EQ(first[0], 0xEE) << "nothing's read before the submission";

    AprResult result{-1, 99};
    u32 submission = 0;
    ASSERT_EQ(Libkernel<SubmitFn>("ASoW5WE-UPo")(&cb.header, 1, &result, &submission), 0);
    EXPECT_EQ(result.result, 0);
    EXPECT_EQ(result.error_offset, 0u);
    EXPECT_NE(submission, 0u);
    EXPECT_TRUE(std::equal(first.begin(), first.end(), file_a.begin() + 0x1000));
    EXPECT_EQ(second, (std::vector<u8>{'b', 'b', 'b', 0xEE, 0xEE, 0xEE, 0xEE, 0xEE}))
        << "up to the file's end";
    EXPECT_EQ(Libkernel<WaitFn>("rqwFKI4PAiM")(submission), 0);
    EXPECT_EQ(Libkernel<WaitFn>("rqwFKI4PAiM")(submission), -1) << "waited on already";
    EXPECT_EQ(Errno(), POSIX_ESRCH);

    // Reset: the next file's reads, from the start of the buffer.
    EXPECT_EQ(Ampr<ConstructorFn>("baQO9ez2gL4")(&cb.header), PROSPERO_OK);
    EXPECT_EQ(cb.header.offset, 0u);
    EXPECT_EQ(cb.header.num_commands, 0);
    EXPECT_EQ(Libkernel<SubmitFn>("ASoW5WE-UPo")(&cb.header, 1, &result, &submission), -1)
        << "nothing to submit";
    EXPECT_EQ(Errno(), POSIX_EINVAL);
    std::fill(first.begin(), first.end(), 0xEE);
    ASSERT_EQ(Read(cb, ids[0], first.data(), 16, 0), PROSPERO_OK);
    ASSERT_EQ(Libkernel<SubmitFn>("ASoW5WE-UPo")(&cb.header, 1, nullptr, nullptr), 0);
    EXPECT_TRUE(std::equal(first.begin(), first.begin() + 16, file_a.begin()));
    EXPECT_EQ(first[16], 0xEE) << "only the reads since the reset";
    EXPECT_EQ(Hle<ConstructorFn>("GuchCTefuZw", "libSceAmpr", "libSceAmpr")(&cb.header),
              PROSPERO_OK);
}

TEST_F(AmprTest, Errors) {
    const auto resolve = Libkernel<ResolveFn>("WT-5NKy42fw");
    const std::array<const char*, 2> paths = {"/app0/Data/a.bin", "/app0/Data/missing.bin"};
    std::array<u32, 2> ids{};
    u32 error_index = 99;
    EXPECT_EQ(resolve(paths.data(), 2, ids.data(), &error_index), -1);
    EXPECT_EQ(Errno(), POSIX_ENOENT);
    EXPECT_EQ(error_index, 1u);
    EXPECT_EQ(ids[1], 0xFFFFFFFFu);
    EXPECT_EQ(resolve(paths.data(), 0, ids.data(), nullptr), -1);
    EXPECT_EQ(Errno(), POSIX_EINVAL);
    EXPECT_EQ(resolve(nullptr, 1, ids.data(), nullptr), -1);
    EXPECT_EQ(Errno(), POSIX_EINVAL);
    u64 size = 0;
    EXPECT_EQ(Libkernel<FileSizeFn>("WvEu7yl3Ivg")(1000, &size), -1);
    EXPECT_EQ(Errno(), POSIX_ENOENT);
    Libraries::Kernel::ProsperoKernelStat st{};
    EXPECT_EQ(Libkernel<FileStatFn>("ApkYaHb8Sek")(1000, &st), -1);
    EXPECT_EQ(Errno(), POSIX_ENOENT);
    EXPECT_EQ(Libkernel<FileStatFn>("ApkYaHb8Sek")(ids[0], nullptr), -1);
    EXPECT_EQ(Errno(), POSIX_EINVAL);

    AprCommandBuffer cb{};
    std::vector<u32> buffer(10);
    EXPECT_EQ(Ampr<ConstructorFn>("8aI7R7WaOlc")(&cb.header), PROSPERO_OK);
    std::vector<u8> destination(64);
    EXPECT_EQ(Read(cb, ids[0], destination.data(), 64, 0), PROSPERO_KERNEL_ERROR_EPERM)
        << "no buffer yet";
    EXPECT_EQ(Ampr<SetBufferFn>("N-FSPA4S3nI")(&cb.header, buffer.data(), 6),
              PROSPERO_KERNEL_ERROR_EINVAL)
        << "a whole number of words";
    EXPECT_EQ(Ampr<SetBufferFn>("N-FSPA4S3nI")(&cb.header, buffer.data(), 40), PROSPERO_OK);
    EXPECT_EQ(Ampr<SetBufferFn>("N-FSPA4S3nI")(&cb.header, buffer.data(), 40),
              PROSPERO_KERNEL_ERROR_EBUSY)
        << "it has one";
    EXPECT_EQ(Read(cb, ids[0], destination.data(), 0, 0), PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(Read(cb, ids[0], nullptr, ~u64{0}, 0), PROSPERO_KERNEL_ERROR_EINVAL);

    // An offset past 4 GiB takes 24 bytes, as the measure says.
    const auto measure = Ampr<MeasureReadFileFn>("vWU-odnS+fU");
    EXPECT_EQ(measure(0, destination.data(), 64, 0), 0x14u);
    EXPECT_EQ(measure(0, destination.data(), 64, 0x1'0000'0000ull), 0x18u);
    EXPECT_EQ(measure(0, destination.data(), 0, 0), static_cast<u32>(PROSPERO_KERNEL_ERROR_EINVAL));
    ASSERT_EQ(Read(cb, ids[0], destination.data(), 64, 0x1'0000'0000ull), PROSPERO_OK);
    EXPECT_EQ(cb.header.offset, 0x18u);
    EXPECT_EQ(Read(cb, ids[0], destination.data(), 64, 0), PROSPERO_KERNEL_ERROR_EBUSY)
        << "20 more bytes don't fit in 40";

    // A read of a file with no ID fails the submission at its record; past the end, nothing.
    EXPECT_EQ(Ampr<ConstructorFn>("baQO9ez2gL4")(&cb.header), PROSPERO_OK);
    ASSERT_EQ(Read(cb, ids[0], destination.data(), 64, 0x1'0000'0000ull - 0x1000), PROSPERO_OK);
    ASSERT_EQ(Read(cb, 1000, destination.data(), 64, 0), PROSPERO_OK);
    AprResult result{};
    u32 submission = 0;
    ASSERT_EQ(Libkernel<SubmitFn>("ASoW5WE-UPo")(&cb.header, 1, &result, &submission), 0);
    EXPECT_EQ(result.result, PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(result.error_offset, 0x14u) << "the second record";
    EXPECT_EQ(Libkernel<WaitFn>("rqwFKI4PAiM")(submission), 0);
    EXPECT_EQ(Libkernel<SubmitFn>("ASoW5WE-UPo")(&cb.header, 7, &result, nullptr), -1)
        << "priorities 0 to 6";
    EXPECT_EQ(Errno(), POSIX_EINVAL);

    // A read into address 0 is recorded, and fails when it runs.
    EXPECT_EQ(Ampr<ConstructorFn>("baQO9ez2gL4")(&cb.header), PROSPERO_OK);
    ASSERT_EQ(Read(cb, ids[0], nullptr, 64, 0), PROSPERO_OK);
    ASSERT_EQ(Libkernel<SubmitFn>("ASoW5WE-UPo")(&cb.header, 1, &result, nullptr), 0);
    EXPECT_EQ(result.result, PROSPERO_KERNEL_ERROR_EFAULT);
    EXPECT_EQ(result.error_offset, 0u);
}
