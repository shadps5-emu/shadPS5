// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadLauncher5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadLauncher5's ucp.cpp, without extracting the files to the disk.

#include <algorithm>
#include <utility>

#include "common/logging/log.h"
#include "core/file_format/ucp.h"

bool Ucp::Open(std::unique_ptr<Core::FileSys::IFile> file) {
    m_entries.clear();
    m_file.Reset(std::move(file));

    UcpHeader header{};
    if (!m_file.ReadObject(header) || header.magic != UCP_MAGIC) {
        LOG_ERROR(Loader, "Not a UCP container");
        return false;
    }
    const u64 file_size = m_file.GetSize();
    const u64 toc_offset = header.toc_offset;
    const u64 toc_size = UCP_TOC_RESERVED_SIZE + u64{header.num_files} * sizeof(UcpTocEntry);
    if (toc_offset > file_size || toc_size > file_size - toc_offset) {
        LOG_ERROR(Loader, "Its {} files' names go past its end", u32{header.num_files});
        return false;
    }
    std::vector<UcpTocEntry> toc(header.num_files);
    if (!m_file.Seek(static_cast<s64>(toc_offset + UCP_TOC_RESERVED_SIZE)) ||
        m_file.Read(toc) != toc.size()) {
        LOG_ERROR(Loader, "Can't read its files' names");
        return false;
    }
    for (const auto& entry : toc) {
        const std::string name(entry.name, std::ranges::find(entry.name, '\0'));
        if (entry.offset > file_size || entry.size > file_size - entry.offset) {
            LOG_WARNING(Loader, "{} goes past the container's end, skipping it", name);
            continue;
        }
        m_entries.push_back({name, entry.offset, entry.size});
    }
    return true;
}

std::optional<std::vector<u8>> Ucp::Read(std::string_view name) {
    const auto entry = std::ranges::find(m_entries, name, &Entry::name);
    if (entry == m_entries.end()) {
        return std::nullopt;
    }
    std::vector<u8> data(entry->size);
    if (!m_file.Seek(static_cast<s64>(entry->offset)) || m_file.Read(data) != data.size()) {
        LOG_ERROR(Loader, "Can't read {} from its container", name);
        return std::nullopt;
    }
    return data;
}
