// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-24  BufferFormatAddressShift.

#pragma once

#include <span>
#include <vector>

#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/program.h"

namespace Shader {
struct Profile;
void InjectClipDistanceAttributes(IR::Program& program, RuntimeInfo& runtime_info);
} // namespace Shader

namespace Shader::Optimization {

void SsaRewritePass(IR::Program& program);
[[nodiscard]] std::vector<u32> AnalyzeMovRelBounds(const IR::Program& program,
                                                   const RuntimeInfo& runtime_info);
void LowerMovRelPass(IR::Program& program, const RuntimeInfo& runtime_info,
                     std::span<const u32> bounds = {});
void SsaRepairPass(IR::Program& program);
void PhiSimplificationPass(IR::Program& program);
void InverseBallotEliminationPass(IR::Program& program);
void LowerWave64Pass(IR::Program& program, const RuntimeInfo& runtime_info, const Profile& profile);
void LowerMeshLanesPass(IR::Program& program, const RuntimeInfo& runtime_info);
void LowerHardwareIntrinsics(IR::Program& program);
void LowerPhisToRegsPass(IR::Program& program);
void DeadCodeEliminationPass(IR::Program& program);
void ConstantPropagationPass(IR::BlockList& program);
void FlattenExtendedUserdataPass(IR::Program& program, ResourceDiscoveryList& resources);
void ReadLaneEliminationPass(IR::Program& program);
// The instructions that are only there for the CPU to find resources by are added to guesses.
// They're removed once the resources are patched.
ResourceDiscoveryList ResourceDiscoverPass(IR::Program& program, const Profile& profile,
                                           std::vector<IR::Inst*>& guesses);
void RemoveGuessesPass(std::vector<IR::Inst*>& guesses);
void ResourcePatchingPass(Shader::Info& info, const ResourceDiscoveryList& sharp_usages,
                          const Profile& profile);
// What a formatted buffer load's address, in bytes, is shifted by to be in elements.
u32 BufferFormatAddressShift(AmdGpu::DataFormat data_format);
void CollectShaderInfoPass(IR::Program& program, const Profile& profile);
void LowerBufferFormatToRaw(IR::Program& program);
void LowerHitShaderPass(IR::Program& program);
// Threads that call the same shader aren't always those of one wave, and each only uses its own bit
// of a lane mask: it's a wave of one thread.
void LowerHitShaderWavePass(IR::Program& program);
void LowerUserClipPlanes(IR::Program& program, const RuntimeInfo& runtime_info);
void LowerFp64ToFp32(IR::Program& program);
void RingAccessElimination(const IR::Program& program, const RuntimeInfo& runtime_info);
void TessellationPreprocess(IR::Program& program, RuntimeInfo& runtime_info);
void HullShaderTransform(IR::Program& program, const RuntimeInfo& runtime_info);
void DomainShaderTransform(const IR::Program& program, const RuntimeInfo& runtime_info);
void SharedMemoryBarrierPass(IR::Program& program, const RuntimeInfo& runtime_info,
                             const Profile& profile);
void SharedMemorySimplifyPass(IR::Program& program, const Profile& profile);
void SharedMemoryToStoragePass(IR::Program& program, const RuntimeInfo& runtime_info,
                               const Profile& profile);

} // namespace Shader::Optimization
