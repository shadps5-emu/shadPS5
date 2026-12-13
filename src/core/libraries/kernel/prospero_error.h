// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  ToProsperoError, shadPS4's ToOrbisError from orbis_error.h.

#pragma once

#include "core/kernel/errno.h"
#include "core/libraries/error_codes.h"

constexpr s32 ToProsperoError(Core::KernelError err) noexcept {
    if (err == Core::KernelError::Ok) {
        return PROSPERO_OK;
    }
    return static_cast<s32>(0x80020000U | static_cast<u32>(Core::ToErrno(err)));
}

// Libkernel library
constexpr int PROSPERO_KERNEL_ERROR_UNKNOWN = 0x80020000; /* Unknown error */
constexpr int PROSPERO_KERNEL_ERROR_EPERM = 0x80020001;   /* Operation not permitted */
constexpr int PROSPERO_KERNEL_ERROR_ENOENT = 0x80020002;  /* No such file or directory */
constexpr int PROSPERO_KERNEL_ERROR_ESRCH = 0x80020003;   /* Invalid ID */
constexpr int PROSPERO_KERNEL_ERROR_EINTR = 0x80020004;   /* Interrupted system call */
constexpr int PROSPERO_KERNEL_ERROR_EIO = 0x80020005;     /* Input/output error */
constexpr int PROSPERO_KERNEL_ERROR_ENXIO = 0x80020006;   /* Device not configured */
constexpr int PROSPERO_KERNEL_ERROR_E2BIG = 0x80020007;   /* Argument list too long */
constexpr int PROSPERO_KERNEL_ERROR_ENOEXEC = 0x80020008; /* Exec format error */
constexpr int PROSPERO_KERNEL_ERROR_EBADF = 0x80020009;   /* Bad file descriptor */
constexpr int PROSPERO_KERNEL_ERROR_ECHILD = 0x8002000A;  /* No child processes */
constexpr int PROSPERO_KERNEL_ERROR_EDEADLK = 0x8002000B; /* Resource deadlock avoided */
constexpr int PROSPERO_KERNEL_ERROR_ENOMEM = 0x8002000C;  /* Cannot allocate memory */
constexpr int PROSPERO_KERNEL_ERROR_EACCES = 0x8002000D;  /* Permission denied */
constexpr int PROSPERO_KERNEL_ERROR_EFAULT = 0x8002000E;  /* Bad address */
constexpr int PROSPERO_KERNEL_ERROR_ENOTBLK = 0x8002000F; /* Block device required */
constexpr int PROSPERO_KERNEL_ERROR_EBUSY = 0x80020010;   /* Device busy */
constexpr int PROSPERO_KERNEL_ERROR_EEXIST = 0x80020011;  /* File exists */
constexpr int PROSPERO_KERNEL_ERROR_EXDEV = 0x80020012;   /* Cross-device link */
constexpr int PROSPERO_KERNEL_ERROR_ENODEV = 0x80020013;  /* Operation not supported by device */
constexpr int PROSPERO_KERNEL_ERROR_ENOTDIR = 0x80020014; /* Not a directory */
constexpr int PROSPERO_KERNEL_ERROR_EISDIR = 0x80020015;  /* Is a directory */
constexpr int PROSPERO_KERNEL_ERROR_EINVAL = 0x80020016;  /* Invalid argument */
constexpr int PROSPERO_KERNEL_ERROR_ENFILE = 0x80020017;  /* Too many open files in system */
constexpr int PROSPERO_KERNEL_ERROR_EMFILE = 0x80020018;  /* Too many open files */
constexpr int PROSPERO_KERNEL_ERROR_ENOTTY = 0x80020019;  /* Inappropriate ioctl for device */
constexpr int PROSPERO_KERNEL_ERROR_ETXTBSY = 0x8002001A; /* Text file busy */
constexpr int PROSPERO_KERNEL_ERROR_EFBIG = 0x8002001B;   /* File too large */
constexpr int PROSPERO_KERNEL_ERROR_ENOSPC = 0x8002001C;  /* No space left on device */
constexpr int PROSPERO_KERNEL_ERROR_ESPIPE = 0x8002001D;  /* Illegal seek */
constexpr int PROSPERO_KERNEL_ERROR_EROFS = 0x8002001E;   /* Read-only filesystem */
constexpr int PROSPERO_KERNEL_ERROR_EMLINK = 0x8002001F;  /* Too many links */
constexpr int PROSPERO_KERNEL_ERROR_EPIPE = 0x80020020;   /* Broken pipe */
constexpr int PROSPERO_KERNEL_ERROR_EDOM = 0x80020021;    /* Numerical argument out of domain */
constexpr int PROSPERO_KERNEL_ERROR_ERANGE = 0x80020022;  /* Result too large */
constexpr int PROSPERO_KERNEL_ERROR_EAGAIN = 0x80020023;  /* Resource temporarily unavailable */
constexpr int PROSPERO_KERNEL_ERROR_EWOULDBLOCK =
    0x80020023; /* Operation would block (PROSPERO_KERNEL_ERROR_EAGAIN) */
