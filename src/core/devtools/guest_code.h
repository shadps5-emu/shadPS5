// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  The guest's code and memory, for the devtools' disassembler and memory viewer.
//               shadPS4 has no such windows; this reads the linker's modules and the memory
//               manager directly. Decoding is shadPS4's Common::Decoder.

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "common/types.h"

namespace Core {
class Linker;
class MemoryManager;
} // namespace Core

namespace Core::Devtools::GuestCode {

struct CodeRange {
    u64 start = 0;
    u64 end = 0; // exclusive
};

struct Module {
    std::string name;
    u64 base = 0;
    u64 size = 0;  // with the trampoline area
    u64 entry = 0; // 0: none
    // The executable segments, then the instruction patcher's trampoline area.
    std::vector<CodeRange> code;
};

// Where guest code comes from, and what its addresses are. Every function but read may be empty.
struct Reader {
    // Copies up to size bytes of guest code at address into dst and returns how many: it stops
    // at the end of the code range that holds address, and returns 0 outside guest code.
    std::function<std::size_t(u64 address, void* dst, std::size_t size)> read;
    // The same, from the ELF file: the bytes before relocation and before the instruction
    // patcher rewrote them. 0 outside the file's part of a segment, and in trampolines.
    std::function<std::size_t(u64 address, void* dst, std::size_t size)> read_elf;
    // The import whose GOT slot is at slot ("sceKernelUsleep (libKernel) -> HLE"), or "".
    std::function<std::string(u64 slot)> import_name;
    // The symbol exported at exactly address, or "".
    std::function<std::string(u64 address)> symbol_name;
    // "eboot.bin+0x1234", or "" outside the loaded modules.
    std::function<std::string(u64 address)> locate;
};

// The linker's modules, in load order.
std::vector<Module> ListModules(Linker& linker);

// A Reader over the linker's modules and the memory manager's memory. Each call takes the
// linker's lock, so a module can't be unloaded while it's read.
Reader LiveReader(Linker& linker, MemoryManager& memory);

// A range of the guest's address space that isn't free.
struct VirtualArea {
    u64 start = 0;
    u64 size = 0;
    bool readable = false; // mapped, and readable or executable: ReadMapped reads it
    std::string type;      // the VMA type's name
    std::string name;
};

// The memory manager's areas, in address order.
std::vector<VirtualArea> ListAreas(MemoryManager& memory);

struct Instruction {
    u64 address = 0;
    u8 length = 0;  // 1 for a byte that doesn't decode
    u8 bytes[15]{}; // the first length are used
    bool valid = false;
    std::string text; // Intel syntax; "db 0xNN" when not valid

    // A relative call, jump or conditional jump: where it goes.
    bool is_branch = false;
    bool is_call = false;
    u64 target = 0;
    // A RIP-relative memory operand: its address.
    u64 memory = 0;
    // What target or memory is: an import, an exported symbol or, for calls, a module offset.
    std::string comment;

    // The bytes differ from the ELF file's, from relocation or the instruction patcher.
    // elf_text is the ELF's instruction here.
    bool patched = false;
    std::string elf_text;
};

// Decodes count instructions from address on, fewer where the code ends.
std::vector<Instruction> Disassemble(const Reader& reader, u64 address, std::size_t count);

// Up to before instructions that end exactly at pc (found by decoding from earlier starts until
// one lines up with pc), pc's, and after more. index_of_pc is set to pc's position.
std::vector<Instruction> DisassembleAround(const Reader& reader, u64 pc, std::size_t before,
                                           std::size_t after, std::size_t* index_of_pc);

} // namespace Core::Devtools::GuestCode
