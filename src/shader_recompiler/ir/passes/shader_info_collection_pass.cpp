// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-29  A fill may have several stores in a thread, and its value behind a pointer.

#include <bit>
#include <optional>

#include "core/emulator_settings.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/ir/shared_memory.h"
#include "shader_recompiler/profile.h"

namespace Shader::Optimization {

static void AddFlatbuf(Info& info) {
    if (!info.has_flatbuf) {
        info.buffers.push_back({
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::Flatbuf,
        });
        info.has_flatbuf = true;
    }
}

static void RecordSharedMemInfo(Info& info, const IR::Inst& inst, IR::Type type) {
    auto alignment = [&]() {
        switch (type) {
        case IR::Type::U16:
            return 2;
        case IR::Type::U32:
        case IR::Type::F32:
            return 4;
        case IR::Type::U64:
        case IR::Type::F64:
            return 8;
        default:
            UNREACHABLE();
        }
    }();

    auto flags = inst.Flags<SharedMemory::Flags>();
    Info::SharedMemorySegment& segment_info =
        flags.is_scratch ? info.shared_scratch_segment : info.shared_guest_segment;
    segment_info.UseType(type);
    segment_info.SetMinAlignment(alignment);
}

void Visit(Info& info, const IR::Inst& inst, Profile const& profile) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::GetAttribute:
    case IR::Opcode::GetAttributeU1:
    case IR::Opcode::GetAttributeU32:
        info.loads.Set(inst.Arg(0).Attribute(), inst.Arg(1).U32());
        break;
    case IR::Opcode::SetAttribute:
        info.stores.Set(inst.Arg(0).Attribute(), inst.Arg(2).U32());
        break;
    case IR::Opcode::GetUserData:
        AddFlatbuf(info);
        break;
    case IR::Opcode::SetPatch: {
        const auto patch = inst.Arg(0).Patch();
        if (patch <= IR::Patch::TessellationLodBottom) {
            info.stores_tess_level_outer = true;
        } else if (patch <= IR::Patch::TessellationLodInteriorV) {
            info.stores_tess_level_inner = true;
        } else {
            info.uses_patches |= 1U << IR::GenericPatchIndex(patch);
        }
        break;
    }
    case IR::Opcode::GetPatch: {
        const auto patch = inst.Arg(0).Patch();
        info.uses_patches |= 1U << IR::GenericPatchIndex(patch);
        break;
    }
    case IR::Opcode::LoadSharedU16:
    case IR::Opcode::WriteSharedU16:
        RecordSharedMemInfo(info, inst, IR::Type::U16);
        break;
    case IR::Opcode::LoadSharedU32:
    case IR::Opcode::WriteSharedU32:
    case IR::Opcode::PredicatedWriteSharedU32:
    case IR::Opcode::SharedAtomicIAdd32:
    case IR::Opcode::SharedAtomicISub32:
    case IR::Opcode::SharedAtomicSMin32:
    case IR::Opcode::SharedAtomicUMin32:
    case IR::Opcode::SharedAtomicSMax32:
    case IR::Opcode::SharedAtomicUMax32:
    case IR::Opcode::SharedAtomicInc32:
    case IR::Opcode::SharedAtomicDec32:
    case IR::Opcode::SharedAtomicAnd32:
    case IR::Opcode::SharedAtomicOr32:
    case IR::Opcode::SharedAtomicXor32:
    case IR::Opcode::SharedAtomicCmpSwap32:
        RecordSharedMemInfo(info, inst, IR::Type::U32);
        break;
    case IR::Opcode::SharedAtomicIAdd64:
    case IR::Opcode::SharedAtomicISub64:
    case IR::Opcode::SharedAtomicSMin64:
    case IR::Opcode::SharedAtomicUMin64:
    case IR::Opcode::SharedAtomicSMax64:
    case IR::Opcode::SharedAtomicUMax64:
    case IR::Opcode::SharedAtomicInc64:
    case IR::Opcode::SharedAtomicDec64:
    case IR::Opcode::SharedAtomicAnd64:
    case IR::Opcode::SharedAtomicOr64:
    case IR::Opcode::SharedAtomicXor64:
    case IR::Opcode::SharedAtomicCmpSwap64:
        info.uses_shared_int64_atomics = true;
        [[fallthrough]];
    case IR::Opcode::LoadSharedU64:
    case IR::Opcode::WriteSharedU64:
        RecordSharedMemInfo(info, inst, IR::Type::U64);
        break;
    case IR::Opcode::ConvertF16F32:
    case IR::Opcode::ConvertF32F16:
    case IR::Opcode::BitCastU16F16:
    case IR::Opcode::BitCastF16U16:
        info.uses_fp16 = true;
        break;
    case IR::Opcode::PackDouble2x32:
    case IR::Opcode::UnpackDouble2x32:
    case IR::Opcode::FPAbs64:
    case IR::Opcode::FPAdd64:
    case IR::Opcode::FPFma64:
    case IR::Opcode::FPMax64:
    case IR::Opcode::FPMin64:
    case IR::Opcode::FPMul64:
    case IR::Opcode::FPDiv64:
    case IR::Opcode::FPNeg64:
    case IR::Opcode::FPRecip64:
    case IR::Opcode::FPRecipSqrt64:
    case IR::Opcode::FPSaturate64:
    case IR::Opcode::FPClamp64:
    case IR::Opcode::FPRoundEven64:
    case IR::Opcode::FPFloor64:
    case IR::Opcode::FPCeil64:
    case IR::Opcode::FPTrunc64:
    case IR::Opcode::FPFract64:
    case IR::Opcode::FPFrexpSig64:
    case IR::Opcode::FPFrexpExp64:
    case IR::Opcode::FPOrdEqual64:
    case IR::Opcode::FPUnordEqual64:
    case IR::Opcode::FPOrdNotEqual64:
    case IR::Opcode::FPUnordNotEqual64:
    case IR::Opcode::FPOrdLessThan64:
    case IR::Opcode::FPUnordLessThan64:
    case IR::Opcode::FPOrdGreaterThan64:
    case IR::Opcode::FPUnordGreaterThan64:
    case IR::Opcode::FPOrdLessThanEqual64:
    case IR::Opcode::FPUnordLessThanEqual64:
    case IR::Opcode::FPOrdGreaterThanEqual64:
    case IR::Opcode::FPUnordGreaterThanEqual64:
    case IR::Opcode::FPIsNan64:
    case IR::Opcode::FPIsInf64:
    case IR::Opcode::ConvertS32F64:
    case IR::Opcode::ConvertF32F64:
    case IR::Opcode::ConvertF64F32:
    case IR::Opcode::ConvertF64S32:
    case IR::Opcode::ConvertF64U32:
        info.uses_fp64 = true;
        break;
    case IR::Opcode::QuadBroadcast:
        info.uses_group_quad = true;
        break;
    case IR::Opcode::Shuffle:
    case IR::Opcode::ShuffleXor:
        info.uses_group_shuffle = true;
        break;
    case IR::Opcode::ReadLane:
    case IR::Opcode::ReadFirstLane:
        info.uses_group_ballot = true;
        break;
    case IR::Opcode::WriteLane:
        info.uses_lane_id = true;
        break;
    case IR::Opcode::ElectOrLane0:
        info.uses_group_ballot = true;
        info.uses_group_vote = true;
        break;
    case IR::Opcode::OrderedCountEpilogue:
        info.uses_group_ballot = true;
        break;
    case IR::Opcode::Discard:
    case IR::Opcode::DiscardCond:
        info.has_discard = true;
        break;
    case IR::Opcode::BitwiseXor32:
        info.has_bitwise_xor = true;
        break;
    case IR::Opcode::ImageGather:
    case IR::Opcode::ImageGatherDref:
        info.has_image_gather = true;
        break;
    case IR::Opcode::ImageQueryDimensions:
    case IR::Opcode::ImageQueryLod:
        info.has_image_query = true;
        break;
    case IR::Opcode::ImageAtomicFMax32:
    case IR::Opcode::ImageAtomicFMin32:
        info.uses_image_atomic_float_min_max = true;
        break;
    case IR::Opcode::BufferAtomicFMax32:
    case IR::Opcode::BufferAtomicFMin32:
        info.uses_buffer_atomic_float_min_max = true;
        break;
    case IR::Opcode::SharedAtomicFMax32:
    case IR::Opcode::SharedAtomicFMin32: {
        info.uses_shared_atomic_float_min_max = true;
        auto type = profile.supports_shared_fp32_atomic_min_max ? IR::Type::F32 : IR::Type::U32;
        RecordSharedMemInfo(info, inst, type);
        break;
    }
    case IR::Opcode::BufferAtomicIAdd64:
    case IR::Opcode::BufferAtomicSMax64:
    case IR::Opcode::BufferAtomicSMin64:
    case IR::Opcode::BufferAtomicUMax64:
    case IR::Opcode::BufferAtomicUMin64:
        info.uses_buffer_int64_atomics = true;
        break;
    case IR::Opcode::DataAppend:
    case IR::Opcode::DataConsume:
    case IR::Opcode::Ballot:
    case IR::Opcode::InverseBallot:
    case IR::Opcode::BallotFindLsb:
        info.uses_group_ballot = true;
        [[fallthrough]];
    case IR::Opcode::LaneId:
        info.uses_lane_id = true;
        break;
    case IR::Opcode::WaveId:
    case IR::Opcode::SubgroupId:
        info.uses_subgroup_id = true;
        break;
    case IR::Opcode::GroupAny:
        info.uses_group_vote = true;
        break;
    case IR::Opcode::Memtime:
        info.uses_shader_clock = true;
        break;
    case IR::Opcode::ReadConst:
        AddFlatbuf(info);
        if (inst.Flags<u32>() == 0) {
            info.readconst_types |= Info::ReadConstType::Immediate;
            info.readconst_types |= Info::ReadConstType::Dynamic;
            info.uses_dma = true;
        }
        break;
    case IR::Opcode::BvhIntersectRay:
        info.uses_dma = true;
        info.traces_rays = true;
        break;
    case IR::Opcode::PackUfloat10_11_11:
        info.uses_pack_10_11_11 = true;
        break;
    case IR::Opcode::UnpackUfloat10_11_11:
        info.uses_unpack_10_11_11 = true;
        break;
    case IR::Opcode::OrderedCount: {
        auto flags = inst.Flags<OrderedCount::Flags>();
        info.uses_ordered_count = true;
        if (flags.wave_release.Value() == 0) {
            info.uses_ordered_count_acquire_only = true;
        }
        info.ordered_count_permutations.emplace(
            std::make_pair(flags.instruction_type.Value(), bool(flags.wave_release.Value())));
        break;
    }
    default:
        break;
    }

    if (IsImageInstruction(inst)) {
        info.has_storage_images = true;
    }
}