constexpr int PROSPERO_KERNEL_ERROR_EINPROGRESS = 0x80020024;  /* Operation now in progress */
constexpr int PROSPERO_KERNEL_ERROR_EALREADY = 0x80020025;     /* Operation already in progress */
constexpr int PROSPERO_KERNEL_ERROR_ENOTSOCK = 0x80020026;     /* Socket operation on non-socket */
constexpr int PROSPERO_KERNEL_ERROR_EDESTADDRREQ = 0x80020027; /* Destination address required */
constexpr int PROSPERO_KERNEL_ERROR_EMSGSIZE = 0x80020028;     /* Message too long */
constexpr int PROSPERO_KERNEL_ERROR_EPROTOTYPE = 0x80020029;   /* Protocol wrong type for socket */
constexpr int PROSPERO_KERNEL_ERROR_ENOPROTOOPT = 0x8002002A;  /* Protocol not available */
constexpr int PROSPERO_KERNEL_ERROR_EPROTONOSUPPORT = 0x8002002B; /* Protocol not supported */
constexpr int PROSPERO_KERNEL_ERROR_ESOCKTNOSUPPORT = 0x8002002C; /* Socket type not supported */
constexpr int PROSPERO_KERNEL_ERROR_EOPNOTSUPP = 0x8002002D;      /* Operation not supported */
constexpr int PROSPERO_KERNEL_ERROR_ENOTSUP =
    0x8002002D; /* Operation not supported (PROSPERO_KERNEL_ERROR_EOPNOTSUPP) */
constexpr int PROSPERO_KERNEL_ERROR_EPFNOSUPPORT = 0x8002002E; /* Protocol family not supported */
constexpr int PROSPERO_KERNEL_ERROR_EAFNOSUPPORT =
    0x8002002F; /* Address family not supported by protocol family */
constexpr int PROSPERO_KERNEL_ERROR_EADDRINUSE = 0x80020030;    /* Address already in use */
constexpr int PROSPERO_KERNEL_ERROR_EADDRNOTAVAIL = 0x80020031; /* Can't assign requested address */
constexpr int PROSPERO_KERNEL_ERROR_ENETDOWN = 0x80020032;      /* Network is down */
constexpr int PROSPERO_KERNEL_ERROR_ENETUNREACH = 0x80020033;   /* Network is unreachable */
constexpr int PROSPERO_KERNEL_ERROR_ENETRESET =
    0x80020034; /* Network dropped connection on reset */
constexpr int PROSPERO_KERNEL_ERROR_ECONNABORTED =
    0x80020035;                                              /* Software caused connection abort */
