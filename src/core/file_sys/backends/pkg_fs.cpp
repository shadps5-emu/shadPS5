// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadLauncher5 Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  based on shadLauncher5's PkgGameBackend, made an IBackend with
//               streaming files. Map maps with main's FileMapContext, as the ZArchive backend does.
//   2026-12-14  Map through the memory manager, as the ZArchive backend does.
//   2026-12-25  A folder with only folders in it is added like any other: it was left out of its
//               parent's listing, and asking for it crashed.

#include <algorithm>
#include <bit>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <thread>
#include <unordered_map>

#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "common/thread.h"
#include "core/file_format/ps5_pkg.h"
#include "core/file_format/ps5_pkg_extract.h"
#include "core/file_format/ps5_pkg_image.h"
#include "core/file_format/ps5_pkg_keys.h"
#include "core/file_sys/backends/pkg_fs.h"
#include "core/kernel/kernel.h"

namespace Core::FileSys {

namespace {

constexpr std::string_view SceSysDir = "sce_sys";

// "/sce_sys\\param.json/" -> "sce_sys/param.json". Empty components and "." are dropped; ".." is
// kept so that it simply never matches anything.
std::string NormalizePkgPath(std::string_view rel) {
    std::string out;
    out.reserve(rel.size());
    size_t start = 0;
    while (start <= rel.size()) {
        size_t end = rel.find_first_of("/\\", start);
        if (end == std::string_view::npos) {
            end = rel.size();
        }
        const std::string_view part = rel.substr(start, end - start);
        if (!part.empty() && part != ".") {
            if (!out.empty()) {
                out += '/';
            }
            out += part;
        }
        start = end + 1;
    }
    return out;
}

std::string ParentOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string{} : path.substr(0, slash);
}

std::string NameOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// --- The real package ---------------------------------------------------------------------

bool CanOpen(const PS5Pkg::PkgInfo& info) {
    if (!info.error.empty() || !info.has_cnt) {
        return false;
    }
    switch (info.kind) {
    case PS5Pkg::PackageKind::Debug:
    case PS5Pkg::PackageKind::Retail:
    case PS5Pkg::PackageKind::Patch:
    case PS5Pkg::PackageKind::MetadataOnly:
        return true;
    case PS5Pkg::PackageKind::PS4:
    case PS5Pkg::PackageKind::Unknown:
    default:
        return false;
    }
}

class RealPkgSource final : public PkgSource {
public:
    explicit RealPkgSource(PS5Pkg::PkgInfo info) : m_info(std::move(info)) {
        for (const auto& item : PS5Pkg::ListSceSysItems(m_info)) {
            const auto it =
                std::find_if(m_info.entries.begin(), m_info.entries.end(),
                             [&](const PS5Pkg::CntEntry& e) { return e.id == item.entry.id; });
            if (it == m_info.entries.end()) {
                continue;
            }
            m_metadata.push_back({std::string(SceSysDir) + "/" + item.path, item.entry.size});
            m_metadata_entry.push_back(static_cast<size_t>(it - m_info.entries.begin()));
        }
    }

    std::vector<Entry> MetadataFiles() override {
        return m_metadata;
    }

    std::optional<std::vector<u8>> ReadMetadataFile(size_t index, std::string* problem) override {
        const PS5Pkg::CntEntry& entry = m_info.entries[m_metadata_entry[index]];
        return entry.IsEncrypted()
                   ? PS5Pkg::DecryptEntry(m_info, entry, PS5Pkg::DEFAULT_PASSCODE, problem)
                   : PS5Pkg::ReadEntryData(m_info, entry, problem);
    }

    bool OpenGameFiles(std::string* problem) override {
        const auto fail = [&](std::string why) {
            if (problem != nullptr) {
                *problem = std::move(why);
            }
            return false;
        };
        if (m_info.kind == PS5Pkg::PackageKind::Patch) {
            return fail("Game files of update packages are not supported yet.");
        }
        if (m_info.kind != PS5Pkg::PackageKind::Debug &&
            m_info.kind != PS5Pkg::PackageKind::Retail) {
            return fail("The package holds metadata only.");
        }
        m_keys = std::make_unique<PS5Pkg::KeyCheck>(PS5Pkg::VerifyKeys(m_info));
        if (m_keys->scheme.empty()) {
            return fail(m_keys->error.empty() ? "The package keys could not be verified."
                                              : m_keys->error);
        }
        auto image = std::make_unique<PS5Pkg::InnerImage>();
        std::string why;
        if (!image->Open(m_info, *m_keys, &why)) {
            return fail(why.empty() ? "The game image could not be opened." : why);
        }
        m_image = std::move(image);
        return true;
    }

