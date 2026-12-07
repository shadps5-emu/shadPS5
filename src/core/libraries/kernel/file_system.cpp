// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's file_system.cpp: open, close, read, write and lseek. Devices: the
//               standard handles only. No stat, mkdir, unlink, sce* wrappers, other devices,
//               sockets, pipes, fcntl, dup or directory listings yet: a directory opens and
//               closes, and reads and seeks in it give EISDIR.

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/devices/base_device.h"
#include "core/file_sys/fs.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/libs.h"

namespace D = Core::Devices;
namespace fs = std::filesystem;
using FactoryDevice = std::function<std::shared_ptr<D::BaseDevice>(u32, const char*, int, u16)>;

#define GET_DEVICE_FD(fd)                                                                          \
    [](u32, const char*, int, u16) {                                                               \
        return Common::Singleton<Core::FileSys::HandleTable>::Instance()->GetFile(fd)->device;     \
    }

// prefix path, only dev devices
static std::map<std::string, FactoryDevice> available_device = {
    // clang-format off
    {"/dev/stdin", GET_DEVICE_FD(0)},
    {"/dev/stdout", GET_DEVICE_FD(1)},
    {"/dev/stderr", GET_DEVICE_FD(2)},

    {"/dev/fd/0", GET_DEVICE_FD(0)},
    {"/dev/fd/1", GET_DEVICE_FD(1)},
    {"/dev/fd/2", GET_DEVICE_FD(2)},

    {"/dev/deci_stdin", GET_DEVICE_FD(0)},
    {"/dev/deci_stdout", GET_DEVICE_FD(1)},
    {"/dev/deci_stderr", GET_DEVICE_FD(2)},

    // TODO: /dev/null, /dev/zero, /dev/random, /dev/urandom, /dev/srandom, /dev/console,
    // /dev/deci_tty6, /dev/deci_tty7 and /dev/rng.
    // clang-format on
};

