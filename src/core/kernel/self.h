// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's self.h: loading SELF and ELF images.

#pragma once

#include <filesystem>
#include <span>

#include "common/types.h"
#include "core/kernel/errno.h"
#include "core/loader/elf.h"

namespace Core {

struct ExecveImage;
struct LibraryInfo;
struct Proc;
class MemoryManager;

void Elf64GetEhFrameInfo(VAddr header, u64 header_size, VAddr relocbase,
                         std::span<const elf_program_header> phdrs, VAddr& frame_addr,
                         u32& frame_size);
KernelError SelfLoadSharedObject(LibraryInfo& obj, bool wire = false);
void SelfUnloadImage(MemoryManager& memory, VAddr image_base, u64 mapsize);
KernelError ExecSelfImgact(Proc& process, const std::filesystem::path& path, ExecveImage& image);

} // namespace Core
