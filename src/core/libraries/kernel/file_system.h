// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's file_system.h: paths, iovecs, the open flags and the functions this
//               port has. No stat, access flags, dirents, statfs, flock, fcntl or pathconf yet.

#pragma once

#include <cstddef>

#include "common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {

constexpr int PROSPERO_MAX_PATH = 1024;

struct ProsperoKernelIovec {
    void* iov_base;
    std::size_t iov_len;
};

// flags for Open
constexpr int PROSPERO_KERNEL_O_RDONLY = 0x0000;
constexpr int PROSPERO_KERNEL_O_WRONLY = 0x0001;
constexpr int PROSPERO_KERNEL_O_RDWR = 0x0002;
constexpr int PROSPERO_KERNEL_O_ACCMODE = 0x0003;

constexpr int PROSPERO_KERNEL_O_NONBLOCK = 0x0004;
constexpr int PROSPERO_KERNEL_O_APPEND = 0x0008;
constexpr int PROSPERO_KERNEL_O_FSYNC = 0x0080;
constexpr int PROSPERO_KERNEL_O_SYNC = 0x0080;
constexpr int PROSPERO_KERNEL_O_CREAT = 0x0200;
constexpr int PROSPERO_KERNEL_O_TRUNC = 0x0400;
constexpr int PROSPERO_KERNEL_O_EXCL = 0x0800;
constexpr int PROSPERO_KERNEL_O_DSYNC = 0x1000;
constexpr int PROSPERO_KERNEL_O_DIRECT = 0x00010000;
constexpr int PROSPERO_KERNEL_O_DIRECTORY = 0x00020000;

s32 PS5_SYSV_ABI open(const char* path, s32 flags, u16 mode);
s32 PS5_SYSV_ABI close(s32 fd);
s64 PS5_SYSV_ABI read(s32 fd, void* buf, u64 nbytes);
s64 PS5_SYSV_ABI write(s32 fd, const void* buf, u64 nbytes);
s64 PS5_SYSV_ABI posix_lseek(s32 fd, s64 offset, s32 whence);
void RegisterFileSystem(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Kernel
