// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-11  Copied from shadPS4 Emulator Project, with [[maybe_unused]] on the unused
//               parameters and the repo's ioctl signature.
//   2026-12-14  shadPS4's ioctl signature.

#include <cstdlib>
#include <cstring>
#include <ctime>
#include "common/logging/log.h"
#include "core/file_sys/devices/urandom_device.h"

namespace Core::Devices {

std::shared_ptr<BaseDevice> URandomDevice::Create(u32 handle, const char*, s32, u16) {
    std::srand(std::time(nullptr));
    return std::static_pointer_cast<BaseDevice>(std::make_shared<URandomDevice>(handle));
}

KernelError URandomDevice::ioctl(u32 cmd, [[maybe_unused]] void* args) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called, cmd = {:#x}", cmd);
    return KernelError::Ok;
}

s64 URandomDevice::write([[maybe_unused]] const void* buf, [[maybe_unused]] u64 nbytes) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::writev([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                          [[maybe_unused]] s32 iovcnt) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::readv([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                         [[maybe_unused]] s32 iovcnt) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::preadv([[maybe_unused]] const Libraries::Kernel::ProsperoKernelIovec* iov,
                          [[maybe_unused]] s32 iovcnt, [[maybe_unused]] s64 offset) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::lseek([[maybe_unused]] s64 offset, [[maybe_unused]] s32 whence) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::read(void* buf, u64 nbytes) {
    auto rbuf = static_cast<s8*>(buf);
    for (u64 i = 0; i < nbytes; i++) {
        rbuf[i] = std::rand() & 0xFF;
    }
    return nbytes;
}

s32 URandomDevice::fstat(Libraries::Kernel::ProsperoKernelStat* sb) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    std::memset(sb, 0, sizeof(Libraries::Kernel::ProsperoKernelStat));
    sb->st_mode = 0000777u | 0020000u;
    return 0;
}

s32 URandomDevice::fsync() {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s32 URandomDevice::ftruncate([[maybe_unused]] s64 length) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::getdents([[maybe_unused]] void* buf, [[maybe_unused]] u32 nbytes,
                            [[maybe_unused]] s64* basep) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

s64 URandomDevice::pwrite([[maybe_unused]] const void* buf, [[maybe_unused]] u64 nbytes,
                          [[maybe_unused]] s64 offset) {
    LOG_ERROR(Kernel_Fs, "(STUBBED) called");
    return 0;
}

} // namespace Core::Devices