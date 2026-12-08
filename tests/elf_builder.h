// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Builds small PS5 modules for the tests, byte by byte at the documented offsets rather than with
// the loader's own structs, so a wrong struct shows up as a failing test.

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
    return options.procparam ? 3 : 1;
}

// ELF header at 0, program headers at 0x40, the code at 0x100, PROCPARAM at 0x140, optional
// section headers at 0x180. The code is loaded at 0, PROCPARAM at 0x4000 by a read-only
// segment of its own.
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
        phdr(2, 1 /*PT_LOAD*/, 4 /*R*/, PROCPARAM_OFFSET, 0x4000, PROCPARAM_SIZE);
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

    const u64 offsets[] = {CODE_OFFSET, PROCPARAM_OFFSET, PROCPARAM_OFFSET};
    const u64 sizes[] = {CODE_SIZE, PROCPARAM_SIZE, PROCPARAM_SIZE};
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

// A segment for MakeModule.
struct Segment {
    u32 type = 1;  // PT_LOAD
    u32 flags = 4; // R
    u64 vaddr = 0;
    std::vector<u8> data;
    u64 memsz = 0; // the data's size when 0
    u64 align = 0x4000;
};

// Where program header index's field at offset (as in Put's offsets: 4 is p_flags, 8 p_offset,
// 16 p_vaddr, 32 p_filesz, 40 p_memsz, 48 p_align) is in a MakeModule ELF.
inline u64 PhdrField(u64 index, u64 offset) {
    return 0x40 + index * 56 + offset;
}

// An ELF with these segments: the headers, then each segment's data, in order.
inline std::vector<u8> MakeModule(const std::vector<Segment>& segments, const Options& options = {},
                                  u64 entry = ENTRY) {
    std::vector<u8> elf(0x40 + 56 * segments.size());
    const u8 ident[16] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 9, options.abi_version};
    std::memcpy(elf.data(), ident, sizeof(ident));
    Put(elf, 0x10, options.type, 2);
    Put(elf, 0x12, options.machine, 2);
    Put(elf, 0x14, 1, 4);
    Put(elf, 0x18, entry, 8);
    Put(elf, 0x20, 0x40, 8);
    Put(elf, 0x34, 0x40, 2);
    Put(elf, 0x36, 56, 2);
    Put(elf, 0x38, segments.size(), 2);
    for (u64 i = 0; i < segments.size(); ++i) {
        const Segment& segment = segments[i];
        const u64 offset = (elf.size() + 15) & ~u64{15};
        Put(elf, PhdrField(i, 0), segment.type, 4);
        Put(elf, PhdrField(i, 4), segment.flags, 4);
        Put(elf, PhdrField(i, 8), offset, 8);
        Put(elf, PhdrField(i, 16), segment.vaddr, 8);
        Put(elf, PhdrField(i, 24), segment.vaddr, 8);
        Put(elf, PhdrField(i, 32), segment.data.size(), 8);
        Put(elf, PhdrField(i, 40), segment.memsz != 0 ? segment.memsz : segment.data.size(), 8);
        Put(elf, PhdrField(i, 48), segment.align, 8);
        elf.resize(offset + segment.data.size());
        if (!segment.data.empty()) {
            std::memcpy(elf.data() + offset, segment.data.data(), segment.data.size());
        }
    }
    return elf;
}

// Bytes to put in a segment.
struct Blob {
    std::vector<u8> bytes;

    // Appends value, size bytes; returns where it went.
    u64 Add(u64 value, int size = 8) {
        const u64 at = bytes.size();
        Put(bytes, at, value, size);
        return at;
    }
    // Appends a string and its terminator; returns where it went.
    u64 AddString(const char* text) {
        const u64 at = bytes.size();
        bytes.insert(bytes.end(), text, text + std::strlen(text) + 1);
        return at;
    }
    void Pad(u64 size) {
        bytes.resize(size);
    }
};

// A dynamic segment: the tags, then DT_NULL.
struct Dynamic {
    Blob blob;

    Dynamic& Tag(s64 tag, u64 value) {
        blob.Add(static_cast<u64>(tag));
        blob.Add(value);
        return *this;
    }
    std::vector<u8> Bytes() const {
        Blob out = blob;
        out.Add(0);
        out.Add(0);
        return out.bytes;
    }
};

// DT_SCE_NEEDED_MODULE's and DT_SCE_MODULE_INFO's value.
inline u64 ModuleValue(u64 name_offset, u8 major, u8 minor, u16 id) {
    return name_offset | (u64{minor} << 32) | (u64{major} << 40) | (u64{id} << 48);
}

// DT_SCE_IMPORT_LIB's and DT_SCE_EXPORT_LIB's value.
inline u64 LibraryValue(u64 name_offset, u16 version, u16 id) {
    return name_offset | (u64{version} << 32) | (u64{id} << 48);
}

