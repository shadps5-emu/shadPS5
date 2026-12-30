// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The file a game's compiled shaders and pipelines are kept in.

#include <array>
#include <chrono>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "common/serdes.h"
#include "video_core/shader_cache_file.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace VideoCore {

using Common::Crypto::Digest256;
using Common::FS::FileAccessMode;
using Common::FS::IOFile;

namespace {

struct RecordHeader {
    u32 type;
    u32 size;
    Digest256 signature;
};
static_assert(sizeof(RecordHeader) == 40);

constexpr size_t KeySize = 32;

std::vector<u8> GetKey(const std::filesystem::path& path) {
    std::vector<u8> key(KeySize);
    if (std::error_code ec; std::filesystem::file_size(path, ec) == KeySize && !ec) {
        const IOFile file{path, FileAccessMode::Read};
        if (file.IsOpen() && file.ReadRaw<u8>(key.data(), key.size()) == key.size()) {
            return key;
        }
    }
    std::random_device random;
    for (auto& byte : key) {
        byte = static_cast<u8>(random());
    }
    const IOFile file{path, FileAccessMode::Create};
    if (!file.IsOpen() || file.WriteRaw<u8>(key.data(), key.size()) != key.size()) {
        LOG_ERROR(Render, "Can't write {}", Common::FS::PathToUTF8String(path));
    }
    return key;
}

std::filesystem::path GetExecutablePath() {
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
#elif defined(__APPLE__)
    std::array<char, 4096> path{};
    u32 size = path.size();
    return _NSGetExecutablePath(path.data(), &size) == 0 ? path.data() : "";
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
}

} // namespace

ShaderCacheFile::ShaderCacheFile(const std::filesystem::path& cache_dir,
                                 const std::filesystem::path& game)
    : path{cache_dir / game / "shaders.bin"}, mark_path{cache_dir / game / "shaders.loading"} {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    key = GetKey(cache_dir / "shader_cache.key");
    if (std::filesystem::exists(path, ec)) {
        file.Open(path, FileAccessMode::Read);
    }
}

Digest256 ShaderCacheFile::Sign(u32 type, std::span<const u8> data) const {
    Serialization::Archive ar;
    ar.Write(last_signature);
    ar.Write(type);
    ar.WriteBytes(data.data(), data.size());
    return Common::Crypto::HmacSha256(key, ar.Data());
}

std::optional<ShaderCacheFile::Record> ShaderCacheFile::Next() {
    RecordHeader header;
    if (!file.IsOpen() || !file.ReadObject(header) ||
        header.size > file.GetSize() - read_end - sizeof(header)) {
        return std::nullopt;
    }
    std::vector<u8> data(header.size);
    if (file.ReadRaw<u8>(data.data(), data.size()) != data.size() ||
        Sign(header.type, data) != header.signature) {
        return std::nullopt;
    }
    last_signature = header.signature;
    read_end += sizeof(header) + data.size();
    return Record{header.type, std::move(data)};
}

bool ShaderCacheFile::StartWriting() {
    file.Close();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec && size > read_end) {
        LOG_WARNING(Render, "The shader cache's end is broken: {} bytes are left out",
                    size - read_end);
        std::filesystem::resize_file(path, read_end, ec);
        if (ec) {
            return Restart();
        }
    }
    file.Open(path, FileAccessMode::Append);
    return file.IsOpen();
}

bool ShaderCacheFile::Restart() {
    file.Close();
    last_signature = {};
    read_end = 0;
    file.Open(path, FileAccessMode::Create);
    if (!file.IsOpen()) {
        LOG_ERROR(Render, "Can't write {}", Common::FS::PathToUTF8String(path));
    }
    return file.IsOpen();
}

void ShaderCacheFile::Append(u32 type, std::span<const u8> data) {
    if (!file.IsOpen()) {
        return;
    }
    const RecordHeader header{
        .type = type,
        .size = static_cast<u32>(data.size()),
        .signature = Sign(type, data),
    };
    // Flushed each time, as nothing is when the emulator ends.
    if (!file.WriteObject(header) || file.WriteRaw<u8>(data.data(), data.size()) != data.size() ||
        !file.Flush()) {
        LOG_ERROR(Render, "Can't write {}: no more shaders are saved",
                  Common::FS::PathToUTF8String(path));
        file.Close();
        return;
    }
    last_signature = header.signature;
}

bool ShaderCacheFile::IsMarked() const {
    std::error_code ec;
    return std::filesystem::exists(mark_path, ec);
}

void ShaderCacheFile::SetMark(bool marked) const {
    if (marked) {
        const IOFile mark{mark_path, FileAccessMode::Create};
    } else {
        std::error_code ec;
        std::filesystem::remove(mark_path, ec);
    }
}

std::vector<u8> GetBuildIdentity() {
    // The revision doesn't change with the source files, and the executable does.
    Serialization::Archive ar;
    ar.WriteList(std::string_view{Common::g_scm_rev});
    const auto path = GetExecutablePath();
    std::error_code ec;
    ar.Write(static_cast<u64>(std::filesystem::file_size(path, ec)));
    ar.Write(
        static_cast<s64>(std::filesystem::last_write_time(path, ec).time_since_epoch().count()));
    const auto data = ar.Data();
    return {data.begin(), data.end()};
}

} // namespace VideoCore