    std::vector<Entry> GameFiles() override {
        std::vector<Entry> files;
        if (m_image) {
            files.reserve(m_image->Files().size());
            for (const auto& file : m_image->Files()) {
                files.push_back({file.path, file.size});
            }
        }
        return files;
    }

    bool ReadGameFile(size_t index, u64 offset, std::span<u8> out, std::string* problem) override {
        const PS5Pkg::InnerFile& file = m_image->Files()[index];
        return m_image->Read(file.offset + offset, out, problem);
    }

private:
    PS5Pkg::PkgInfo m_info;
    std::vector<Entry> m_metadata;
    std::vector<size_t> m_metadata_entry; // into m_info.entries
    std::unique_ptr<PS5Pkg::KeyCheck> m_keys;
    std::unique_ptr<PS5Pkg::InnerImage> m_image;
};

// Runs the package's decryption and decompression on a thread of its own, as the .zar backend
// does, instead of on whichever (guest) thread asked.
class IoWorker {
public:
    IoWorker() {
        m_thread = std::thread([this] { Loop(); });
        m_id = m_thread.get_id();
    }

    ~IoWorker() {
        {
            std::scoped_lock lk{m_mutex};
            m_stop = true;
        }
        m_cv.notify_all();
        m_thread.join();
    }

    IoWorker(const IoWorker&) = delete;
    IoWorker& operator=(const IoWorker&) = delete;

    void Run(const std::function<void()>& job) {
        if (std::this_thread::get_id() == m_id) {
            job();
            return;
        }
        std::unique_lock lk{m_mutex};
        m_cv.wait(lk, [this] { return m_job == nullptr; });
        m_job = &job;
        m_cv.notify_all();
        m_cv.wait(lk, [this, &job] { return m_job != &job; });
    }

private:
    void Loop() {
        Common::SetCurrentThreadName("shadPS5:PkgIO");
        std::unique_lock lk{m_mutex};
        while (true) {
            m_cv.wait(lk, [this] { return m_job != nullptr || m_stop; });
            if (m_job == nullptr) {
                break;
            }
            const auto* job = m_job;
            lk.unlock();
            (*job)();
            lk.lock();
            m_job = nullptr;
            m_cv.notify_all();
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_cv;
    const std::function<void()>* m_job{nullptr};
    bool m_stop{false};
    std::thread m_thread;
    std::thread::id m_id;
};

} // namespace

std::unique_ptr<PkgSource> OpenPkgSource(const std::filesystem::path& pkg_path,
                                         std::string* problem) {
    PS5Pkg::PkgInfo info = PS5Pkg::ReadPkgInfo(pkg_path);
    if (!CanOpen(info)) {
        if (problem != nullptr) {
            *problem = !info.error.empty() ? info.error
                       : !info.has_cnt     ? "The package has no metadata container."
                                           : std::string(PS5Pkg::KindName(info.kind));
        }
        return nullptr;
    }
    return std::make_unique<RealPkgSource>(std::move(info));
}

// --- What the backend and its files share -------------------------------------------------

struct PkgArchive {
    // Where a file's bytes come from.
    struct FileSource {
        bool metadata = false;
        size_t index = 0; // into the source's MetadataFiles() or GameFiles()
        u64 size = 0;
    };

    struct Tree {
        std::map<std::string, FileSource, std::less<>> files;
        // Directory -> children (name -> is_directory). Holds every directory, including the
        // root "".
        std::map<std::string, std::map<std::string, bool>, std::less<>> dirs;
        // Lower-case path -> path, for games that use another letter case than the package.
        std::unordered_map<std::string, std::string> folded;
        // Path -> node number for the guest inode; a path keeps its number in both trees.
        std::unordered_map<std::string, u32> nodes;
        u32 next_node = 1;

