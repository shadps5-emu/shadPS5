// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's file_system.h: paths, iovecs, the open flags and the functions this
//               port has. No stat, access flags, dirents, statfs, flock, fcntl or pathconf yet.
//   2026-12-11  shadPS4's stat, access flags, dirents, fcntl and the functions the rest of
//               file_system.cpp has.
//   2026-12-14  shadPS4's statfs, flock and pathconf definitions and the new functions. Registered
//               as an HLE module.

#pragma once

#include "common/types.h"
#include "core/libraries/kernel/time.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {

constexpr int PROSPERO_MAX_PATH = 1024;
constexpr int PROSPERO_MAX_NAME = 255;

struct ProsperoKernelIovec {
    void* iov_base;
    std::size_t iov_len;
};

struct ProsperoKernelStat {
    u32 st_dev;
    u32 st_ino;
    u16 st_mode;
    u16 st_nlink;
    u32 st_uid;
    u32 st_gid;
    u32 st_rdev;
    ProsperoKernelTimespec st_atim;
    ProsperoKernelTimespec st_mtim;
    ProsperoKernelTimespec st_ctim;
    s64 st_size;
    s64 st_blocks;
    u32 st_blksize;
    u32 st_flags;
    u32 st_gen;
    s32 st_lspare;
    ProsperoKernelTimespec st_birthtim;
    u32 : (8 / 2) * (16 - static_cast<int>(sizeof(ProsperoKernelTimespec)));
    u32 : (8 / 2) * (16 - static_cast<int>(sizeof(ProsperoKernelTimespec)));
};
static_assert(sizeof(ProsperoKernelStat) == 0x78);

struct ProsperoKernelStatfs {
    u32 f_version;
    u32 f_type;
    u64 f_flags;
    u64 f_bsize;
    u64 f_iosize;
    u64 f_blocks;
    u64 f_bfree;
    s64 f_bavail;
    u64 f_files;
    s64 f_ffree;
    u64 f_syncwrites;
    u64 f_asyncwrites;
    u64 f_syncreads;
    u64 f_asyncreads;
    u64 f_spare[10];
    u32 f_namemax;
    u32 f_owner;
    u32 f_fsid[2];
    char f_charspare[80];
    char f_fstypename[16];
    char f_mntfromname[88];
    char f_mntonname[88];
};
static_assert(sizeof(ProsperoKernelStatfs) == 472);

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

// flags for access
constexpr int PROSPERO_KERNEL_F_OK = 0;
constexpr int PROSPERO_KERNEL_X_OK = 1;
constexpr int PROSPERO_KERNEL_W_OK = 2;
constexpr int PROSPERO_KERNEL_R_OK = 4;

// commands for fcntl
constexpr int PROSPERO_KERNEL_F_DUPFD = 0;
constexpr int PROSPERO_KERNEL_F_GETFD = 1;
constexpr int PROSPERO_KERNEL_F_SETFD = 2;
constexpr int PROSPERO_KERNEL_F_GETFL = 3;
constexpr int PROSPERO_KERNEL_F_SETFL = 4;
constexpr int PROSPERO_KERNEL_F_GETOWN = 5;
constexpr int PROSPERO_KERNEL_F_SETOWN = 6;
constexpr int PROSPERO_KERNEL_F_OGETLK = 7;
constexpr int PROSPERO_KERNEL_F_OSETLK = 8;
constexpr int PROSPERO_KERNEL_F_OSETLKW = 9;
constexpr int PROSPERO_KERNEL_F_DUP2FD = 10;
constexpr int PROSPERO_KERNEL_F_GETLK = 11;
constexpr int PROSPERO_KERNEL_F_SETLK = 12;
constexpr int PROSPERO_KERNEL_F_SETLKW = 13;
constexpr int PROSPERO_KERNEL_F_READAHEAD = 15;
constexpr int PROSPERO_KERNEL_F_RDAHEAD = 16;
constexpr int PROSPERO_KERNEL_F_DUPFD_CLOEXEC = 17;
constexpr int PROSPERO_KERNEL_F_DUP2FD_CLOEXEC = 18;

// flags for fcntl F_GETFD / F_SETFD
constexpr int PROSPERO_KERNEL_FD_CLOEXEC = 1;

// flags for flock
constexpr int PROSPERO_KERNEL_LOCK_SH = 0x01;
constexpr int PROSPERO_KERNEL_LOCK_EX = 0x02;
constexpr int PROSPERO_KERNEL_LOCK_NB = 0x04;
constexpr int PROSPERO_KERNEL_LOCK_UN = 0x08;