constexpr int PROSPERO_KERNEL_ERROR_ECONNRESET = 0x80020036; /* Connection reset by peer */
constexpr int PROSPERO_KERNEL_ERROR_ENOBUFS = 0x80020037;    /* No buffer space available */
constexpr int PROSPERO_KERNEL_ERROR_EISCONN = 0x80020038;    /* Socket is already connected */
constexpr int PROSPERO_KERNEL_ERROR_ENOTCONN = 0x80020039;   /* Socket is not connected */
constexpr int PROSPERO_KERNEL_ERROR_ESHUTDOWN = 0x8002003A;  /* Can't send after socket shutdown */
constexpr int PROSPERO_KERNEL_ERROR_ETOOMANYREFS =
    0x8002003B;                                             /* Too many references: can't splice */
constexpr int PROSPERO_KERNEL_ERROR_ETIMEDOUT = 0x8002003C; /* Operation timed out */
constexpr int PROSPERO_KERNEL_ERROR_ECONNREFUSED = 0x8002003D; /* Connection refused */
constexpr int PROSPERO_KERNEL_ERROR_ELOOP = 0x8002003E; /* Too many levels of symbolic links */
constexpr int PROSPERO_KERNEL_ERROR_ENAMETOOLONG = 0x8002003F; /* File name too long */
constexpr int PROSPERO_KERNEL_ERROR_EHOSTDOWN = 0x80020040;    /* Host is down */
constexpr int PROSPERO_KERNEL_ERROR_EHOSTUNREACH = 0x80020041; /* No route to host */
constexpr int PROSPERO_KERNEL_ERROR_ENOTEMPTY = 0x80020042;    /* Directory not empty */
constexpr int PROSPERO_KERNEL_ERROR_EPROCLIM = 0x80020043;     /* Too many processes */
constexpr int PROSPERO_KERNEL_ERROR_EUSERS = 0x80020044;       /* Too many users */
constexpr int PROSPERO_KERNEL_ERROR_EDQUOT = 0x80020045;       /* Disc quota exceeded */
constexpr int PROSPERO_KERNEL_ERROR_ESTALE = 0x80020046;       /* Stale NFS file handle */
constexpr int PROSPERO_KERNEL_ERROR_EREMOTE = 0x80020047; /* Too many levels of remote in path */
constexpr int PROSPERO_KERNEL_ERROR_EBADRPC = 0x80020048; /* RPC struct is bad */
constexpr int PROSPERO_KERNEL_ERROR_ERPCMISMATCH = 0x80020049;  /* RPC version wrong */
constexpr int PROSPERO_KERNEL_ERROR_EPROGUNAVAIL = 0x8002004A;  /* RPC prog. not avail */
constexpr int PROSPERO_KERNEL_ERROR_EPROGMISMATCH = 0x8002004B; /* Program version wrong */
constexpr int PROSPERO_KERNEL_ERROR_EPROCUNAVAIL = 0x8002004C;  /* Bad procedure for program */
constexpr int PROSPERO_KERNEL_ERROR_ENOLCK = 0x8002004D;        /* No locks available */
constexpr int PROSPERO_KERNEL_ERROR_ENOSYS = 0x8002004E;        /* Function not implemented */
constexpr int PROSPERO_KERNEL_ERROR_EFTYPE = 0x8002004F;    /* Inappropriate file type or format */
constexpr int PROSPERO_KERNEL_ERROR_EAUTH = 0x80020050;     /* Authentication error */
constexpr int PROSPERO_KERNEL_ERROR_ENEEDAUTH = 0x80020051; /* Need authenticator */
constexpr int PROSPERO_KERNEL_ERROR_EIDRM = 0x80020052;     /* Identifier removed */
constexpr int PROSPERO_KERNEL_ERROR_ENOMSG = 0x80020053;    /* No message of desired type */
constexpr int PROSPERO_KERNEL_ERROR_EOVERFLOW =
    0x80020054; /* Value too large to be stored in data type */
