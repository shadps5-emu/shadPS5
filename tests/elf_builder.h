// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <vector>

#include "common/types.h"

namespace TestElf {

struct Options {
    u8 abi_version = 2;       // PS5; 0 is a PS4 module
    u16 type = 0xFE10;        // ET_SCE_DYNEXEC; 0xFE18 is a library
    u16 machine = 62;         // x86-64
    u32 ps4_sdk = 0x08050001; // PROCPARAM +0x10
    u32 ps5_sdk = 0x02000009; // PROCPARAM +0x14
    bool procparam = true;
    bool section_headers = false;
};

// The code segment's contents and where they are in the ELF.
constexpr u64 CODE_OFFSET = 0x100;
constexpr u64 CODE_SIZE = 0x40;
constexpr u64 PROCPARAM_OFFSET = 0x140;
constexpr u64 PROCPARAM_SIZE = 0x40;
constexpr u64 ENTRY = 0x10;

inline u8 CodeByte(u64 i) {
    return static_cast<u8>(0xC0 + i * 7);
}

inline void Put(std::vector<u8>& out, u64 at, u64 value, int size) {
    if (out.size() < at + size) {
        out.resize(at + size);
    }
    std::memcpy(out.data() + at, &value, size); // little-endian hosts only
}

// The program headers' count.
inline u16 SegmentCount(const Options& options) {
    return options.procparam ? 2 : 1;
}

// ELF header at 0, program headers at 0x40, the code at 0x100, PROCPARAM at 0x140, optional
// section headers at 0x180.
inline std::vector<u8> MakeElf(const Options& options = {}) {
    std::vector<u8> elf(0x180);
    const u8 ident[16] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 9, options.abi_version};
    std::memcpy(elf.data(), ident, sizeof(ident));
    Put(elf, 0x10, options.type, 2);
    Put(elf, 0x12, options.machine, 2);
    Put(elf, 0x14, 1, 4);     // e_version
    Put(elf, 0x18, ENTRY, 8); // e_entry
    Put(elf, 0x20, 0x40, 8);  // e_phoff
    Put(elf, 0x34, 0x40, 2);  // e_ehsize
    Put(elf, 0x36, 56, 2);    // e_phentsize
    Put(elf, 0x38, SegmentCount(options), 2);

    const auto phdr = [&](int index, u32 type, u32 flags, u64 offset, u64 vaddr, u64 size) {
        const u64 at = 0x40 + index * 56;
        Put(elf, at, type, 4);
        Put(elf, at + 4, flags, 4);
        Put(elf, at + 8, offset, 8);
        Put(elf, at + 16, vaddr, 8);
        Put(elf, at + 24, vaddr, 8);
        Put(elf, at + 32, size, 8); // p_filesz
        Put(elf, at + 40, size, 8); // p_memsz
        Put(elf, at + 48, 0x4000, 8);
    };
    phdr(0, 1 /*PT_LOAD*/, 5 /*R X*/, CODE_OFFSET, 0, CODE_SIZE);
    for (u64 i = 0; i < CODE_SIZE; ++i) {
        elf[CODE_OFFSET + i] = CodeByte(i);
    }
    if (options.procparam) {
        phdr(1, 0x61000001 /*PT_SCE_PROCPARAM*/, 4, PROCPARAM_OFFSET, 0x4000, PROCPARAM_SIZE);
        Put(elf, PROCPARAM_OFFSET, PROCPARAM_SIZE, 8);
        Put(elf, PROCPARAM_OFFSET + 8, 0x4942524F, 4); // "ORBI"
        Put(elf, PROCPARAM_OFFSET + 12, 3, 4);
        Put(elf, PROCPARAM_OFFSET + 0x10, options.ps4_sdk, 4);
        Put(elf, PROCPARAM_OFFSET + 0x14, options.ps5_sdk, 4);
    }
    if (options.section_headers) {
        // One empty (SHT_NULL) section header.
        Put(elf, 0x28, 0x180, 8); // e_shoff
        Put(elf, 0x3A, 64, 2);    // e_shentsize
        Put(elf, 0x3C, 1, 2);     // e_shnum
        elf.resize(0x180 + 64);
    }
    return elf;
}

// The module wrapped in a SELF: the SELF header, a segment header per program header, the
// ELF header and program headers, then each segment's data, from 0x200.
inline std::vector<u8> MakeSelf(const Options& options = {}, bool ps5 = true,
                                bool encrypted = false) {
    const std::vector<u8> elf = MakeElf(options);
    const u16 segments = SegmentCount(options);
    std::vector<u8> self(0x200);
    Put(self, 0x00, ps5 ? 0xEEF51454 : 0x1D3D154F, 4);
    Put(self, 0x04, ps5 ? 0x10 : 0x00, 1); // version
    Put(self, 0x05, 1, 1);                 // mode
    Put(self, 0x06, 1, 1);                 // endian
    Put(self, 0x07, 0x12, 1);              // attributes
    Put(self, 0x08, 1, 1);                 // category
    Put(self, 0x09, 1, 1);                 // program type
    Put(self, 0x0A, ps5 ? 0x1000 : 0, 2);
    Put(self, 0x18, segments, 2);
    Put(self, 0x1A, ps5 ? 0x32 : 0x22, 2);

    const u64 elf_pos = 0x20 + 0x20 * segments;
    std::memcpy(self.data() + elf_pos, elf.data(), 0x40 + 56 * segments);
    // The ELF's section headers aren't part of a SELF.
    Put(self, elf_pos + 0x28, 0, 8);
    Put(self, elf_pos + 0x3A, 0, 4);

    const u64 offsets[] = {CODE_OFFSET, PROCPARAM_OFFSET};
    const u64 sizes[] = {CODE_SIZE, PROCPARAM_SIZE};
    u64 data_at = 0x200;
    for (u16 i = 0; i < segments; ++i) {
        const u64 at = 0x20 + 0x20 * i;
        const u64 flags = 0x800 | (u64{i} << 20) | (encrypted ? 2 : 0);
        Put(self, at, flags, 8);
        Put(self, at + 8, data_at, 8);
        Put(self, at + 16, sizes[i], 8);
        Put(self, at + 24, sizes[i], 8);
        self.resize(data_at + sizes[i]);
        std::memcpy(self.data() + data_at, elf.data() + offsets[i], sizes[i]);
        data_at += sizes[i];
    }
    Put(self, 0x10, self.size(), 4); // file size
    return self;
}

} // namespace TestElf
