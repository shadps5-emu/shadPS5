// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  The shaders the game creates, dumped as shadPS4's pipeline cache dumps those it
//               compiles: the binary in user/shader/dumps/{title id}/{type}_{hash}.bin, when
//               dump_shaders is on. Its header goes next to it as text, and the shader goes to
//               the devtools' shader list when shader_collect is on. The program's size, and the
//               bytes hashed, are the ones the binary's footer gives.
//   2026-12-10  A created shader goes to the shader map, for draws to find.
//   2026-12-10  ShaderCodeSize.

#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "common/types.h"

namespace Libraries::Agc {

struct Shader;

// How many bytes of a shader binary are its program: the code and, 16-byte aligned after it,
// its literals, as the 0x30-byte "barefoot" block that ends the binary gives them. The whole
// binary when there's no such block, or it doesn't fit.
u32 ShaderProgramSize(std::span<const u8> binary);

// How many bytes of the program are its instructions, before its literals, as the same block gives
// them. The whole binary when there's no such block.
u32 ShaderCodeSize(std::span<const u8> binary);

// XXH3-64 of the program's bytes: the name of the shader's dump.
u64 ShaderProgramHash(std::span<const u8> binary);

// "cs", "ps", "gs", ..., or "type{n}" for one that isn't known.
std::string ShaderTypeName(u8 type);

// Where the game with this title ID's shaders are dumped: user/shader/dumps/{title_id}, or the
// dumps folder itself when there's no title ID.
std::filesystem::path ShaderDumpDir(std::string_view title_id);

// "{type}_{hash:#018x}", as shadPS4 names its dumps.
std::string ShaderName(u8 type, u64 hash);

// The header as text: its sizes, registers, specials, user data and semantics.
std::string DescribeShader(const Shader& shader);

// Dumps a shader sceAgcCreateShader has made and adds it to the shader list, as the settings
// say. Its pointers are real by now.
void OnShaderCreated(const Shader& shader);

} // namespace Libraries::Agc
