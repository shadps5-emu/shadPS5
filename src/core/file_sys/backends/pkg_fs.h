// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadLauncher5 Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  based on shadLauncher5's PkgGameBackend, made an IBackend with
//               streaming files. Map maps with main's FileMapContext, as the ZArchive backend does.
//   2026-12-14  Map takes the guest address, flags and protection, as shadPS4's backends do.

#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/file_sys/ifile.h"

namespace Core::FileSys {

// Where the bytes of a package's files come from. The backend builds its file tree from this and
// calls it from one thread at a time. OpenPkgSource gives the one that reads a real .pkg; tests
// give one that keeps the files in memory.
class PkgSource {
public:
    struct Entry {
        std::string path; // relative to the game root, '/' or '\\' separated
        u64 size = 0;
    };

    virtual ~PkgSource() = default;

    // The metadata container's entries, as sce_sys/... paths. Always readable, decrypted when
    // they are encrypted.
    virtual std::vector<Entry> MetadataFiles() = 0;
    virtual std::optional<std::vector<u8>> ReadMetadataFile(size_t index, std::string* problem) = 0;

    // The game files of the inner image. They are opened on first use, because verifying the
    // keys and parsing the layout takes a while; false with `problem` set when they can't be.
    virtual bool OpenGameFiles(std::string* problem) = 0;
    virtual std::vector<Entry> GameFiles() = 0;
    virtual bool ReadGameFile(size_t index, u64 offset, std::span<u8> out,
                              std::string* problem) = 0;
};

// Opens a real package: nullptr with `problem` set when it is not one that can be read (a PS4
// package, an unknown kind, or a damaged header).
[[nodiscard]] std::unique_ptr<PkgSource> OpenPkgSource(const std::filesystem::path& pkg_path,
                                                       std::string* problem = nullptr);

struct PkgArchive;

// IFile for one file in a package. Metadata entries are small and read whole when opened; game
// files are read from the inner image as they are asked for.
class PkgFile final : public IFile {
public:
    PkgFile(std::shared_ptr<PkgArchive> archive, std::string path);
    ~PkgFile() override;

    s64 Read(void* dst, u64 size) override;
    s64 Write(const void* src, u64 size) override;
    bool Seek(s64 offset, Common::FS::SeekOrigin origin) override;
    u64 Tell() const override;
    u64 Size() const override;
    bool Flush() override;
    bool IsOpen() const override;

    std::optional<std::filesystem::path> GetMetadataHostPath() const override;
    void Stat(FileStat& out) override;

    MmapPolicy GetMmapPolicy() const override {
        return MmapPolicy::Copy;
    }
    bool Map(VAddr addr, u64 size, u64 offset, MemoryMapFlags flags, MemoryProt raw_prot) override;

    bool IsReadOnly() const override {
        return true;
    }

private:
    // Reads at `pos` without moving the file position; the number of bytes read.
    u64 ReadAt(u64 pos, std::span<u8> out);

    std::shared_ptr<PkgArchive> m_archive;
    std::string m_path;
    bool m_open{false};
    bool m_metadata{false};
    size_t m_index{0};
    u64 m_size{0};
    std::shared_ptr<const std::vector<u8>> m_data; // a metadata entry's bytes
    mutable std::mutex m_position_mutex;
    u64 m_position{0};
};

// Read-only view of a PS5 package (.pkg) laid out the same way as an installed game folder:
//
//   sce_sys/...  the package's metadata entries (param.json, icon0.png, ...), decrypted on
//                demand when they are encrypted.
//   ...          the game files of the inner image (eboot.bin, sce_module/...), available when
//                the package's keys verify (debug packages).
//
// The metadata entries win over the inner image's own sce_sys copies, as the installer writes
// them. Lookups that only touch sce_sys never open the inner image.
class PkgBackend final : public IBackend {
public:
    explicit PkgBackend(const std::filesystem::path& pkg_path);
    // With a source of its own (tests).
    PkgBackend(const std::filesystem::path& pkg_path, std::unique_ptr<PkgSource> source);
    ~PkgBackend() override;

    PkgBackend(const PkgBackend&) = delete;
    PkgBackend& operator=(const PkgBackend&) = delete;

    [[nodiscard]] bool IsOpen() const;

    bool Exists(std::string_view rel_path) override;
    bool IsDirectory(std::string_view rel_path) override;
    bool Stat(std::string_view rel_path, FileStat& out) override;

    std::unique_ptr<IFile> Open(std::string_view rel_path,
                                Common::FS::FileAccessMode mode) override;
    std::unique_ptr<IDirectory> OpenDir(std::string_view rel_path) override;

    bool IsReadOnly() const override {
        return true;
    }

    std::optional<std::filesystem::path> RootHostPath() const override {
        return std::nullopt;
    }

    [[nodiscard]] std::filesystem::path RootPath() const override {
        return m_pkg_path;
    }

    std::optional<std::vector<u8>> ReadFile(std::string_view rel_path) const override;

    // Whether the game files (outside sce_sys) can be read. Opens the inner image if that has
    // not happened yet.
    [[nodiscard]] bool HasGameFiles() const;

    // Why the game files are not available; empty when they are, or before the inner image was
    // opened.
    [[nodiscard]] std::string GameFilesProblem() const;

private:
    std::filesystem::path m_pkg_path;
    std::shared_ptr<PkgArchive> m_archive;
};

} // namespace Core::FileSys