        void Note(const std::string& path) {
            folded.try_emplace(Common::ToLower(path), path);
            if (nodes.try_emplace(path, next_node).second) {
                ++next_node;
            }
        }

        // Adds the folder and the ones it's in, each to its parent's listing.
        void AddDir(const std::string& path) {
            if (!dirs.try_emplace(path).second) {
                return;
            }
            Note(path);
            if (path.empty()) {
                return;
            }
            // Before it's listed there: dirs[parent] makes the parent, which would then look added.
            const std::string parent = ParentOf(path);
            AddDir(parent);
            dirs[parent][NameOf(path)] = true;
        }

        // Earlier files win: a later one with the same path is left out.
        void AddFile(const std::string& path, FileSource source) {
            if (path.empty() || dirs.contains(path) || files.contains(path)) {
                return;
            }
            // A file can't also be a folder on the way to another file.
            for (std::string up = ParentOf(path); !up.empty(); up = ParentOf(up)) {
                if (files.contains(up)) {
                    return;
                }
            }
            files.emplace(path, source);
            Note(path);
            const std::string parent = ParentOf(path);
            AddDir(parent);
            dirs[parent].try_emplace(NameOf(path), false);
        }

        // The path as the tree spells it: exact first, then ignoring case.
        const std::string* Find(const std::string& path) const {
            if (files.contains(path) || dirs.contains(path)) {
                return &nodes.find(path)->first;
            }
            const auto it = folded.find(Common::ToLower(path));
            return it == folded.end() ? nullptr : &it->second;
        }
    };

    PkgArchive(std::filesystem::path path, std::unique_ptr<PkgSource> src)
        : pkg_path(std::move(path)), source(std::move(src)) {
        host_file = std::make_unique<Common::FS::IOFile>(pkg_path, Common::FS::FileAccessMode::Read,
                                                         Common::FS::FileType::BinaryFile,
                                                         Common::FS::FileShareFlag::ShareReadWrite);
        meta.AddDir({});
        std::vector<PkgSource::Entry> entries;
        worker.Run([&] { entries = source->MetadataFiles(); });
        for (size_t i = 0; i < entries.size(); ++i) {
            meta.AddFile(NormalizePkgPath(entries[i].path),
                         FileSource{.metadata = true, .index = i, .size = entries[i].size});
        }
        full = meta;
    }

    // Opens the inner image once and merges its files into `full`.
    void EnsureGameFiles() {
        std::scoped_lock lk{mutex};
        if (tried) {
            return;
        }
        tried = true;
        std::vector<PkgSource::Entry> files;
        bool ok = false;
        worker.Run([&] {
            ok = source->OpenGameFiles(&problem);
            if (ok) {
                files = source->GameFiles();
            }
        });
        if (!ok) {
            if (problem.empty()) {
                problem = "The game files could not be opened.";
            }
            LOG_WARNING(Kernel_Fs, "PKG {}: game files unavailable, only sce_sys is readable: {}",
                        pkg_path.string(), problem);
            return;
        }
        has_game_files = true;
        problem.clear();
        for (size_t i = 0; i < files.size(); ++i) {
            full.AddFile(NormalizePkgPath(files[i].path),
                         FileSource{.metadata = false, .index = i, .size = files[i].size});
        }
    }

    // The tree to answer a lookup for `path` from: the metadata-only tree when that is enough,
    // else the full tree, which opens the inner image.
    const Tree& TreeFor(const std::string& path) {
        if (const auto* found = meta.Find(path)) {
            // Folders that only hold metadata entries (sce_sys/trophy2, ...) are answered
            // without the image. The root and sce_sys itself may also hold game files.
            if (meta.files.contains(*found) ||
                (!found->empty() && *found != SceSysDir && meta.dirs.contains(*found))) {
                return meta;
            }
        }
        EnsureGameFiles();
        return full;
    }

    std::optional<u32> Inode(const Tree& tree, const std::string& path) {
        const auto info = host_file->GetInfo();
        if (!info) {
            return std::nullopt;
        }
        return GetGuestInode(FileIdentity{.kind = FileIdentity::Kind::ArchiveEntry,
                                          .host = info->identity,
                                          .node = tree.nodes.at(path)});
    }

