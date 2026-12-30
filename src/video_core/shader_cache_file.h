// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The file a game's compiled shaders and pipelines are kept in.

#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/crypto.h"
#include "common/io_file.h"
#include "common/types.h"

namespace VideoCore {

// A list of records that only grows. Each is signed, with the one before it, by a key made on this
// computer: a file that broke, or that came from somewhere else, isn't used. That matters, as the
// records have code that runs on the CPU.
class ShaderCacheFile {
public:
    using Record = std::pair<u32, std::vector<u8>>; // its type and data

    // <cache_dir>/<game>/shaders.bin, with the key in cache_dir. No file is made yet.
    ShaderCacheFile(const std::filesystem::path& cache_dir, const std::filesystem::path& game);

    // Reads the next record, from the first one on. Empty at the end of the good ones.
    std::optional<Record> Next();
    // What follows the last record read is dropped, and new ones go there. False if they can't.
    bool StartWriting();
    // Drops them all, and starts writing an empty file.
    bool Restart();
    // Does nothing if there's no writing, or no more of it since a write failed.
    void Append(u32 type, std::span<const u8> data);

    // A mark that the records are being used for the first time in this run. If it's there already,
    // the last run ended while it did that.
    [[nodiscard]] bool IsMarked() const;
    void SetMark(bool marked) const;

private:
    [[nodiscard]] Common::Crypto::Digest256 Sign(u32 type, std::span<const u8> data) const;

    std::filesystem::path path;
    std::filesystem::path mark_path;
    std::vector<u8> key;
    Common::Crypto::Digest256 last_signature{};
    Common::FS::IOFile file;
    u64 read_end = 0;
};

// The emulator's build: another one may translate shaders in another way.
[[nodiscard]] std::vector<u8> GetBuildIdentity();

} // namespace VideoCore
