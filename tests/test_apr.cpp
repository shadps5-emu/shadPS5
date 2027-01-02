// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>

#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/apr.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"

using namespace Libraries::Kernel;
namespace fs = std::filesystem;

namespace {

constexpr u64 FILE_SIZE = 5_MB + 123; // more than one of the reads' chunks

u8 Byte(u64 offset) {
    return static_cast<u8>(offset * 7 + (offset >> 11));
}

// Commands as libSceAmpr writes them.
struct Commands {
    std::vector<u32> dwords;

    void Read(u32 id, u64 address, u64 size, u64 offset) {
        const bool is_far = offset >> 32;
        dwords.push_back(((is_far ? 5 : 4) << 8) | 0x28 | Low(offset));
        dwords.push_back(static_cast<u32>(size - 1));
        dwords.push_back(id);
        dwords.push_back(static_cast<u32>(address));
        dwords.push_back(Middle(offset, address));
        if (is_far) {
            dwords.push_back(static_cast<u32>(offset >> 32));
        }
    }

    void Gather(u64 size, u64 offset) {
        const bool is_far = offset >> 18;
        dwords.push_back(((is_far ? 2 : 1) << 8) | 0x29 | Low(offset));
        dwords.push_back(static_cast<u32>(size - 1));
        if (is_far) {
            dwords.push_back(static_cast<u32>(offset >> 18));
        }
    }

    void Scatter(u64 address, u64 size) {
        dwords.push_back(0x22A | static_cast<u32>((address >> 32) << 12));
        dwords.push_back(static_cast<u32>(size - 1));
        dwords.push_back(static_cast<u32>(address));
    }

    void GatherScatter(u64 address, u64 size, u64 offset) {
        dwords.push_back(0x32B | Low(offset));
        dwords.push_back(static_cast<u32>(size - 1));
        dwords.push_back(static_cast<u32>(address));
        dwords.push_back(Middle(offset, address));
    }

    void Write(u64 address, u64 value) {
        dwords.push_back(static_cast<u32>((address >> 32) << 16) | (2 << 14) |
                         static_cast<u32>((value & 3) << 12) | 0x305);
        dwords.push_back(static_cast<u32>(address));
        dwords.push_back(static_cast<u32>(value >> 2));
        dwords.push_back(static_cast<u32>(value >> 34));
    }

    void Trigger(ProsperoKernelEqueue eq, s32 id, u64 data) {
        dwords.push_back(static_cast<u32>((eq >> 32) << 16) | 0x408);
        dwords.push_back(static_cast<u32>(eq));
        dwords.push_back(static_cast<u32>(id));
        dwords.push_back(static_cast<u32>(data));
        dwords.push_back(static_cast<u32>(data >> 32));
    }

    static u32 Low(u64 offset) {
        return static_cast<u32>(offset & 0x3FFFF) << 12;
    }

    static u32 Middle(u64 offset, u64 address) {
        return static_cast<u32>(offset & 0xFFFC0000) | static_cast<u32>((address >> 32) & 0xFFFF);
    }

    ProsperoAmprCommandBuffer Buffer() const {
        const auto size = static_cast<u32>(dwords.size() * sizeof(u32));
        return {.type = 0, .used = size, .num_commands = 1, .size = size, .buffer = dwords.data()};
    }
};

// /app0 with a file, and guest memory to read it into.
class AprTest : public ::testing::Test {
protected:
    void SetUp() override {
        if constexpr (!Core::CAN_RESERVE_GUEST_RANGES) {
            GTEST_SKIP() << "this sanitizer's shadow memory is where the guest's ranges are";
        }
        root = fs::temp_directory_path() / "shadps5_apr_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        fs::create_directories(root / "data");
        std::string bytes(FILE_SIZE, '\0');
        for (u64 i = 0; i < FILE_SIZE; ++i) {
            bytes[i] = static_cast<char>(Byte(i));
        }
        std::ofstream(root / "data" / "big.bin", std::ios::binary) << bytes;
        std::ofstream(root / "data" / "small.bin", std::ios::binary) << "small";
        Mounts()->Mount(root, "/app0", true);

        memory = Core::Memory::Instance();
        ASSERT_TRUE(memory->SetupMemoryRegions({}));
        void* mapped = nullptr;
        ASSERT_EQ(sceKernelMapNamedFlexibleMemory(&mapped, MEMORY_SIZE, 3, 0, "apr"), PROSPERO_OK);
        dest = static_cast<u8*>(mapped);
        std::memset(dest, 0xEE, MEMORY_SIZE);
        address = reinterpret_cast<u64>(dest);
    }