namespace Libraries::Kernel {

// TODO: directory listings (shadPS4's Directories::BaseDirectory). Until then a directory opens
// and closes, and nothing reads from it.
static s64 DirectoryNotReadable(Core::FileSys::File* file) {
    LOG_WARNING(Kernel_Fs, "(STUBBED) reading or seeking in directory {}", file->m_guest_name);
    *__Error() = POSIX_EISDIR;
    return -1;
}

s32 PS5_SYSV_ABI open(const char* raw_path, s32 flags, u16 mode) {
    if (raw_path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    LOG_INFO(Kernel_Fs, "path = {} flags = {:#x} mode = {:#o}", raw_path, flags, mode);

    if (raw_path[0] == '\0') {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();

    bool read = (flags & 0x3) == PROSPERO_KERNEL_O_RDONLY;
    bool write = (flags & 0x3) == PROSPERO_KERNEL_O_WRONLY;
    bool rdwr = (flags & 0x3) == PROSPERO_KERNEL_O_RDWR;

    if (!read && !write && !rdwr) {
        // Start by checking for invalid flags.
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, invalid flags {:#x}", raw_path, flags);
        return -1;
    }

    if (strlen(raw_path) >= PROSPERO_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, path is too long", raw_path);
        return -1;
    }

    bool nonblock = (flags & PROSPERO_KERNEL_O_NONBLOCK) != 0;
    // Flags fsync and sync behave the same
    bool sync = (flags & PROSPERO_KERNEL_O_SYNC) != 0 || (flags & PROSPERO_KERNEL_O_FSYNC) != 0;
    bool create = (flags & PROSPERO_KERNEL_O_CREAT) != 0;
    bool truncate = (flags & PROSPERO_KERNEL_O_TRUNC) != 0;
    bool excl = (flags & PROSPERO_KERNEL_O_EXCL) != 0;
    bool dsync = (flags & PROSPERO_KERNEL_O_DSYNC) != 0;
    bool direct = (flags & PROSPERO_KERNEL_O_DIRECT) != 0;
    bool directory = (flags & PROSPERO_KERNEL_O_DIRECTORY) != 0;

    if (truncate && !write && !rdwr) {
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, O_TRUNC specified without write access",
                  raw_path);
        return -1;
    }

    if (sync || direct || dsync || nonblock) {
        LOG_WARNING(Kernel_Fs, "flags {:#x} not fully handled", flags);
    }

    const auto sanitized_path = Core::FileSys::MntPoints::SanitizeGuestPath(raw_path);
    if (!sanitized_path) {
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, invalid path", raw_path);
        return -1;
    }
    const std::string& path = *sanitized_path;
    u32 handle = h->CreateHandle();
    auto* file = h->GetFile(handle);
    file->m_flags = flags;

    if (path.starts_with("/dev/")) {
        for (const auto& [prefix, factory] : available_device) {
            if (path == prefix) {
                file->is_opened = true;
                file->type = Core::FileSys::FileType::Device;
                file->m_guest_name = path;
                file->device = factory(handle, path.data(), flags, mode);
                return handle;
            }
        }
    }

    bool read_only = false;
    file->m_guest_name = path;
    file->m_host_name = mnt->GetHostPath(file->m_guest_name, &read_only);
    bool exists = mnt->Exists(file->m_guest_name);

    if (create) {
        if (excl && exists) {
            // Error if file exists
            h->DeleteHandle(handle);
            *__Error() = POSIX_EEXIST;
            LOG_ERROR(Kernel_Fs, "Creating {} failed, file already exists", raw_path);
            return -1;
        }

        if (!exists) {
            if (read_only) {
                // Can't create files in a read only directory
                h->DeleteHandle(handle);
                *__Error() = POSIX_EROFS;
                LOG_ERROR(Kernel_Fs, "Creating {} failed, path is read-only", raw_path);
                return -1;
            }
            const auto parent = fs::path(file->m_guest_name).parent_path().generic_string();
            if (!mnt->IsDirectory(parent)) {
                h->DeleteHandle(handle);
                *__Error() = mnt->Exists(parent) ? POSIX_ENOTDIR : POSIX_ENOENT;
                LOG_ERROR(Kernel_Fs, "Creating {} failed, parent is not a directory", raw_path);
                return -1;
            }
            // Create a file if it doesn't exist
            Common::FS::IOFile out(file->m_host_name, Common::FS::FileAccessMode::Create);
            mnt->InvalidateCache(file->m_guest_name);
        }
    } else if (!exists) {
        // If we're not creating a file, and it doesn't exist, return ENOENT
        h->DeleteHandle(handle);
        *__Error() = POSIX_ENOENT;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, file does not exist", raw_path);
        return -1;
    }

    if (mnt->IsDirectory(file->m_guest_name) || directory) {
        // Directories can be opened even if the directory flag isn't set.
        // In these cases, error behavior is identical to the directory code path.
        directory = true;
    }

    if (directory) {
        if (!mnt->IsDirectory(file->m_guest_name)) {
            // If the opened file is not a directory, return ENOTDIR.
            // This will trigger when create & directory is specified, this is expected.
            h->DeleteHandle(handle);
            *__Error() = POSIX_ENOTDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory {} failed, file is not a directory", raw_path);
            return -1;
        }

        if (write || rdwr) {
            // Cannot open directories with any type of write access
            h->DeleteHandle(handle);
            *__Error() = POSIX_EISDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory {} failed, cannot open directories for writing",
                      raw_path);
            return -1;
        }

        if (truncate) {
            // Cannot open directories with truncate
            h->DeleteHandle(handle);
            *__Error() = POSIX_EISDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory {} failed, cannot truncate directories",
                      raw_path);
            return -1;
        }

        file->type = Core::FileSys::FileType::Directory;
        file->is_opened = true;
    } else {
        file->type = Core::FileSys::FileType::Regular;

        // Reject writes to read-only mounts up front, so we can report
        // the right errno instead of a generic open failure.
        if ((write || rdwr || truncate) && read_only) {
            h->DeleteHandle(handle);
            *__Error() = POSIX_EROFS;
            LOG_ERROR(Kernel_Fs, "Opening {} for writing failed, path is read-only", raw_path);
            return -1;
        }

        // Map the guest open flags onto a single host access mode.
        // O_APPEND is not part of it, it is applied per write (see SeekToEndIfAppend).
        Common::FS::FileAccessMode access_mode;
        if (read) {
            access_mode = Common::FS::FileAccessMode::Read;
        } else if (write) {
            access_mode = Common::FS::FileAccessMode::Write;
        } else if (rdwr) {
            access_mode = Common::FS::FileAccessMode::ReadWrite;
        } else {
            access_mode = Common::FS::FileAccessMode::Read;
        }

        file->handle = mnt->Open(file->m_guest_name, access_mode);
        if (!file->handle || !file->handle->IsOpen()) {
            h->DeleteHandle(handle);
            auto mount = mnt->GetMount(raw_path);
            *__Error() =
                mount ? (write || rdwr || truncate) && mount->read_only ? POSIX_EROFS : POSIX_EIO
                      : POSIX_EINVAL;
            LOG_ERROR(Kernel_Fs, "Opening {} failed, backend did not serve the file", raw_path);
            return -1;
        }

        if (truncate) {
            if (auto* host = file->handle->GetHostFile()) {
                host->SetSize(0);
            }
        }
    }

    file->is_opened = true;
    return handle;
}

s32 PS5_SYSV_ABI close(s32 fd) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }
    if (fd < 3) {
        *__Error() = POSIX_EPERM;
        return -1;
    }
    LOG_INFO(Kernel_Fs, "Closing {}", file->m_guest_name);
    if (auto* to_delete = h->UnrefHandle(fd)) {
        if (to_delete->type == Core::FileSys::FileType::Regular) {
            to_delete->handle.reset();
        }
        to_delete->is_opened = false;
        delete to_delete;
    }
    return PROSPERO_OK;
}

