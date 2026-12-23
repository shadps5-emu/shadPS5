// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadLauncher5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadLauncher5's ucp.h: the container only. It's read through the game's
//               mount, so it can be in a package or an archive.

#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/endian.h"
#include "common/types.h"
#include "core/file_sys/ifile.h"

constexpr u32 UCP_MAGIC = 0xB228C60A;
constexpr u32 UCP_TOC_RESERVED_SIZE = 0x20;

struct UcpHeader {
    u32_be magic;
    u32_be version;
    u64_be file_size;
    u32_be num_files;
    u32_be toc_offset; // usually 0x40
    u64_be unknown;
    u8 hmac[0x10];
};
static_assert(sizeof(UcpHeader) == 0x30);

struct UcpTocEntry {
    char name[0x20]; // without a null if it takes all of it
    u64_be offset;
    u64_be size;
    u8 reserved[0x10];
};
static_assert(sizeof(UcpTocEntry) == 0x40);

// The container of a game's trophies (sce_sys/trophy2/trophyNN.ucp) or of what its events mean
// (sce_sys/uds/udsNN.ucp): JSON files and PNG icons.
class Ucp {
public:
    struct Entry {
        std::string name;
        u64 offset;
        u64 size;
    };

    // Reads the names of the files in it. The files are read from it as they're asked for.
    bool Open(std::unique_ptr<Core::FileSys::IFile> file);

    [[nodiscard]] const std::vector<Entry>& GetEntries() const {
        return m_entries;
    }

    [[nodiscard]] std::optional<std::vector<u8>> Read(std::string_view name);

private:
    Core::FileSys::FileReader m_file;
    std::vector<Entry> m_entries;
};