// A module that needs these modules (DT_NEEDED), with its names in PT_SCE_DYNLIBDATA as on the
// PS4: code at 0 and data at 0x4000, 0xC000 bytes of memory.
inline std::vector<u8> MakeModuleNeeding(const std::vector<const char*>& needed,
                                         const Options& options = {},
                                         const std::vector<u8>& code = {0xC3}, u64 init = 0) {
    Blob strings;
    strings.AddString("");
    Dynamic dynamic;
    dynamic.Tag(0x61000035 /*DT_SCE_STRTAB*/, 0);
    std::vector<u64> offsets;
    for (const char* name : needed) {
        offsets.push_back(strings.AddString(name));
    }
    dynamic.Tag(0x61000037 /*DT_SCE_STRSZ*/, strings.bytes.size());
    for (const u64 offset : offsets) {
        dynamic.Tag(1 /*DT_NEEDED*/, offset);
    }
    if (init != 0) {
        dynamic.Tag(12 /*DT_INIT*/, init);
    }
    return MakeModule(
        {
            {1 /*PT_LOAD*/, 5 /*R X*/, 0, code},
            {1, 6 /*R W*/, 0x4000, {1, 2, 3}, 0x6000},
            {2 /*PT_DYNAMIC*/, 4, 0, dynamic.Bytes()},
            {0x61000000 /*PT_SCE_DYNLIBDATA*/, 4, 0, strings.bytes},
        },
        options);
}

struct Rela {
    u64 offset;
    u32 type;
    u32 symbol;
    s64 addend = 0;
};

constexpr u32 R_64 = 1;
constexpr u32 R_GLOB_DAT = 6;
constexpr u32 R_JUMP_SLOT = 7;
constexpr u32 R_RELATIVE = 8;
constexpr u32 R_DTPMOD64 = 16;

// Symbols: 1 is local, at 0x40; 2 an import.
constexpr u32 LOCAL = 1;
constexpr u32 IMPORT = 2;
constexpr u64 LOCAL_ADDR = 0x40;

// What relocation targets hold before they are relocated.
constexpr u64 UNTOUCHED = 0xAAAAAAAAAAAAAAAA;

// A module with TLS, data at 0x4000 full of UNTOUCHED, and these relocations. As on the PS4,
// its tables are in PT_SCE_DYNLIBDATA; as on the PS5, in a no-access segment at 0xC000.
inline std::vector<u8> RelocModule(const std::vector<Rela>& relas, const std::vector<Rela>& jmprels,
                            bool ps5 = false, u64 data_at = 0x4000,
                            const std::vector<u8>& code = {0xC3}) {
    Blob t;
    t.AddString("");
    const u64 kernel = t.AddString("libkernel");
    const u64 local = t.AddString("local");
    const u64 import = t.AddString("imported#A#A");
    const u64 strsz = t.bytes.size();
    t.Pad((t.bytes.size() + 7) & ~u64{7});
    const u64 symtab = t.bytes.size();
    const auto symbol = [&t](u64 name, u8 info, u64 value) {
        t.Add(name, 4);
        t.Add(info, 1);
        t.Add(0, 1);
        t.Add(0, 2);
        t.Add(value);
        t.Add(0);
    };
    symbol(0, 0, 0);
    symbol(local, 0 << 4 | 2 /*local function*/, LOCAL_ADDR);
    symbol(import, 1 << 4 | 2 /*global function*/, 0);
    // Past the table's end: a good symbol, so only the index's check refuses it.
    symbol(local, 0 << 4 | 2, LOCAL_ADDR);
    const auto table = [&t](const std::vector<Rela>& entries) {
        const u64 at = t.bytes.size();
        for (const auto& rela : entries) {
            t.Add(rela.offset);
            t.Add(u64{rela.symbol} << 32 | rela.type);
            t.Add(static_cast<u64>(rela.addend));
        }
        return at;
    };
    const u64 rela = table(relas);
    const u64 jmprel = table(jmprels);

    const u64 base = ps5 ? 0xC000 : 0;
    Dynamic dynamic;
    dynamic
        .Tag(ps5 ? 5 : 0x61000035, base)                // STRTAB
        .Tag(ps5 ? 10 : 0x61000037, strsz)              // STRSZ
        .Tag(ps5 ? 6 : 0x61000039, base + symtab)       // SYMTAB
        .Tag(0x6100003f, 3 * 24)                        // DT_SCE_SYMTABSZ, on both
        .Tag(ps5 ? 7 : 0x6100002f, base + rela)         // RELA
        .Tag(ps5 ? 8 : 0x61000031, relas.size() * 24)   // RELASZ
        .Tag(ps5 ? 23 : 0x61000029, base + jmprel)      // JMPREL
        .Tag(ps5 ? 2 : 0x6100002d, jmprels.size() * 24) // PLTRELSZ
        .Tag(0x6100000f /*DT_SCE_NEEDED_MODULE*/, ModuleValue(kernel, 1, 1, 0))
        .Tag(0x61000015 /*DT_SCE_IMPORT_LIB*/, LibraryValue(kernel, 1, 0));

    std::vector<u8> data(0x40);
    for (auto& byte : data) {
        byte = 0xAA;
    }
    std::vector<Segment> segments = {
        {1, 5, 0, code},
        {1, 6, data_at, data, 0x6000},
        {7 /*PT_TLS*/, 4, data_at, {}, 0x10, 8},
        {2 /*PT_DYNAMIC*/, 4, 0, dynamic.Bytes()},
    };
    if (ps5) {
        segments.push_back({1, 0, 0xC000, t.bytes});
    } else {
        segments.push_back({0x61000000 /*PT_SCE_DYNLIBDATA*/, 4, 0, t.bytes});
    }
    return MakeModule(segments);
}