// The scalar that a component of a vector was made with.
static IR::Value ResolveComponent(IR::Value vector, u32 component) {
    while (!vector.IsImmediate()) {
        const IR::Inst* inst = vector.Inst();
        switch (inst->GetOpcode()) {
        case IR::Opcode::CompositeConstructU32x2:
        case IR::Opcode::CompositeConstructU32x3:
        case IR::Opcode::CompositeConstructU32x4:
        case IR::Opcode::CompositeConstructF32x2:
        case IR::Opcode::CompositeConstructF32x3:
        case IR::Opcode::CompositeConstructF32x4:
            return inst->Arg(component);
        case IR::Opcode::CompositeShuffleU32x2:
        case IR::Opcode::CompositeShuffleF32x2:
        case IR::Opcode::CompositeShuffleU32x3:
        case IR::Opcode::CompositeShuffleF32x3:
        case IR::Opcode::CompositeShuffleU32x4:
        case IR::Opcode::CompositeShuffleF32x4: {
            // Both vectors have as many components as the result.
            const u32 size = static_cast<u32>(inst->NumArgs()) - 2;
            const u32 from = inst->Arg(2 + component).U32();
            vector = inst->Arg(from < size ? 0 : 1);
            component = from % size;
            break;
        }
        default:
            return {};
        }
    }
    return {};
}

