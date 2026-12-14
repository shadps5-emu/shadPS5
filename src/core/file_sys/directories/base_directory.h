// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  Copied from shadPS4 Emulator Project: the entries of a directory a game opened, for
//               read and getdents.

#pragma once

#include <vector>
#include "common/types.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"

namespace Libraries::Kernel {
struct ProsperoKernelStat;
struct ProsperoKernelIovec;
struct ProsperoKernelDirent;
} // namespace Libraries::Kernel

namespace Core::Directories {

class BaseDirectory {
protected:
    static inline u32 fileno_pool{10};

    static u32 next_fileno() {
        return ++fileno_pool;
    }

    s64 file_offset = 0;
    u64 directory_size = 0;
    std::vector<u8> dirent_cache_bin{};

public:
    explicit BaseDirectory();

    virtual ~BaseDirectory() = 0;

    virtual s64 read([[maybe_unused]] void* buf, [[maybe_unused]] u64 nbytes) {
        return PROSPERO_KERNEL_ERROR_EISDIR;
    }

    virtual s64 readv(const Libraries::Kernel::ProsperoKernelIovec* iov, s32 iovcnt);
    virtual s64 preadv(const Libraries::Kernel::ProsperoKernelIovec* iov, s32 iovcnt, s64 offset);

    virtual s64 write([[maybe_unused]] const void* buf, [[maybe_unused]] u64 nbytes) {
        return PROSPERO_KERNEL_ERROR_EISDIR;
    }

    virtual s64 writev([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                       [[maybe_unused]] s32 iovcnt) {
        return PROSPERO_KERNEL_ERROR_EISDIR;
    }

    virtual s64 pwritev([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                        [[maybe_unused]] s32 iovcnt, [[maybe_unused]] s64 offset) {
        return PROSPERO_KERNEL_ERROR_EISDIR;
    }

    virtual s64 lseek(s64 offset, s32 whence);

    virtual s32 fstat([[maybe_unused]] Libraries::Kernel::ProsperoKernelStat* stat) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 getdents([[maybe_unused]] void* buf, [[maybe_unused]] u64 nbytes,
                         [[maybe_unused]] s64* basep) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
};

} // namespace Core::Directories
