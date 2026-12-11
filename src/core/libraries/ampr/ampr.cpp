// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  libSceAmpr's command buffers and libkernel's APR, for the games that read their
//               files with them. A path resolves to an ID once, through the mount points; IDs
//               aren't given back. A command buffer's header is the game's (type, offset, number
//               of commands, size and buffer); its file reads are kept here, the record in the
//               game's buffer holding only the opcode, as libSceAmpr's own format isn't known.
//               A submission runs its reads at once, on the submitting thread, and is complete
//               when it returns: the result is written and the ID can be waited on once. Only
//               file reads so far: no gather, scatter, waits, writes on completion, events,
//               markers or AMM. A file's stat is stat's on its path, and a read into address 0
//               fails with EFAULT when it runs.

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/libraries/ampr/ampr.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"

namespace Libraries::Ampr {

namespace {

constexpr u32 MaxCommandBufferSize = 64 * 1024 * 1024;
constexpr u32 MaxPathsPerResolve = 1024;
constexpr u64 MaxReadSize = 0x1'0000'0000ull;
constexpr u64 MaxFileOffset = 0x100'0000'0000ull;
constexpr u64 MaxAppAddress = 0xF000'0000'0000ull;
constexpr u64 ReadChunkSize = 4 * 1024 * 1024;
// A directory's size, as APR gives it.
constexpr u64 DirectorySize = 0x10000;
// The opcode at a file read's record.
constexpr u8 ReadFileOpcode = 0x17;
// The type bit a file read sets.
constexpr u32 TypeGatherScatterValid = 0x10000;

struct ResolvedFile {
    std::string guest_path;
    std::filesystem::path host_path;
    u64 size;
};

struct ReadCommand {
    u64 record_offset;
    u32 file_id;
    u64 destination;
    u64 size;
    u64 file_offset;
};

struct CommandBufferState {
    std::vector<ReadCommand> reads;
};

std::mutex g_mutex;
// The resolved files by ID - 1, and the IDs by guest path.
std::vector<ResolvedFile> g_files;
std::unordered_map<std::string, u32> g_file_ids;
std::unordered_map<AmprCommandBuffer*, CommandBufferState> g_command_buffers;
// Submissions whose IDs haven't been waited on.
std::unordered_set<u32> g_submissions;
u32 g_next_submission = 1;

// -1 and errno, as libkernel's APR gives an error.
s32 PosixResult(s32 result) {
    if (result >= 0) {
        return result;
    }
    Kernel::ErrSceToPosix(result);
    return -1;
}

// A read's size is 1 byte to 4 GiB, all of it below the application's addresses.
bool IsValidRead(u64 destination, u64 size, u64 file_offset) {
    return size != 0 && size <= MaxReadSize && destination <= MaxAppAddress &&
           MaxAppAddress - destination >= size && file_offset < MaxFileOffset;
}

// An offset past 4 GiB takes a longer record.
u64 ReadFileRecordSize(u64 file_offset) {
    return (file_offset >> 32) != 0 ? 0x18 : 0x14;
}

s32 ResolveOne(const std::string& path, u32* id, u64* size) {
    if (path.empty()) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    std::scoped_lock lock{g_mutex};
    auto it = g_file_ids.find(path);
    if (it == g_file_ids.end()) {
        auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
        const auto host_path = mnt->GetHostPath(path);
        std::error_code ec;
        const auto status = std::filesystem::status(host_path, ec);
        if (ec || !std::filesystem::exists(status)) {
            LOG_WARNING(Lib_Kernel, "APR: {} isn't there", path);
            return PROSPERO_KERNEL_ERROR_ENOENT;
        }
        const u64 file_size = std::filesystem::is_directory(status)
                                  ? DirectorySize
                                  : std::filesystem::file_size(host_path, ec);
        g_files.push_back({path, host_path, ec ? 0 : file_size});
        it = g_file_ids.emplace(path, static_cast<u32>(g_files.size())).first;
        LOG_DEBUG(Lib_Kernel, "APR: {} is file {:#x}, {} bytes", path, it->second,
                  g_files.back().size);
    }
    if (id != nullptr) {
        *id = it->second;
    }
    if (size != nullptr) {
        *size = g_files[it->second - 1].size;
    }
    return PROSPERO_OK;
}

s32 ResolvePaths(const char* const* paths, u32 count, u32* ids, u64* sizes, u32* error_index) {
    if (paths == nullptr || count == 0 || count > MaxPathsPerResolve ||
        (ids == nullptr && sizes == nullptr)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    for (u32 i = 0; i < count; i++) {
        const s32 result = paths[i] == nullptr
                               ? PROSPERO_KERNEL_ERROR_EFAULT
                               : ResolveOne(paths[i], ids != nullptr ? &ids[i] : nullptr,
                                            sizes != nullptr ? &sizes[i] : nullptr);
        if (result != PROSPERO_OK) {
            if (ids != nullptr) {
                ids[i] = 0xFFFFFFFFu;
            }
            if (sizes != nullptr) {
                sizes[i] = 0;
            }
            if (error_index != nullptr) {
                *error_index = i;
            }
            return result;
        }
    }
    return PROSPERO_OK;
}

// Reads up to size bytes of the file at file_offset into the game's memory. Past the end of the
// file nothing is read, which isn't an error.
s32 ReadFile(const ReadCommand& read) {
    std::filesystem::path host_path;
    {
        std::scoped_lock lock{g_mutex};
        if (read.file_id == 0 || read.file_id > g_files.size()) {
            LOG_ERROR(Lib_Kernel, "APR: no file with ID {:#x}", read.file_id);
            return PROSPERO_KERNEL_ERROR_ENOENT;
        }
        host_path = g_files[read.file_id - 1].host_path;
    }
    Common::FS::IOFile file{host_path, Common::FS::FileAccessMode::Read};
    if (!file.IsOpen()) {
        LOG_ERROR(Lib_Kernel, "APR: can't open {}", host_path.string());
        return PROSPERO_KERNEL_ERROR_ENOENT;
    }
    if (read.destination == 0) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    const u64 file_size = file.GetSize();
    if (read.file_offset >= file_size) {
        return PROSPERO_OK;
    }
    if (!file.Seek(static_cast<s64>(read.file_offset))) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    const u64 readable = std::min(read.size, file_size - read.file_offset);
    auto* destination = reinterpret_cast<u8*>(read.destination);
    for (u64 done = 0; done < readable;) {
        const u64 chunk = std::min(ReadChunkSize, readable - done);
        const size_t got = file.ReadRaw<u8>(destination + done, chunk);
        if (got == 0) {
            break;
        }
        done += got;
    }
    return PROSPERO_OK;
}

s32 Submit(AmprCommandBuffer* command_buffer, u32 priority, AprResult* result, u32* id) {
    if (command_buffer == nullptr || priority > 6) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    std::vector<ReadCommand> reads;
    {
        std::scoped_lock lock{g_mutex};
        if (command_buffer->offset == 0) {
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        if (const auto it = g_command_buffers.find(command_buffer); it != g_command_buffers.end()) {
            reads = it->second.reads;
        }
    }
    s32 status = PROSPERO_OK;
    u32 error_offset = 0;
    for (const auto& read : reads) {
        status = ReadFile(read);
        if (status != PROSPERO_OK) {
            error_offset = static_cast<u32>(read.record_offset);
            break;
        }
    }
    if (result != nullptr) {
        *result = {.result = status, .error_offset = error_offset};
    }
    if (id != nullptr) {
        std::scoped_lock lock{g_mutex};
        u32 submission = g_next_submission++;
        if (submission == 0) {
            submission = g_next_submission++;
        }
        g_submissions.insert(submission);
        *id = submission;
    }
    return PROSPERO_OK;
}

} // namespace

s32 PS5_SYSV_ABI sceAmprCommandBufferConstructor(AmprCommandBuffer* command_buffer) {
    if (command_buffer == nullptr) {
        return PROSPERO_OK;
    }
    *command_buffer = {};
    std::scoped_lock lock{g_mutex};
    g_command_buffers.erase(command_buffer);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAmprCommandBufferDestructor(AmprCommandBuffer* command_buffer) {
    std::scoped_lock lock{g_mutex};
    g_command_buffers.erase(command_buffer);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAmprCommandBufferSetBuffer(AmprCommandBuffer* command_buffer, void* buffer,
                                               u32 size) {
    if (command_buffer == nullptr || buffer == nullptr ||
        (reinterpret_cast<u64>(buffer) & 3) != 0 || size == 0 || size > MaxCommandBufferSize ||
        (size & 3) != 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (command_buffer->buffer != 0) {
        return PROSPERO_KERNEL_ERROR_EBUSY;
    }
    command_buffer->buffer = reinterpret_cast<u64>(buffer);
    command_buffer->size = size;
    command_buffer->offset = 0;
    command_buffer->num_commands = 0;
    std::scoped_lock lock{g_mutex};
    g_command_buffers[command_buffer] = {};
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAmprCommandBufferReset(AmprCommandBuffer* command_buffer) {
    if (command_buffer == nullptr || command_buffer->buffer == 0) {
        return PROSPERO_KERNEL_ERROR_EPERM;
    }
    command_buffer->offset = 0;
    command_buffer->num_commands = 0;
    command_buffer->type &= ~TypeGatherScatterValid;
    std::scoped_lock lock{g_mutex};
    g_command_buffers[command_buffer] = {};
    return PROSPERO_OK;
}

void* PS5_SYSV_ABI sceAmprCommandBufferClearBuffer(AmprCommandBuffer* command_buffer) {
    if (command_buffer == nullptr || command_buffer->buffer == 0) {
        return nullptr;
    }
    void* const buffer = reinterpret_cast<void*>(command_buffer->buffer);
    command_buffer->buffer = 0;
    command_buffer->size = 0;
    std::scoped_lock lock{g_mutex};
    g_command_buffers.erase(command_buffer);
    return buffer;
}

u64 PS5_SYSV_ABI sceAmprCommandBufferGetSize(AmprCommandBuffer* command_buffer) {
    return command_buffer != nullptr ? command_buffer->size : 0;
}

u64 PS5_SYSV_ABI sceAmprCommandBufferGetCurrentOffset(AmprCommandBuffer* command_buffer) {
    return command_buffer != nullptr ? command_buffer->offset : 0;
}

u32 PS5_SYSV_ABI sceAmprCommandBufferGetNumCommands(AmprCommandBuffer* command_buffer) {
    return command_buffer != nullptr ? static_cast<u32>(command_buffer->num_commands) : 0;
}

void* PS5_SYSV_ABI sceAmprCommandBufferGetBufferBaseAddress(AmprCommandBuffer* command_buffer) {
    return command_buffer != nullptr ? reinterpret_cast<void*>(command_buffer->buffer) : nullptr;
}

s32 PS5_SYSV_ABI sceAmprAprCommandBufferConstructor(AmprCommandBuffer* command_buffer,
                                                    u64* reserved_state0, u64* reserved_state1) {
    if (command_buffer == nullptr) {
        return PROSPERO_OK;
    }
    // The two words after the header, unless the game keeps them elsewhere.
    auto* const words = reinterpret_cast<u64*>(command_buffer + 1);
    *(reserved_state0 != nullptr ? reserved_state0 : &words[0]) = 0;
    *(reserved_state1 != nullptr ? reserved_state1 : &words[1]) = 0;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAmprAprCommandBufferDestructor(AmprCommandBuffer*) {
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAmprAprCommandBufferReadFile(AmprCommandBuffer* command_buffer, u64*, u64*,
                                                 u32 file_id, void* destination, u64 size,
                                                 u64 file_offset) {
    const u64 address = reinterpret_cast<u64>(destination);
    if (command_buffer == nullptr || !IsValidRead(address, size, file_offset)) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (command_buffer->buffer == 0) {
        return PROSPERO_KERNEL_ERROR_EPERM;
    }
    const u64 record_size = ReadFileRecordSize(file_offset);
    if (record_size > command_buffer->size ||
        command_buffer->offset > command_buffer->size - record_size) {
        return PROSPERO_KERNEL_ERROR_EBUSY;
    }
    auto* const record = reinterpret_cast<u8*>(command_buffer->buffer) + command_buffer->offset;
    std::memset(record, 0, record_size);
    record[0] = ReadFileOpcode;
    std::scoped_lock lock{g_mutex};
    g_command_buffers[command_buffer].reads.push_back(
        {command_buffer->offset, file_id, address, size, file_offset});
    command_buffer->offset += static_cast<u32>(record_size);
    command_buffer->num_commands++;
    command_buffer->type |= TypeGatherScatterValid;
    return PROSPERO_OK;
}

u64 PS5_SYSV_ABI sceAmprMeasureCommandSizeReadFile(u32, void* destination, u64 size,
                                                   u64 file_offset) {
    return IsValidRead(reinterpret_cast<u64>(destination), size, file_offset)
               ? ReadFileRecordSize(file_offset)
               : static_cast<u32>(PROSPERO_KERNEL_ERROR_EINVAL);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIds(const char* const* paths, u32 count, u32* ids,
                                                   u32* error_index) {
    return PosixResult(ResolvePaths(paths, count, ids, nullptr, error_index));
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsAndFileSizes(const char* const* paths, u32 count,
                                                               u32* ids, u64* sizes,
                                                               u32* error_index) {
    return PosixResult(ResolvePaths(paths, count, ids, sizes, error_index));
}

s32 PS5_SYSV_ABI sceKernelAprGetFileSize(u32 file_id, u64* size) {
    if (size == nullptr) {
        return PosixResult(PROSPERO_KERNEL_ERROR_EINVAL);
    }
    std::scoped_lock lock{g_mutex};
    if (file_id == 0 || file_id > g_files.size()) {
        return PosixResult(PROSPERO_KERNEL_ERROR_ENOENT);
    }
    *size = g_files[file_id - 1].size;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceKernelAprGetFileStat(u32 file_id, Kernel::ProsperoKernelStat* stat) {
    if (stat == nullptr) {
        return PosixResult(PROSPERO_KERNEL_ERROR_EINVAL);
    }
    std::string guest_path;
    {
        std::scoped_lock lock{g_mutex};
        if (file_id == 0 || file_id > g_files.size()) {
            return PosixResult(PROSPERO_KERNEL_ERROR_ENOENT);
        }
        guest_path = g_files[file_id - 1].guest_path;
    }
    // As stat on its path does.
    return Kernel::posix_stat(guest_path.c_str(), stat);
}

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBuffer(AmprCommandBuffer* command_buffer, u32 priority) {
    return PosixResult(Submit(command_buffer, priority, nullptr, nullptr));
}

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetId(AmprCommandBuffer* command_buffer,
                                                         u32 priority, u32* id) {
    if (id == nullptr) {
        return PosixResult(PROSPERO_KERNEL_ERROR_EINVAL);
    }
    return PosixResult(Submit(command_buffer, priority, nullptr, id));
}

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetResult(AmprCommandBuffer* command_buffer,
                                                             u32 priority, AprResult* result,
                                                             u32* id) {
    return PosixResult(Submit(command_buffer, priority, result, id));
}

s32 PS5_SYSV_ABI sceKernelAprWaitCommandBuffer(u32 id) {
    std::scoped_lock lock{g_mutex};
    if (g_submissions.erase(id) == 0) {
        return PosixResult(PROSPERO_KERNEL_ERROR_ESRCH);
    }
    return PROSPERO_OK;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_files.clear();
    g_file_ids.clear();
    g_command_buffers.clear();
    g_submissions.clear();
    g_next_submission = 1;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("8aI7R7WaOlc", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferConstructor);
    LIB_FUNCTION("GuchCTefuZw", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferDestructor);
    LIB_FUNCTION("N-FSPA4S3nI", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferSetBuffer);
    LIB_FUNCTION("baQO9ez2gL4", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferReset);
    LIB_FUNCTION("ULvXMDz56po", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferClearBuffer);
    LIB_FUNCTION("tZDDEo2tE5k", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferGetSize);
    LIB_FUNCTION("GnxKOHEawhk", "libSceAmpr", 1, "libSceAmpr",
                 sceAmprCommandBufferGetCurrentOffset);
    LIB_FUNCTION("gzndltBEzWc", "libSceAmpr", 1, "libSceAmpr", sceAmprCommandBufferGetNumCommands);
    LIB_FUNCTION("RPCAhx-aabE", "libSceAmpr", 1, "libSceAmpr",
                 sceAmprCommandBufferGetBufferBaseAddress);
    LIB_FUNCTION("a8uLzYY--tM", "libSceAmpr", 1, "libSceAmpr", sceAmprAprCommandBufferConstructor);
    LIB_FUNCTION("Qs1xtplKo0U", "libSceAmpr", 1, "libSceAmpr", sceAmprAprCommandBufferDestructor);
    LIB_FUNCTION("mQ16-QdKv7k", "libSceAmpr", 1, "libSceAmpr", sceAmprAprCommandBufferReadFile);
    LIB_FUNCTION("vWU-odnS+fU", "libSceAmpr", 1, "libSceAmpr", sceAmprMeasureCommandSizeReadFile);

    LIB_FUNCTION("WT-5NKy42fw", "libkernel", 1, "libkernel", sceKernelAprResolveFilepathsToIds);
    LIB_FUNCTION("gEpBkcwxUjw", "libkernel", 1, "libkernel",
                 sceKernelAprResolveFilepathsToIdsAndFileSizes);
    LIB_FUNCTION("WvEu7yl3Ivg", "libkernel", 1, "libkernel", sceKernelAprGetFileSize);
    LIB_FUNCTION("ApkYaHb8Sek", "libkernel", 1, "libkernel", sceKernelAprGetFileStat);
    LIB_FUNCTION("eE4Szl8sil8", "libkernel", 1, "libkernel", sceKernelAprSubmitCommandBuffer);
    LIB_FUNCTION("qvMUCyyaCSI", "libkernel", 1, "libkernel",
                 sceKernelAprSubmitCommandBufferAndGetId);
    LIB_FUNCTION("ASoW5WE-UPo", "libkernel", 1, "libkernel",
                 sceKernelAprSubmitCommandBufferAndGetResult);
    LIB_FUNCTION("rqwFKI4PAiM", "libkernel", 1, "libkernel", sceKernelAprWaitCommandBuffer);
}

} // namespace Libraries::Ampr
