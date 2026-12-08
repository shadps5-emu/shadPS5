// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-23  Mount points from shadPS4's fs.cpp, without the update/patch/mod overlays, the
//               file handle table and devices.
//   2026-11-25  The file handle table, from shadPS4's fs.cpp, without duplicated descriptors,
//               their flags and sockets. Reset closes every descriptor.
//   2026-12-08  From the playground: .pkg games are mounted with the package backend, as .zar
//               ones are with theirs.

#include <algorithm>
#include <array>
#include <unordered_set>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "core/file_sys/backends/host_fs.h"
#include "core/file_sys/backends/pkg_fs.h"
#include "core/file_sys/backends/zarchive_fs.h"
#include "core/file_sys/devices/logger.h"
#include "core/file_sys/fs.h"

namespace Core::FileSys {

// Iterates a pre-collected entry list produced by merging the backend stack.
class MergedDirectory final : public IDirectory {
public:
    explicit MergedDirectory(std::vector<DirEntry> entries) : entries{std::move(entries)} {}

    bool Next(DirEntry& out) override {
        if (index >= entries.size()) {
            return false;
        }
        out = entries[index++];
        return true;
    }

    void Rewind() override {
        index = 0;
    }

private:
    std::vector<DirEntry> entries;
    size_t index{0};
};

std::string RemoveTrailingSlashes(const std::string& path) {
    // Remove trailing slashes to make comparisons simpler.
    std::string path_sanitized = path;
    while (path_sanitized.ends_with("/")) {
        path_sanitized.pop_back();
    }
    return path_sanitized;
}

std::optional<std::filesystem::path> ResolveGameRoot(const std::filesystem::path& root) {
    if (std::filesystem::is_directory(root)) {
        return root;
    }
    if (IsGameArchiveFile(root)) {
        return root;
    }
    std::filesystem::path with_zar = root;
    with_zar += ".zar";
    if (IsZArchiveFile(with_zar)) {
        return with_zar;
    }
    for (const char* ext : {".pkg", ".PKG"}) {
        std::filesystem::path with_pkg = root;
        with_pkg += ext;
        if (IsPkgFile(with_pkg)) {
            return with_pkg;
        }
    }
    return std::nullopt;
}

std::shared_ptr<IBackend> MntPoints::CreateBackend(const std::filesystem::path& host_path,
                                                   bool read_only) {
    if (std::filesystem::is_directory(host_path)) {
        return std::make_shared<HostFsBackend>(host_path, read_only);
    }
    // A single-file game: "game.zar" or "game.pkg", also when asked for as "game".
    const auto resolved = ResolveGameRoot(host_path);
    if (!resolved || std::filesystem::is_directory(*resolved)) {
        return nullptr;
    }
    if (IsZArchiveFile(*resolved)) {
        auto backend = std::make_shared<ZArchiveBackend>(*resolved);
        if (backend->IsOpen()) {
            return backend;
        }
    } else if (IsPkgFile(*resolved)) {
        auto backend = std::make_shared<PkgBackend>(*resolved);
        if (backend->IsOpen()) {
            return backend;
        }
    }
    return nullptr;
}

void MntPoints::Mount(const std::filesystem::path& host_folder, const std::string& guest_folder,
                      bool read_only) {
    std::scoped_lock lock{m_mutex};
    const auto guest_folder_sanitized = RemoveTrailingSlashes(guest_folder);
    auto it = std::find_if(m_mnt_pairs.begin(), m_mnt_pairs.end(), [&](const MntPair& pair) {
        return pair.mount == guest_folder_sanitized;
    });
    if (it != m_mnt_pairs.end()) {
        if (it->host_path == host_folder && it->read_only == read_only) {
            LOG_DEBUG(Kernel_Fs, "Mount point {} already mounted to {}, skipping",
                      guest_folder_sanitized, host_folder.string());
            return;
        }
        LOG_INFO(Kernel_Fs, "Replacing mount point {} (old: {}, new: {})", guest_folder_sanitized,
                 it->host_path.string(), host_folder.string());
        m_mnt_pairs.erase(it);
    }

    // Build the backend stack for this mount. Overlays come before the base; shadPS5 has none yet.
    // TODO: update, patch and mod overlays for /app0 and /hostapp.
    std::vector<std::shared_ptr<IBackend>> stack;

    std::shared_ptr<IBackend> base = CreateBackend(host_folder, read_only);
    ASSERT_MSG(base, "Mount: base path does not resolve to a backend: {}", host_folder.string());
    stack.push_back(std::move(base));

    m_mnt_pairs.emplace_back(host_folder, guest_folder_sanitized, read_only, std::move(stack));
    // Keep mounts sorted by prefix length in descending order for longest-prefix matching.
    std::stable_sort(
        m_mnt_pairs.begin(), m_mnt_pairs.end(),
        [](const MntPair& a, const MntPair& b) { return a.mount.size() > b.mount.size(); });
    LOG_INFO(Kernel_Fs, "Mounted '{}' -> '{}'", guest_folder_sanitized, host_folder.string());
}

void MntPoints::Unmount(const std::string& guest_folder) {
    std::scoped_lock lock{m_mutex};
    const auto guest_folder_sanitized = RemoveTrailingSlashes(guest_folder);
    auto it = std::remove_if(m_mnt_pairs.begin(), m_mnt_pairs.end(), [&](const MntPair& pair) {
        return pair.mount == guest_folder_sanitized;
    });
    m_mnt_pairs.erase(it, m_mnt_pairs.end());
}

void MntPoints::UnmountAll() {
    std::scoped_lock lock{m_mutex};
    m_mnt_pairs.clear();
}

// Normalize a guest path. Resolves redundant slashes (e.g. Turok2 double slashes like
// /app0//game.kpf) and directory traversal (e.g. /app0/../savedata0/) per POSIX pathname resolution
// standards.
std::optional<std::string> MntPoints::SanitizeGuestPath(std::string_view path) {
    if (path.empty() || path.length() >= 1024) {
        return std::nullopt;
    }
    std::filesystem::path p(path);
    std::string normalized = p.lexically_normal().generic_string();
    if (normalized.length() >= 1024) {
        return std::nullopt;
    }
    return normalized;
}

// Strip the mount prefix from a corrected guest path
std::string_view RelativeToMount(const std::string& corrected, const MntPoints::MntPair& mount) {
    if (corrected.size() <= mount.mount.size() + 1) {
        return {};
    }
    return std::string_view{corrected}.substr(mount.mount.size() + 1);
}

std::filesystem::path MntPoints::GetHostPath(std::string_view path, bool* is_read_only) {
    const auto sanitized = SanitizeGuestPath(path);
    if (!sanitized) {
        return "";
    }
    const std::string& corrected_path = *sanitized;

    if (corrected_path == "/") {
        if (is_read_only) {
            *is_read_only = true;
        }
        return "/";
    }

    const auto* mount = GetMount(corrected_path);
    if (!mount) {
        return "";
    }

    if (is_read_only) {
        *is_read_only = mount->read_only;
    }

    const bool host_backed =
        mount->backends.empty() || mount->backends.back()->RootHostPath().has_value();

    const auto corrected_path_sanitized = RemoveTrailingSlashes(corrected_path);
    std::filesystem::path host_path = mount->host_path;

    // If we're just retrieving the mount, return the correct mount path.
    if (corrected_path_sanitized == mount->mount) {
        return host_path;
    }

    // Remove device (e.g /app0) from path to retrieve relative path.
    const auto rel_path = RelativeToMount(corrected_path, *mount);
    if (!rel_path.empty()) {
        host_path /= rel_path;
    }

    // TODO: the mod and update/patch folders come first here in shadPS4.

    if (!NeedsCaseInsensitiveSearch || !host_backed) {
        return host_path;
    }

    const auto search = [&](const auto host_path) {
        // If the path does not exist attempt to verify this.
        // Retrieve parent path until we find one that exists.
        std::scoped_lock lk{m_mutex};
        path_parts.clear();
        auto current_path = host_path;
        std::error_code ec;
        while (!current_path.empty() && !std::filesystem::exists(current_path, ec)) {
            if (ec) {
                LOG_ERROR(Kernel_Fs, "fs::exists returned {}", ec.message());
                current_path = "";
                break;
            }
            // We have probably cached this if it's a folder.
            if (auto it = path_cache.find(current_path); it != path_cache.end()) {
                current_path = it->second;
                break;
            }
            path_parts.emplace_back(current_path.filename());
            current_path = current_path.parent_path();
        }
        if (!current_path.empty()) {
            // We have found an anchor. Traverse parts we recoded and see if they
            // exist in filesystem but in different case.
            auto guest_path = current_path;
            while (!path_parts.empty()) {
                const auto part = path_parts.back();
                const auto add_match = [&](const auto& host_part) {
                    current_path /= host_part;
                    guest_path /= part;
                    path_cache[guest_path] = current_path;
                    path_parts.pop_back();
                };
                // Can happen when the mismatch is in upper folder.
                std::error_code ec;
                if (std::filesystem::exists(current_path / part, ec)) {
                    add_match(part);
                    continue;
                } else if (ec) {
                    LOG_ERROR(Kernel_Fs, "fs::exists returned {}", ec.message());
                }
                const auto part_low = Common::ToLower(part.string());
                bool found_match = false;
                for (const auto& path : std::filesystem::directory_iterator(current_path, ec)) {
                    const auto candidate = path.path().filename();
                    const auto filename = Common::ToLower(candidate.string());
                    // Check if a filename matches in case insensitive manner.
                    if (filename != part_low) {
                        continue;
                    }
                    // We found a match, record the actual path in the cache.
                    add_match(candidate);
                    found_match = true;
                    break;
                }
                if (!found_match) {
                    return std::optional<std::filesystem::path>({});
                }
            }
        }
        return std::optional<std::filesystem::path>(current_path);
    };

    if (const auto path = search(host_path)) {
        return *path;
    }

    // Opening the guest path will surely fail but at least gives
    // a better error message than the empty path.
    return host_path;
}

void MntPoints::IterateDirectory(std::string_view guest_directory,
                                 const IterateDirectoryCallback& callback) {
    const auto corrected_opt = SanitizeGuestPath(guest_directory);
    if (!corrected_opt) {
        return;
    }
    const auto& corrected = *corrected_opt;
    if (corrected == "/") {
        callback(std::filesystem::path("/."), false);
        callback(std::filesystem::path("/.."), false);
        std::scoped_lock lock{m_mutex};
        std::unordered_set<std::string> seen;
        for (const auto& mount : m_mnt_pairs) {
            std::string name = mount.mount;
            if (name.starts_with("/")) {
                name = name.substr(1);
            }
            if (!name.empty() && seen.insert(name).second) {
                callback(std::filesystem::path("/") / name, /*is_file=*/false);
            }
        }
        return;
    }
    const auto mount = GetMount(corrected);
    if (!mount || mount->backends.empty()) {
        return;
    }
    const auto rel = std::string{RelativeToMount(corrected, *mount)};

    const auto& base_backend = mount->backends.back();
    std::filesystem::path base_host;
    if (auto root = base_backend->RootHostPath(); root.has_value()) {
        base_host = rel.empty() ? *root : (*root / rel);
    } else {
        base_host = std::filesystem::path(corrected);
    }

    // Prepend "." and ".." (PS4 exposes these as file entries via getdents).
    callback(base_host / ".", false);
    callback(base_host / "..", false);

    const auto resolve =
        [&](const std::string& leaf) -> std::optional<std::pair<std::filesystem::path, bool>> {
        const std::string entry_rel = rel.empty() ? leaf : rel + "/" + leaf;
        for (const auto& b : mount->backends) {
            if (!b->Exists(entry_rel)) {
                continue;
            }
            const bool is_dir = b->IsDirectory(entry_rel);
            std::filesystem::path host;
            if (auto root = b->RootHostPath(); root.has_value()) {
                host = rel.empty() ? (*root / leaf) : (*root / rel / leaf);
            } else {
                host = base_host / leaf;
            }
            return std::make_pair(host, is_dir);
        }
        return std::nullopt;
    };

    std::unordered_set<std::string> emitted;
    const auto emit_key = [](const std::string& name) {
        return NeedsCaseInsensitiveSearch ? Common::ToLower(name) : name;
    };

    if (auto dir = base_backend->OpenDir(rel)) {
        DirEntry entry;
        while (dir->Next(entry)) {
            if (auto hit = resolve(entry.name)) {
                emitted.insert(emit_key(entry.name));
                callback(hit->first, /*is_file=*/!hit->second);
            }
        }
    }

    for (size_t i = mount->backends.size() - 1; i-- > 0;) {
        const auto& overlay = mount->backends[i];
        auto dir = overlay->OpenDir(rel);
        if (!dir) {
            continue;
        }
        DirEntry entry;
        while (dir->Next(entry)) {
            if (emitted.contains(emit_key(entry.name))) {
                continue;
            }
            if (auto hit = resolve(entry.name)) {
                emitted.insert(emit_key(entry.name));
                callback(hit->first, /*is_file=*/!hit->second);
            }
        }
    }
}

bool MntPoints::Exists(std::string_view guest_path) {
    const auto corrected = SanitizeGuestPath(guest_path);
    if (!corrected) {
        return false;
    }
    if (*corrected == "/") {
        return true;
    }
    const auto mount = GetMount(*corrected);
    if (!mount || mount->backends.empty()) {
        return false;
    }
    const auto rel = RelativeToMount(*corrected, *mount);
    for (const auto& backend : mount->backends) {
        if (backend->Exists(rel)) {
            return true;
        }
    }
    return false;
}

bool MntPoints::IsDirectory(std::string_view guest_path) {
    const auto corrected = SanitizeGuestPath(guest_path);
    if (!corrected) {
        return false;
    }
    if (*corrected == "/") {
        return true;
    }
    const auto mount = GetMount(*corrected);
    if (!mount || mount->backends.empty()) {
        return false;
    }
    const auto rel = RelativeToMount(*corrected, *mount);
    for (const auto& backend : mount->backends) {
        if (backend->Exists(rel)) {
            return backend->IsDirectory(rel);
        }
    }
    return false;
}

void MntPoints::InvalidateCache(std::string_view guest_path) {
    if (guest_path.empty()) {
        {
            std::scoped_lock lock{m_mutex};
            path_cache.clear();
        }
        for (const auto& mount : m_mnt_pairs) {
            for (const auto& backend : mount.backends) {
                backend->InvalidateCache();
            }
        }
        return;
    }
    const auto corrected = SanitizeGuestPath(guest_path);
    if (!corrected) {
        return;
    }
    const std::string& path_str = *corrected;
    const std::string path_slash = path_str + "/";
    {
        std::scoped_lock lock{m_mutex};
        for (auto it = path_cache.begin(); it != path_cache.end();) {
            const std::string cached = it->first.generic_string();
            if (cached == path_str || cached.starts_with(path_slash)) {
                it = path_cache.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (const auto* mount = GetMount(path_str)) {
        const auto rel = RelativeToMount(path_str, *mount);
        for (const auto& backend : mount->backends) {
            backend->InvalidateCache(rel);
        }
    }
}
bool MntPoints::Stat(std::string_view guest_path, FileStat& out) {
    const auto corrected = SanitizeGuestPath(guest_path);
    if (!corrected) {
        return false;
    }
    const auto mount = GetMount(*corrected);
    if (!mount || mount->backends.empty()) {
        return false;
    }
    const auto rel = RelativeToMount(*corrected, *mount);
    for (const auto& backend : mount->backends) {
        if (backend->Exists(rel)) {
            return backend->Stat(rel, out);
        }
    }
    return false;
}

std::unique_ptr<IFile> MntPoints::Open(std::string_view guest_path, bool writable) {
    return Open(guest_path, writable ? Common::FS::FileAccessMode::ReadWrite
                                     : Common::FS::FileAccessMode::Read);
}

std::unique_ptr<IFile> MntPoints::Open(std::string_view guest_path,
                                       Common::FS::FileAccessMode mode) {
    const auto corrected = SanitizeGuestPath(guest_path);
    if (!corrected || *corrected == "/") {
        return nullptr;
    }
    const auto mount = GetMount(*corrected);
    if (!mount || mount->backends.empty()) {
        return nullptr;
    }
    const bool writable = mode != Common::FS::FileAccessMode::Read;
    if (writable && mount->read_only) {
        return nullptr;
    }
    const auto rel = RelativeToMount(*corrected, *mount);
    const std::string rel_copy{rel};

    if (mode == Common::FS::FileAccessMode::Create) {
        return mount->backends.back()->Open(rel_copy, mode);
    }

    for (const auto& backend : mount->backends) {
        if (backend->Exists(rel) && !backend->IsDirectory(rel)) {
            return backend->Open(rel_copy, mode);
        }
    }
    return nullptr;
}

std::unique_ptr<IDirectory> MntPoints::OpenDir(std::string_view guest_path) {
    const auto corrected = SanitizeGuestPath(guest_path);
    if (!corrected) {
        return nullptr;
    }
    if (*corrected == "/") {
        std::scoped_lock lock{m_mutex};
        std::vector<DirEntry> entries;
        std::unordered_set<std::string> seen;
        for (const auto& mount : m_mnt_pairs) {
            std::string name = mount.mount;
            if (name.starts_with("/")) {
                name = name.substr(1);
            }
            if (!name.empty() && seen.insert(name).second) {
                entries.push_back(DirEntry{
                    .name = std::move(name),
                    .is_directory = true,
                });
            }
        }
        return std::make_unique<MergedDirectory>(std::move(entries));
    }
    const auto mount = GetMount(*corrected);
    if (!mount || mount->backends.empty()) {
        return nullptr;
    }
    const auto rel = RelativeToMount(*corrected, *mount);
    const std::string rel_copy{rel};
    std::vector<DirEntry> entries;
    std::unordered_set<std::string> seen;
    bool found = false;
    for (const auto& backend : mount->backends) {
        if (!backend->Exists(rel) || !backend->IsDirectory(rel)) {
            continue;
        }
        found = true;
        auto dir = backend->OpenDir(rel_copy);
        if (!dir) {
            continue;
        }
        DirEntry entry;
        while (dir->Next(entry)) {
            const auto key = NeedsCaseInsensitiveSearch ? Common::ToLower(entry.name) : entry.name;
            if (!seen.insert(key).second) {
                continue;
            }
            entries.push_back(entry);
        }
    }
    if (!found) {
        return nullptr;
    }
    return std::make_unique<MergedDirectory>(std::move(entries));
}

std::optional<std::vector<u8>> MntPoints::ReadFile(std::string_view guest_path) {
    auto handle = Open(guest_path, /*writable=*/false);
    if (!handle) {
        return std::nullopt;
    }
    const u64 size = handle->Size();
    std::vector<u8> buf(size);
    if (size == 0) {
        return buf;
    }
    const s64 got = handle->Read(buf.data(), size);
    if (got < 0 || static_cast<u64>(got) != size) {
        return std::nullopt;
    }
    return buf;
}

int HandleTable::CreateHandle() {
    std::scoped_lock lock{m_mutex};

    auto* file = new File{};
    file->is_opened = false;

    int existingFilesNum = m_files.size();

    for (int index = 0; index < existingFilesNum; index++) {
        if (m_files.at(index) == nullptr) {
            m_files[index] = file;
            return index;
        }
    }

    m_files.push_back(file);
    return m_files.size() - 1;
}

File* HandleTable::UnrefHandle(int d) {
    File* to_delete = nullptr;
    {
        std::scoped_lock lock{m_mutex};
        if (d < 0 || static_cast<size_t>(d) >= m_files.size()) {
            return nullptr;
        }
        auto* file = m_files[d];
        if (!file) {
            return nullptr;
        }
        m_files[d] = nullptr;
        if (--file->ref_count == 0) {
            to_delete = file;
        }
    }
    return to_delete;
}

void HandleTable::DeleteHandle(int d) {
    delete UnrefHandle(d);
}

File* HandleTable::GetFile(int d) {
    std::scoped_lock lock{m_mutex};
    if (d < 0 || static_cast<size_t>(d) >= m_files.size()) {
        return nullptr;
    }
    return m_files.at(d);
}

File* HandleTable::GetFile(const std::filesystem::path& host_name) {
    std::scoped_lock lock{m_mutex};
    for (auto* file : m_files) {
        if (file != nullptr && file->m_host_name == host_name) {
            return file;
        }
    }
    return nullptr;
}

void HandleTable::CreateStdHandles() {
    auto setup = [this](const char* path, Devices::BaseDevice* device) {
        int fd = CreateHandle();
        auto* file = GetFile(fd);
        file->is_opened = true;
        file->type = FileType::Device;
        file->m_guest_name = path;
        file->device = std::shared_ptr<Devices::BaseDevice>{device};
    };
    // order matters
    setup("/dev/stdin", new Devices::Logger("stdin", false));   // stdin
    setup("/dev/stdout", new Devices::Logger("stdout", false)); // stdout
    setup("/dev/stderr", new Devices::Logger("stderr", true));  // stderr
}

int HandleTable::GetFileDescriptor(File* file) {
    std::scoped_lock lock{m_mutex};
    auto it = std::find(m_files.begin(), m_files.end(), file);

    if (it != m_files.end()) {
        return std::distance(m_files.begin(), it);
    }
    return 0;
}

void HandleTable::FlushAll() {
    std::scoped_lock lock{m_mutex};
    for (auto* file : m_files) {
        if (file != nullptr && file->is_opened) {
            std::scoped_lock lk{file->m_mutex};
            if (file->type == FileType::Device && file->device) {
                file->device->fsync();
            } else if (file->type == FileType::Regular) {
                file->Flush();
            }
        }
    }
}

void HandleTable::Reset() {
    // What the game wrote last reaches the log and the host files.
    FlushAll();
    std::vector<File*> files;
    {
        std::scoped_lock lock{m_mutex};
        files.swap(m_files);
    }
    for (auto* file : files) {
        if (file != nullptr && --file->ref_count == 0) {
            delete file;
        }
    }
}

} // namespace Core::FileSys