// The constant, or the dword of a constant buffer or of the user data, that a scalar is.
static std::optional<BufferFill> ResolveFill(IR::Value value) {
    while (!value.IsEmpty() && !value.IsImmediate()) {
        const IR::Inst* inst = value.Inst();
        switch (inst->GetOpcode()) {
        case IR::Opcode::BitCastF32U32:
        case IR::Opcode::BitCastU32F32:
            value = inst->Arg(0);
            break;
        case IR::Opcode::CompositeExtractU32x2:
        case IR::Opcode::CompositeExtractU32x3:
        case IR::Opcode::CompositeExtractU32x4:
        case IR::Opcode::CompositeExtractF32x2:
        case IR::Opcode::CompositeExtractF32x3:
        case IR::Opcode::CompositeExtractF32x4:
            if (!inst->Arg(1).IsImmediate()) {
                return std::nullopt;
            }
            value = ResolveComponent(inst->Arg(0), inst->Arg(1).U32());
            break;
        case IR::Opcode::ReadConstBuffer:
            if (!inst->Arg(0).IsImmediate() || !inst->Arg(1).IsImmediate()) {
                return std::nullopt;
            }
            return BufferFill{.src = static_cast<u8>(inst->Arg(0).U32()),
                              .value_or_offset = inst->Arg(1).U32()};
        case IR::Opcode::ReadConst:
            // In memory, where the SRT walker found it.
            if (inst->Flags<u32>() == 0) {
                return std::nullopt;
            }
            return BufferFill{.src = BufferFill::UserData, .value_or_offset = inst->Flags<u32>()};
        case IR::Opcode::GetUserData:
            return BufferFill{.src = BufferFill::UserData,
                              .value_or_offset = static_cast<u32>(inst->Arg(0).ScalarReg())};
        default:
            return std::nullopt;
        }
    }
    if (value.IsEmpty()) {
        return std::nullopt;
    }
    if (value.Type() == IR::Type::U32) {
        return BufferFill{.value_or_offset = value.U32()};
    }
    if (value.Type() == IR::Type::F32) {
        return BufferFill{.value_or_offset = std::bit_cast<u32>(value.F32())};
    }
    return std::nullopt;
}

