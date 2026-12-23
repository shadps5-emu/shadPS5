// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-22  libkernel's half of APR. A submit runs its commands before it returns, so a wait
//               never blocks. Commands: file reads with their gathers and scatters, writes of a
//               value, event queue triggers, nops and markers. No waits, counters or memory
//               mapping yet: one of those ends the buffer with an error. No AmprSystem events.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/kernel/kernel.h"
#include "core/libraries/kernel/apr.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

namespace {

// A command's first dword has its opcode in bits 0 to 7 and its length in dwords, less one, in
// bits 8 to 11.
enum class AprOp : u8 {
    WriteAddress = 0x05,
    WriteEqueue = 0x08,
    Nop = 0x0F, // and markers
    ReadFile = 0x28,
    ReadGather = 0x29,
    ReadScatter = 0x2A,
    ReadGatherScatter = 0x2B,
    ReadReset = 0x2F,
    WriteAddressFlush = 0x75,
    WriteEqueueFlush = 0x78,
};

constexpr u32 MaxPriority = 6;
// libSceAmpr's ReadFile takes ids of 31 bits; 24 are plenty.
constexpr size_t MaxFileIds = 0xFFFFFF;

std::mutex g_files_mutex;
std::vector<std::string> g_files; // by id, less one
std::unordered_map<std::string, ProsperoAprFileId> g_file_ids;
std::atomic<ProsperoAprSubmitId> g_last_submit{0};

s32 PosixError(s32 error) {
    *__Error() = error;
    return -1;
}

std::string FilePath(ProsperoAprFileId id) {
    std::scoped_lock lock{g_files_mutex};
    return id != 0 && id <= g_files.size() ? g_files[id - 1] : std::string{};
}

// Gives the file's id, and its size if asked. Returns a POSIX error.
s32 ResolvePath(const char* prefix, const char* path, ProsperoAprFileId& id, u64* size) {
    if (path == nullptr) {
        return POSIX_EFAULT;
    }
    std::string full;
    if (prefix != nullptr) {
        full = prefix;
        if (!full.empty() && !full.ends_with('/')) {
            full += '/';
        }
    }
    full += path;

    ProsperoKernelStat sb{};
    if (posix_stat(full.c_str(), &sb) != 0) {
        return *__Error();
    }
    if ((sb.st_mode & 0170000) == 0040000) {
        return POSIX_EISDIR;
    }
    const auto name = Core::FileSys::MntPoints::SanitizeGuestPath(full);
    if (!name) {
        return POSIX_ENAMETOOLONG;
    }

    std::scoped_lock lock{g_files_mutex};
    if (const auto it = g_file_ids.find(*name); it != g_file_ids.end()) {
        id = it->second;
    } else {
        if (g_files.size() >= MaxFileIds) {
            return POSIX_ENFILE;
        }
        g_files.push_back(*name);
        id = static_cast<ProsperoAprFileId>(g_files.size());
        g_file_ids.emplace(*name, id);
        LOG_DEBUG(Kernel_Fs, "APR file {} = {}", id, *name);
    }
    if (size != nullptr) {
        *size = static_cast<u64>(sb.st_size);
    }
    return 0;
}

// Stops at the first path that fails.
s32 ResolveAll(const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids,
               u64* sizes, u32* error_index) {
    if (count == 0) {
        return PosixError(POSIX_EINVAL);
    }
    if (paths == nullptr || ids == nullptr) {
        return PosixError(POSIX_EFAULT);
    }
    for (u32 i = 0; i < count; ++i) {
        if (const s32 error =
                ResolvePath(prefix, paths[i], ids[i], sizes != nullptr ? &sizes[i] : nullptr);
            error != 0) {
            LOG_WARNING(Kernel_Fs, "Can't resolve {}{}: error {}", prefix ? prefix : "",
                        paths[i] ? paths[i] : "null", error);
            if (error_index != nullptr) {
                *error_index = i;
            }
            return PosixError(error);
        }
    }
    return 0;
}

// Tries every path, with a result for each. Returns how many it found.
s32 ResolveEach(const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids,
                u64* sizes, s32* results) {
    if (count == 0) {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    if (paths == nullptr || ids == nullptr || results == nullptr) {
        return PROSPERO_KERNEL_ERROR_EFAULT;
    }
    s32 found = 0;
    for (u32 i = 0; i < count; ++i) {
        ProsperoAprFileId id = PROSPERO_APR_FILE_ID_INVALID;
        u64 size = 0;
        const s32 error = ResolvePath(prefix, paths[i], id, &size);
        ids[i] = id;
        if (sizes != nullptr) {
            sizes[i] = size;
        }
        results[i] = error == 0 ? 0 : ErrnoToSceKernelError(error);
        found += error == 0;
    }
    return found;
}

// Runs a buffer's commands in order, up to the first that fails.
class AprRunner {
public:
    ProsperoAprResult Run(const u32* commands, u32 num_dwords) {
        for (u32 pos = 0; pos < num_dwords;) {
            const u32* cmd = commands + pos;
            const u32 length = ((cmd[0] >> 8) & 0xF) + 1;
            const s32 error =
                length > num_dwords - pos ? PROSPERO_KERNEL_ERROR_EINVAL : RunCommand(cmd, length);
            if (error != 0) {
                LOG_ERROR(Kernel_Fs, "APR command {:#010x} at {:#x} failed: {:#x}", cmd[0], pos * 4,
                          static_cast<u32>(error));
                return {.result = error, .error_offset = pos * 4};
            }
            pos += length;
        }
        return {};
    }

private:
    s32 RunCommand(const u32* cmd, u32 length) {
        const auto op = static_cast<AprOp>(cmd[0] & 0xFF);
        // A read's file offset: 18 bits in the first dword, 14 beside the address's upper half
        // and 8 more in a last dword that only the offsets that need it have.
        const u64 offset_low = (cmd[0] >> 12) & 0x3FFFF;
        switch (op) {
        case AprOp::ReadFile:
            if (length < 5) {
                return PROSPERO_KERNEL_ERROR_EINVAL;
            }
            m_file_id = cmd[2] & 0x7FFFFFFF;
            m_address = Address(cmd[4], cmd[3]);
            m_offset = offset_low | (cmd[4] & 0xFFFC0000) | High(cmd, length, 5);
            m_can_continue = true;
            return Read(cmd[1]);
        case AprOp::ReadGather:
            // Another part of the file, after the last one in memory.
            if (length < 2 || !m_can_continue) {
                return PROSPERO_KERNEL_ERROR_EINVAL;
            }
            m_offset = offset_low | (length > 2 ? static_cast<u64>(cmd[2] & 0x3FFFFF) << 18 : 0);
            return Read(cmd[1]);
        case AprOp::ReadScatter:
            // The next part of the file, elsewhere in memory.
            if (length < 3 || !m_can_continue) {
                return PROSPERO_KERNEL_ERROR_EINVAL;
            }
            m_address = Address(cmd[0] >> 12, cmd[2]);
            return Read(cmd[1]);
        case AprOp::ReadGatherScatter:
            if (length < 4 || !m_can_continue) {
                return PROSPERO_KERNEL_ERROR_EINVAL;
            }
            m_address = Address(cmd[3], cmd[2]);
            m_offset = offset_low | (cmd[3] & 0xFFFC0000) | High(cmd, length, 4);
            return Read(cmd[1]);
        case AprOp::ReadReset:
            m_can_continue = false;
            return 0;
        case AprOp::WriteAddress:
        case AprOp::WriteAddressFlush:
            return WriteAddress(cmd, length);
        case AprOp::WriteEqueue:
        case AprOp::WriteEqueueFlush:
            return WriteEqueue(cmd, length);
        case AprOp::Nop:
            return 0;
        }
        LOG_ERROR(Kernel_Fs, "(STUBBED) APR opcode {:#x}", cmd[0] & 0xFF);
        return PROSPERO_KERNEL_ERROR_EOPNOTSUPP;
    }

    static VAddr Address(u32 high, u32 low) {
        return (static_cast<u64>(high & 0xFFFF) << 32) | low;
    }

    static u64 High(const u32* cmd, u32 length, u32 index) {
        return length > index ? static_cast<u64>(cmd[index] & 0xFF) << 32 : 0;
    }

    // Reads into m_address from m_offset, and moves both past it.
    s32 Read(u32 size_minus_one) {
        const u64 size = static_cast<u64>(size_minus_one) + 1;
        auto* memory = Core::Memory::Instance();
        if (!memory->IsValidMapping(m_address, size)) {
            LOG_ERROR(Kernel_Fs, "APR read into {:#x}, size {:#x}", m_address, size);
            return PROSPERO_KERNEL_ERROR_EFAULT;
        }
        if (!m_file || m_open_id != m_file_id) {
            const std::string path = FilePath(m_file_id);
            if (path.empty()) {
                LOG_ERROR(Kernel_Fs, "APR read of unknown file {}", m_file_id);
                return PROSPERO_KERNEL_ERROR_EBADF;
            }
            m_file = Common::Singleton<Core::FileSys::MntPoints>::Instance()->Open(path);
            if (!m_file || !m_file->IsOpen()) {
                m_file.reset();
                LOG_ERROR(Kernel_Fs, "Can't open {}", path);
                return PROSPERO_KERNEL_ERROR_EIO;
            }
            m_open_id = m_file_id;
        }

        const u64 file_size = m_file->Size();
        const u64 available = m_offset < file_size ? std::min(size, file_size - m_offset) : 0;
        if (available != 0) {
            if (!m_file->Seek(static_cast<s64>(m_offset), Common::FS::SeekOrigin::SetOrigin)) {
                return PROSPERO_KERNEL_ERROR_EIO;
            }
            memory->InvalidateMemory(m_address, available);
        }
        // Through a buffer, as sceKernelRead does: the host can't read into memory that the GPU's
        // page tracking protects.
        static constexpr u64 ChunkSize = 4_MB;
        static thread_local std::vector<u8> chunk;
        chunk.resize(std::max<u64>(chunk.size(), std::min(available, ChunkSize)));
        for (u64 done = 0; done < available;) {
            const s64 bytes =
                m_file->Read(chunk.data(), std::min<u64>(available - done, ChunkSize));
            if (bytes <= 0) {
                return PROSPERO_KERNEL_ERROR_EIO;
            }
            std::memcpy(reinterpret_cast<void*>(m_address + done), chunk.data(), bytes);
            done += static_cast<u64>(bytes);
        }
        if (available != size) {
            LOG_ERROR(Kernel_Fs, "APR read past the end of {}: offset {:#x}, size {:#x} of {:#x}",
                      FilePath(m_file_id), m_offset, size, file_size);
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        m_address += size;
        m_offset += size;
        return 0;
    }

    s32 WriteAddress(const u32* cmd, u32 length) {
        // 0 is a value; the others are the time and the counters.
        const u32 kind = length < 2 ? ~0u : cmd[1] & 7;
        if (kind != 0) {
            LOG_ERROR(Kernel_Fs, "(STUBBED) APR write of kind {}", kind);
            return PROSPERO_KERNEL_ERROR_EOPNOTSUPP;
        }
        u64 value = (cmd[0] >> 12) & 3;
        value |= length > 2 ? static_cast<u64>(cmd[2]) << 2 : 0;
        value |= length > 3 ? static_cast<u64>(cmd[3]) << 34 : 0;
        const VAddr address = Address(cmd[0] >> 16, cmd[1] & ~7u);
        auto* memory = Core::Memory::Instance();
        if (!memory->IsValidMapping(address, sizeof(u64))) {
            return PROSPERO_KERNEL_ERROR_EFAULT;
        }
        memory->InvalidateMemory(address, sizeof(u64));
        std::atomic_ref{*reinterpret_cast<u64*>(address)}.store(value, std::memory_order_release);
        return 0;
    }

    s32 WriteEqueue(const u32* cmd, u32 length) {
        if (length < 5) {
            return PROSPERO_KERNEL_ERROR_EINVAL;
        }
        const auto eq = static_cast<ProsperoKernelEqueue>(Address(cmd[0] >> 16, cmd[1]));
        const auto id = static_cast<s32>(cmd[2]);
        const u64 data = (static_cast<u64>(cmd[4]) << 32) | cmd[3];
        const auto equeue = GetEqueue(eq);
        if (!equeue || !equeue->TriggerEvent(id, ProsperoKernelEvent::Filter::Ampr,
                                             reinterpret_cast<void*>(data))) {
            LOG_WARNING(Kernel_Fs, "No Ampr event {} in event queue {:#x}", id, eq);
        }
        return 0;
    }

    ProsperoAprFileId m_file_id{};
    ProsperoAprFileId m_open_id{};
    std::unique_ptr<Core::FileSys::IFile> m_file;
    VAddr m_address{};
    u64 m_offset{};
    bool m_can_continue{};
};

s32 Submit(const ProsperoAmprCommandBuffer* cb, u32 priority, ProsperoAprResult* result,
           ProsperoAprSubmitId* id) {
    if (cb == nullptr) {
        return PosixError(POSIX_EFAULT);
    }
    if (cb->buffer == nullptr) {
        return PosixError(POSIX_EPERM);
    }
    if (cb->used == 0 || priority > MaxPriority) {
        LOG_ERROR(Kernel_Fs, "Bad APR submit: {:#x} bytes, priority {}", cb->used, priority);
        return PosixError(POSIX_EINVAL);
    }
    const auto outcome = AprRunner{}.Run(cb->buffer, cb->used / sizeof(u32));
    if (result != nullptr) {
        *result = outcome;
    }
    const ProsperoAprSubmitId submit = ++g_last_submit;
    if (id != nullptr) {
        *id = submit;
    }
    return 0;
}

} // namespace

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIds(const char* const* paths, u32 count,
                                                   ProsperoAprFileId* ids, u32* error_index) {
    return ResolveAll(nullptr, paths, count, ids, nullptr, error_index);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsAndFileSizes(const char* const* paths, u32 count,
                                                               ProsperoAprFileId* ids, u64* sizes,
                                                               u32* error_index) {
    return ResolveAll(nullptr, paths, count, ids, sizes, error_index);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIds(const char* prefix,
                                                             const char* const* paths, u32 count,
                                                             ProsperoAprFileId* ids,
                                                             u32* error_index) {
    return ResolveAll(prefix, paths, count, ids, nullptr, error_index);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes(
    const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids, u64* sizes,
    u32* error_index) {
    return ResolveAll(prefix, paths, count, ids, sizes, error_index);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsForEach(const char* const* paths, u32 count,
                                                          ProsperoAprFileId* ids, s32* results) {
    return ResolveEach(nullptr, paths, count, ids, nullptr, results);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsToIdsAndFileSizesForEach(const char* const* paths,
                                                                      u32 count,
                                                                      ProsperoAprFileId* ids,
                                                                      u64* sizes, s32* results) {
    return ResolveEach(nullptr, paths, count, ids, sizes, results);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIdsForEach(
    const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids, s32* results) {
    return ResolveEach(prefix, paths, count, ids, nullptr, results);
}

s32 PS5_SYSV_ABI sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizesForEach(
    const char* prefix, const char* const* paths, u32 count, ProsperoAprFileId* ids, u64* sizes,
    s32* results) {
    return ResolveEach(prefix, paths, count, ids, sizes, results);
}

s32 PS5_SYSV_ABI sceKernelAprGetFileStat(ProsperoAprFileId id, ProsperoKernelStat* sb) {
    const std::string path = FilePath(id);
    if (path.empty()) {
        return PosixError(POSIX_EBADF);
    }
    return posix_stat(path.c_str(), sb);
}

s32 PS5_SYSV_ABI sceKernelAprGetFileSize(ProsperoAprFileId id, u64* size) {
    ProsperoKernelStat sb{};
    if (sceKernelAprGetFileStat(id, &sb) != 0) {
        return -1;
    }
    if (size == nullptr) {
        return PosixError(POSIX_EFAULT);
    }
    *size = static_cast<u64>(sb.st_size);
    return 0;
}

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBuffer(const ProsperoAmprCommandBuffer* cb,
                                                 u32 priority) {
    return Submit(cb, priority, nullptr, nullptr);
}

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetResult(const ProsperoAmprCommandBuffer* cb,
                                                             u32 priority,
                                                             ProsperoAprResult* result,
                                                             ProsperoAprSubmitId* id) {
    return Submit(cb, priority, result, id);
}

s32 PS5_SYSV_ABI sceKernelAprSubmitCommandBufferAndGetId(const ProsperoAmprCommandBuffer* cb,
                                                         u32 priority, ProsperoAprSubmitId* id) {
    return Submit(cb, priority, nullptr, id);
}

s32 PS5_SYSV_ABI sceKernelAprWaitCommandBuffer(ProsperoAprSubmitId id) {
    if (id == 0 || id > g_last_submit) {
        LOG_ERROR(Kernel_Fs, "Unknown APR submit {}", id);
        return PosixError(POSIX_EINVAL);
    }
    return 0;
}

s32 PS5_SYSV_ABI sceKernelAddAmprEvent(ProsperoKernelEqueue eq, s32 id, void* udata) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    EqueueEvent event{};
    event.event.ident = static_cast<u64>(static_cast<s64>(id));
    event.event.filter = ProsperoKernelEvent::Filter::Ampr;
    event.event.flags = ProsperoKernelEvent::Flags::Add | ProsperoKernelEvent::Flags::Clear;
    event.event.udata = udata;
    return equeue->AddEvent(event) ? PROSPERO_OK : PROSPERO_KERNEL_ERROR_ENOMEM;
}

s32 PS5_SYSV_ABI sceKernelDeleteAmprEvent(ProsperoKernelEqueue eq, s32 id) {
    const auto equeue = GetEqueue(eq);
    if (!equeue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    return equeue->RemoveEvent(static_cast<u64>(static_cast<s64>(id)),
                               ProsperoKernelEvent::Filter::Ampr)
               ? PROSPERO_OK
               : PROSPERO_KERNEL_ERROR_ENOENT;
}

void ResetApr() {
    std::scoped_lock lock{g_files_mutex};
    g_files.clear();
    g_file_ids.clear();
    g_last_submit = 0;
}

void RegisterApr(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libkernel", 1, "libkernel");
    lib.Export<&sceKernelAprResolveFilepathsToIds>("WT-5NKy42fw");
    lib.Export<&sceKernelAprResolveFilepathsToIdsAndFileSizes>("gEpBkcwxUjw");
    lib.Export<&sceKernelAprResolveFilepathsWithPrefixToIds>("i3HWvW35jao");
    lib.Export<&sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes>("w5fcCG+t31g");
    lib.Export<&sceKernelAprResolveFilepathsToIdsForEach>("eYAh2vlCY-U");
    lib.Export<&sceKernelAprResolveFilepathsToIdsAndFileSizesForEach>("QzB4O+bJQyA");
    lib.Export<&sceKernelAprResolveFilepathsWithPrefixToIdsForEach>("VB-BtuIW8Xc");
    lib.Export<&sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizesForEach>("C+Khtbbx2g8");
    lib.Export<&sceKernelAprGetFileSize>("WvEu7yl3Ivg");
    lib.Export<&sceKernelAprGetFileStat>("ApkYaHb8Sek");
    lib.Export<&sceKernelAprSubmitCommandBuffer>("eE4Szl8sil8");
    lib.Export<&sceKernelAprSubmitCommandBufferAndGetResult>("ASoW5WE-UPo");
    lib.Export<&sceKernelAprSubmitCommandBufferAndGetId>("qvMUCyyaCSI");
    lib.Export<&sceKernelAprWaitCommandBuffer>("rqwFKI4PAiM");
    lib.Export<&sceKernelAddAmprEvent>("bBfz7kMF2Ho");
    lib.Export<&sceKernelDeleteAmprEvent>("bMmid3pfyjo");
}

} // namespace Libraries::Kernel
