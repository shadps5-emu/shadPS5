// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <cstring>
#include <vector>

#include "common/types.h"
#include "core/file_sys/ifile.h"

namespace TestElf {

	// A read-only file in memory, so the tests don't touch the disk.
	class MemoryFile final : public Core::FileSys::IFile {
	public:
		explicit MemoryFile(std::vector<u8> data) : m_data(std::move(data)) {}

		s64 Read(void* dst, u64 size) override {
			const u64 count = std::min<u64>(size, m_data.size() - m_pos);
			if (count != 0) {
				std::memcpy(dst, m_data.data() + m_pos, count);
			}
			m_pos += count;
			return static_cast<s64>(count);
		}
		s64 Write(const void*, u64) override {
			return -1;
		}
		bool Seek(s64 offset, Common::FS::SeekOrigin origin) override {
			s64 base = 0;
			if (origin == Common::FS::SeekOrigin::CurrentPosition) {
				base = static_cast<s64>(m_pos);
			} else if (origin == Common::FS::SeekOrigin::End) {
				base = static_cast<s64>(m_data.size());
			}
			if (offset < -base || offset > static_cast<s64>(m_data.size()) - base) {
				return false;
			}
			m_pos = static_cast<u64>(base + offset);
			return true;
		}
		u64 Tell() const override {
			return m_pos;
		}
		u64 Size() const override {
			return m_data.size();
		}
		bool Flush() override {
			return true;
		}
		bool IsOpen() const override {
			return true;
		}

	private:
		std::vector<u8> m_data;
		u64 m_pos = 0;
	};

} // namespace TestElf