// Whether all that a compute shader does is to store one dword over a buffer.
static BufferFill FindBufferFill(const IR::Program& program) {
    const Info& info = program.info;
    if (info.sw_stage != SwStage::Compute || !info.images.empty() || info.has_bitwise_xor) {
        return {};
    }
    BufferFill result{};
    for (const IR::Block* const block : program.post_order_blocks) {
        for (const IR::Inst& inst : block->Instructions()) {
            u32 components = 0;
            switch (inst.GetOpcode()) {
            case IR::Opcode::StoreBufferU32:
            case IR::Opcode::StoreBufferF32:
                components = 1;
                break;
            case IR::Opcode::StoreBufferU32x2:
            case IR::Opcode::StoreBufferF32x2:
                components = 2;
                break;
            case IR::Opcode::StoreBufferU32x3:
            case IR::Opcode::StoreBufferF32x3:
                components = 3;
                break;
            case IR::Opcode::StoreBufferU32x4:
            case IR::Opcode::StoreBufferF32x4:
                components = 4;
                break;
            default:
                // A value's bookkeeping, and the wave's setup, have no effect of their own.
                if (inst.MayHaveSideEffects() && inst.GetOpcode() != IR::Opcode::Prologue &&
                    inst.GetOpcode() != IR::Opcode::Epilogue) {
                    return {};
                }
                continue;
            }
            if (!inst.Arg(0).IsImmediate()) {
                return {};
            }
            BufferFill stored{};
            for (u32 i = 0; i < components; ++i) {
                auto fill =
                    ResolveFill(components == 1 ? inst.Arg(2) : ResolveComponent(inst.Arg(2), i));
                if (!fill) {
                    return {};
                }
                if (i != 0 &&
                    (stored.src != fill->src || stored.value_or_offset != fill->value_or_offset)) {
                    return {};
                }
                stored = *fill;
            }
            stored.dst = static_cast<u8>(inst.Arg(0).U32());
            stored.num_dwords = static_cast<u8>(components);
            if (result.dst != BufferFill::None) {
                // A thread may have more than one store, each of its own part of the buffer.
                if (result.dst != stored.dst || result.src != stored.src ||
                    result.value_or_offset != stored.value_or_offset) {
                    return {};
                }
                stored.num_dwords += result.num_dwords;
            }
            result = stored;
        }
    }
    return result;
}

void CollectShaderInfoPass(IR::Program& program, const Profile& profile) {
    Info& info = program.info;
    for (IR::Block* const block : program.post_order_blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            Visit(info, inst, profile);
        }
    }
    info.buffer_fill = FindBufferFill(program);

    if (!EmulatorSettings.IsDirectMemoryAccessEnabled() || !profile.support_bda) {
        info.uses_dma = false;
        info.readconst_types = Info::ReadConstType::None;
    }

    if (info.uses_dma) {
        info.buffers.push_back({
            .used_types = IR::Type::U64,
            .buffer_type = BufferType::BdaPagetable,
            .is_written = true,
        });
        info.buffers.push_back({
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::FaultBuffer,
            .is_written = true,
        });
        LOG_INFO(Render, "Enabling DMA for shader {:#x}", info.pgm_hash);
    }

    for (const auto& segment : {info.shared_guest_segment, info.shared_scratch_segment}) {
        if (std::popcount(static_cast<u64>(segment.used_types)) > 1) {
            info.uses_aliased_shared_memory = true;
        }
    }
    if (info.uses_ordered_count) {
        info.buffers.push_back({
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::OrderedCountUtility,
            .is_written = true,
        });
        info.buffers.push_back({
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::GdsBuffer,
            .is_written = true,
        });
        // For sharing emulated workgroup ID in prologue
        info.shared_scratch_segment.UseType(IR::Type::U32);
        info.shared_scratch_segment.SetMinAlignment(sizeof(u32));
        info.shared_scratch_segment.SetMinSize(sizeof(u32));
    }
}

} // namespace Shader::Optimization