constexpr int PROSPERO_KERNEL_ERROR_ECANCELED = 0x80020055;   /* Operation canceled */
constexpr int PROSPERO_KERNEL_ERROR_EILSEQ = 0x80020056;      /* Illegal byte sequence */
constexpr int PROSPERO_KERNEL_ERROR_ENOATTR = 0x80020057;     /* Attribute not found */
constexpr int PROSPERO_KERNEL_ERROR_EDOOFUS = 0x80020058;     /* Programming error */
constexpr int PROSPERO_KERNEL_ERROR_EBADMSG = 0x80020059;     /* Bad message */
constexpr int PROSPERO_KERNEL_ERROR_EMULTIHOP = 0x8002005A;   /* Multihop attempted */
constexpr int PROSPERO_KERNEL_ERROR_ENOLINK = 0x8002005B;     /* Link has been severed */
constexpr int PROSPERO_KERNEL_ERROR_EPROTO = 0x8002005C;      /* Protocol error */
constexpr int PROSPERO_KERNEL_ERROR_ENOTCAPABLE = 0x8002005D; /* Capabilities insufficient */
constexpr int PROSPERO_KERNEL_ERROR_ECAPMODE = 0x8002005E;    /* Not permitted in capability mode */
constexpr int PROSPERO_KERNEL_ERROR_ENOBLK = 0x8002005F;      /* Block not ready */
constexpr int PROSPERO_KERNEL_ERROR_EICV = 0x80020060;        /* Integrity check error */
constexpr int PROSPERO_KERNEL_ERROR_ENOPLAYGOENT =
    0x80020061; /* File not found in PlayGo chunk definition */
constexpr int PROSPERO_KERNEL_ERROR_EREVOKE = 0x80020062; /* File is revoked */
constexpr int PROSPERO_KERNEL_ERROR_ESDKVERSION =
    0x80020063; /* SDK version of a binary file is invalid */
constexpr int PROSPERO_KERNEL_ERROR_ESTART = 0x80020064; /* module_start() fails */
constexpr int PROSPERO_KERNEL_ERROR_ESTOP = 0x80020065;  /* module_stop() fails */
constexpr int PROSPERO_KERNEL_ERROR_ECOMMITINPROGRESS =
    0x80020067; /* commit of transacatin savedata is in progress */
constexpr int PROSPERO_KERNEL_ERROR_EWSMIRROR = 0x80020068; /* Workspace failed to mirror */
constexpr int PROSPERO_KERNEL_ERROR_EWSCMPFORMAT =
    0x80020069; /* Unsupported compression format for workspace */
constexpr int PROSPERO_KERNEL_ERROR_EEXECNOSUP =
    0x8002006A; /* Program that is prohibited from being executed */
constexpr int PROSPERO_KERNEL_ERROR_EFSCORRUPTED = 0x8002006D; /* FileSystem is corrupted */
constexpr int PROSPERO_KERNEL_ERROR_EWSHOSTBUSY =
    0x8002006E; /* Host is busy to serve the request to the workspace */
constexpr int PROSPERO_KERNEL_ERROR_EREMOTEIO = 0x8002006F;   /* Remote I/O error */
constexpr int PROSPERO_KERNEL_ERROR_EIOCNOG6MEM = 0x80020070; /* Not enough IOC G6 memory */
constexpr int PROSPERO_KERNEL_ERROR_EPATHMAPNOTSUP =
    0x80020071; /* path mapping specified is not supported */
constexpr int PROSPERO_KERNEL_ERROR_ENOCOWBLK = 0x80020072; /* No blocks left for Copy On Write */
constexpr int PROSPERO_KERNEL_ERROR_EMEMCFGMISMATCH =
    0x80020073;                                                /* Memory configuration mismatch */
constexpr int PROSPERO_KERNEL_ERROR_ESPARSE = 0x80020074;      /* File is sparse */
constexpr int PROSPERO_KERNEL_ERROR_EPOWERSTATE = 0x80020075;  /* Unexpected power state */
constexpr int PROSPERO_KERNEL_ERROR_ENODYNLIBMEM = 0x80020076; /* Lack of dyynamic linker memory */
constexpr int PROSPERO_KERNEL_ERROR_ENODATA = 0x80020410;      /* No data exists */
