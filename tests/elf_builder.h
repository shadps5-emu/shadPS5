// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Builds small PS5 modules for the tests, byte by byte at the documented offsets rather than with
// the loader's own structs, so a wrong struct shows up as a failing test.

#pragma once

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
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

// Any ELF wrapped in a SELF, as MakeSelf does: a segment per program header with file data.
// Segments of skip_type aren't in it, as PS5 SELFs leave PT_SCE_LIBVERSION's data out.
inline std::vector<u8> WrapInSelf(const std::vector<u8>& elf, bool ps5 = true, u32 skip_type = 0) {
    const auto get = [&elf](u64 at, int size) {
        u64 value{};
        std::memcpy(&value, elf.data() + at, size);
        return value;
    };
    const u64 phnum = get(0x38, 2);
    std::vector<u64> with_data;
    for (u64 i = 0; i < phnum; ++i) {
        if (get(0x40 + i * 56 + 32, 8) != 0 &&
            (skip_type == 0 || get(0x40 + i * 56, 4) != skip_type)) {
            with_data.push_back(i);
        }
    }
    const u64 segments = with_data.size();
    const u64 elf_pos = 0x20 + 0x20 * segments;
    std::vector<u8> self(elf_pos + 0x40 + 56 * phnum);
    Put(self, 0x00, ps5 ? 0xEEF51454 : 0x1D3D154F, 4);
    Put(self, 0x04, ps5 ? 0x10 : 0x00, 1);
    Put(self, 0x05, 1, 1);
    Put(self, 0x06, 1, 1);
    Put(self, 0x07, 0x12, 1);
    Put(self, 0x08, 1, 1);
    Put(self, 0x09, 1, 1);
    Put(self, 0x0A, ps5 ? 0x1000 : 0, 2);
    Put(self, 0x18, segments, 2);
    Put(self, 0x1A, ps5 ? 0x32 : 0x22, 2);
    std::memcpy(self.data() + elf_pos, elf.data(), 0x40 + 56 * phnum);
    Put(self, elf_pos + 0x28, 0, 8);
    Put(self, elf_pos + 0x3A, 0, 4);
    for (u64 s = 0; s < segments; ++s) {
        const u64 i = with_data[s];
        const u64 offset = get(0x40 + i * 56 + 8, 8);
        const u64 size = get(0x40 + i * 56 + 32, 8);
        const u64 data_at = (self.size() + 15) & ~u64{15};
        const u64 at = 0x20 + 0x20 * s;
        Put(self, at, 0x800 | (i << 20), 8);
        Put(self, at + 8, data_at, 8);
        Put(self, at + 16, size, 8);
        Put(self, at + 24, size, 8);
        self.resize(data_at + size);
        std::memcpy(self.data() + data_at, elf.data() + offset, size);
    }
    Put(self, 0x10, self.size(), 4);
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

// An ELF with these segments: the headers, then each segment's data, in order. A loaded segment's
// data starts on a 16 KiB page, as the loader wants; a PS5 loader segment's (no access) needn't.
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
        const u64 page = segment.type == 1 && segment.flags != 0 ? 0x4000 : 16;
        const u64 offset = (elf.size() + page - 1) & ~(page - 1);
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

// What relocation targets hold before they are relocated.
constexpr u64 UNTOUCHED = 0xAAAAAAAAAAAAAAAA;

// For Ps5Module: a symbol the module defines (value set) or imports (value 0). name is a NID; the
// library and module are given by their IDs, as the NID's "#L#M" suffix encodes them.
struct Ps5Symbol {
    const char* nid;
    u16 library;
    u16 module;
    u8 type = 2; // function; 1 object, 6 TLS
    u64 value = 0;
    u8 bind = 1; // global; 2 weak
};

// A library or module of a Ps5Module, as its _1 tags name it.
struct Ps5Library {
    const char* name;
    u16 id;
    u16 version = 1;
};

// A PS5 module, laid out as the PS5's SDK does, for the linker:
//   text   R X at 0: the code, entry at ENTRY
//   rodata R   at 0x4000: PROCPARAM, then 0x55 bytes
//   relro  R W at 0x8000, also PT_GNU_RELRO: UNTOUCHED
//   data   R W at 0xC000, 0x3E00 bytes of memory: UNTOUCHED, then the PLT GOT at 0xC100
//   loader no access, at 0xFE10 (in data's last page): the tables, then the dynamic segment
// Its tables use the standard tags and the _1 module and library tags, with no fingerprint.
struct Ps5Module {
    static constexpr u64 RODATA = 0x4000;
    static constexpr u64 RELRO = 0x8000;
    static constexpr u64 DATA = 0xC000;
    static constexpr u64 PLTGOT = 0xC100;
    static constexpr u64 LOADER = 0xFE10;
    static constexpr u64 DATA_MEMSZ = 0x3E00;
    static constexpr u64 RODATA_FILL = 0x55;
    static constexpr u64 UNWIND_HEADER = RODATA + 0x80;
    static constexpr u64 UNWIND_TABLE = RODATA + 0x90;

    Options options{};
    std::vector<u8> code{0xC3};
    // DATA's file bytes: UNTOUCHED by default.
    std::vector<u8> data = std::vector<u8>(0x200, 0xAA);
    // The module's own name (DT_SCE_MODULE_INFO_1), id 0, and the libraries it exports.
    const char* name = "eboot";
    std::vector<Ps5Library> exports;
    // The modules and libraries it imports.
    std::vector<Ps5Library> import_modules;
    std::vector<Ps5Library> import_libraries;
    std::vector<const char*> needed;
    // After the null symbol: the first is 1.
    std::vector<Ps5Symbol> symbols;
    std::vector<Rela> relas;
    std::vector<Rela> jmprels;
    u64 tls_size = 0; // a PT_TLS of this many bytes at DATA, when not 0
    bool gnu_relro = true;
    bool unwind_table = false;        // PT_GNU_EH_FRAME and its .eh_frame, in the read-only data
    u32 loader_flags = 0;             // no access, as the PS5's SDK makes it
    u32 procparam_magic = 0x4942524F; // "ORBI"
    // The param's segment type and size field: a module's param is 0x61000002, with the magic
    // 0x3C13F4BF and SDKs at the same places.
    u32 param_segment = 0x61000001;
    u64 param_size = 0x60;
    bool libversion = false; // a PT_SCE_LIBVERSION record
    // Tags left out (for broken modules) or added after the others.
    std::vector<s64> drop;
    std::vector<std::pair<s64, u64>> extra;

    static char Digit(u16 id) {
        return "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-"[id];
    }

    // "nid#L#M", with one-digit IDs.
    static std::string Mangle(const Ps5Symbol& symbol) {
        return std::string{symbol.nid} + '#' + Digit(symbol.library) + '#' + Digit(symbol.module);
    }

    std::vector<u8> Build() const {
        Blob t;
        t.AddString("");
        const u64 module_name = t.AddString(name);
        const u64 original_filename = t.AddString((std::string{name} + ".prx").c_str());
        std::vector<u64> needed_names, export_names, module_names, library_names, symbol_names;
        for (const char* n : needed) {
            needed_names.push_back(t.AddString(n));
        }
        for (const auto& lib : exports) {
            export_names.push_back(t.AddString(lib.name));
        }
        for (const auto& mod : import_modules) {
            module_names.push_back(t.AddString(mod.name));
        }
        for (const auto& lib : import_libraries) {
            library_names.push_back(t.AddString(lib.name));
        }
        for (const auto& symbol : symbols) {
            symbol_names.push_back(t.AddString(Mangle(symbol).c_str()));
        }
        const u64 strsz = t.bytes.size();
        t.Pad((t.bytes.size() + 7) & ~u64{7});

        const u64 symtab = t.bytes.size();
        t.Pad(t.bytes.size() + 24); // the null symbol
        for (size_t i = 0; i < symbols.size(); ++i) {
            t.Add(symbol_names[i], 4);
            t.Add(u64(symbols[i].bind << 4 | symbols[i].type), 1);
            t.Add(0, 1);
            t.Add(symbols[i].value != 0 ? 1 : 0, 2); // st_shndx: defined or not
            t.Add(symbols[i].value);
            t.Add(0);
        }
        const u64 symtab_size = t.bytes.size() - symtab;

        // One bucket, all symbols on its chain: every lookup goes through them all.
        const u64 count = symbols.size() + 1;
        const u64 hash = t.bytes.size();
        t.Add(1, 4);
        t.Add(count, 4);
        t.Add(count - 1, 4);
        for (u64 i = 0; i < count; ++i) {
            t.Add(i == 0 ? 0 : i - 1, 4);
        }
        const u64 hash_size = t.bytes.size() - hash;
        t.Pad((t.bytes.size() + 7) & ~u64{7});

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

        const u64 dynamic_at = t.bytes.size();
        Dynamic dynamic;
        const auto tag = [&](s64 which, u64 value) {
            if (std::find(drop.begin(), drop.end(), which) == drop.end()) {
                dynamic.Tag(which, value);
            }
        };
        tag(4, LOADER + hash);        // DT_HASH
        tag(0x6100003d, hash_size);   // DT_SCE_HASHSZ
        tag(5, LOADER);               // DT_STRTAB
        tag(10, strsz);               // DT_STRSZ
        tag(6, LOADER + symtab);      // DT_SYMTAB
        tag(11, 24);                  // DT_SYMENT
        tag(0x6100003f, symtab_size); // DT_SCE_SYMTABSZ
        tag(7, LOADER + rela);        // DT_RELA
        tag(8, relas.size() * 24);    // DT_RELASZ
        tag(9, 24);                   // DT_RELAENT
        tag(23, LOADER + jmprel);     // DT_JMPREL
        tag(2, jmprels.size() * 24);  // DT_PLTRELSZ
        tag(20, 7);                   // DT_PLTREL: DT_RELA
        tag(3, PLTGOT);               // DT_PLTGOT
        tag(0x15, 0);                 // DT_DEBUG
        for (const u64 n : needed_names) {
            tag(1, n); // DT_NEEDED
        }
        tag(0x61000043, ModuleValue(module_name, 1, 1, 0)); // DT_SCE_MODULE_INFO_1
        tag(0x61000041, original_filename);                 // DT_SCE_ORIGINAL_FILENAME_1
        for (size_t i = 0; i < exports.size(); ++i) {
            tag(0x61000047, LibraryValue(export_names[i], exports[i].version, exports[i].id));
        }
        for (size_t i = 0; i < import_modules.size(); ++i) {
            tag(0x61000045, ModuleValue(module_names[i], 1, 1, import_modules[i].id));
        }
        for (size_t i = 0; i < import_libraries.size(); ++i) {
            tag(0x61000049, LibraryValue(library_names[i], import_libraries[i].version,
                                         import_libraries[i].id));
        }
        for (const auto& [which, value] : extra) {
            dynamic.Tag(which, value);
        }
        const auto dynamic_bytes = dynamic.Bytes();
        t.bytes.insert(t.bytes.end(), dynamic_bytes.begin(), dynamic_bytes.end());
        // Past data's last page, as a game's tables are.
        t.Pad(std::max<u64>(t.bytes.size(), 0x400));

        Blob rodata;
        rodata.Add(param_size); // PROCPARAM: size, magic, entry count, PS4 and PS5 SDKs
        rodata.Add(procparam_magic, 4);
        rodata.Add(5, 4);
        rodata.Add(options.ps4_sdk, 4);
        rodata.Add(options.ps5_sdk, 4);
        rodata.Pad(0x60);
        rodata.bytes.resize(0x80, RODATA_FILL);
        if (unwind_table) {
            // The header: version, encodings (the table's address is relative), the address.
            rodata.Add(0x3b031b01, 4);
            rodata.Add(UNWIND_TABLE - (UNWIND_HEADER + 4), 4);
            rodata.Pad(UNWIND_TABLE - RODATA);
            // A record of 0x14 bytes, then the end.
            rodata.Add(0x14, 4);
            rodata.bytes.resize(rodata.bytes.size() + 0x14, 0xEE);
            rodata.Add(0, 4);
            rodata.bytes.resize(rodata.bytes.size() + 0x20, RODATA_FILL);
        }

        std::vector<Segment> segments = {
            {1, 5, 0, code},
            {1, 4, RODATA, rodata.bytes},
            {1, 6, RELRO, std::vector<u8>(0x40, 0xAA)},
            {1, 6, DATA, data, DATA_MEMSZ},
            {1, loader_flags, LOADER, t.bytes},
            {2 /*PT_DYNAMIC*/, 6, LOADER + dynamic_at, dynamic_bytes, 0, 8},
        };
        if (options.procparam) {
            segments.push_back({param_segment, 4, RODATA,
                                std::vector<u8>(rodata.bytes.begin(), rodata.bytes.begin() + 0x60),
                                0, 8});
        }
        if (gnu_relro) {
            segments.push_back({0x6474e552, 4, RELRO, std::vector<u8>(0x40, 0xAA), 0x3000, 1});
        }
        if (unwind_table) {
            const auto at = rodata.bytes.begin() + (UNWIND_HEADER - RODATA);
            segments.push_back({0x6474e550, 4, UNWIND_HEADER, std::vector<u8>(at, at + 8), 0, 4});
        }
        if (tls_size != 0) {
            // Its image is the start of DATA.
            const auto image_size = std::min<u64>(tls_size, data.size());
            segments.push_back({7 /*PT_TLS*/, 4, DATA,
                                std::vector<u8>(data.begin(), data.begin() + image_size), tls_size,
                                16});
        }
        if (libversion) {
            // A record: its length, then "name:" and the SDK version's four bytes.
            const std::vector<u8> record = {9, 'l', 'i', 'b', 'c', ':', 2, 0, 0, 9};
            segments.push_back({0x6fffff01, 0, 0, record, 0, 1});
        }
        auto elf = MakeModule(segments, options);
        // PT_DYNAMIC is the loader segment's bytes, not a copy: point it there.
        const u64 loader_offset = Get(elf, PhdrField(4, 8));
        Put(elf, PhdrField(5, 8), loader_offset + dynamic_at, 8);
        return elf;
    }

    static u64 Get(const std::vector<u8>& bytes, u64 at) {
        u64 value{};
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        return value;
    }
};

} // namespace TestElf
