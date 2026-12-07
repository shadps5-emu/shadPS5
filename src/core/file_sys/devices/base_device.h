// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  Copied from shadPS4 Emulator Project, with [[maybe_unused]] on the unused
//               parameters.

#pragma once

#include "common/types.h"
#include "core/libraries/kernel/prospero_error.h"

namespace Common {
struct VaCtx;
}

namespace Libraries::Kernel {
struct ProsperoKernelStat;
struct ProsperoKernelIovec;
} // namespace Libraries::Kernel

namespace Core::Devices {

class BaseDevice {
public:
    explicit BaseDevice();

    virtual ~BaseDevice() = 0;

    virtual s32 ioctl([[maybe_unused]] u64 cmd, [[maybe_unused]] Common::VaCtx* args) {
        return PROSPERO_KERNEL_ERROR_ENOTTY;
    }

    virtual s64 write([[maybe_unused]] const void* buf, [[maybe_unused]] u64 nbytes) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 readv([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                      [[maybe_unused]] s32 iovcnt) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 writev([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                       [[maybe_unused]] s32 iovcnt) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 preadv([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                       [[maybe_unused]] s32 iovcnt, [[maybe_unused]] s64 offset) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 pwritev([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                        [[maybe_unused]] s32 iovcnt, [[maybe_unused]] s64 offset) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 lseek([[maybe_unused]] s64 offset, [[maybe_unused]] int whence) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 read([[maybe_unused]] void* buf, [[maybe_unused]] u64 nbytes) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s32 fstat([[maybe_unused]] Libraries::Kernel::ProsperoKernelStat* sb) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s32 fsync() {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s32 ftruncate([[maybe_unused]] s64 length) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 getdents([[maybe_unused]] void* buf, [[maybe_unused]] u32 nbytes,
                         [[maybe_unused]] s64* basep) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }

    virtual s64 pwrite([[maybe_unused]] const void* buf, [[maybe_unused]] u64 nbytes,
                       [[maybe_unused]] s64 offset) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
};

} // namespace Core::Devices