// For LinkModule: a library or module the module imports or exports, by name.
struct LinkLib {
    const char* name;
    u16 version;
    u16 id;
    bool exported = false;
};
struct LinkMod {
    const char* name;
    u16 id;
    bool exported = false;
};
struct LinkSymbol {
    const char* name;
    u8 bind; // 1 global, 2 weak
    u8 type; // 1 object, 2 function
    u64 value = 0;
};

// A module with these libraries, modules, symbols (after the null symbol: the first is 1)
// and relocations, its tables in PT_SCE_DYNLIBDATA. Code at 0, data at 0x4000 full of
// UNTOUCHED: 0xC000 bytes.
inline std::vector<u8> LinkModule(const std::vector<LinkLib>& libs,
                                  const std::vector<LinkMod>& mods,
                                  const std::vector<LinkSymbol>& symbols,
                                  const std::vector<Rela>& relas, const std::vector<Rela>& jmprels,
                                  const Options& options = {},
                                  const std::vector<const char*>& needed = {},
                                  const std::vector<u8>& code = {0xC3}, u64 init = 0) {
    Blob t;
    t.AddString("");
    std::vector<u64> lib_names, mod_names, symbol_names, needed_names;
    for (const char* name : needed) {
        needed_names.push_back(t.AddString(name));
    }
    for (const auto& lib : libs) {
        lib_names.push_back(t.AddString(lib.name));
    }
    for (const auto& mod : mods) {
        mod_names.push_back(t.AddString(mod.name));
    }
    for (const auto& symbol : symbols) {
        symbol_names.push_back(t.AddString(symbol.name));
    }
    const u64 strsz = t.bytes.size();
    t.Pad((t.bytes.size() + 7) & ~u64{7});
    const u64 symtab = t.bytes.size();
    t.Pad(t.bytes.size() + 24); // the null symbol
    for (size_t i = 0; i < symbols.size(); ++i) {
        t.Add(symbol_names[i], 4);
        t.Add(u64(symbols[i].bind << 4 | symbols[i].type), 1);
        t.Add(0, 1);
        t.Add(0, 2);
        t.Add(symbols[i].value);
        t.Add(0);
    }
    const auto table = [&t](const std::vector<Rela>& entries) {
        const u64 at = t.bytes.size();
        for (const auto& rela : entries) {
            t.Add(rela.offset);
            t.Add(u64{rela.symbol} << 32 | rela.type);
            t.Add(static_cast<u64>(rela.addend));
        }
        return at;
    };
    const u64 rela = table(relas);
    const u64 jmprel = table(jmprels);

    Dynamic dynamic;
    dynamic
        .Tag(0x61000035, 0)                         // DT_SCE_STRTAB
        .Tag(0x61000037, strsz)                     // DT_SCE_STRSZ
        .Tag(0x61000039, symtab)                    // DT_SCE_SYMTAB
        .Tag(0x6100003f, (symbols.size() + 1) * 24) // DT_SCE_SYMTABSZ
        .Tag(0x6100002f, rela)                      // DT_SCE_RELA
        .Tag(0x61000031, relas.size() * 24)         // DT_SCE_RELASZ
        .Tag(0x61000029, jmprel)                    // DT_SCE_JMPREL
        .Tag(0x6100002d, jmprels.size() * 24);      // DT_SCE_PLTRELSZ
    for (size_t i = 0; i < libs.size(); ++i) {
        dynamic.Tag(libs[i].exported ? 0x61000013 : 0x61000015, // DT_SCE_EXPORT/IMPORT_LIB
                    LibraryValue(lib_names[i], libs[i].version, libs[i].id));
    }
    for (const u64 name : needed_names) {
        dynamic.Tag(1 /*DT_NEEDED*/, name);
    }
    if (init != 0) {
        dynamic.Tag(12 /*DT_INIT*/, init);
    }
    for (size_t i = 0; i < mods.size(); ++i) {
        dynamic.Tag(mods[i].exported ? 0x6100000d : 0x6100000f, // DT_SCE_MODULE_INFO/NEEDED
                    ModuleValue(mod_names[i], 1, 1, mods[i].id));
    }

    return MakeModule(
        {
            {1, 5, 0, code},
            {1, 6, 0x4000, std::vector<u8>(0x40, 0xAA), 0x6000},
            {2 /*PT_DYNAMIC*/, 4, 0, dynamic.Bytes()},
            {0x61000000 /*PT_SCE_DYNLIBDATA*/, 4, 0, t.bytes},
        },
        options);
}

} // namespace TestElf
