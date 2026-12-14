// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  Copied from shadPS4 Emulator Project, with [[maybe_unused]] on the unused
//               parameters and the repo's ioctl signature.
//   2026-12-14  shadPS4's ioctl signature.

#pragma once

#include <cstring>
#include <memory>
#include "core/file_sys/devices/base_device.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/prospero_error.h"

namespace Core::Devices {

class NopDevice final : public BaseDevice {
    [[maybe_unused]] u32 handle;

public:
    static std::shared_ptr<BaseDevice> Create(u32 handle, const char*, s32, u16) {
        return std::make_shared<NopDevice>(handle);
    }

    explicit NopDevice(u32 handle) : handle(handle) {}

    ~NopDevice() override = default;

    KernelError ioctl([[maybe_unused]] u32 cmd, [[maybe_unused]] void* args) override {
        return KernelError::Ok;
    }

    s64 write([[maybe_unused]] const void* buf, u64 nbytes) override {
        return static_cast<s64>(nbytes);
    }

    s64 readv([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
              [[maybe_unused]] s32 iovcnt) override {
        return 0;
    }

    s64 writev(const Libraries::Kernel::ProsperoKernelIovec* iov, s32 iovcnt) override {
        if (!iov || iovcnt <= 0) {
            return 0;
        }
        s64 total = 0;
        for (s32 i = 0; i < iovcnt; ++i) {
            total += static_cast<s64>(iov[i].iov_len);
        }
        return total;
    }

    s64 preadv([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
               [[maybe_unused]] s32 iovcnt, [[maybe_unused]] s64 offset) override {
        return 0;
    }

    s64 pwritev(const Libraries::Kernel::ProsperoKernelIovec* iov, s32 iovcnt,
                [[maybe_unused]] s64 offset) override {
        return writev(iov, iovcnt);
    }

    s64 lseek([[maybe_unused]] s64 offset, [[maybe_unused]] s32 whence) override {
        return 0;
    }

    s64 read([[maybe_unused]] void* buf, [[maybe_unused]] u64 nbytes) override {
        return 0;
    }

    s32 fstat(Libraries::Kernel::ProsperoKernelStat* sb) override {
        if (sb) {
            std::memset(sb, 0, sizeof(Libraries::Kernel::ProsperoKernelStat));
            sb->st_mode = 0000666u | 0020000u; // S_IFCHR
            sb->st_nlink = 1;
        }
        return 0;
    }

    s32 fsync() override {
        return 0;
    }

    s32 ftruncate([[maybe_unused]] s64 length) override {
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }

    s64 getdents([[maybe_unused]] void* buf, [[maybe_unused]] u32 nbytes,
                 [[maybe_unused]] s64* basep) override {
        return PROSPERO_KERNEL_ERROR_ENOTDIR;
    }

    s64 pwrite([[maybe_unused]] const void* buf, u64 nbytes, [[maybe_unused]] s64 offset) override {
        return static_cast<s64>(nbytes);
    }
};

} // namespace Core::Devices