// TODO: invalidate the guest memory the read fills, for the GPU caches (shadPS4 reads through a
// host buffer for that).
static s64 ReadFile(Core::FileSys::File* file, void* buf, u64 nbytes) {
    if (nbytes == 0) {
        return 0;
    }
    return file->Read(buf, nbytes);
}

s64 PS5_SYSV_ABI read(s32 fd, void* buf, u64 nbytes) {
    if (nbytes > 0 && buf == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->read(buf, nbytes);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        return DirectoryNotReadable(file);
    }

    if (file->IsWriteOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return ReadFile(file, buf, nbytes);
}

// With O_APPEND set, every write goes to the end of the file. Checked per write because
// fcntl(F_SETFL) can toggle it. The caller must hold file->m_mutex.
static bool SeekToEndIfAppend(Core::FileSys::File* file) {
    if ((file->m_flags.load() & PROSPERO_KERNEL_O_APPEND) == 0) {
        return true;
    }
    return file->Seek(0, Common::FS::SeekOrigin::End);
}

s64 PS5_SYSV_ABI write(s32 fd, const void* buf, u64 nbytes) {
    if (nbytes > 0 && buf == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->write(buf, nbytes);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EISDIR;
        return -1;
    }

    if (file->IsReadOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (!SeekToEndIfAppend(file)) {
        *__Error() = POSIX_EIO;
        return -1;
    }

    return file->Write(buf, nbytes);
}

s64 PS5_SYSV_ABI posix_lseek(s32 fd, s64 offset, s32 whence) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->lseek(offset, whence);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        return DirectoryNotReadable(file);
    }

    Common::FS::SeekOrigin origin{};
    if (whence == 0) {
        origin = Common::FS::SeekOrigin::SetOrigin;
    } else if (whence == 1) {
        origin = Common::FS::SeekOrigin::CurrentPosition;
    } else if (whence == 2) {
        origin = Common::FS::SeekOrigin::End;
    } else if (whence == 3 || whence == 4) {
        // SEEK_DATA / SEEK_HOLE not supported by the backend
        *__Error() = POSIX_EINVAL;
        return -1;
    } else {
        // whence parameter is invalid
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    if (!file->Seek(offset, origin)) {
        if (errno != 0) {
            // Seek failed in platform-specific code, errno needs to be converted.
            SetPosixErrno(errno);
            return -1;
        }
        // Shouldn't be possible, but just in case.
        return -1;
    }

    s64 result = file->Tell();
    if (result < 0) {
        // Tell failed in platform-specific code, errno needs to be converted.
        SetPosixErrno(errno);
        return -1;
    }
    return result;
}

void RegisterFileSystem(Core::Loader::SymbolsResolver* sym) {
    // TODO: the rest of the file functions as games need them.
    LIB_FUNCTION("6c3rCVE-fTU", "libkernel", 1, "libkernel", open);
    LIB_FUNCTION("NNtFaKJbPt0", "libkernel", 1, "libkernel", close);
    LIB_FUNCTION("DRuBt2pvICk", "libkernel", 1, "libkernel", read);
    LIB_FUNCTION("FxVZqBAA7ks", "libkernel", 1, "libkernel", write);
    LIB_FUNCTION("Oy6IpwgtYOk", "libScePosix", 1, "libkernel", posix_lseek);
    LIB_FUNCTION("Oy6IpwgtYOk", "libkernel", 1, "libkernel", posix_lseek);
}

} // namespace Libraries::Kernel