    void TearDown() override {
        if (memory == nullptr) {
            return;
        }
        ResetApr();
        ResetEqueues();
        EXPECT_EQ(memory->UnmapMemory(address, MEMORY_SIZE), Core::KernelError::Ok);
        EXPECT_TRUE(memory->SetupMemoryRegions({}));
        Mounts()->UnmountAll();
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    static Core::FileSys::MntPoints* Mounts() {
        return Common::Singleton<Core::FileSys::MntPoints>::Instance();
    }

    static u32 Id(const char* path) {
        u32 id = 0;
        u32 error_index = 0;
        EXPECT_EQ(sceKernelAprResolveFilepathsToIds(&path, 1, &id, &error_index), 0);
        return id;
    }

    static ProsperoAprResult Submit(const Commands& commands) {
        const auto cb = commands.Buffer();
        ProsperoAprResult result{-1, 99};
        u32 id = 0;
        EXPECT_EQ(sceKernelAprSubmitCommandBufferAndGetResult(&cb, 3, &result, &id), 0);
        EXPECT_NE(id, 0u);
        EXPECT_EQ(sceKernelAprWaitCommandBuffer(id), 0);
        return result;
    }

    // The file's bytes from offset are at this place in the memory.
    void ExpectBytes(u64 place, u64 size, u64 offset) const {
        for (u64 i = 0; i < size; ++i) {
            ASSERT_EQ(dest[place + i], Byte(offset + i)) << "at " << place + i;
        }
    }

    static constexpr u64 MEMORY_SIZE = 8_MB;
    fs::path root;
    Core::MemoryManager* memory = nullptr;
    u8* dest = nullptr;
    u64 address = 0;
};

} // namespace

// The bytes that the PS5's libSceAmpr.sprx writes for two reads, and what's in them.
TEST_F(AprTest, TheModulesOwnPackets) {
    Commands commands;
    commands.Read(0x123456, 0x212340000, 0x8000, 0x7654321);
    commands.Read(0x123456, 0x212340000, 0x8000, 0x3007654321);
    const std::vector<u32> expected{0x14321428, 0x00007fff, 0x00123456, 0x12340000,
                                    0x07640002, 0x14321528, 0x00007fff, 0x00123456,
                                    0x12340000, 0x07640002, 0x00000030};
    EXPECT_EQ(commands.dwords, expected);
}

TEST_F(AprTest, ResolveGivesIds) {
    const char* paths[] = {"/app0/data/big.bin", "/app0/data/small.bin", "/app0/data//big.bin"};
    u32 ids[3]{};
    u64 sizes[3]{};
    u32 error_index = 77;
    EXPECT_EQ(sceKernelAprResolveFilepathsToIdsAndFileSizes(paths, 3, ids, sizes, &error_index), 0);
    EXPECT_NE(ids[0], 0u);
    EXPECT_NE(ids[0], ids[1]);
    EXPECT_EQ(ids[0], ids[2]) << "one file, one id";
    EXPECT_EQ(sizes[0], FILE_SIZE);
    EXPECT_EQ(sizes[1], 5u);

    const char* names[] = {"small.bin", "big.bin"};
    u32 prefixed[2]{};
    EXPECT_EQ(
        sceKernelAprResolveFilepathsWithPrefixToIds("/app0/data", names, 2, prefixed, nullptr), 0);
    EXPECT_EQ(prefixed[0], ids[1]);
    EXPECT_EQ(prefixed[1], ids[0]);

    u64 size = 0;
    EXPECT_EQ(sceKernelAprGetFileSize(ids[0], &size), 0);
    EXPECT_EQ(size, FILE_SIZE);
    EXPECT_EQ(sceKernelAprGetFileSize(1000, &size), -1);
    EXPECT_EQ(*__Error(), POSIX_EBADF);
}

TEST_F(AprTest, ResolveErrors) {
    const char* paths[] = {"/app0/data/small.bin", "/app0/data/none.bin", "/app0/data/big.bin"};
    u32 ids[3]{};
    u32 error_index = 77;
    EXPECT_EQ(sceKernelAprResolveFilepathsToIds(paths, 3, ids, &error_index), -1);
    EXPECT_EQ(*__Error(), POSIX_ENOENT);
    EXPECT_EQ(error_index, 1u);
    EXPECT_NE(ids[0], 0u);

    // Each path has its own result here.
    s32 results[3]{-1, -1, -1};
    EXPECT_EQ(sceKernelAprResolveFilepathsToIdsForEach(paths, 3, ids, results), 2);
    EXPECT_EQ(results[0], 0);
    EXPECT_EQ(results[1], PROSPERO_KERNEL_ERROR_ENOENT);
    EXPECT_EQ(results[2], 0);
    EXPECT_EQ(ids[1], PROSPERO_APR_FILE_ID_INVALID);

    EXPECT_EQ(sceKernelAprResolveFilepathsToIds(paths, 0, ids, &error_index), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
}

TEST_F(AprTest, ReadsFiles) {
    const u32 big = Id("/app0/data/big.bin");
    const u32 small = Id("/app0/data/small.bin");
    Commands commands;
    commands.Read(big, address, 0x100, 0);
    commands.Read(small, address + 0x100, 5, 0);
    commands.Read(big, address + 0x200, 0x100, FILE_SIZE - 0x100);
    const auto result = Submit(commands);
    EXPECT_EQ(result.result, 0);
    EXPECT_EQ(result.error_offset, 0u);
    ExpectBytes(0, 0x100, 0);
    EXPECT_EQ(std::memcmp(dest + 0x100, "small", 5), 0);
    EXPECT_EQ(dest[0x105], 0xEE) << "nothing past the read";
    ExpectBytes(0x200, 0x100, FILE_SIZE - 0x100);

    Commands whole;
    whole.Read(big, address, FILE_SIZE, 0);
    EXPECT_EQ(Submit(whole).result, 0);
    ExpectBytes(0, FILE_SIZE, 0);
    EXPECT_EQ(dest[FILE_SIZE], 0xEE);
}

TEST_F(AprTest, GathersAndScatters) {
    Commands commands;
    commands.Read(Id("/app0/data/big.bin"), address, 0x10, 0x1000);
    commands.Gather(0x20, 0x2000);           // after it in memory
    commands.Scatter(address + 0x400, 0x30); // after that in the file
    commands.Gather(0x10, 0x123456);         // an offset of over 18 bits
    commands.GatherScatter(address + 0x800, 0x40, 0x200001);
    EXPECT_EQ(Submit(commands).result, 0);
    ExpectBytes(0, 0x10, 0x1000);
    ExpectBytes(0x10, 0x20, 0x2000);
    EXPECT_EQ(dest[0x30], 0xEE);
    ExpectBytes(0x400, 0x30, 0x2020);
    ExpectBytes(0x430, 0x10, 0x123456);
    ExpectBytes(0x800, 0x40, 0x200001);

    // They need a read to follow.
    Commands alone;
    alone.Gather(0x20, 0);
    EXPECT_EQ(Submit(alone).result, PROSPERO_KERNEL_ERROR_EINVAL);
}

TEST_F(AprTest, FailuresSayWhere) {
    const u32 small = Id("/app0/data/small.bin");
    // Past the end: what there is, and an error. The next command doesn't run.
    Commands commands;
    commands.Read(small, address, 5, 0);
    commands.Read(small, address + 0x10, 8, 0);
    commands.Read(small, address + 0x20, 5, 0);
    auto result = Submit(commands);
    EXPECT_EQ(result.result, PROSPERO_KERNEL_ERROR_EINVAL);
    EXPECT_EQ(result.error_offset, 20u);
    EXPECT_EQ(std::memcmp(dest + 0x10, "small", 5), 0);
    EXPECT_EQ(dest[0x20], 0xEE);

    Commands unknown;
    unknown.Read(1000, address, 5, 0);
    EXPECT_EQ(Submit(unknown).result, PROSPERO_KERNEL_ERROR_EBADF);

    Commands nowhere;
    nowhere.Read(small, 0x10, 5, 0);
    EXPECT_EQ(Submit(nowhere).result, PROSPERO_KERNEL_ERROR_EFAULT);

    Commands cut;
    cut.Read(small, address, 5, 0);
    cut.dwords.pop_back();
    EXPECT_EQ(Submit(cut).result, PROSPERO_KERNEL_ERROR_EINVAL);

    Commands wait;
    wait.dwords = {0x101, 0}; // a wait on an address
    EXPECT_EQ(Submit(wait).result, PROSPERO_KERNEL_ERROR_EOPNOTSUPP);
}

TEST_F(AprTest, WritesAndTriggers) {
    ProsperoKernelEqueue eq{};
    ASSERT_EQ(sceKernelCreateEqueue(&eq, "apr"), PROSPERO_OK);
    int tag = 0;
    ASSERT_EQ(sceKernelAddAmprEvent(eq, 5, &tag), PROSPERO_OK);

    Commands commands;
    commands.Read(Id("/app0/data/small.bin"), address, 5, 0);
    commands.dwords.push_back(0x5452000F); // a nop
    commands.Write(address + 0x40, 0x123456789ABCDEF3);
    commands.Trigger(eq, 5, 0xFEDCBA9876543210);
    EXPECT_EQ(Submit(commands).result, 0);
    u64 written = 0;
    std::memcpy(&written, dest + 0x40, sizeof(written));
    EXPECT_EQ(written, 0x123456789ABCDEF3u);

    ProsperoKernelEvent event{};
    int count = 0;
    u32 timeout = 0;
    ASSERT_EQ(sceKernelWaitEqueue(eq, &event, 1, &count, &timeout), PROSPERO_OK);
    ASSERT_EQ(count, 1);
    EXPECT_EQ(event.ident, 5u);
    EXPECT_EQ(event.filter, ProsperoKernelEvent::Filter::Ampr);
    EXPECT_EQ(static_cast<u64>(event.data), 0xFEDCBA9876543210u);
    EXPECT_EQ(event.udata, &tag);

    EXPECT_EQ(sceKernelDeleteAmprEvent(eq, 5), PROSPERO_OK);
    EXPECT_EQ(sceKernelDeleteAmprEvent(eq, 5), PROSPERO_KERNEL_ERROR_ENOENT);
}

TEST_F(AprTest, SubmitErrorsAndIds) {
    Commands commands;
    commands.dwords = {0x5452000F};
    auto cb = commands.Buffer();
    u32 first = 0;
    u32 second = 0;
    EXPECT_EQ(sceKernelAprSubmitCommandBufferAndGetId(&cb, 1, &first), 0);
    EXPECT_EQ(sceKernelAprSubmitCommandBuffer(&cb, 1), 0);
    EXPECT_EQ(sceKernelAprSubmitCommandBufferAndGetId(&cb, 1, &second), 0);
    EXPECT_EQ(second, first + 2);

    EXPECT_EQ(sceKernelAprSubmitCommandBuffer(&cb, 7), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
    cb.used = 0;
    EXPECT_EQ(sceKernelAprSubmitCommandBuffer(&cb, 1), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
    cb.buffer = nullptr;
    EXPECT_EQ(sceKernelAprSubmitCommandBuffer(&cb, 1), -1);
    EXPECT_EQ(*__Error(), POSIX_EPERM);

    EXPECT_EQ(sceKernelAprWaitCommandBuffer(second + 1), -1);
    EXPECT_EQ(*__Error(), POSIX_EINVAL);
}
