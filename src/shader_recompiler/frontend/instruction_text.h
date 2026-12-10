// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  Decoded instructions as text, for the shader list, as there's no disassembler
//               for the PS5's instruction set.

#pragma once

#include <span>
#include <string>

#include "shader_recompiler/frontend/instruction.h"

namespace Shader::Gcn {

// One instruction: its opcode and operands.
std::string InstructionText(const GcnInst& inst);

// A program's instructions, a line each, with their byte offsets. Decodes to the end of code.
std::string DisassembleProgram(std::span<const u32> code);

} // namespace Shader::Gcn