    bool StatPath(const Tree& tree, const std::string& path, FileStat& out,
                  std::optional<u32> inode = std::nullopt) {
        out = {};
        const auto info = host_file->GetInfo();
        if (!info) {
            return false;
        }
        if (!inode) {
            inode = Inode(tree, path);
        }
        if (!inode || *inode == 0) {
            return false;
        }
        const auto file = tree.files.find(path);
        const bool is_directory = file == tree.files.end();
        out = {
            .size = is_directory ? 0 : file->second.size,
            .inode = *inode,
            .mtime_sec = info->mtime_sec,
            .mtime_nsec = info->mtime_nsec,
            .atime_sec = info->atime_sec,
            .atime_nsec = info->atime_nsec,
            .ctime_sec = info->ctime_sec,
            .ctime_nsec = info->ctime_nsec,
            .is_directory = is_directory,
        };
        return true;
    }

    // A metadata entry's bytes, shared by everything that has it open.
    std::shared_ptr<const std::vector<u8>> MetadataData(size_t index, const std::string& path) {
        std::scoped_lock lk{mutex};
        if (auto cached = metadata_cache[index].lock()) {
            return cached;
        }
        std::optional<std::vector<u8>> data;
        std::string why;
        worker.Run([&] { data = source->ReadMetadataFile(index, &why); });
        if (!data) {
            LOG_ERROR(Kernel_Fs, "Failed to read {} from PKG {}: {}", path, pkg_path.string(), why);
            return nullptr;
        }
        auto shared = std::make_shared<const std::vector<u8>>(std::move(*data));
        metadata_cache[index] = shared;
        return shared;
    }

    bool ReadGame(size_t index, u64 offset, std::span<u8> out, const std::string& path) {
        std::scoped_lock lk{mutex};
        bool ok = false;
        std::string why;
        worker.Run([&] { ok = source->ReadGameFile(index, offset, out, &why); });
        if (!ok) {
            LOG_ERROR(Kernel_Fs, "Failed to read {} from PKG {} at {:#x}: {}", path,
                      pkg_path.string(), offset, why);
        }
        return ok;
    }

    std::filesystem::path pkg_path;
    std::unique_ptr<Common::FS::IOFile> host_file; // the package's identity and times
    IoWorker worker;
    std::unique_ptr<PkgSource> source;

    Tree meta; // sce_sys only; not changed after construction