// names for pathconf
constexpr s32 PROSPERO_PC_LINK_MAX = 1;
constexpr s32 PROSPERO_PC_MAX_CANON = 2;
constexpr s32 PROSPERO_PC_MAX_INPUT = 3;
constexpr s32 PROSPERO_PC_NAME_MAX = 4;
constexpr s32 PROSPERO_PC_PATH_MAX = 5;
constexpr s32 PROSPERO_PC_PIPE_BUF = 6;
constexpr s32 PROSPERO_PC_CHOWN_RESTRICTED = 7;
constexpr s32 PROSPERO_PC_NO_TRUNC = 8;
constexpr s32 PROSPERO_PC_VDISABLE = 9;
constexpr s32 PROSPERO_PC_ALLOC_SIZE_MIN = 10;
constexpr s32 PROSPERO_PC_FILESIZEBITS = 11;
constexpr s32 PROSPERO_PC_REC_INCR_XFER_SIZE = 12;
constexpr s32 PROSPERO_PC_REC_MAX_XFER_SIZE = 13;
constexpr s32 PROSPERO_PC_REC_MIN_XFER_SIZE = 14;
constexpr s32 PROSPERO_PC_REC_XFER_ALIGN = 15;
constexpr s32 PROSPERO_PC_SYMLINK_MAX = 16;
constexpr s32 PROSPERO_PC_MIN_HOLE_SIZE = 21;
constexpr s32 PROSPERO_PC_ACL_EXTENDED = 59;
constexpr s32 PROSPERO_PC_ACL_PATH_MAX = 60;
constexpr s32 PROSPERO_PC_CAP_PRESENT = 61;
constexpr s32 PROSPERO_PC_INF_PRESENT = 62;
constexpr s32 PROSPERO_PC_MAC_PRESENT = 63;

// lock types for fcntl
constexpr s16 PROSPERO_KERNEL_F_RDLCK = 1;
constexpr s16 PROSPERO_KERNEL_F_UNLCK = 2;
constexpr s16 PROSPERO_KERNEL_F_WRLCK = 3;

struct ProsperoKernelFlock {
    s64 l_start;
    s64 l_len;
    s32 l_pid;
    s16 l_type;
    s16 l_whence;
    s32 l_sysid;
};

s32 PS5_SYSV_ABI posix_open(const char* path, s32 flags, u16 mode);
s32 PS5_SYSV_ABI sceKernelOpen(const char* path, s32 flags, u16 mode);
s32 PS5_SYSV_ABI posix_close(s32 fd);
s32 PS5_SYSV_ABI sceKernelClose(s32 fd);
s64 PS5_SYSV_ABI posix_lseek(s32 fd, s64 offset, s32 whence);
s64 PS5_SYSV_ABI sceKernelLseek(s32 fd, s64 offset, s32 whence);
s64 PS5_SYSV_ABI posix_read(s32 fd, void* buf, u64 nbytes);
s64 PS5_SYSV_ABI sceKernelRead(s32 fd, void* buf, u64 nbytes);
s64 PS5_SYSV_ABI posix_write(s32 fd, const void* buf, u64 nbytes);
s64 PS5_SYSV_ABI sceKernelWrite(s32 fd, const void* buf, u64 nbytes);
s64 PS5_SYSV_ABI sceKernelPread(s32 fd, void* buf, u64 nbytes, s64 offset);
s64 PS5_SYSV_ABI sceKernelPwrite(s32 fd, void* buf, u64 nbytes, s64 offset);
s32 PS5_SYSV_ABI posix_stat(const char* path, ProsperoKernelStat* sb);
s32 PS5_SYSV_ABI sceKernelStat(const char* path, ProsperoKernelStat* sb);
s32 PS5_SYSV_ABI posix_fstat(s32 fd, ProsperoKernelStat* sb);
s32 PS5_SYSV_ABI sceKernelFstat(s32 fd, ProsperoKernelStat* sb);
s32 PS5_SYSV_ABI posix_truncate(const char* path, s64 length);
s32 PS5_SYSV_ABI sceKernelTruncate(const char* path, s64 length);
s32 PS5_SYSV_ABI posix_unlink(const char* path);
s32 PS5_SYSV_ABI sceKernelUnlink(const char* path);

s32 PS5_SYSV_ABI posix_openat(s32 fd, const char* path, s32 flags, u16 mode);
s32 PS5_SYSV_ABI posix_creat(const char* path, u16 mode);
s64 PS5_SYSV_ABI posix_fpathconf(s32 fd, s32 name);
s64 PS5_SYSV_ABI posix_pathconf(const char* path, s32 name);
s32 PS5_SYSV_ABI posix_fstatfs(s32 fd, ProsperoKernelStatfs* buf);
s32 PS5_SYSV_ABI posix_statfs(const char* path, ProsperoKernelStatfs* buf);
s32 PS5_SYSV_ABI posix_chmod(const char* path, u32 mode);
s32 PS5_SYSV_ABI sceKernelChmod(const char* path, u32 mode);
s32 PS5_SYSV_ABI posix_fchmod(s32 fd, u32 mode);
s32 PS5_SYSV_ABI sceKernelFchmod(s32 fd, u32 mode);
s32 PS5_SYSV_ABI posix_utimes(const char* path, const ProsperoKernelTimeval* times);
s32 PS5_SYSV_ABI sceKernelUtimes(const char* path, const ProsperoKernelTimeval* times);
s32 PS5_SYSV_ABI posix_futimes(s32 fd, const ProsperoKernelTimeval* times);
s32 PS5_SYSV_ABI sceKernelFutimes(s32 fd, const ProsperoKernelTimeval* times);
s32 PS5_SYSV_ABI posix_fdatasync(s32 fd);
s32 PS5_SYSV_ABI sceKernelFdatasync(s32 fd);
s32 PS5_SYSV_ABI posix_flock(s32 fd, s32 operation);
s32 PS5_SYSV_ABI sceKernelFlock(s32 fd, s32 operation);
void PS5_SYSV_ABI posix_sync();
void PS5_SYSV_ABI sceKernelSync();

void RegisterFileSystem(HleModuleDefinition& module);

} // namespace Libraries::Kernel