    std::mutex mutex; // guards the source and everything below
    bool tried{false};
    bool has_game_files{false};
    std::string problem;
    Tree full; // meta plus the inner image, once opened; not changed after that
    std::unordered_map<size_t, std::weak_ptr<const std::vector<u8>>> metadata_cache;
};

// --- PkgFile ------------------------------------------------------------------------------

PkgFile::PkgFile(std::shared_ptr<PkgArchive> archive, std::string path)
    : m_archive(std::move(archive)), m_path(std::move(path)) {
    const auto& tree = m_archive->TreeFor(m_path);
    const auto it = tree.files.find(m_path);
    if (it == tree.files.end()) {
        return;
    }
    m_metadata = it->second.metadata;
    m_index = it->second.index;
    m_size = it->second.size;
    if (m_metadata) {
        m_data = m_archive->MetadataData(m_index, m_path);
        if (!m_data) {
            return;
        }
        m_size = m_data->size();
    }
    m_open = true;
}

PkgFile::~PkgFile() = default;

u64 PkgFile::ReadAt(u64 pos, std::span<u8> out) {
    if (!m_open || pos >= m_size || out.empty()) {
        return 0;
    }
    const u64 n = std::min<u64>(out.size(), m_size - pos);
    if (m_metadata) {
        std::memcpy(out.data(), m_data->data() + pos, static_cast<size_t>(n));
        return n;
    }
    if (!m_archive->ReadGame(m_index, pos, out.first(static_cast<size_t>(n)), m_path)) {
        return 0;
    }
    return n;
}

s64 PkgFile::Read(void* dst, u64 size) {
    if (!m_open || size == 0) {
        return 0;
    }
    u64 pos;
    {
        std::scoped_lock lk{m_position_mutex};
        pos = m_position;
    }
    const u64 read = ReadAt(pos, {static_cast<u8*>(dst), static_cast<size_t>(size)});
    {
        std::scoped_lock lk{m_position_mutex};
        m_position = pos + read;
    }
    return static_cast<s64>(read);
}

s64 PkgFile::Write(const void* /*src*/, u64 /*size*/) {
    return -1; // packages are read-only
}

bool PkgFile::Seek(s64 offset, Common::FS::SeekOrigin origin) {
    std::scoped_lock lk{m_position_mutex};
    s64 base = 0;
    switch (origin) {
    case Common::FS::SeekOrigin::SetOrigin:
        base = 0;
        break;
    case Common::FS::SeekOrigin::CurrentPosition:
        base = static_cast<s64>(m_position);
        break;
    case Common::FS::SeekOrigin::End:
        base = static_cast<s64>(m_size);
        break;
    }
    const s64 target = base + offset;
    if (target < 0) {
        return false;
    }
    m_position = static_cast<u64>(target);
    return true;
}

u64 PkgFile::Tell() const {
    std::scoped_lock lk{m_position_mutex};
    return m_position;
}

u64 PkgFile::Size() const {
    return m_size;
}

bool PkgFile::Flush() {
    return true; // nothing is ever written
}

bool PkgFile::IsOpen() const {
    return m_open;
}

std::optional<std::filesystem::path> PkgFile::GetMetadataHostPath() const {
    return m_archive->pkg_path;
}

void PkgFile::Stat(FileStat& out) {
    out = {};
    if (m_open) {
        m_archive->StatPath(m_archive->TreeFor(m_path), m_path, out);
    }
}

bool PkgFile::Map(VAddr addr, u64 size, u64 offset, [[maybe_unused]] MemoryMapFlags flags,
                  MemoryProt raw_prot) {
    if (!m_open) {
        return false;
    }
    // Writable anonymous pages, filled from the package, then the asked-for protection, as the
    // ZArchive backend maps. Past the end of the file they stay zero.
    const auto& memory = Core::Memory::Instance();
    auto& address_space = memory->GetAddressSpace();
    address_space.Map(addr, size);
    if (offset < m_size) {
        const u64 n = std::min(size, m_size - offset);
        if (ReadAt(offset, {std::bit_cast<u8*>(addr), static_cast<size_t>(n)}) != n) {
            LOG_ERROR(Kernel_Fs, "Short read mapping {} from PKG {}", m_path,
                      m_archive->pkg_path.string());
        }
    }
    Core::MemoryPermission perms{};
    if (True(raw_prot & MemoryProt::CpuRead)) {
        perms |= Core::MemoryPermission::Read;
    }
    if (True(raw_prot & MemoryProt::CpuWrite)) {
        perms |= Core::MemoryPermission::Write;
    }
    if (True(raw_prot & MemoryProt::CpuExec)) {
        perms |= Core::MemoryPermission::Execute;
    }
    address_space.Protect(reinterpret_cast<VAddr>(addr), size, perms);
    return true;
}

// --- PkgDirectory -------------------------------------------------------------------------

namespace {

class PkgDirectory final : public IDirectory {
public:
    explicit PkgDirectory(std::vector<DirEntry> entries) : m_entries(std::move(entries)) {}

    bool Next(DirEntry& out) override {
        if (m_index >= m_entries.size()) {
            return false;
        }
        out = m_entries[m_index++];
        return true;
    }

    void Rewind() override {
        m_index = 0;
    }

private:
    std::vector<DirEntry> m_entries;
    size_t m_index{0};
};

} // namespace

// --- PkgBackend ---------------------------------------------------------------------------

PkgBackend::PkgBackend(const std::filesystem::path& pkg_path) : m_pkg_path(pkg_path) {
    std::string problem;
    auto source = OpenPkgSource(pkg_path, &problem);
    if (!source) {
        LOG_ERROR(Kernel_Fs, "Failed to open PKG {}: {}", pkg_path.string(), problem);
        return;
    }
    m_archive = std::make_shared<PkgArchive>(pkg_path, std::move(source));
}

PkgBackend::PkgBackend(const std::filesystem::path& pkg_path, std::unique_ptr<PkgSource> source)
    : m_pkg_path(pkg_path) {
    if (source) {
        m_archive = std::make_shared<PkgArchive>(pkg_path, std::move(source));
    }
}

PkgBackend::~PkgBackend() = default;

bool PkgBackend::IsOpen() const {
    return m_archive != nullptr && m_archive->host_file->IsOpen();
}

bool PkgBackend::Exists(std::string_view rel_path) {
    if (!IsOpen()) {
        return false;
    }
    const std::string path = NormalizePkgPath(rel_path);
    return path.empty() || m_archive->TreeFor(path).Find(path) != nullptr;
}

bool PkgBackend::IsDirectory(std::string_view rel_path) {
    if (!IsOpen()) {
        return false;
    }
    const std::string path = NormalizePkgPath(rel_path);
    const auto& tree = m_archive->TreeFor(path);
    const auto* found = tree.Find(path);
    return found != nullptr && tree.dirs.contains(*found);
}

bool PkgBackend::Stat(std::string_view rel_path, FileStat& out) {
    out = {};
    if (!IsOpen()) {
        return false;
    }
    const std::string path = NormalizePkgPath(rel_path);
    const auto& tree = m_archive->TreeFor(path);
    const auto* found = tree.Find(path);
    return found != nullptr && m_archive->StatPath(tree, *found, out);
}

std::unique_ptr<IFile> PkgBackend::Open(std::string_view rel_path,
                                        Common::FS::FileAccessMode mode) {
    if (!IsOpen() || mode != Common::FS::FileAccessMode::Read) {
        return nullptr;
    }
    const std::string path = NormalizePkgPath(rel_path);
    const auto& tree = m_archive->TreeFor(path);
    const auto* found = tree.Find(path);
    if (found == nullptr || !tree.files.contains(*found)) {
        return nullptr;
    }
    auto file = std::make_unique<PkgFile>(m_archive, *found);
    if (!file->IsOpen()) {
        return nullptr;
    }
    return file;
}

std::unique_ptr<IDirectory> PkgBackend::OpenDir(std::string_view rel_path) {
    if (!IsOpen()) {
        return nullptr;
    }
    const std::string path = NormalizePkgPath(rel_path);
    const auto& tree = m_archive->TreeFor(path);
    const auto* found = tree.Find(path);
    if (found == nullptr) {
        return nullptr;
    }
    const auto dir = tree.dirs.find(*found);
    if (dir == tree.dirs.end()) {
        return nullptr;
    }
    std::vector<DirEntry> entries;
    entries.reserve(dir->second.size());
    for (const auto& [name, is_dir] : dir->second) {
        u64 size = 0;
        if (!is_dir) {
            size = tree.files.at(dir->first.empty() ? name : dir->first + "/" + name).size;
        }
        entries.push_back(DirEntry{.name = name, .is_directory = is_dir, .size = size});
    }
    return std::make_unique<PkgDirectory>(std::move(entries));
}

std::optional<std::vector<u8>> PkgBackend::ReadFile(std::string_view rel_path) const {
    if (!IsOpen()) {
        return std::nullopt;
    }
    const std::string path = NormalizePkgPath(rel_path);
    const auto& tree = m_archive->TreeFor(path);
    const auto* found = tree.Find(path);
    if (found == nullptr) {
        return std::nullopt;
    }
    const auto it = tree.files.find(*found);
    if (it == tree.files.end()) {
        return std::nullopt;
    }
    const auto& source = it->second;
    if (source.metadata) {
        const auto data = m_archive->MetadataData(source.index, *found);
        if (!data) {
            return std::nullopt;
        }
        return *data;
    }
    std::vector<u8> data(static_cast<size_t>(source.size));
    if (!data.empty() && !m_archive->ReadGame(source.index, 0, data, *found)) {
        return std::nullopt;
    }
    return data;
}

bool PkgBackend::HasGameFiles() const {
    if (!IsOpen()) {
        return false;
    }
    m_archive->EnsureGameFiles();
    std::scoped_lock lk{m_archive->mutex};
    return m_archive->has_game_files;
}

std::string PkgBackend::GameFilesProblem() const {
    if (!IsOpen()) {
        return "The package could not be opened.";
    }
    std::scoped_lock lk{m_archive->mutex};
    return m_archive->problem;
}

} // namespace Core::FileSys
