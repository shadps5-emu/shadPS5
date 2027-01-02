// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-11-25  AgcInit, AgcGetRegisterDefaults2 and AgcGetRegisterDefaults2Internal, with the
//               register defaults for versions 0 to 13. The rest of libSceAgc is
//               stubbed.
//   2026-12-07  AgcCreateShader, without the renderer's shader registry and the dump. Bad
//               arguments and headers are errors, the header is checked before its pointers are
//               changed.
//   2026-12-07  The command buffer allocation and its register packet functions: the indirect
//               Cx, Sh and Uc packets and their patching, the direct Sh range, the queue reset,
//               packet payloads, prim state and interpolant mapping. Bad arguments are errors,
//               and nothing is written before they're checked.
//   2026-12-16  AgcDcbSetFlip, AgcSuspendPoint, and the index size, index
//               buffer and indexed draw packet writers; bad arguments are errors. With no GPU yet,
//               AgcDriverSubmitDcb only runs a buffer's flips, in order, writing their labels as
//               the GPU would, and skips the other packets. Registered as libSceAgcDriver.
//   2026-12-16  AgcDriverSubmitMultiDcbs, and the Agr submits as the same
//               functions. A flip packet must have R set.
//   2026-12-18  AgcDcbSetNumInstances, AgcDcbDrawIndexAuto, AgcDcbEventWrite
//               and AgcDcbAcquireMem, with the GetSize functions, which give u64 sizes as the
//               SDK's do. A missing or full command buffer, an odd index buffer address or a
//               bad event type stops the emulator; instances and memory acquires return null
//               instead. Each packet of a submitted buffer is logged at Trace with its opcode's
//               name.
//   2026-12-18  A created shader is dumped, when dump_shaders is on.
//   2026-12-18  A submitted command buffer goes to the GPU's command processor, made at the first
//               submit, which runs it on its own thread. Gpu, ResetGpu and WaitGpuIdle. RunFlip
//               runs a flip block for it, with the label write main's walk did.
//   2026-12-18  AgcDcbContextStateOp_0100 and its size: the PS5's packet sizes and allocations,
//               with the operation as a USERDATA_2 tag in the first and NOPs after.
//   2026-12-18  ResetGpu forgets the shader map.
//   2026-12-18  AgcCbNop and its size, AgcCbReleaseMem, AgcDcbDmaData, AgcDcbWaitRegMem,
//               AgcDcbPushMarker, AgcDcbPopMarker and AgcDcbWaitUntilSafeForRendering, as libSceAgc
//               writes them: a wait sits between USERDATA_2 tags that hold its address.
//               AgcDmaDataPatchSetDstAddressOrOffset,
//               AgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate, AgcWaitRegMemPatchAddress and
//               AgcQueueEndOfPipeActionPatchAddress. A packet of another kind is an error.
//   2026-12-22  AgcDcbDrawIndex and its size: a draw with its own index buffer, as shadPS4's
//               DRAW_INDEX_2.
//   2026-12-23  AgcDcbWriteData, to memory.
//   2026-12-23  AgcCbSetShRegistersDirect and AgcCbDispatch.
//   2026-12-24  AgcCbBranch and AgcDcbSetIndexCount, with their sizes, and AgcDcbSetMarker.
//   2026-12-25  AgcDcbSetIndexSize_0600. The driver's resource registration, which names resources
//               for debugging, is an error, so that games leave it out.
//   2026-12-25  The compute queues: AgcDriverSubmitAcb and the Acb functions, which write what
//               the Dcb ones do. AgcDriverAddEqEvent and AgcDriverDeleteEqEvent, and
//               AgcGetIsTrinityMode: it's never a Pro.
//   2026-12-25  AgcWriteDataPatchSetAddressOrOffset and AgcBranchPatchSetThenTarget, for games that
//               write the packet first and its address later, and the size of the indirect UC
//               registers' packet.
//   2026-12-25  AgcCreateInterpolantMapping2, which differs in 16-bit inputs in a high half.
//   2026-12-25  The indirect draws and dispatches.
//   2026-12-26  AgcDcbSetShRegisterDirect, AgcCbSetUcRegistersDirect and the size of a wait.
//   2026-12-25  AgcGetFusedShaderSize and AgcFuseShaderHalves. A game drew with the registers of a
//               shader these hadn't filled in.
//   2026-12-26  AgcDcbJump, AgcDcbSetPredication, AgcSetPacketPredication and
//               AgcDcbStallCommandBufferParser.
//   2026-12-29  AgcDriverGetEqContextId.
//   2026-12-29  AgcDcbCopyData and its size.
//   2026-12-29  AgcGetGsOversubscription and AgcDcbSetCxRegisterDirect.
//   2026-12-31  The sizes of more packets.
//   2027-01-01  AgcJumpPatchSetTarget. Without it, a frame in several command buffers ended with
//               the first.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <vector>
#include <fmt/format.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/agc/shader_dump.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/videoout/video_out.h"
#include "video_core/amdgpu/oberon.h"
#include "video_core/amdgpu/shader_map.h"

namespace Libraries::Agc {

namespace {

// The defaults as they're stored: each table's registers, and the indices of those its pointer
// table points to.
struct CompactRegisterDefaults {
    ShaderRegister* tbl0_regs;
    u32 tbl0_register_count;
    const u16* tbl0_pointer_offsets;
    u32 tbl0_pointer_count;
    ShaderRegister* tbl1_regs;
    u32 tbl1_register_count;
    const u16* tbl1_pointer_offsets;
    u32 tbl1_pointer_count;
    ShaderRegister* tbl2_regs;
    u32 tbl2_register_count;
    const u16* tbl2_pointer_offsets;
    u32 tbl2_pointer_count;
    ShaderRegister* tbl3_regs;
    u32 tbl3_register_count;
    const u16* tbl3_pointer_offsets;
    u32 tbl3_pointer_count;
    u32* types;
    u32 count;
};

#include "core/libraries/agc/agc_register_defaults.inc"

constexpr u32 MaxVersion = 13;

struct Storage {
    RegisterDefaults defaults{};
    std::vector<ShaderRegister*> tables[4];
    bool initialized = false;
};

std::mutex g_defaults_mutex;
std::array<Storage, MaxVersion + 1> g_public_defaults;
std::array<Storage, MaxVersion + 1> g_internal_defaults;

ShaderRegister** PointerTable(std::vector<ShaderRegister*>* table, ShaderRegister* regs,
                              u32 register_count, const u16* offsets, u32 pointer_count) {
    table->clear();
    if (pointer_count == 0) {
        return nullptr;
    }
    table->resize(pointer_count);
    for (u32 i = 0; i < pointer_count; i++) {
        ASSERT_MSG(offsets[i] < register_count, "Register default {} is past its table", i);
        (*table)[i] = regs + offsets[i];
    }
    return table->data();
}

RegisterDefaults* Defaults(CompactRegisterDefaults* const* by_version,
                           std::array<Storage, MaxVersion + 1>& storages, u32 version) {
    if (version > MaxVersion) {
        LOG_WARNING(Lib_Agc, "Register defaults version {} is past {}: using {}", version,
                    MaxVersion, MaxVersion);
        version = MaxVersion;
    }
    const CompactRegisterDefaults& compact = *by_version[version];
    Storage& storage = storages[version];
    std::scoped_lock lock{g_defaults_mutex};
    if (!storage.initialized) {
        auto& d = storage.defaults;
        d.tbl0 = PointerTable(&storage.tables[0], compact.tbl0_regs, compact.tbl0_register_count,
                              compact.tbl0_pointer_offsets, compact.tbl0_pointer_count);
        d.tbl1 = PointerTable(&storage.tables[1], compact.tbl1_regs, compact.tbl1_register_count,
                              compact.tbl1_pointer_offsets, compact.tbl1_pointer_count);
        d.tbl2 = PointerTable(&storage.tables[2], compact.tbl2_regs, compact.tbl2_register_count,
                              compact.tbl2_pointer_offsets, compact.tbl2_pointer_count);
        d.tbl3 = PointerTable(&storage.tables[3], compact.tbl3_regs, compact.tbl3_register_count,
                              compact.tbl3_pointer_offsets, compact.tbl3_pointer_count);
        d.tbl0_register_count = compact.tbl0_register_count;
        d.tbl1_register_count = compact.tbl1_register_count;
        d.tbl2_register_count = compact.tbl2_register_count;
        d.tbl3_register_count = compact.tbl3_register_count;
        d.types = compact.types;
        d.count = compact.count;
        storage.initialized = true;
    }
    return &storage.defaults;
}

// A header's pointers are offsets from where they're stored; null stays null.
template <typename T>
void Relocate(T*& field) {
    if (field != nullptr) {
        field = reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(field) +
                                     reinterpret_cast<uintptr_t>(&field));
    }
}

bool ProgramAddressRegister(u8 type, u32* lo_offset) {
    switch (static_cast<ShaderType>(type)) {
    case ShaderType::Cs:
        *lo_offset = COMPUTE_PGM_LO;
        return true;
    case ShaderType::Ps:
        *lo_offset = SPI_SHADER_PGM_LO_PS;
        return true;
    case ShaderType::Gs:
        *lo_offset = SPI_SHADER_PGM_LO_ES;
        return true;
    case ShaderType::Hs:
        *lo_offset = SPI_SHADER_PGM_LO_LS;
        return true;
    case ShaderType::GsBack:
        *lo_offset = SPI_SHADER_PGM_LO_GS;
        return true;
    case ShaderType::HsBack:
        *lo_offset = SPI_SHADER_PGM_LO_HS;
        return true;
    case ShaderType::GsFront:
    case ShaderType::HsFront:
    case ShaderType::Fs:
        return false;
    }
    return false;
}

// Adds the code's address to the program address in the registers: bits 8 to 39 in the low
// register, 40 to 47 in the high one's low byte.
s32 PatchProgramAddress(ShaderRegister* regs, u32 num_regs, u8 type, u64 base) {
    u32 lo_offset = 0;
    if (!ProgramAddressRegister(type, &lo_offset)) {
        return PROSPERO_OK;
    }
    if (regs == nullptr || num_regs == 0) {
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    for (u32 lo = 0; lo < num_regs; lo++) {
        if (regs[lo].offset != lo_offset) {
            continue;
        }
        const u32 hi = lo + 1;
        if (hi >= num_regs || regs[hi].offset != lo_offset + 1) {
            return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
        }
        const u64 shader_offset = (static_cast<u64>(regs[lo].value) << 8) |
                                  ((static_cast<u64>(regs[hi].value) & 0xFF) << 40);
        const u64 address = base + shader_offset;
        regs[lo].value = static_cast<u32>((address >> 8) & 0xFFFFFFFF);
        regs[hi].value = (regs[hi].value & 0xFFFFFF00) | static_cast<u32>((address >> 40) & 0xFF);
        return PROSPERO_OK;
    }
    return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
}
// The dwords left for packets, past the space the game keeps free.
u64 AvailableDW(const CommandBuffer* buf) {
    const auto distance = static_cast<s64>(reinterpret_cast<uintptr_t>(buf->cursor_down) -
                                           reinterpret_cast<uintptr_t>(buf->cursor_up));
    const auto available = static_cast<u64>(distance >> 2);
    return available <= buf->reserved_dw ? 0 : available - buf->reserved_dw;
}

bool ReserveDW(CommandBuffer* buf, u32 num_dw) {
    const u64 remaining = AvailableDW(buf);
    if (num_dw <= remaining) {
        return true;
    }
    if (buf->callback == nullptr) {
        LOG_ERROR(Lib_Agc, "The command buffer is full and can't grow: {} dwords wanted, {} left",
                  num_dw, remaining);
        return false;
    }
    if (!buf->callback(buf, num_dw + buf->reserved_dw, buf->user_data)) {
        LOG_ERROR(Lib_Agc, "The game couldn't grow the command buffer by {} dwords", num_dw);
        return false;
    }
    if (AvailableDW(buf) < num_dw) {
        LOG_ERROR(Lib_Agc, "The game grew the command buffer to {} dwords, not {}",
                  AvailableDW(buf), num_dw);
        return false;
    }
    return true;
}

u32* AllocateDW(CommandBuffer* buf, u32 size_dw) {
    if (!ReserveDW(buf, size_dw)) {
        return nullptr;
    }
    u32* cmd = buf->cursor_up;
    buf->cursor_up += size_dw;
    return cmd;
}

enum class RegIndirect { Cx, Sh, Uc };

u32 RegIndirectOpcode(RegIndirect type) {
    switch (type) {
    case RegIndirect::Cx:
        return Pm4::IT_SET_CONTEXT_REG_INDIRECT;
    case RegIndirect::Sh:
        return Pm4::IT_SET_SH_REG_INDIRECT;
    case RegIndirect::Uc:
        return Pm4::IT_SET_UCONFIG_REG_INDIRECT;
    }
    return 0;
}

bool IsRegIndirectPacket(const u32* cmd, RegIndirect type) {
    return ((cmd[0] >> 8) & 0xFF) == RegIndirectOpcode(type);
}

u32* WriteRegIndirect(CommandBuffer* buf, const volatile ShaderRegister* regs, u32 num_regs,
                      RegIndirect type) {
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, RegIndirectPacketSizeDw);
    if (cmd == nullptr) {
        return nullptr;
    }
    const auto address = reinterpret_cast<u64>(regs);
    // TODO: R is 1 for Uc packets in PS5 Pro (Trinity) mode.
    cmd[0] = Pm4Header(RegIndirectPacketSizeDw, RegIndirectOpcode(type), 0);
    cmd[1] = static_cast<u32>(address) & 0xFFFFFFFC;
    cmd[2] = static_cast<u32>(address >> 32);
    cmd[3] = 0x80000000;
    cmd[4] = num_regs & 0x3FFF;
    return cmd;
}

s32 PatchSetAddress(u32* cmd, const volatile ShaderRegister* regs, RegIndirect type) {
    if (cmd == nullptr || regs == nullptr || !IsRegIndirectPacket(cmd, type)) {
        LOG_ERROR(Lib_Agc, "Not a register indirect packet: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    const auto address = reinterpret_cast<u64>(regs);
    cmd[1] = (cmd[1] & 0x3) | (static_cast<u32>(address) & 0xFFFFFFFC);
    cmd[2] = static_cast<u32>(address >> 32);
    return PROSPERO_OK;
}

s32 PatchSetNumRegisters(u32* cmd, u32 num_regs, RegIndirect type) {
    if (cmd == nullptr || !IsRegIndirectPacket(cmd, type)) {
        LOG_ERROR(Lib_Agc, "Not a register indirect packet: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    cmd[4] = (cmd[4] & ~0x3FFFu) | (num_regs & 0x3FFF);
    return PROSPERO_OK;
}

s32 PatchAddRegisters(u32* cmd, u32 num_regs, RegIndirect type) {
    if (cmd == nullptr || !IsRegIndirectPacket(cmd, type)) {
        LOG_ERROR(Lib_Agc, "Not a register indirect packet: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    const u32 total = ((cmd[4] & 0x3FFF) + num_regs) & 0x3FFF;
    cmd[4] = (cmd[4] & ~0x3FFFu) | total;
    return PROSPERO_OK;
}

// What a geometry shader puts out for a primitive type.
u32 GsOutPrimType(u32 prim_type) {
    switch (prim_type) {
    case 1: // point list
        return 0;
    case 2:  // line list
    case 3:  // line strip
    case 10: // line list with adjacency
    case 11: // line strip with adjacency
    case 18: // line loop
        return 1;
    case 7: // rect list
        return 3;
    case 17: // legacy rect list
        return 4;
    default: // triangles
        return 2;
    }
}

u32 InterpolantDefaultValue(u32 value, u32 ps_word) {
    value &= ~0x00000300u;
    value |= ((ps_word >> 28) & 0x3) << 8;
    return value;
}

u32 InterpolantDefaultValueHi(u32 value, u32 ps_word) {
    value &= ~0x00600000u;
    value |= ((ps_word >> 30) & 0x3) << 21;
    return value;
}

u32 InterpolantMappingValue(u32 value, u32 ps_word, u32 gs_word) {
    const u32 flat_shade =
        (ps_word & 0x00400000) != 0 || (ps_word & 0x01000000) != 0 ? 0x00000400 : 0;
    value &= ~0x0000001Fu;
    value |= (gs_word >> 8) & 0x1F;
    value &= ~0x00000400u;
    value |= flat_shade;
    return InterpolantDefaultValue(value, ps_word);
}

u32 InterpolantUnmappedValue(u32 value, u32 ps_word) {
    value &= ~0x0000001Fu;
    value &= ~0x00000400u;
    return InterpolantDefaultValue(value, ps_word);
}

u32 InterpolantF16Value(u32 ps_word, const ShaderSemantic* gs_semantic) {
    u32 value = (ps_word << 4) & 0x03000000;
    if (gs_semantic == nullptr) {
        value |= 0x00180020;
    } else {
        const u32 common_word = ps_word & gs_semantic->word;
        value &= 0xFFF7FFDF;
        value |= (common_word >> 15) & 0x20;
        value ^= 0x00080020;
        value &= ~0x00100000u;
        value |= (~common_word >> 1) & 0x00100000;
    }
    return InterpolantDefaultValueHi(value, ps_word);
}

u32 InterpolantNonF16Value(u32 ps_word, const ShaderSemantic* gs_semantic) {
    return (ps_word & 0x01000000) != 0 || gs_semantic == nullptr ? 0x20 : 0;
}

// A 16-bit input that only a slot's high half has: it's the one that may be missing, and it has the
// high half's default value.
u32 InterpolantHighHalfValue(u32 value, u32 ps_word, const ShaderSemantic* gs_semantic) {
    const bool is_mapped =
        gs_semantic != nullptr && (ps_word & gs_semantic->word & 0x00200000) != 0;
    value &= ~0x00100320u;
    value |= is_mapped ? 0 : 0x20;
    value |= ((ps_word >> 30) & 0x3) << 8;
    return value;
}

const ShaderSemantic* FindOutputSemantic(const Shader* gs, u32 semantic) {
    if (gs->output_semantics == nullptr) {
        return nullptr;
    }
    for (u16 i = 0; i < gs->num_output_semantics; i++) {
        if (gs->output_semantics[i].Semantic() == semantic) {
            return &gs->output_semantics[i];
        }
    }
    return nullptr;
}

void SetInterpolantRegister(ShaderRegister* regs, u32 index, u32 value) {
    regs[index].offset = Pm4::SPI_PS_INPUT_CNTL_0 + index;
    regs[index].value = value;
}

// The inputs the pixel shader doesn't use read their own slot.
void SetIdentityInterpolantRegisters(ShaderRegister* regs, u32 first) {
    for (u32 i = first; i < 32; i++) {
        SetInterpolantRegister(regs, i, i);
    }
}
} // namespace

s32 PS5_SYSV_ABI sceAgcCreateShader(Shader** dst, void* header, const volatile void* code) {
    LOG_INFO(Lib_Agc, "header = {}, code = {}", fmt::ptr(header),
             fmt::ptr(const_cast<const void*>(code)));
    if (dst == nullptr || header == nullptr || code == nullptr) {
        LOG_ERROR(Lib_Agc, "A null argument: dst = {}, header = {}, code = {}", fmt::ptr(dst),
                  fmt::ptr(header), fmt::ptr(const_cast<const void*>(code)));
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    auto* h = static_cast<Shader*>(header);
    if (h->file_header != ShaderFileHeader || h->version != ShaderVersion) {
        LOG_ERROR(Lib_Agc, "Not a shader header: {:#x}, version {:#x}", h->file_header, h->version);
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    const auto base = reinterpret_cast<u64>(code);
    // The program address holds bits 8 to 47.
    if ((base & 0xFFFF0000000000FFull) != 0) {
        LOG_ERROR(Lib_Agc, "The code at {:#x} can't be a program address", base);
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }

    Relocate(h->cx_registers);
    Relocate(h->sh_registers);
    Relocate(h->user_data);
    Relocate(h->specials);
    Relocate(h->input_semantics);
    Relocate(h->output_semantics);
    if (h->user_data != nullptr) {
        Relocate(h->user_data->direct_resource_offset);
        for (auto& offset : h->user_data->sharp_resource_offset) {
            Relocate(offset);
        }
    }
    h->code = code;

    // TODO: the renderer's shader registry.
    const s32 result = PatchProgramAddress(h->sh_registers, h->num_sh_registers, h->type, base);
    if (result != PROSPERO_OK) {
        LOG_ERROR(Lib_Agc, "Shader type {} has no program address register", h->type);
        return result;
    }
    OnShaderCreated(*h);
    *dst = h;
    return PROSPERO_OK;
}

namespace {

// Whether they're the two halves of one shader.
bool AreShaderHalves(const Shader* front, const Shader* back) {
    if (front == nullptr || back == nullptr) {
        return false;
    }
    const auto front_type = static_cast<ShaderType>(front->type);
    const auto back_type = static_cast<ShaderType>(back->type);
    return (front_type == ShaderType::GsFront && back_type == ShaderType::GsBack) ||
           (front_type == ShaderType::HsFront && back_type == ShaderType::HsBack);
}

// The register at the offset, skipping as many others there as said.
template <typename Register>
Register* FindRegister(Register* regs, u32 num_regs, u32 offset, u32 skip = 0) {
    for (u32 i = 0; regs != nullptr && i < num_regs; i++) {
        if (regs[i].offset == offset && skip-- == 0) {
            return &regs[i];
        }
    }
    return nullptr;
}

} // namespace

void PS5_SYSV_ABI sceAgcGetGsOversubscription(ShaderRegister* regs, const Shader* gs, u32 unknown,
                                              float factor) {
    LOG_DEBUG(Lib_Agc, "regs = {}, gs = {}, unknown = {:#x}, factor = {}", fmt::ptr(regs),
              fmt::ptr(gs), unknown, factor);
    if (regs == nullptr) {
        LOG_ERROR(Lib_Agc, "No registers");
        return;
    }
    // How far the geometry shaders get ahead of what takes their output only matters to the
    // hardware: neither does.
    regs[0] = {Pm4::GE_PC_ALLOC, 0};
    regs[1] = {SPI_SHADER_PGM_RSRC4_GS, 0};
}

s32 PS5_SYSV_ABI sceAgcGetFusedShaderSize(SizeAlign* size, const Shader* front,
                                          const Shader* back) {
    LOG_DEBUG(Lib_Agc, "front = {}, back = {}", fmt::ptr(front), fmt::ptr(back));
    if (size == nullptr || !AreShaderHalves(front, back)) {
        LOG_ERROR(Lib_Agc, "Not a shader's halves: front = {}, back = {}", fmt::ptr(front),
                  fmt::ptr(back));
        return PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES;
    }
    size->size = u64{back->num_sh_registers} * sizeof(ShaderRegister);
    size->align = alignof(ShaderRegister);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcFuseShaderHalves(Shader* fused, const Shader* front, const Shader* back,
                                        void* memory) {
    LOG_INFO(Lib_Agc, "fused = {}, front = {}, back = {}, memory = {}", fmt::ptr(fused),
             fmt::ptr(front), fmt::ptr(back), fmt::ptr(memory));
    if (fused == nullptr || !AreShaderHalves(front, back) || front->specials == nullptr ||
        back->specials == nullptr) {
        LOG_ERROR(Lib_Agc, "Not a shader's halves: front = {}, back = {}", fmt::ptr(front),
                  fmt::ptr(back));
        return PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES;
    }
    const bool is_gs = static_cast<ShaderType>(front->type) == ShaderType::GsFront;
    // Both have waves of as many lanes.
    const u32 wave_bit = is_gs ? 1u << 22 : 1u << 21;
    if (((front->specials->vgt_shader_stages_en.value ^
          back->specials->vgt_shader_stages_en.value) &
         wave_bit) != 0) {
        LOG_ERROR(Lib_Agc, "The halves' waves have different sizes");
        return PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES;
    }

    // The back half, with what the front one needs.
    Shader result = *back;
    result.type = static_cast<u8>(is_gs ? ShaderType::Gs : ShaderType::Hs);
    if (memory != nullptr) {
        result.sh_registers = static_cast<ShaderRegister*>(memory);
        std::memcpy(memory, back->sh_registers,
                    size_t{back->num_sh_registers} * sizeof(ShaderRegister));
    }
    const auto find = [](const Shader& shader, u32 offset, u32 skip = 0) {
        return FindRegister(shader.sh_registers, shader.num_sh_registers, offset, skip);
    };
    const u32 rsrc1 = is_gs ? SPI_SHADER_PGM_RSRC1_GS : SPI_SHADER_PGM_RSRC1_HS;
    const u32 rsrc2 = is_gs ? SPI_SHADER_PGM_RSRC2_GS : SPI_SHADER_PGM_RSRC2_HS;
    const u32 address = is_gs ? SPI_SHADER_PGM_LO_ES : SPI_SHADER_PGM_LO_LS;
    const auto* front1 = find(*front, rsrc1);
    const auto* front2 = find(*front, rsrc2);
    auto* fused1 = find(result, rsrc1);
    auto* fused2 = find(result, rsrc2);
    auto* address_lo = find(result, address);
    auto* address_hi = find(result, address + 1);
    if (!front1 || !front2 || !fused1 || !fused2 || !address_lo || !address_hi) {
        LOG_ERROR(Lib_Agc, "The halves' registers aren't the ones expected");
        return PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES;
    }

    const u32 checksum = is_gs ? SPI_SHADER_PGM_CHKSUM_GS : SPI_SHADER_PGM_CHKSUM_HS;
    for (u32 i = 0; i < 2; i++) {
        const auto* from = find(*front, checksum, i);
        auto* to = find(result, checksum, i);
        if (from != nullptr && to != nullptr) {
            to->value = from->value;
        }
    }

    // The VGPRs the lanes of two waves share: as many as the half that has more of them needs past
    // the other's.
    const auto num_vgprs = [](u32 value) { return ((value & 0x3F) + 1) * 4; };
    const u32 front_vgprs = num_vgprs(front1->value);
    const u32 back_vgprs = num_vgprs(fused1->value);
    const u32 front_total = front_vgprs + (front2->value >> 28) * 8;
    const u32 back_total = back_vgprs + (fused2->value >> 28) * 8;
    const auto [fewest, most] = std::minmax({front_total, back_total});
    const u32 shared = std::max(front_vgprs, back_vgprs) >= most ? 0 : (most - fewest + 7) / 64;

    // A field of both: the larger one.
    const auto merge = [](ShaderRegister* to, const ShaderRegister* from, u32 shift, u32 mask) {
        const u32 value = std::max((to->value >> shift) & mask, (from->value >> shift) & mask);
        to->value = (to->value & ~(mask << shift)) | (value << shift);
    };
    fused2->value = (fused2->value & 0x0FFFFFFF) | (shared << 28);
    merge(fused1, front1, 0, 0x3F);
    if (is_gs) {
        merge(fused1, front1, 29, 0x3);
        merge(fused2, front2, 16, 0x3);
    } else {
        merge(fused1, front1, 28, 0x3);
    }
    // The user data are the front half's.
    const u32 front_bits = is_gs ? 0x0804003Eu : 0x0800003Eu;
    fused2->value = (fused2->value & ~front_bits) | (front2->value & front_bits);

    // It starts with the front half, which goes on in the back one.
    const auto code = reinterpret_cast<u64>(front->code);
    address_lo->value = static_cast<u32>(code >> 8);
    address_hi->value = (address_hi->value & 0xFFFFFF00) | static_cast<u32>((code >> 40) & 0xFF);
    result.user_data = nullptr;
    *fused = result;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcInit(void* state, u32 version) {
    LOG_INFO(Lib_Agc, "state = {}, version = {}", fmt::ptr(state), version);
    if (version > MaxVersion) {
        LOG_WARNING(Lib_Agc, "Version {} is past {}", version, MaxVersion);
    }
    return PROSPERO_OK;
}

RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2(u32 version) {
    LOG_INFO(Lib_Agc, "version = {}", version);
    return Defaults(g_agc_public_reg_defaults_by_version, g_public_defaults, version);
}

RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2Internal(u32 version) {
    LOG_INFO(Lib_Agc, "version = {}", version);
    return Defaults(g_agc_internal_reg_defaults_by_version, g_internal_defaults, version);
}

s32 PS5_SYSV_ABI sceAgcGetDataPacketPayloadAddress(u32** addr, u32* cmd, s32 type) {
    LOG_DEBUG(Lib_Agc, "cmd = {}, type = {}", fmt::ptr(cmd), type);
    if (addr == nullptr || cmd == nullptr) {
        LOG_ERROR(Lib_Agc, "A null argument: addr = {}, cmd = {}", fmt::ptr(addr), fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    if (type != 0) {
        *addr = cmd + 2;
        return PROSPERO_OK;
    }
    *addr = (~cmd[0] & 0x3FFF0000) != 0 ? cmd + 1 : nullptr;
    return PROSPERO_OK;
}

u32* PS5_SYSV_ABI sceAgcDcbSetCxRegistersIndirect(CommandBuffer* buf,
                                                  const volatile ShaderRegister* regs,
                                                  u32 num_regs) {
    LOG_DEBUG(Lib_Agc, "regs = {}, num_regs = {}", fmt::ptr(const_cast<ShaderRegister*>(regs)),
              num_regs);
    return WriteRegIndirect(buf, regs, num_regs, RegIndirect::Cx);
}

u32* PS5_SYSV_ABI sceAgcDcbSetShRegistersIndirect(CommandBuffer* buf,
                                                  const volatile ShaderRegister* regs,
                                                  u32 num_regs) {
    LOG_DEBUG(Lib_Agc, "regs = {}, num_regs = {}", fmt::ptr(const_cast<ShaderRegister*>(regs)),
              num_regs);
    return WriteRegIndirect(buf, regs, num_regs, RegIndirect::Sh);
}

u32* PS5_SYSV_ABI sceAgcDcbSetUcRegistersIndirect(CommandBuffer* buf,
                                                  const volatile ShaderRegister* regs,
                                                  u32 num_regs) {
    LOG_DEBUG(Lib_Agc, "regs = {}, num_regs = {}", fmt::ptr(const_cast<ShaderRegister*>(regs)),
              num_regs);
    return WriteRegIndirect(buf, regs, num_regs, RegIndirect::Uc);
}

u64 PS5_SYSV_ABI sceAgcDcbSetCxRegistersIndirectGetSize() {
    return RegIndirectPacketSizeDw * sizeof(u32);
}

u64 PS5_SYSV_ABI sceAgcDcbSetShRegistersIndirectGetSize() {
    return RegIndirectPacketSizeDw * sizeof(u32);
}

u64 PS5_SYSV_ABI sceAgcDcbSetUcRegistersIndirectGetSize() {
    return RegIndirectPacketSizeDw * sizeof(u32);
}

s32 PS5_SYSV_ABI sceAgcSetCxRegIndirectPatchSetAddress(u32* cmd,
                                                       const volatile ShaderRegister* regs) {
    return PatchSetAddress(cmd, regs, RegIndirect::Cx);
}

s32 PS5_SYSV_ABI sceAgcSetShRegIndirectPatchSetAddress(u32* cmd,
                                                       const volatile ShaderRegister* regs) {
    return PatchSetAddress(cmd, regs, RegIndirect::Sh);
}

s32 PS5_SYSV_ABI sceAgcSetUcRegIndirectPatchSetAddress(u32* cmd,
                                                       const volatile ShaderRegister* regs) {
    return PatchSetAddress(cmd, regs, RegIndirect::Uc);
}

s32 PS5_SYSV_ABI sceAgcSetCxRegIndirectPatchSetNumRegisters(u32* cmd, u32 num_regs) {
    return PatchSetNumRegisters(cmd, num_regs, RegIndirect::Cx);
}

s32 PS5_SYSV_ABI sceAgcSetShRegIndirectPatchSetNumRegisters(u32* cmd, u32 num_regs) {
    return PatchSetNumRegisters(cmd, num_regs, RegIndirect::Sh);
}

s32 PS5_SYSV_ABI sceAgcSetUcRegIndirectPatchSetNumRegisters(u32* cmd, u32 num_regs) {
    return PatchSetNumRegisters(cmd, num_regs, RegIndirect::Uc);
}

s32 PS5_SYSV_ABI sceAgcSetCxRegIndirectPatchAddRegisters(u32* cmd, u32 num_regs) {
    return PatchAddRegisters(cmd, num_regs, RegIndirect::Cx);
}

s32 PS5_SYSV_ABI sceAgcSetShRegIndirectPatchAddRegisters(u32* cmd, u32 num_regs) {
    return PatchAddRegisters(cmd, num_regs, RegIndirect::Sh);
}

s32 PS5_SYSV_ABI sceAgcSetUcRegIndirectPatchAddRegisters(u32* cmd, u32 num_regs) {
    return PatchAddRegisters(cmd, num_regs, RegIndirect::Uc);
}

u32* PS5_SYSV_ABI sceAgcCbSetShRegisterRangeDirect(CommandBuffer* buf, u32 offset,
                                                   const u32* values, u32 num_values) {
    LOG_DEBUG(Lib_Agc, "offset = {:#x}, num_values = {}", offset, num_values);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, num_values + 2);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(num_values + 2, Pm4::IT_SET_SH_REG, 0);
    cmd[1] = offset & 0xFFFF;
    if (values != nullptr) {
        std::memcpy(cmd + 2, values, static_cast<size_t>(num_values) * sizeof(u32));
    }
    return cmd;
}

// Writes the registers into the command buffer, with the packet for their kind.
static u32* SetRegistersDirect(CommandBuffer* buf, const volatile ShaderRegister* regs,
                               u32 num_regs, u32 opcode) {
    LOG_TRACE(Lib_Agc, "regs = {}, num_regs = {}",
              fmt::ptr(const_cast<const ShaderRegister*>(regs)), num_regs);
    if (buf == nullptr || (regs == nullptr && num_regs != 0)) {
        LOG_ERROR(Lib_Agc, "A null argument: buf = {}, regs = {}", fmt::ptr(buf),
                  fmt::ptr(const_cast<const ShaderRegister*>(regs)));
        return nullptr;
    }
    // A packet for each run of neighbours. The first is given back.
    u32* first = num_regs == 0 ? buf->cursor_up : nullptr;
    for (u32 start = 0; start < num_regs;) {
        u32 end = start + 1;
        while (end < num_regs && regs[end].offset == regs[end - 1].offset + 1) {
            ++end;
        }
        const u32 count = end - start;
        u32* cmd = AllocateDW(buf, count + 2);
        if (cmd == nullptr) {
            return nullptr;
        }
        cmd[0] = Pm4Header(count + 2, opcode, 0);
        cmd[1] = regs[start].offset & 0xFFFF;
        for (u32 i = 0; i < count; ++i) {
            cmd[2 + i] = regs[start + i].value;
        }
        if (first == nullptr) {
            first = cmd;
        }
        start = end;
    }
    return first;
}

u32* PS5_SYSV_ABI sceAgcCbSetShRegistersDirect(CommandBuffer* buf,
                                               const volatile ShaderRegister* regs, u32 num_regs) {
    return SetRegistersDirect(buf, regs, num_regs, Pm4::IT_SET_SH_REG);
}

u32* PS5_SYSV_ABI sceAgcCbSetUcRegistersDirect(CommandBuffer* buf,
                                               const volatile ShaderRegister* regs, u32 num_regs) {
    return SetRegistersDirect(buf, regs, num_regs, Pm4::IT_SET_UCONFIG_REG);
}

u32* PS5_SYSV_ABI sceAgcDcbSetShRegisterDirect(CommandBuffer* buf, ShaderRegister reg) {
    return SetRegistersDirect(buf, &reg, 1, Pm4::IT_SET_SH_REG);
}

u32* PS5_SYSV_ABI sceAgcDcbSetCxRegisterDirect(CommandBuffer* buf, ShaderRegister reg) {
    return SetRegistersDirect(buf, &reg, 1, Pm4::IT_SET_CONTEXT_REG);
}

// The shader's modifier can size the dispatch in threads, order its appends, and make its waves 32
// wide. COMPUTE_SHADER_EN and ORDER_MODE are always set.
static u32 DispatchInitiator(u32 modifier) {
    constexpr u32 ModifierMask = 0xA038;
    return (modifier & ModifierMask) | 0x41u;
}

u32* PS5_SYSV_ABI sceAgcCbDispatch(CommandBuffer* buf, u32 x, u32 y, u32 z, u32 modifier) {
    LOG_TRACE(Lib_Agc, "x = {}, y = {}, z = {}, modifier = {:#x}", x, y, z, modifier);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 5);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(5, Pm4::IT_DISPATCH_DIRECT, 0);
    cmd[1] = x;
    cmd[2] = y;
    cmd[3] = z;
    cmd[4] = DispatchInitiator(modifier);
    return cmd;
}

u32 PS5_SYSV_ABI sceAgcCbSetShRegisterRangeDirectGetSize(u32 num_values) {
    return 4 * num_values + 8;
}

u32* PS5_SYSV_ABI sceAgcDcbResetQueue(CommandBuffer* buf, u32 op, u32 state) {
    LOG_DEBUG(Lib_Agc, "op = {:#x}, state = {:#x}", op, state);
    if (buf == nullptr || (op & ~0xFFFu) != 0) {
        LOG_ERROR(Lib_Agc, "Can't reset the queue: buf = {}, op = {:#x}", fmt::ptr(buf), op);
        return nullptr;
    }
    using namespace Pm4;
    std::array<u32, 29> packets{Pm4Header(3, IT_SET_UCONFIG_REG, 1), SQ_THREAD_TRACE_USERDATA_2,
                                USERDATA_TAG_RESET_QUEUE | op};
    u32* end = packets.data() + 3;
    const auto emit = [&](u32 bit, std::initializer_list<u32> dwords) {
        if ((op & bit) != 0) {
            end = std::copy(dwords.begin(), dwords.end(), end);
        }
    };
    emit(ResetQueueOp::InstanceCount, {Pm4Header(2, IT_NUM_INSTANCES, 0), 1});
    emit(ResetQueueOp::IndexAttributes,
         {Pm4Header(3, IT_SET_UCONFIG_REG_INDEX, 0), 0x20000000u | VGT_INDEX_TYPE, 0x480,
          Pm4Header(3, IT_INDEX_BASE, 0), 0, 0, Pm4Header(2, IT_INDEX_BUFFER_SIZE, 0), 0xFFFFFFFF});
    emit(ResetQueueOp::BaseIndirectPointers,
         {Pm4Header(4, IT_SET_BASE, 0) | 2u, 1, 0, 0, Pm4Header(4, IT_SET_BASE, 0), 1, 0, 0});
    // GL2 writeback and invalidation of every cache over the whole address space.
    emit(ResetQueueOp::FlushCaches,
         {Pm4Header(8, IT_ACQUIRE_MEM, 0), 0x86007FC0, 0xFFFFFFFE, 0xFF, 1, 0, 0x19, 0xC3E1});
    u32* cmd = AllocateDW(buf, static_cast<u32>(end - packets.data()));
    if (cmd == nullptr) {
        return nullptr;
    }
    std::copy(packets.data(), end, cmd);
    return cmd;
}

// The sizes of what sceAgcDcbContextStateOp_0100 writes, in dwords; 0 for no operation it knows.
static u32 ContextStateOpSizeDw(u32 op) {
    switch (op) {
    case Pm4::ContextStateOp::Clear:
        return 5;
    case Pm4::ContextStateOp::Push:
    case Pm4::ContextStateOp::Pop:
        return 27;
    case Pm4::ContextStateOp::PushClear:
        return 32;
    default:
        return 0;
    }
}

u32* PS5_SYSV_ABI sceAgcDcbContextStateOp_0100(CommandBuffer* buf, u32 op) {
    LOG_DEBUG(Lib_Agc, "op = {}", op);
    if (buf == nullptr || ContextStateOpSizeDw(op) == 0) {
        LOG_ERROR(Lib_Agc, "Can't write the context state operation: buf = {}, op = {}",
                  fmt::ptr(buf), op);
        return nullptr;
    }
    using namespace Pm4;
    // The PS5's packet sizes and allocations: the first carries the operation, as a tag in
    // USERDATA_2, and the others are NOPs. The PS5's save and restore the context in memory of
    // the driver's own.
    u32* first = nullptr;
    const auto append = [&](u32 size_dw) {
        u32* cmd = AllocateDW(buf, size_dw);
        if (cmd == nullptr) {
            return false;
        }
        std::fill_n(cmd, size_dw, 0u);
        if (first == nullptr) {
            first = cmd;
            cmd[0] = Pm4Header(3, IT_SET_UCONFIG_REG, 1);
            cmd[1] = SQ_THREAD_TRACE_USERDATA_2;
            cmd[2] = USERDATA_TAG_CONTEXT_STATE | op;
            if (size_dw > 3) {
                cmd[3] = Pm4Header(size_dw - 3, IT_NOP, 0);
            }
        } else {
            cmd[0] = Pm4Header(size_dw, IT_NOP, 0);
        }
        return true;
    };
    const auto append_save_restore = [&] {
        return ReserveDW(buf, 22) && append(5) && append(8) && append(9);
    };
    bool complete = false;
    switch (op) {
    case ContextStateOp::Clear:
        complete = append(5);
        break;
    case ContextStateOp::Push:
        complete = append_save_restore() && append(3) && append(2);
        break;
    case ContextStateOp::Pop:
        complete = append(3) && append_save_restore() && append(2);
        break;
    case ContextStateOp::PushClear:
        complete = append_save_restore() && append(3) && append(2) && append(5);
        break;
    }
    return complete ? first : nullptr;
}

u64 PS5_SYSV_ABI sceAgcDcbContextStateOpGetSize(u32 op) {
    return u64{ContextStateOpSizeDw(op)} * sizeof(u32);
}

s32 PS5_SYSV_ABI sceAgcCreatePrimState(ShaderRegister* cx_regs, ShaderRegister* uc_regs,
                                       const Shader* hs, const Shader* gs, u32 prim_type) {
    LOG_DEBUG(Lib_Agc, "hs = {}, gs = {}, prim_type = {}", fmt::ptr(hs), fmt::ptr(gs), prim_type);
    if (cx_regs == nullptr && uc_regs == nullptr) {
        return PROSPERO_OK;
    }
    const auto is = [](const Shader* shader, ShaderType type) {
        return shader->type == static_cast<u8>(type) && shader->specials != nullptr;
    };
    if (gs == nullptr || !is(gs, ShaderType::Gs) || (hs != nullptr && !is(hs, ShaderType::Hs))) {
        LOG_ERROR(Lib_Agc, "Not a geometry and hull shader: gs = {}, hs = {}", fmt::ptr(gs),
                  fmt::ptr(hs));
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    const auto& g = *gs->specials;
    const auto* h = hs != nullptr ? hs->specials : nullptr;
    const bool cx_ok =
        g.vgt_shader_stages_en.offset == Pm4::VGT_SHADER_STAGES_EN &&
        g.vgt_gs_out_prim_type.offset == Pm4::VGT_GS_OUT_PRIM_TYPE &&
        (h == nullptr || (h->vgt_shader_stages_en.offset == Pm4::VGT_SHADER_STAGES_EN &&
                          h->vgt_gs_out_prim_type.offset == Pm4::VGT_GS_OUT_PRIM_TYPE));
    const bool uc_ok = g.ge_cntl.offset == Pm4::GE_CNTL &&
                       g.ge_user_vgpr_en.offset == Pm4::GE_USER_VGPR_EN &&
                       (h == nullptr || h->ge_user_vgpr_en.offset == Pm4::GE_USER_VGPR_EN);
    if ((cx_regs != nullptr && !cx_ok) || (uc_regs != nullptr && !uc_ok)) {
        LOG_ERROR(Lib_Agc, "The shaders' special registers aren't the ones expected");
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }

    if (cx_regs != nullptr) {
        cx_regs[0] = g.vgt_shader_stages_en;
        if ((cx_regs[0].value & 0x20) != 0) {
            cx_regs[1] = g.vgt_gs_out_prim_type;
        } else {
            cx_regs[1] = {Pm4::VGT_GS_OUT_PRIM_TYPE, GsOutPrimType(prim_type)};
        }
        if (h != nullptr) {
            cx_regs[0].value |= h->vgt_shader_stages_en.value;
            if ((cx_regs[0].value & 0x20) == 0) {
                cx_regs[1] = h->vgt_gs_out_prim_type;
            }
        }
    }
    if (uc_regs != nullptr) {
        uc_regs[0] = g.ge_cntl;
        uc_regs[1] = h != nullptr ? h->ge_user_vgpr_en : g.ge_user_vgpr_en;
        uc_regs[2] = {Pm4::VGT_PRIMITIVE_TYPE, prim_type};
    }
    return PROSPERO_OK;
}

static s32 CreateInterpolantMapping(ShaderRegister* regs, const Shader* gs, const Shader* ps,
                                    bool has_high_halves) {
    LOG_DEBUG(Lib_Agc, "gs = {}, ps = {}", fmt::ptr(gs), fmt::ptr(ps));
    if (regs == nullptr) {
        LOG_ERROR(Lib_Agc, "No registers to fill");
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    if (ps == nullptr || ps->num_input_semantics == 0) {
        SetIdentityInterpolantRegisters(regs, 0);
        return PROSPERO_OK;
    }
    if (ps->input_semantics == nullptr || ps->num_input_semantics > 32 || gs == nullptr ||
        (gs->num_output_semantics != 0 && gs->output_semantics == nullptr)) {
        LOG_ERROR(Lib_Agc, "Shaders without their semantics: gs = {}, ps = {}", fmt::ptr(gs),
                  fmt::ptr(ps));
        return PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM;
    }
    for (u32 i = 0; i < ps->num_input_semantics; i++) {
        const u32 ps_word = ps->input_semantics[i].word;
        const auto* gs_semantic = FindOutputSemantic(gs, ps->input_semantics[i].Semantic());
        u32 value = (ps_word & 0x00300000) != 0 ? InterpolantF16Value(ps_word, gs_semantic)
                                                : InterpolantNonF16Value(ps_word, gs_semantic);
        value = gs_semantic == nullptr ? InterpolantUnmappedValue(value, ps_word)
                                       : InterpolantMappingValue(value, ps_word, gs_semantic->word);
        if (has_high_halves && (ps_word & 0x00300000) == 0x00200000) {
            value = InterpolantHighHalfValue(value, ps_word, gs_semantic);
        }
        SetInterpolantRegister(regs, i, value);
    }
    SetIdentityInterpolantRegisters(regs, ps->num_input_semantics);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcCreateInterpolantMapping(ShaderRegister* regs, const Shader* gs,
                                                const Shader* ps) {
    return CreateInterpolantMapping(regs, gs, ps, false);
}

s32 PS5_SYSV_ABI sceAgcCreateInterpolantMapping2(ShaderRegister* regs, const Shader* gs,
                                                 const Shader* ps) {
    return CreateInterpolantMapping(regs, gs, ps, true);
}

u32* PS5_SYSV_ABI sceAgcDcbSetFlip(CommandBuffer* buf, u32 video_out_handle,
                                   s32 display_buffer_index, u32 flip_mode, s64 flip_arg) {
    LOG_TRACE(Lib_Agc,
              "video_out_handle = {}, display_buffer_index = {}, flip_mode = {}, "
              "flip_arg = {}",
              video_out_handle, display_buffer_index, flip_mode, flip_arg);
    s32 bus = 0;
    u64* labels = VideoOut::GetBufferLabels(static_cast<s32>(video_out_handle), &bus);
    if (buf == nullptr || labels == nullptr || display_buffer_index < -2 ||
        display_buffer_index > 15) {
        LOG_ERROR(Lib_Agc, "Can't flip: buf = {}, video_out_handle = {}, index = {}", fmt::ptr(buf),
                  video_out_handle, display_buffer_index);
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, Pm4::FLIP_PACKET_DW);
    if (cmd == nullptr) {
        return nullptr;
    }
    using namespace Pm4;
    const bool shown = display_buffer_index >= 0;
    const u64 label = shown ? reinterpret_cast<u64>(labels + display_buffer_index) : 0;
    // The tag holds the flip mode and buffer index; bit 16 and bits 0 to 2 are always set.
    cmd[0] = Pm4Header(4, IT_SET_UCONFIG_REG, 1);
    cmd[1] = SQ_THREAD_TRACE_USERDATA_2;
    cmd[2] = USERDATA_TAG_FLIP | 0x10000u | ((flip_mode & 0xFu) << 8) |
             ((static_cast<u32>(display_buffer_index) & 0x1Fu) << 3) | 0x7u;
    cmd[3] = static_cast<u32>(bus);
    // WRITE_DATA puts both flip argument dwords in SQ_THREAD_TRACE_USERDATA_3, without
    // incrementing the address.
    cmd[4] = Pm4Header(6, IT_WRITE_DATA, 1);
    cmd[5] = 0x06010000u;
    cmd[6] = 0xC343u;
    cmd[7] = 0;
    cmd[8] = static_cast<u32>(static_cast<u64>(flip_arg));
    cmd[9] = static_cast<u32>(static_cast<u64>(flip_arg) >> 32);
    // An end-of-pipe CB/DB and GL2 writeback writes 1 to a shown buffer's label, then interrupts
    // with the port as context id.
    cmd[10] = Pm4Header(8, IT_RELEASE_MEM, 0);
    cmd[11] = 0x06200504u;
    cmd[12] = shown ? 0x42010000u : 0x02010000u;
    cmd[13] = static_cast<u32>(label) & ~0x3u;
    cmd[14] = static_cast<u32>(label >> 32);
    cmd[15] = shown ? 1u : 0u;
    cmd[16] = 0;
    cmd[17] = video_out_handle & 0x0FFFFFFFu;
    cmd[18] = Pm4Header(FLIP_PACKET_DW - 18u, IT_NOP, 0);
    return cmd;
}

s32 PS5_SYSV_ABI sceAgcSuspendPoint() {
    LOG_TRACE(Lib_Agc, "called");
    return PROSPERO_OK;
}

u32* PS5_SYSV_ABI sceAgcDcbSetIndexSize(CommandBuffer* buf, u8 index_size, u8 cache_policy) {
    LOG_TRACE(Lib_Agc, "index_size = {:#x}, cache_policy = {:#x}", index_size, cache_policy);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 3);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(3, Pm4::IT_SET_UCONFIG_REG_INDEX, 0);
    cmd[1] = 0x20000000u | Pm4::VGT_INDEX_TYPE;
    cmd[2] = 0x400u | (index_size & 0x3u) | ((cache_policy & 0x3u) << 6);
    return cmd;
}

// SDK 6.00's, with one more bit of VGT_INDEX_TYPE.
u32* PS5_SYSV_ABI sceAgcDcbSetIndexSize_0600(CommandBuffer* buf, u32 index_size, u32 cache_policy,
                                             u32 flag) {
    LOG_TRACE(Lib_Agc, "index_size = {:#x}, cache_policy = {:#x}, flag = {:#x}", index_size,
              cache_policy, flag);
    if (buf == nullptr) {
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 3);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(3, Pm4::IT_SET_UCONFIG_REG_INDEX, 0);
    cmd[1] = 0x20000000u | Pm4::VGT_INDEX_TYPE;
    cmd[2] = 0x400u | (index_size & 0x3u) | ((cache_policy & 0x3u) << 6) | ((flag & 0x1u) << 14);
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbSetIndexBuffer(CommandBuffer* buf, u64 index_addr) {
    LOG_TRACE(Lib_Agc, "index_addr = {:#x}", index_addr);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    ASSERT_MSG((index_addr & 1) == 0, "Index buffer at an odd address: {:#x}", index_addr);
    u32* cmd = AllocateDW(buf, 3);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(3, Pm4::IT_INDEX_BASE, 0);
    cmd[1] = static_cast<u32>(index_addr);
    cmd[2] = static_cast<u32>(index_addr >> 32);
    return cmd;
}

namespace {

// A draw's initiator, from its modifier: bit 5 (use opaque) from bit 8, unless bit 32 is set.
u32 DrawIndexInitiator(u64 modifier) {
    if ((modifier & (1ull << 32)) != 0) {
        return 0;
    }
    return (static_cast<u32>(modifier) >> 3) & 0x20u;
}

} // namespace

u32* PS5_SYSV_ABI sceAgcDcbDrawIndex(CommandBuffer* buf, u32 index_count, u64 index_addr,
                                     u64 modifier) {
    LOG_TRACE(Lib_Agc, "index_count = {}, index_addr = {:#x}, modifier = {:#x}", index_count,
              index_addr, modifier);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    ASSERT_MSG((index_addr & 1) == 0, "Index buffer at an odd address: {:#x}", index_addr);
    u32* cmd = AllocateDW(buf, 6);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(6, Pm4::IT_DRAW_INDEX_2, 0);
    // The maximum size, which is at least 1.
    cmd[1] = index_count == 0 ? 1u : index_count;
    cmd[2] = static_cast<u32>(index_addr);
    cmd[3] = static_cast<u32>(index_addr >> 32);
    cmd[4] = index_count;
    cmd[5] = DrawIndexInitiator(modifier);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbDrawIndexGetSize() {
    return u64{6} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbDrawIndexOffset(CommandBuffer* buf, u32 index_offset, u32 index_count,
                                           u64 modifier) {
    LOG_TRACE(Lib_Agc, "index_offset = {}, index_count = {}, modifier = {:#x}", index_offset,
              index_count, modifier);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 5);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(5, Pm4::IT_DRAW_INDEX_OFFSET_2, 0);
    // The maximum size, which is at least 1.
    cmd[1] = index_count == 0 ? 1u : index_count;
    cmd[2] = index_offset;
    cmd[3] = index_count;
    cmd[4] = DrawIndexInitiator(modifier);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbDrawIndexOffsetGetSize() {
    return u64{5} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbSetIndexCount(CommandBuffer* buf, u32 index_count) {
    LOG_TRACE(Lib_Agc, "index_count = {}", index_count);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 2);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(2, Pm4::IT_INDEX_BUFFER_SIZE, 0);
    cmd[1] = index_count;
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbSetIndexCountGetSize() {
    return u64{2} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbSetNumInstances(CommandBuffer* buf, u32 num_instances) {
    LOG_TRACE(Lib_Agc, "num_instances = {}", num_instances);
    if (buf == nullptr) {
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 2);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(2, Pm4::IT_NUM_INSTANCES, 0);
    cmd[1] = num_instances;
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbSetNumInstancesGetSize() {
    return u64{2} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbDrawIndexAuto(CommandBuffer* buf, u32 index_count, u64 modifier) {
    LOG_TRACE(Lib_Agc, "index_count = {}, modifier = {:#x}", index_count, modifier);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 3);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(3, Pm4::IT_DRAW_INDEX_AUTO, 0);
    cmd[1] = index_count;
    // Auto index: the indices are generated.
    cmd[2] = DrawIndexInitiator(modifier) | 0x2u;
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbDrawIndexAutoGetSize() {
    return u64{3} * 4;
}

namespace {

// The events with an address: ZPASS_DONE and PIXEL_PIPE_STAT_DUMP.
bool IsAddressedEvent(u8 event_type) {
    return (event_type & 0xFEu) == 0x38u;
}

} // namespace

u32* PS5_SYSV_ABI sceAgcDcbEventWrite(CommandBuffer* buf, u8 event_type,
                                      const volatile void* address) {
    LOG_TRACE(Lib_Agc, "event_type = {:#x}, address = {}", event_type,
              fmt::ptr(const_cast<const void*>(address)));
    ASSERT_MSG(buf != nullptr, "No command buffer");
    ASSERT_MSG(event_type <= 0x3F, "Not an event type: {:#x}", event_type);
    const bool addressed = IsAddressedEvent(event_type);
    u32* cmd = AllocateDW(buf, addressed ? 4 : 2);
    ASSERT_MSG(cmd != nullptr, "The command buffer is full");
    cmd[0] = Pm4Header(addressed ? 4 : 2, Pm4::IT_EVENT_WRITE, 0);
    if (event_type == 7 || event_type == 15 || event_type == 16) {
        // The cache flushes: event index 4.
        cmd[1] = 0x400u | event_type;
    } else if (addressed) {
        const auto addr = reinterpret_cast<u64>(address);
        cmd[1] = 0x100u | event_type;
        cmd[2] = static_cast<u32>(addr) & 0xFFFFFFF8u;
        cmd[3] = static_cast<u32>(addr >> 32);
    } else {
        cmd[1] = event_type & 0x3Fu;
    }
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbEventWriteGetSize(u8 event_type) {
    return IsAddressedEvent(event_type) ? 4 * 4 : 2 * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbAcquireMem(CommandBuffer* buf, u8 engine, u32 cb_db_op, u32 gcr_cntl,
                                      const volatile void* base, u64 size_bytes, u32 poll_cycles) {
    LOG_TRACE(Lib_Agc,
              "engine = {}, cb_db_op = {:#x}, gcr_cntl = {:#x}, base = {}, size = {:#x}, "
              "poll_cycles = {}",
              engine, cb_db_op, gcr_cntl, fmt::ptr(const_cast<const void*>(base)), size_bytes,
              poll_cycles);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 8);
    if (cmd == nullptr) {
        LOG_ERROR(Lib_Agc, "Can't allocate an acquire mem packet");
        return nullptr;
    }
    constexpr u64 AddressMask = 0xFFFF'FFFF'FFFFull;
    const auto vaddr = reinterpret_cast<u64>(base);
    // The byte range in 256-byte units, within the 48-bit address space.
    const u64 size = std::min((((vaddr & 0xFFu) + size_bytes) & AddressMask) + 0xFFu,
                              (AddressMask & ~u64{0xFF}) - vaddr) >>
                     8;
    cmd[0] = Pm4Header(8, Pm4::IT_ACQUIRE_MEM, 0);
    cmd[1] = (static_cast<u32>(engine) << 31) | (cb_db_op & 0x06007FC0u);
    cmd[2] = static_cast<u32>(size);
    cmd[3] = static_cast<u32>((size >> 32) & 0xFFu);
    cmd[4] = static_cast<u32>(vaddr >> 8);
    cmd[5] = static_cast<u32>(vaddr >> 40);
    cmd[6] = std::min(poll_cycles >> 4, 0xFFFFu);
    cmd[7] = gcr_cntl & 0x7FFFFu;
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbAcquireMemGetSize() {
    return u64{8} * 4;
}

namespace {

// The driver's own data: a tag written to USERDATA_2. R is 1 in a DCB.
void WriteInternalDataPacket(u32* cmd, u32 tag, u32 r = 1) {
    cmd[0] = Pm4Header(Pm4::INTERNAL_DATA_PACKET_DW, Pm4::IT_SET_UCONFIG_REG, r);
    cmd[1] = Pm4::SQ_THREAD_TRACE_USERDATA_2;
    cmd[2] = tag;
}

u32 PacketOpcode(const u32* cmd) {
    return (cmd[0] >> 8) & 0xFFu;
}

u32 PollCyclesToPacket(u32 poll_cycles) {
    return std::min(poll_cycles >> 4, 0xFFFFu);
}

u32 WaitRegMem32Control(u8 compare_function, u8 op, u8 cache_policy) {
    return 0x10u | (compare_function & 0x7u) | ((op & 0x3u) << 8) | ((op & 0xCu) << 4) |
           ((cache_policy & 0x3u) << 25);
}

u32 WaitRegMem64Control(u8 compare_function, u8 op, u8 cache_policy) {
    return 0x10u | (compare_function & 0x7u) | ((op & 0x1u) << 8) | ((op & 0x6u) << 5) |
           ((cache_policy & 0x3u) << 25);
}

// The wait in a block AgcDcbWaitRegMem wrote, or null if the block isn't one.
u32* WaitPacket(u32* cmd) {
    if (cmd == nullptr || Pm4PacketSizeDw(cmd[0]) != Pm4::WAIT_BEGIN_DW ||
        PacketOpcode(cmd) != Pm4::IT_SET_UCONFIG_REG || cmd[1] != Pm4::SQ_THREAD_TRACE_USERDATA_2) {
        return nullptr;
    }
    u32* wait = cmd + Pm4::WAIT_BEGIN_DW;
    const u32 tag = cmd[2] & 0xFFFF0000u;
    const u32 op = PacketOpcode(wait);
    const u32 length = Pm4PacketSizeDw(wait[0]);
    const bool wait32 =
        op == Pm4::IT_WAIT_REG_MEM && length == 7 && tag == Pm4::USERDATA_TAG_WAIT_BEGIN_32;
    const bool wait64 =
        op == Pm4::IT_WAIT_REG_MEM_64 && length == 9 && tag == Pm4::USERDATA_TAG_WAIT_BEGIN_64;
    if (((wait[0] >> 2) & 0x3Fu) != 0 || !(wait32 || wait64)) {
        return nullptr;
    }
    return wait;
}

} // namespace

u32* PS5_SYSV_ABI sceAgcCbNop(CommandBuffer* buf, u32 size_in_dwords) {
    LOG_TRACE(Lib_Agc, "size_in_dwords = {}", size_in_dwords);
    if (buf == nullptr || size_in_dwords == 0) {
        LOG_ERROR(Lib_Agc, "Can't write a NOP: buf = {}, size = {}", fmt::ptr(buf), size_in_dwords);
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, size_in_dwords);
    if (cmd == nullptr) {
        return nullptr;
    }
    // A NOP of one dword has the largest count.
    cmd[0] = Pm4Header(size_in_dwords, Pm4::IT_NOP, 0);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcCbNopGetSize(u32 size_in_dwords) {
    return 4 * size_in_dwords;
}

u32* PS5_SYSV_ABI sceAgcCbReleaseMem(CommandBuffer* buf, u8 action, u16 gcr_cntl, u8 dst,
                                     u8 cache_policy, const volatile u64* address, u8 data_sel,
                                     u64 data, u16 gds_offset, u16 gds_size, u8 interrupt,
                                     u32 interrupt_ctx_id) {
    LOG_TRACE(Lib_Agc,
              "action = {:#x}, gcr_cntl = {:#x}, dst = {}, cache_policy = {}, address = {}, "
              "data_sel = {}, data = {:#x}, gds = {:#x}+{}, interrupt = {}, ctx = {:#x}",
              action, gcr_cntl, dst, cache_policy, fmt::ptr(const_cast<const u64*>(address)),
              data_sel, data, gds_offset, gds_size, interrupt, interrupt_ctx_id);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    ASSERT_MSG(dst <= 1, "Unknown destination {}", dst);
    ASSERT_MSG(data_sel <= 3 || data_sel == 5, "Unknown data select {}", data_sel);
    ASSERT_MSG(interrupt <= 4, "Unknown interrupt select {}", interrupt);
    u32* cmd = AllocateDW(buf, 8);
    if (cmd == nullptr) {
        LOG_ERROR(Lib_Agc, "Can't allocate a release mem packet");
        return nullptr;
    }
    u32 packet_gcr_cntl = gcr_cntl;
    if ((packet_gcr_cntl & 0x300u) == 0x100u) {
        packet_gcr_cntl |= 0x200u;
    }
    auto address_value = reinterpret_cast<u64>(address);
    u64 packet_data = data;
    if ((interrupt & 0x7u) == 4) {
        // An interrupt with the context id only: no address or data.
        address_value = 0;
        packet_data = 0;
    } else if ((data_sel & 0x7u) == 5) {
        packet_data = gds_offset | (static_cast<u64>(gds_size) << 16);
    }
    const u32 event_index = action >= 0x2F ? 6u : 5u;
    cmd[0] = Pm4Header(8, Pm4::IT_RELEASE_MEM, 0);
    cmd[1] = (action & 0x3Fu) | (event_index << 8) | ((packet_gcr_cntl & 0xFFFu) << 12) |
             ((cache_policy & 0x3u) << 25);
    cmd[2] = ((dst & 0x3u) << 16) | ((interrupt & 0x7u) << 24) | ((data_sel & 0x7u) << 29);
    cmd[3] = static_cast<u32>(address_value) & 0xFFFFFFFCu;
    cmd[4] = static_cast<u32>(address_value >> 32);
    cmd[5] = static_cast<u32>(packet_data);
    cmd[6] = static_cast<u32>(packet_data >> 32);
    cmd[7] = interrupt_ctx_id & 0x07FFFFFFu;
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbDmaData(CommandBuffer* buf, u8 engine, u8 dst, u8 dst_cache_policy,
                                   u64 dst_address_or_offset, u8 src, u8 src_cache_policy,
                                   u64 src_address_or_offset_or_immediate, u32 num_bytes,
                                   u8 wait_for_previous, u8 write_confirm, u8 block_engine) {
    LOG_TRACE(Lib_Agc,
              "engine = {}, dst = {:#x}, dst_address = {:#x}, src = {:#x}, src_address = {:#x}, "
              "num_bytes = {:#x}",
              engine, dst, dst_address_or_offset, src, src_address_or_offset_or_immediate,
              num_bytes);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    // Some sources are the PFP's or the ME's registers.
    u64 src_address = src_address_or_offset_or_immediate;
    switch (src) {
    case 0x14:
        src_address = engine == 1 ? 0x30148u : 0x30174u;
        break;
    case 0x24:
        src_address = engine == 1 ? 0x30150u : 0x3017Cu;
        break;
    case 0x64:
        src_address = engine == 1 ? 0x30158u : 0x30184u;
        break;
    default:
        break;
    }
    u32* cmd = AllocateDW(buf, 7);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(7, Pm4::IT_DMA_DATA, 0);
    cmd[1] = (engine & 0x1u) | ((src_cache_policy & 0x3u) << 13) | ((dst & 0x3u) << 20) |
             ((dst_cache_policy & 0x3u) << 25) | ((src & 0x3u) << 29) |
             ((block_engine & 0x1u) << 31);
    cmd[2] = static_cast<u32>(src_address);
    cmd[3] = static_cast<u32>(src_address >> 32);
    cmd[4] = static_cast<u32>(dst_address_or_offset);
    cmd[5] = static_cast<u32>(dst_address_or_offset >> 32);
    cmd[6] = (num_bytes & 0x03FFFFFFu) | ((src & 0x4u) << 24) | ((dst & 0x4u) << 25) |
             ((src & 0x8u) << 25) | ((dst & 0x8u) << 26) | ((wait_for_previous & 0x1u) << 30) |
             ((write_confirm & 0x1u) << 31);
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbCopyData(CommandBuffer* buf, u8 dst, u8 dst_cache_policy,
                                    u64 dst_address, u8 src, u8 src_cache_policy,
                                    u64 src_address_or_immediate, u8 item_size, u8 write_confirm) {
    LOG_DEBUG(Lib_Agc,
              "dst = {:#x}, dst_address = {:#x}, src = {:#x}, src_address = {:#x}, item_size = {}",
              dst, dst_address, src, src_address_or_immediate, item_size);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 6);
    if (cmd == nullptr) {
        return nullptr;
    }
    // The bit 0 of a source is the engine that copies, the ME or the PFP. The others, and a
    // destination's, are the packet's selector.
    cmd[0] = Pm4Header(6, Pm4::IT_COPY_DATA, 0);
    cmd[1] = ((src >> 1) & 0xFu) | (((dst >> 1) & 0xFu) << 8) | ((src_cache_policy & 0x3u) << 13) |
             ((item_size & 0x1u) << 16) | ((write_confirm & 0x1u) << 20) |
             ((dst_cache_policy & 0x3u) << 25) | ((src & 0x1u) << 30);
    cmd[2] = static_cast<u32>(src_address_or_immediate);
    cmd[3] = static_cast<u32>(src_address_or_immediate >> 32);
    cmd[4] = static_cast<u32>(dst_address);
    cmd[5] = static_cast<u32>(dst_address >> 32);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbCopyDataGetSize() {
    return 6 * sizeof(u32);
}

u32* PS5_SYSV_ABI sceAgcDcbWriteData(CommandBuffer* buf, u8 dst, u8 cache_policy,
                                     u64 address_or_offset, const void* data, u32 num_dwords,
                                     u8 increment, u8 write_confirm) {
    LOG_TRACE(Lib_Agc,
              "dst = {}, cache_policy = {}, address = {:#x}, data = {}, num_dwords = {}, "
              "increment = {}, write_confirm = {}",
              dst, cache_policy, address_or_offset, fmt::ptr(data), num_dwords, increment,
              write_confirm);
    // The packet's count is 14 bits.
    constexpr u32 MaxDwords = 0x3FFF - 2;
    if (buf == nullptr || data == nullptr || num_dwords == 0 || num_dwords > MaxDwords) {
        LOG_ERROR(Lib_Agc, "Can't write data: buf = {}, data = {}, num_dwords = {}", fmt::ptr(buf),
                  fmt::ptr(data), num_dwords);
        return nullptr;
    }
    // Arkanoid - Eternal Battle writes its labels with 4 and clears occlusion results with 5.
    if (dst != 4 && dst != 5) {
        LOG_ERROR(Lib_Agc, "Unknown destination {} for {} dwords at {:#x}", dst, num_dwords,
                  address_or_offset);
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, num_dwords + 4);
    if (cmd == nullptr) {
        return nullptr;
    }
    constexpr u32 DstMemory = 5;
    cmd[0] = Pm4Header(num_dwords + 4, Pm4::IT_WRITE_DATA, 0);
    // An increment of 0 is the packet's own: each dword goes after the last.
    cmd[1] = (DstMemory << 8) | ((increment & 0x1u) << 16) | ((write_confirm & 0x1u) << 20) |
             ((cache_policy & 0x3u) << 25);
    cmd[2] = static_cast<u32>(address_or_offset) & ~0x3u;
    cmd[3] = static_cast<u32>(address_or_offset >> 32);
    std::memcpy(cmd + 4, data, static_cast<size_t>(num_dwords) * sizeof(u32));
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbWaitRegMem(CommandBuffer* buf, u8 size, u8 compare_function, u8 op,
                                      u8 cache_policy, const volatile void* address, u64 reference,
                                      u64 mask, u32 poll_cycles) {
    LOG_TRACE(Lib_Agc,
              "size = {}, compare_function = {}, op = {}, cache_policy = {}, address = {}, "
              "reference = {:#x}, mask = {:#x}, poll_cycles = {}",
              size, compare_function, op, cache_policy, fmt::ptr(const_cast<const void*>(address)),
              reference, mask, poll_cycles);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    if (size > 1) {
        LOG_ERROR(Lib_Agc, "A wait of size {}: 0 is 32 bits, 1 is 64", size);
        return nullptr;
    }
    if (cache_policy > 3) {
        LOG_WARNING(Lib_Agc, "Unknown cache policy {}", cache_policy);
    }
    const auto address_value = reinterpret_cast<u64>(address);
    const bool wait32 = size == 0;
    const u32 wait_dw = wait32 ? 7 : 9;
    u32* cmd = AllocateDW(buf, Pm4::WAIT_BEGIN_DW + wait_dw + Pm4::INTERNAL_DATA_PACKET_DW);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(Pm4::WAIT_BEGIN_DW, Pm4::IT_SET_UCONFIG_REG, 1);
    cmd[1] = Pm4::SQ_THREAD_TRACE_USERDATA_2;
    cmd[2] = (wait32 ? Pm4::USERDATA_TAG_WAIT_BEGIN_32 : Pm4::USERDATA_TAG_WAIT_BEGIN_64) |
             static_cast<u32>((address_value >> 32) & 0xFFFFu);
    cmd[3] = static_cast<u32>(address_value);
    u32* wait = cmd + Pm4::WAIT_BEGIN_DW;
    WriteInternalDataPacket(wait + wait_dw, Pm4::USERDATA_TAG_WAIT_END);
    const u32 poll = PollCyclesToPacket(poll_cycles);
    if (wait32) {
        wait[0] = Pm4Header(7, Pm4::IT_WAIT_REG_MEM, 0);
        wait[1] = WaitRegMem32Control(compare_function, op, cache_policy);
        wait[2] = static_cast<u32>(address_value) & ~0x3u;
        wait[3] = static_cast<u32>(address_value >> 32) & 0x3FFFFu;
        wait[4] = static_cast<u32>(reference);
        wait[5] = static_cast<u32>(mask);
        wait[6] = poll;
        return cmd;
    }
    wait[0] = Pm4Header(9, Pm4::IT_WAIT_REG_MEM_64, 0);
    wait[1] = WaitRegMem64Control(compare_function, op, cache_policy);
    wait[2] = static_cast<u32>(address_value) & ~0x7u;
    wait[3] = static_cast<u32>(address_value >> 32) & 0x3FFFFu;
    wait[4] = static_cast<u32>(reference);
    wait[5] = static_cast<u32>(reference >> 32);
    wait[6] = static_cast<u32>(mask);
    wait[7] = static_cast<u32>(mask >> 32);
    wait[8] = poll;
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbWaitOnAddressGetSize(u8 size) {
    // What AgcDcbWaitRegMem writes: 0 is 32 bits, 1 is 64.
    if (size > 1) {
        LOG_ERROR(Lib_Agc, "A wait of size {}: 0 is 32 bits, 1 is 64", size);
        return 0;
    }
    const u32 wait_dw = size == 0 ? 7 : 9;
    return u64{Pm4::WAIT_BEGIN_DW + wait_dw + Pm4::INTERNAL_DATA_PACKET_DW} * 4;
}

u64 PS5_SYSV_ABI sceAgcAcbWaitOnAddressGetSize(u8 size) {
    return sceAgcDcbWaitOnAddressGetSize(size);
}

u32* PS5_SYSV_ABI sceAgcDcbPushMarker(CommandBuffer* buf, const char* str, u32 /*color*/) {
    LOG_TRACE(Lib_Agc, "str = {}", str ? str : "(null)");
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    if (str == nullptr) {
        str = "";
    }
    // The string and its terminator, in whole dwords.
    const auto length = std::strlen(str) + 1;
    const auto size = static_cast<u32>(1 + (length + 3) / 4);
    u32* cmd = AllocateDW(buf, size);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(size, Pm4::IT_NOP, Pm4::R_PUSH_MARKER);
    std::memset(cmd + 1, 0, (size - 1) * sizeof(u32));
    std::memcpy(cmd + 1, str, length);
    return cmd;
}

// A marker on its own is written as a pushed one.
u32* PS5_SYSV_ABI sceAgcDcbSetMarker(CommandBuffer* buf, const char* str, u32 color) {
    return sceAgcDcbPushMarker(buf, str, color);
}

namespace {

void WriteBranchTarget(u32* words, const volatile u32* buffer, u8 cache_policy, u32 size_dw) {
    const auto address = reinterpret_cast<u64>(buffer);
    words[0] = static_cast<u32>(address) & ~0x3u;
    words[1] = static_cast<u32>(address >> 32);
    words[2] = (size_dw & 0xFFFFFu) | ((cache_policy & 0x3u) << 28);
}

} // namespace

u32* PS5_SYSV_ABI sceAgcCbBranch(CommandBuffer* buf, u8 mode, u8 compare_function,
                                 const volatile u64* compare_addr, u64 mask, u64 reference,
                                 u8 then_cache_policy, const volatile u32* then_buffer, u32 then_dw,
                                 u8 else_cache_policy, const volatile u32* else_buffer,
                                 u32 else_dw) {
    const auto compare = reinterpret_cast<u64>(compare_addr);
    LOG_TRACE(Lib_Agc,
              "mode = {}, compare_function = {}, compare_addr = {:#x}, mask = {:#x}, "
              "reference = {:#x}, then = {:#x} of {}, else = {:#x} of {}",
              mode, compare_function, compare, mask, reference, reinterpret_cast<u64>(then_buffer),
              then_dw, reinterpret_cast<u64>(else_buffer), else_dw);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, Pm4::BRANCH_PACKET_DW);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(Pm4::BRANCH_PACKET_DW, Pm4::IT_INDIRECT_BUFFER, 0);
    cmd[1] = (mode & 0x3u) | ((compare_function & 0x7u) << 8);
    cmd[2] = static_cast<u32>(compare) & ~0x7u;
    cmd[3] = static_cast<u32>(compare >> 32);
    cmd[4] = static_cast<u32>(mask);
    cmd[5] = static_cast<u32>(mask >> 32);
    cmd[6] = static_cast<u32>(reference);
    cmd[7] = static_cast<u32>(reference >> 32);
    WriteBranchTarget(cmd + 8, then_buffer, then_cache_policy, then_dw);
    WriteBranchTarget(cmd + 11, else_buffer, else_cache_policy, else_dw);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcCbBranchGetSize() {
    return u64{Pm4::BRANCH_PACKET_DW} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbJump(CommandBuffer* buf, u8 mode, u8 cache_policy,
                                const volatile u32* target, u32 size_dw) {
    LOG_TRACE(Lib_Agc, "mode = {}, target = {:#x} of {}", mode, reinterpret_cast<u64>(target),
              size_dw);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, Pm4::JUMP_PACKET_DW);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(Pm4::JUMP_PACKET_DW, Pm4::IT_INDIRECT_BUFFER, 0);
    WriteBranchTarget(cmd + 1, target, cache_policy, size_dw);
    cmd[3] |= 0x0F200000u | ((mode & 0x1u) << 20);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbJumpGetSize() {
    return u64{Pm4::JUMP_PACKET_DW} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbSetPredication(CommandBuffer* buf, u8 condition, u8 operation,
                                          u8 wait_operation, const volatile void* address,
                                          u32 count) {
    LOG_TRACE(Lib_Agc, "condition = {}, operation = {}, wait = {}, address = {:#x}, count = {}",
              condition, operation, wait_operation, reinterpret_cast<u64>(address), count);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 4);
    if (cmd == nullptr) {
        return nullptr;
    }
    const auto addr = reinterpret_cast<u64>(address);
    cmd[0] = Pm4Header(4, Pm4::IT_SET_PREDICATION, 0);
    cmd[1] =
        ((condition & 0x1u) << 8) | ((wait_operation & 0x1u) << 12) | ((operation & 0x7u) << 16);
    cmd[2] = static_cast<u32>(addr) & ~0xFu;
    cmd[3] = static_cast<u32>(addr >> 32);
    return cmd;
}

s32 PS5_SYSV_ABI sceAgcSetPacketPredication(u32* packet, u8 is_predicated) {
    LOG_TRACE(Lib_Agc, "packet = {}, is_predicated = {}", fmt::ptr(packet), is_predicated);
    if (packet == nullptr) {
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    *packet = (*packet & ~1u) | (is_predicated == 1 ? 1u : 0u);
    return PROSPERO_OK;
}

u32* PS5_SYSV_ABI sceAgcDcbStallCommandBufferParser(CommandBuffer* buf) {
    LOG_TRACE(Lib_Agc, "called");
    ASSERT_MSG(buf != nullptr, "No command buffer");
    u32* cmd = AllocateDW(buf, 2);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(2, Pm4::IT_PFP_SYNC_ME, 0);
    cmd[1] = 0;
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbPopMarker(CommandBuffer* buf) {
    LOG_TRACE(Lib_Agc, "called");
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 2);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(2, Pm4::IT_NOP, Pm4::R_POP_MARKER);
    cmd[1] = 0;
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbWaitUntilSafeForRendering(CommandBuffer* buf, u32 video_out_handle,
                                                     s32 display_buffer_index) {
    LOG_TRACE(Lib_Agc, "video_out_handle = {}, display_buffer_index = {}", video_out_handle,
              display_buffer_index);
    ASSERT_MSG(buf != nullptr, "No command buffer");
    s32 bus = 0;
    u64* labels = VideoOut::GetBufferLabels(static_cast<s32>(video_out_handle), &bus);
    const bool shown = display_buffer_index >= 0;
    if ((shown && labels == nullptr) || display_buffer_index < -2 || display_buffer_index > 15) {
        LOG_ERROR(Lib_Agc, "Can't wait for handle {}, index {}", video_out_handle,
                  display_buffer_index);
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, Pm4::WAIT_FLIP_DONE_PACKET_DW);
    if (cmd == nullptr) {
        return nullptr;
    }
    const u32 index = static_cast<u32>(display_buffer_index) & 0x1Fu;
    WriteInternalDataPacket(cmd, Pm4::USERDATA_TAG_WAIT_FLIP_DONE | index);
    if (shown) {
        // The PFP waits until the buffer's label is 0.
        const auto label = reinterpret_cast<u64>(labels + display_buffer_index);
        cmd[3] = Pm4Header(9, Pm4::IT_WAIT_REG_MEM_64, 0);
        cmd[4] = WaitRegMem64Control(3, 1, 3);
        cmd[5] = static_cast<u32>(label) & ~0x7u;
        cmd[6] = static_cast<u32>(label >> 32) & 0x3FFFFu;
        cmd[7] = 0;
        cmd[8] = 0;
        cmd[9] = 0xFFFFFFFFu;
        cmd[10] = 0xFFFFFFFFu;
        cmd[11] = 0x40u;
    } else {
        cmd[3] = Pm4Header(9, Pm4::IT_NOP, 0);
    }
    WriteInternalDataPacket(cmd + 12, Pm4::USERDATA_TAG_WAIT_FLIP_DONE | 0x20u | index);
    cmd[15] = Pm4Header(Pm4::WAIT_FLIP_DONE_PACKET_DW - 15, Pm4::IT_NOP, 0);
    return cmd;
}

s32 PS5_SYSV_ABI sceAgcDmaDataPatchSetDstAddressOrOffset(u32* cmd, u64 dst_address_or_offset) {
    LOG_TRACE(Lib_Agc, "cmd = {}, dst = {:#x}", fmt::ptr(cmd), dst_address_or_offset);
    if (cmd == nullptr || PacketOpcode(cmd) != Pm4::IT_DMA_DATA) {
        LOG_ERROR(Lib_Agc, "Not a DMA packet: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    cmd[4] = static_cast<u32>(dst_address_or_offset);
    cmd[5] = static_cast<u32>(dst_address_or_offset >> 32);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate(
    u32* cmd, u64 src_address_or_offset_or_immediate) {
    LOG_TRACE(Lib_Agc, "cmd = {}, src = {:#x}", fmt::ptr(cmd), src_address_or_offset_or_immediate);
    if (cmd == nullptr || PacketOpcode(cmd) != Pm4::IT_DMA_DATA) {
        LOG_ERROR(Lib_Agc, "Not a DMA packet: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    cmd[2] = static_cast<u32>(src_address_or_offset_or_immediate);
    cmd[3] = static_cast<u32>(src_address_or_offset_or_immediate >> 32);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcWriteDataPatchSetAddressOrOffset(u32* cmd, u64 address_or_offset) {
    LOG_TRACE(Lib_Agc, "cmd = {}, address = {:#x}", fmt::ptr(cmd), address_or_offset);
    if (cmd == nullptr || PacketOpcode(cmd) != Pm4::IT_WRITE_DATA) {
        LOG_ERROR(Lib_Agc, "Not a data write: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    cmd[2] = static_cast<u32>(address_or_offset) & ~0x3u;
    cmd[3] = static_cast<u32>(address_or_offset >> 32);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcBranchPatchSetThenTarget(u32* cmd, u8 cache_policy,
                                                const volatile u32* target, u32 size_dw) {
    LOG_TRACE(Lib_Agc, "cmd = {}, target = {:#x} of {}", fmt::ptr(cmd),
              reinterpret_cast<u64>(target), size_dw);
    if (cmd == nullptr || PacketOpcode(cmd) != Pm4::IT_INDIRECT_BUFFER) {
        LOG_ERROR(Lib_Agc, "Not a branch: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    WriteBranchTarget(cmd + 8, target, cache_policy, size_dw);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcJumpPatchSetTarget(u32* cmd, u8 cache_policy, const volatile u32* target,
                                          u32 size_dw) {
    LOG_TRACE(Lib_Agc, "cmd = {}, target = {:#x} of {}", fmt::ptr(cmd),
              reinterpret_cast<u64>(target), size_dw);
    if (cmd == nullptr || cmd[0] >> 30 != 3 || PacketOpcode(cmd) != Pm4::IT_INDIRECT_BUFFER ||
        Pm4PacketSizeDw(cmd[0]) != Pm4::JUMP_PACKET_DW) {
        LOG_ERROR(Lib_Agc, "Not a jump: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    const u32 kept = cmd[3] & 0x0FF00000u; // the mode's bit among them
    WriteBranchTarget(cmd + 1, target, cache_policy, size_dw);
    cmd[3] |= kept;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcWaitRegMemPatchAddress(u32* cmd, const volatile void* address) {
    LOG_TRACE(Lib_Agc, "cmd = {}, address = {}", fmt::ptr(cmd),
              fmt::ptr(const_cast<const void*>(address)));
    u32* wait = WaitPacket(cmd);
    if (wait == nullptr) {
        LOG_ERROR(Lib_Agc, "Not a wait: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    const auto vaddr = reinterpret_cast<u64>(address);
    const u32 align_mask = PacketOpcode(wait) == Pm4::IT_WAIT_REG_MEM ? 0x3u : 0x7u;
    cmd[2] = (cmd[2] & 0xFFFF0000u) | static_cast<u32>((vaddr >> 32) & 0xFFFFu);
    cmd[3] = static_cast<u32>(vaddr);
    wait[2] = (wait[2] & align_mask) | (static_cast<u32>(vaddr) & ~align_mask);
    wait[3] = (wait[3] & 0xFFFC0000u) | (static_cast<u32>(vaddr >> 32) & 0x3FFFFu);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcQueueEndOfPipeActionPatchAddress(u32* cmd, const volatile u64* address) {
    LOG_TRACE(Lib_Agc, "cmd = {}, address = {}", fmt::ptr(cmd),
              fmt::ptr(const_cast<const u64*>(address)));
    if (cmd == nullptr || PacketOpcode(cmd) != Pm4::IT_RELEASE_MEM) {
        LOG_ERROR(Lib_Agc, "Not an end-of-pipe action: {}", fmt::ptr(cmd));
        return PROSPERO_AGC_ERROR_INVALID_PACKET;
    }
    // An interrupt with the context id only has no address.
    if (((cmd[2] >> 24) & 0x7u) != 4) {
        const auto vaddr = reinterpret_cast<u64>(address);
        cmd[3] = (cmd[3] & 0x3u) | (static_cast<u32>(vaddr) & ~0x3u);
        cmd[4] = static_cast<u32>(vaddr >> 32);
    }
    return PROSPERO_OK;
}

const char* Pm4OpcodeName(u32 opcode) {
    switch (opcode) {
    case 0x10:
        return "NOP";
    case 0x11:
        return "SET_BASE";
    case 0x12:
        return "CLEAR_STATE";
    case 0x13:
        return "INDEX_BUFFER_SIZE";
    case 0x15:
        return "DISPATCH_DIRECT";
    case 0x16:
        return "DISPATCH_INDIRECT";
    case 0x20:
        return "SET_PREDICATION";
    case 0x22:
        return "COND_EXEC";
    case 0x24:
        return "DRAW_INDIRECT";
    case 0x25:
        return "DRAW_INDEX_INDIRECT";
    case 0x26:
        return "INDEX_BASE";
    case 0x27:
        return "DRAW_INDEX_2";
    case 0x28:
        return "CONTEXT_CONTROL";
    case 0x2A:
        return "INDEX_TYPE";
    case 0x2C:
        return "DRAW_INDIRECT_MULTI";
    case 0x2D:
        return "DRAW_INDEX_AUTO";
    case 0x2F:
        return "NUM_INSTANCES";
    case 0x35:
        return "DRAW_INDEX_OFFSET_2";
    case 0x37:
        return "WRITE_DATA";
    case 0x38:
        return "DRAW_INDEX_INDIRECT_MULTI";
    case 0x39:
        return "MEM_SEMAPHORE";
    case 0x3A:
        return "DRAW_INDEX_MULTI_INST";
    case 0x3C:
        return "WAIT_REG_MEM";
    case 0x3F:
        return "INDIRECT_BUFFER";
    case 0x40:
        return "COPY_DATA";
    case 0x41:
        return "CP_DMA";
    case 0x42:
        return "PFP_SYNC_ME";
    case 0x43:
        return "SURFACE_SYNC";
    case 0x46:
        return "EVENT_WRITE";
    case 0x49:
        return "RELEASE_MEM";
    case 0x50:
        return "DMA_DATA";
    case 0x58:
        return "ACQUIRE_MEM";
    case 0x59:
        return "REWIND";
    case 0x63:
        return "SET_SH_REG_INDIRECT";
    case 0x64:
        return "SET_UCONFIG_REG_INDIRECT";
    case 0x68:
        return "SET_CONFIG_REG";
    case 0x69:
        return "SET_CONTEXT_REG";
    case 0x76:
        return "SET_SH_REG";
    case 0x78:
        return "SET_QUEUE_REG";
    case 0x79:
        return "SET_UCONFIG_REG";
    case 0x7A:
        return "SET_UCONFIG_REG_INDEX";
    case 0x8D:
        return "DISPATCH_DRAW";
    case 0x8E:
        return "GET_LOD_STATS";
    case 0x93:
        return "WAIT_REG_MEM_64";
    case 0x9F:
        return "SET_CONTEXT_REG_INDIRECT";
    }
    return "";
}

namespace {

// The SH registers that get an indirect draw's first vertex, first index, first instance and
// number, as its modifier has them, or one that isn't there.
struct IndirectRegisters {
    u32 vertex;
    u32 index;
    u32 instance;
    u32 draw; // which of a packet's draws it is
};

IndirectRegisters DecodeIndirectRegisters(u64 modifier) {
    constexpr u32 None = 0x280;
    const u32 low = static_cast<u32>(modifier);
    // The vertex shader's stage, whose user data they're in.
    const u32 stage = low >> 29;
    const u32 user_data = stage == 3 || stage == 5 ? 0x10C : 0x8C;
    const auto decode = [&](u32 enable, u32 shift) {
        return (low & enable) != 0 ? user_data + ((low >> shift) & 0x1Fu) : None;
    };
    return {decode(0x1, 9), decode(0x2, 14), decode(0x4, 19), decode(0x8, 24)};
}

} // namespace

u32* PS5_SYSV_ABI sceAgcDcbSetBaseIndirectArgs(CommandBuffer* buf, u32 shader_type,
                                               const volatile void* address) {
    const auto base = reinterpret_cast<u64>(address);
    LOG_TRACE(Lib_Agc, "shader_type = {}, address = {:#x}", shader_type, base);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 4);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(4, Pm4::IT_SET_BASE, 0) | ((shader_type & 0x1u) << 1);
    cmd[1] = 1;
    cmd[2] = static_cast<u32>(base) & ~0x7u;
    cmd[3] = static_cast<u32>(base >> 32);
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbDrawIndirect(CommandBuffer* buf, u32 offset, u64 modifier) {
    LOG_TRACE(Lib_Agc, "offset = {:#x}, modifier = {:#x}", offset, modifier);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 5);
    if (cmd == nullptr) {
        return nullptr;
    }
    const auto regs = DecodeIndirectRegisters(modifier);
    cmd[0] = Pm4Header(5, Pm4::IT_DRAW_INDIRECT, 0);
    cmd[1] = offset;
    cmd[2] = regs.vertex;
    cmd[3] = regs.instance;
    // Auto index: the indices are generated.
    cmd[4] = DrawIndexInitiator(modifier) | 0x2u;
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbDrawIndirectGetSize() {
    return u64{5} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbDrawIndexIndirect(CommandBuffer* buf, u32 offset, u64 modifier) {
    LOG_TRACE(Lib_Agc, "offset = {:#x}, modifier = {:#x}", offset, modifier);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 5);
    if (cmd == nullptr) {
        return nullptr;
    }
    const auto regs = DecodeIndirectRegisters(modifier);
    const bool has_index = (modifier & 0x2) != 0;
    cmd[0] = Pm4Header(5, Pm4::IT_DRAW_INDEX_INDIRECT, 0);
    cmd[1] = offset;
    cmd[2] = regs.vertex | (has_index ? regs.index << 16 : 0u);
    cmd[3] = regs.instance | (u32{has_index} << 28);
    cmd[4] = DrawIndexInitiator(modifier);
    return cmd;
}

// Several draws, whose arguments are stride bytes apart. With a count's address the GPU reads how
// many there are, and count is the most.
static u32* WriteDrawIndirectMulti(CommandBuffer* buf, bool is_indexed, u32 offset,
                                   u32 has_count_address, u32 count,
                                   const volatile void* count_address, u32 stride, u64 modifier) {
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 10);
    if (cmd == nullptr) {
        return nullptr;
    }
    const auto regs = DecodeIndirectRegisters(modifier);
    const bool has_index = is_indexed && (modifier & 0x2) != 0;
    const bool has_draw = (modifier & 0x8) != 0;
    const auto address = reinterpret_cast<u64>(count_address);
    cmd[0] = Pm4Header(
        10, is_indexed ? Pm4::IT_DRAW_INDEX_INDIRECT_MULTI : Pm4::IT_DRAW_INDIRECT_MULTI, 0);
    cmd[1] = offset;
    cmd[2] = regs.vertex | (has_index ? regs.index << 16 : 0u);
    cmd[3] = regs.instance;
    cmd[4] = regs.draw | (u32{has_index} << 28) | ((has_count_address & 0x1u) << 30) |
             (u32{has_draw} << 31);
    cmd[5] = count;
    cmd[6] = static_cast<u32>(address) & ~0x3u;
    cmd[7] = static_cast<u32>(address >> 32);
    cmd[8] = stride;
    // Auto index: the indices are generated.
    cmd[9] = DrawIndexInitiator(modifier) | (is_indexed ? 0u : 0x2u);
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcDcbDrawIndirectMulti(CommandBuffer* buf, u32 offset, u32 has_count_address,
                                             u32 count, const volatile void* count_address,
                                             u32 stride, u64 modifier) {
    LOG_TRACE(Lib_Agc, "offset = {:#x}, count = {}, count_address = {:#x} ({}), stride = {:#x}",
              offset, count, reinterpret_cast<u64>(count_address), has_count_address, stride);
    return WriteDrawIndirectMulti(buf, false, offset, has_count_address, count, count_address,
                                  stride, modifier);
}

u32* PS5_SYSV_ABI sceAgcDcbDrawIndexIndirectMulti(CommandBuffer* buf, u32 offset,
                                                  u32 has_count_address, u32 count,
                                                  const volatile void* count_address, u32 stride,
                                                  u64 modifier) {
    LOG_TRACE(Lib_Agc, "offset = {:#x}, count = {}, count_address = {:#x} ({}), stride = {:#x}",
              offset, count, reinterpret_cast<u64>(count_address), has_count_address, stride);
    return WriteDrawIndirectMulti(buf, true, offset, has_count_address, count, count_address,
                                  stride, modifier);
}

u64 PS5_SYSV_ABI sceAgcDcbDrawIndexIndirectMultiGetSize() {
    return u64{10} * 4;
}

u32* PS5_SYSV_ABI sceAgcDcbDispatchIndirect(CommandBuffer* buf, u32 offset, u32 modifier) {
    LOG_TRACE(Lib_Agc, "offset = {:#x}, modifier = {:#x}", offset, modifier);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 3);
    if (cmd == nullptr) {
        return nullptr;
    }
    cmd[0] = Pm4Header(3, Pm4::IT_DISPATCH_INDIRECT, 0);
    cmd[1] = offset;
    cmd[2] = DispatchInitiator(modifier);
    return cmd;
}

u64 PS5_SYSV_ABI sceAgcDcbDispatchIndirectGetSize() {
    return u64{3} * 4;
}

u32* PS5_SYSV_ABI sceAgcAcbDispatchIndirect(CommandBuffer* buf, const volatile void* address,
                                            u32 modifier) {
    const auto args = reinterpret_cast<u64>(address);
    LOG_TRACE(Lib_Agc, "address = {:#x}, modifier = {:#x}", args, modifier);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 4);
    if (cmd == nullptr) {
        return nullptr;
    }
    // A compute queue's has the arguments' address.
    cmd[0] = Pm4Header(4, Pm4::IT_DISPATCH_INDIRECT, 0);
    cmd[1] = static_cast<u32>(args);
    cmd[2] = static_cast<u32>(args >> 32);
    cmd[3] = DispatchInitiator(modifier);
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcAcbAcquireMem(CommandBuffer* buf, u32 gcr_cntl, const volatile void* base,
                                      u64 size_bytes, u32 poll_cycles) {
    return sceAgcDcbAcquireMem(buf, 0, 0, gcr_cntl, base, size_bytes, poll_cycles);
}

u32* PS5_SYSV_ABI sceAgcAcbDmaData(CommandBuffer* buf, u8 dst, u8 dst_cache_policy,
                                   u64 dst_address_or_offset, u8 src, u8 src_cache_policy,
                                   u64 src_address_or_offset_or_immediate, u32 num_bytes,
                                   u8 wait_for_previous, u8 write_confirm) {
    // The Dcb's 0x64.
    if (src == 0x25) {
        src_address_or_offset_or_immediate = 0x30184;
    }
    return sceAgcDcbDmaData(buf, 0, dst, dst_cache_policy, dst_address_or_offset, src,
                            src_cache_policy, src_address_or_offset_or_immediate, num_bytes,
                            wait_for_previous, write_confirm, 0);
}

u32* PS5_SYSV_ABI sceAgcAcbEventWrite(CommandBuffer* buf, u8 event_type,
                                      const volatile void* address) {
    return sceAgcDcbEventWrite(buf, event_type, address);
}

u32* PS5_SYSV_ABI sceAgcAcbPopMarker(CommandBuffer* buf) {
    return sceAgcDcbPopMarker(buf);
}

u32* PS5_SYSV_ABI sceAgcAcbPushMarker(CommandBuffer* buf, const char* str, u32 color) {
    return sceAgcDcbPushMarker(buf, str, color);
}

u32* PS5_SYSV_ABI sceAgcAcbResetQueue(CommandBuffer* buf, u32 op) {
    LOG_DEBUG(Lib_Agc, "op = {:#x}", op);
    if (buf == nullptr) {
        LOG_ERROR(Lib_Agc, "No command buffer");
        return nullptr;
    }
    u32* cmd = AllocateDW(buf, 2);
    if (cmd == nullptr) {
        return nullptr;
    }
    // Not the PS5's packets: the compute registers are cleared whatever the operation is.
    cmd[0] = Pm4Header(2, Pm4::IT_NOP, Pm4::R_RESET_COMPUTE);
    cmd[1] = 0;
    return cmd;
}

u32* PS5_SYSV_ABI sceAgcAcbWaitRegMem(CommandBuffer* buf, u8 size, u8 compare_function,
                                      u8 cache_policy, const volatile void* address, u64 reference,
                                      u64 mask, u32 poll_cycles) {
    return sceAgcDcbWaitRegMem(buf, size, compare_function, 0, cache_policy, address, reference,
                               mask, poll_cycles);
}

u32* PS5_SYSV_ABI sceAgcAcbWriteData(CommandBuffer* buf, u8 dst, u8 cache_policy,
                                     u64 address_or_offset, const void* data, u32 num_dwords,
                                     u8 increment, u8 write_confirm) {
    // Through the L2 cache or not, it's memory.
    constexpr u8 DstL2 = 2;
    constexpr u8 DstMemory = 5;
    return sceAgcDcbWriteData(buf, dst == DstL2 ? DstMemory : dst, cache_policy, address_or_offset,
                              data, num_dwords, increment, write_confirm);
}

void PS5_SYSV_ABI sceAgcGetIsTrinityMode(u8* result) {
    *result = 0;
}

namespace {

// The GPU, made at the first submit.
std::mutex g_gpu_mutex;
std::unique_ptr<AmdGpu::Oberon> g_oberon;

// The events the game added for the GPU's interrupts.
struct InterruptEvent {
    s64 eq;
    s32 id;

    bool operator==(const InterruptEvent&) const = default;
};
std::mutex g_events_mutex;
std::vector<InterruptEvent> g_events;

} // namespace

bool RunFlip(const u32* block, size_t size_dw) {
    if (size_dw < Pm4::FLIP_PACKET_DW || block[4] != Pm4Header(6, Pm4::IT_WRITE_DATA, 1) ||
        block[10] != Pm4Header(8, Pm4::IT_RELEASE_MEM, 0)) {
        return false;
    }
    const u32 tag = block[2];
    const auto handle = static_cast<s32>(block[17]);
    const s32 index = static_cast<s32>(tag << 24) >> 27;
    const auto flip_mode = static_cast<s32>((tag >> 8) & 0xF);
    const auto flip_arg = static_cast<s64>(block[8] | (static_cast<u64>(block[9]) << 32));
    const s32 result = VideoOut::SubmitFlipFromGpu(handle, index, flip_mode, flip_arg);
    if (result != PROSPERO_OK) {
        LOG_ERROR(Lib_Agc, "Flip of handle {}, index {} failed: {:#x}", handle, index,
                  static_cast<u32>(result));
    }
    const u64 label = (block[13] | (static_cast<u64>(block[14]) << 32)) & ~0x3ull;
    // Data select 2: the 64-bit data.
    if ((block[12] >> 29) == 2 && label != 0) {
        std::atomic_ref<u64>{*reinterpret_cast<u64*>(label)}.store(
            block[15] | (static_cast<u64>(block[16]) << 32));
    }
    return true;
}

AmdGpu::Oberon& Gpu() {
    std::scoped_lock lock{g_gpu_mutex};
    if (!g_oberon) {
        g_oberon = std::make_unique<AmdGpu::Oberon>();
    }
    return *g_oberon;
}

void WaitGpuIdle() {
    std::scoped_lock lock{g_gpu_mutex};
    if (g_oberon) {
        g_oberon->WaitGpuIdle();
    }
}

void SignalInterrupt(u32 id, u32 context_id) {
    LOG_TRACE(Lib_Agc, "id = {:#x}, context_id = {:#x}", id, context_id);
    std::scoped_lock lock{g_events_mutex};
    for (const auto& event : g_events) {
        if (static_cast<u32>(event.id) != id) {
            continue;
        }
        if (const auto queue = Kernel::GetEqueue(event.eq)) {
            queue->TriggerEvent(id, Kernel::ProsperoKernelEvent::Filter::GraphicsCore,
                                reinterpret_cast<void*>(static_cast<u64>(context_id)));
        }
    }
}

void ResetGpu() {
    std::scoped_lock lock{g_gpu_mutex};
    g_oberon.reset();
    AmdGpu::ShaderMapReset();
    std::scoped_lock events_lock{g_events_mutex};
    g_events.clear();
}

s32 PS5_SYSV_ABI sceAgcDriverSubmitDcb(const Packet* packet) {
    if (packet == nullptr) {
        LOG_ERROR(Lib_Agc, "packet is null");
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    LOG_TRACE(Lib_Agc, "addr = {}, dw_num = {:#x}, flags = {:#x}", fmt::ptr(packet->addr),
              packet->dw_num, packet->flags);
    if (packet->addr != nullptr) {
        Gpu().SubmitGfx({packet->addr, packet->dw_num});
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcDriverSubmitMultiDcbs(u32* const* dcbs, const u32* sizes_dw, u32 count) {
    LOG_TRACE(Lib_Agc, "dcbs = {}, sizes_dw = {}, count = {}", fmt::ptr(dcbs), fmt::ptr(sizes_dw),
              count);
    if (count == 0) {
        return PROSPERO_OK;
    }
    if (dcbs == nullptr || sizes_dw == nullptr) {
        LOG_ERROR(Lib_Agc, "No buffers or sizes for {} buffers", count);
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    for (u32 i = 0; i < count; i++) {
        if (dcbs[i] != nullptr) {
            Gpu().SubmitGfx({dcbs[i], sizes_dw[i]});
        }
    }
    return PROSPERO_OK;
}

// The sizes of packets that a game makes room for. Games add them up for the size of a command
// buffer, whether they write the packet or not.
// TODO: The functions that write the ATOMIC_MEM, COND_EXEC and REWIND packets.
u64 PS5_SYSV_ABI sceAgcDcbAtomicMemGetSize() {
    return u64{9} * 4;
}

u64 PS5_SYSV_ABI sceAgcDcbCondExecGetSize() {
    return u64{5} * 4;
}

u64 PS5_SYSV_ABI sceAgcDcbRewindGetSize() {
    return u64{2} * 4;
}

u64 PS5_SYSV_ABI sceAgcDcbStallCommandBufferParserGetSize() {
    return u64{2} * 4;
}

// It's a RELEASE_MEM.
u64 PS5_SYSV_ABI sceAgcCbQueueEndOfPipeActionGetSize() {
    return u64{8} * 4;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAgc", 1, "libSceAgc");
    lib.Export<&sceAgcInit>("23LRUSvYu1M");
    lib.Export<&sceAgcGetRegisterDefaults2>("2JtWUUiYBXs");
    lib.Export<&sceAgcGetRegisterDefaults2Internal>("wRbq6ZjNop4");
    lib.Export<&sceAgcCreateShader>("f3dg2CSgRKY");
    lib.Export<&sceAgcSetCxRegIndirectPatchSetAddress>("vcmNN+AAXnY");
    lib.Export<&sceAgcSetShRegIndirectPatchSetAddress>("Qrj4c+61z4A");
    lib.Export<&sceAgcSetUcRegIndirectPatchSetAddress>("6lNcCp+fxi4");
    lib.Export<&sceAgcSetCxRegIndirectPatchSetNumRegisters>("whb1RL7K4Ss");
    lib.Export<&sceAgcSetShRegIndirectPatchSetNumRegisters>("nCUgItdN2ms");
    lib.Export<&sceAgcSetUcRegIndirectPatchSetNumRegisters>("fRG-JOH5+sI");
    lib.Export<&sceAgcSetCxRegIndirectPatchAddRegisters>("d-6uF9sZDIU");
    lib.Export<&sceAgcSetShRegIndirectPatchAddRegisters>("z2duB-hHQSM");
    lib.Export<&sceAgcSetUcRegIndirectPatchAddRegisters>("vRoArM9zaIk");
    lib.Export<&sceAgcCreatePrimState>("D9sr1xGUriE");
    lib.Export<&sceAgcCreateInterpolantMapping>("HV4j+E0MBHE");
    lib.Export<&sceAgcCreateInterpolantMapping2>("dbOlWdppb4o");
    lib.Export<&sceAgcGetGsOversubscription>("NKIzURsgV7I");
    lib.Export<&sceAgcGetFusedShaderSize>("dolOmWH+huQ");
    lib.Export<&sceAgcFuseShaderHalves>("fd5Bp5tGTgo");
    lib.Export<&sceAgcGetDataPacketPayloadAddress>("V++UgBtQhn0");
    lib.Export<&sceAgcCbSetShRegisterRangeDirect>("n2fD4A+pb+g");
    lib.Export<&sceAgcCbSetShRegisterRangeDirectGetSize>("bxGoVxpdSPQ");
    lib.Export<&sceAgcCbSetShRegistersDirect>("UZbQjYAwwXM");
    lib.Export<&sceAgcCbSetUcRegistersDirect>("03RZmELWWzw");
    lib.Export<&sceAgcDcbSetShRegisterDirect>("pFLArOT53+w");
    lib.Export<&sceAgcDcbSetCxRegisterDirect>("LHFXRrlTPD8");
    lib.Export<&sceAgcDcbWaitOnAddressGetSize>("43WJ08sSugE");
    lib.Export<&sceAgcAcbWaitOnAddressGetSize>("idlaArvdXEs");
    lib.Export<&sceAgcCbDispatch>("k3GhuSNmBLU");
    lib.Export<&sceAgcDcbResetQueue>("TRO721eVt4g");
    lib.Export<&sceAgcDcbSetCxRegistersIndirect>("ZvwO9euwYzc");
    lib.Export<&sceAgcDcbSetCxRegistersIndirectGetSize>("GBCh3zCihoU");
    lib.Export<&sceAgcDcbSetShRegistersIndirect>("-HOOCn0JY48");
    lib.Export<&sceAgcDcbSetShRegistersIndirectGetSize>("nNlUtdDDvZ0");
    lib.Export<&sceAgcDcbSetUcRegistersIndirect>("hvUfkUIQcOE");
    lib.Export<&sceAgcDcbSetFlip>("YUeqkyT7mEQ");
    lib.Export<&sceAgcSuspendPoint>("h9z6+0hEydk");
    lib.Export<&sceAgcDcbContextStateOp_0100>("qj7QZpgr9Uw");
    lib.Export<&sceAgcDcbContextStateOpGetSize>("H6vHS5cidSA");
    lib.Export<&sceAgcDcbSetIndexSize>("GIIW2J37e70");
    lib.Export<&sceAgcDcbSetIndexSize_0600>("-KRzWekV120");
    lib.Export<&sceAgcDcbSetIndexBuffer>("l4fM9K-Lyks");
    lib.Export<&sceAgcDcbSetIndexCount>("8N2tmT3jmC8");
    lib.Export<&sceAgcDcbSetIndexCountGetSize>("mljzuGDZRQ4");
    lib.Export<&sceAgcDcbDrawIndex>("q88lQ+GP5Yk");
    lib.Export<&sceAgcDcbDrawIndexGetSize>("6ee9Hd3EWXQ");
    lib.Export<&sceAgcDcbDrawIndexOffset>("B+aG9DUnTKA");
    lib.Export<&sceAgcDcbDrawIndexOffsetGetSize>("qMlfB1ZhMDc");
    lib.Export<&sceAgcDcbSetNumInstances>("tSBxhAPyytQ");
    lib.Export<&sceAgcDcbSetNumInstancesGetSize>("6DFuRKT4C9w");
    lib.Export<&sceAgcDcbDrawIndexAuto>("Yw0jKSqop+E");
    lib.Export<&sceAgcDcbDrawIndexAutoGetSize>("WrdP9Zxx3lQ");
    lib.Export<&sceAgcDcbEventWrite>("aJf+j5yntiU");
    lib.Export<&sceAgcDcbEventWriteGetSize>("C4l9fB17t8w");
    lib.Export<&sceAgcDcbAcquireMem>("57labkp+rSQ");
    lib.Export<&sceAgcDcbAcquireMemGetSize>("-vnlTPPXPrw");
    lib.Export<&sceAgcCbNop>("LtTouSCZjHM");
    lib.Export<&sceAgcCbNopGetSize>("t7PlZ9nt5Lc");
    lib.Export<&sceAgcCbBranch>("w1KFAHVqpaU");
    lib.Export<&sceAgcCbBranchGetSize>("uZW-mqsxkrM");
    lib.Export<&sceAgcDcbJump>("xSAR0LTcRKM");
    lib.Export<&sceAgcDcbJumpGetSize>("VEGu4dixjUg");
    lib.Export<&sceAgcDcbSetPredication>("bbFueFP+J4k");
    lib.Export<&sceAgcSetPacketPredication>("w6Dj1VJt5qY");
    lib.Export<&sceAgcDcbStallCommandBufferParser>("u2T2DiA5hRI");
    lib.Export<&sceAgcCbReleaseMem>("wr23dPKyWc0");
    lib.Export<&sceAgcDcbDmaData>("WmAc2MEj6Io");
    lib.Export<&sceAgcDcbCopyData>("1rZSWUv1IRc");
    lib.Export<&sceAgcDcbCopyDataGetSize>("b5u0Jzm8TF8");
    lib.Export<&sceAgcDcbWriteData>("i1jyy49AjXU");
    lib.Export<&sceAgcDcbWaitRegMem>("VmW0Tdpy420");
    lib.Export<&sceAgcDcbPushMarker>("+kSrjIVxKFE");
    lib.Export<&sceAgcDcbPopMarker>("H7uZqCoNuWk");
    lib.Export<&sceAgcDcbSetMarker>("QhCbS4X9Rl8");
    lib.Export<&sceAgcDcbWaitUntilSafeForRendering>("MWiElSNE8j8");
    lib.Export<&sceAgcDmaDataPatchSetDstAddressOrOffset>("IxYiarKlXxM");
    lib.Export<&sceAgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate>("cdDRpqcFGbU");
    lib.Export<&sceAgcWaitRegMemPatchAddress>("3KDcnM3lrcU");
    lib.Export<&sceAgcQueueEndOfPipeActionPatchAddress>("0fWWK5uG9rQ");
    lib.Export<&sceAgcWriteDataPatchSetAddressOrOffset>("fPSCdQxgpSw");
    lib.Export<&sceAgcBranchPatchSetThenTarget>("7Wa3aeJgeVU");
    lib.Export<&sceAgcJumpPatchSetTarget>("Ikfdt-rIqCE");
    lib.Export<&sceAgcDcbSetUcRegistersIndirectGetSize>("UQGTw4xRlcM");
    lib.Export<&sceAgcDcbSetBaseIndirectArgs>("RmaJwLtc8rY");
    lib.Export<&sceAgcDcbDrawIndirect>("1q1titRBL6o");
    lib.Export<&sceAgcDcbDrawIndirectGetSize>("cxPZ4Wgvdj8");
    lib.Export<&sceAgcDcbDrawIndexIndirect>("t1vNu082-jM");
    lib.Export<&sceAgcDcbDrawIndirectMulti>("kUlvghKs-mA");
    lib.Export<&sceAgcDcbDrawIndexIndirectMulti>("ypVBz4uPKcQ");
    lib.Export<&sceAgcDcbDrawIndexIndirectMultiGetSize>("r98I08t+LOg");
    lib.Export<&sceAgcDcbDispatchIndirect>("CtB+A9-VxO0");
    lib.Export<&sceAgcDcbDispatchIndirectGetSize>("w8HVkEeXPv8");
    lib.Export<&sceAgcDcbJumpGetSize>("b-oySn+G2tE");
    lib.Export<&sceAgcDcbEventWriteGetSize>("Y-5vneiBtzk");
    lib.Export<&sceAgcDcbAcquireMemGetSize>("ewobAQeMo5k");
    lib.Export<&sceAgcCbQueueEndOfPipeActionGetSize>("hL7C0IRpWZI");
    lib.Export<&sceAgcDcbStallCommandBufferParserGetSize>("+u6dKSLWM2o");
    lib.Export<&sceAgcDcbRewindGetSize>("0ZOG0jc9nRg");
    lib.Export<&sceAgcDcbRewindGetSize>("QIXCsbipds0");
    lib.Export<&sceAgcDcbCondExecGetSize>("ozKzBP4aki4");
    lib.Export<&sceAgcDcbCondExecGetSize>("ou16V5hh5sg");
    lib.Export<&sceAgcDcbAtomicMemGetSize>("da1Sm8-QDoU");
    lib.Export<&sceAgcDcbAtomicMemGetSize>("oz6zQq1JwCE");
    lib.Export<&sceAgcAcbDispatchIndirect>("j3EtxFkSIhQ");
    lib.Export<&sceAgcAcbAcquireMem>("KT-hTp-Ch14");
    lib.Export<&sceAgcAcbDmaData>("-RnpfpxIhec");
    lib.Export<&sceAgcAcbEventWrite>("cFazmnXpJOE");
    lib.Export<&sceAgcAcbPopMarker>("6mFxkVqdmbQ");
    lib.Export<&sceAgcAcbPushMarker>("cpCILPya5Zk");
    lib.Export<&sceAgcAcbResetQueue>("JrtiDtKeS38");
    lib.Export<&sceAgcAcbWaitRegMem>("htn36gPnBk4");
    lib.Export<&sceAgcAcbWriteData>("eZ4+17OQz4Q");
    lib.Export<&sceAgcGetIsTrinityMode>("BfBDZGbti7A");
}

s32 PS5_SYSV_ABI sceAgcDriverSubmitAcb(u32 queue, const Packet* packet) {
    if (packet == nullptr || !AmdGpu::Oberon::IsComputeQueue(queue)) {
        LOG_ERROR(Lib_Agc, "queue = {:#x}, packet = {}", queue, fmt::ptr(packet));
        return PROSPERO_KERNEL_ERROR_EINVAL;
    }
    LOG_TRACE(Lib_Agc, "queue = {:#x}, addr = {}, dw_num = {:#x}, flags = {:#x}", queue,
              fmt::ptr(packet->addr), packet->dw_num, packet->flags);
    if (packet->addr != nullptr) {
        Gpu().SubmitCompute(queue, {packet->addr, packet->dw_num});
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcDriverAddEqEvent(s64 eq, s32 id, void* udata) {
    LOG_INFO(Lib_Agc, "eq = {:#x}, id = {:#x}", eq, id);
    const auto queue = Kernel::GetEqueue(eq);
    if (!queue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    Kernel::EqueueEvent event{};
    event.event.ident = static_cast<u64>(id);
    event.event.filter = Kernel::ProsperoKernelEvent::Filter::GraphicsCore;
    event.event.flags = Kernel::ProsperoKernelEvent::Flags::Add;
    event.event.udata = udata;
    if (!queue->AddEvent(event)) {
        return PROSPERO_KERNEL_ERROR_ENOMEM;
    }
    std::scoped_lock lock{g_events_mutex};
    const InterruptEvent added{eq, id};
    if (std::ranges::find(g_events, added) == g_events.end()) {
        g_events.push_back(added);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAgcDriverDeleteEqEvent(s64 eq, s32 id) {
    LOG_INFO(Lib_Agc, "eq = {:#x}, id = {:#x}", eq, id);
    {
        std::scoped_lock lock{g_events_mutex};
        std::erase(g_events, InterruptEvent{eq, id});
    }
    const auto queue = Kernel::GetEqueue(eq);
    if (!queue) {
        return PROSPERO_KERNEL_ERROR_EBADF;
    }
    return queue->RemoveEvent(static_cast<u64>(id),
                              Kernel::ProsperoKernelEvent::Filter::GraphicsCore)
               ? PROSPERO_OK
               : PROSPERO_KERNEL_ERROR_ENOENT;
}

u32 PS5_SYSV_ABI sceAgcDriverGetEqContextId(const Kernel::ProsperoKernelEvent* event) {
    return event != nullptr ? static_cast<u32>(event->data) : 0;
}

s32 PS5_SYSV_ABI sceAgcDriverQueryResourceRegistrationUserMemoryRequirements(u64* size) {
    LOG_DEBUG(Lib_Agc, "No resource registration");
    if (size != nullptr) {
        *size = 0;
    }
    return PROSPERO_AGC_DRIVER_ERROR_NO_RESOURCE_REGISTRATION;
}

// The rest of the resource registration. Games call these for every resource.
static s32 PS5_SYSV_ABI NoResourceRegistration() {
    LOG_TRACE(Lib_Agc, "No resource registration");
    return PROSPERO_AGC_DRIVER_ERROR_NO_RESOURCE_REGISTRATION;
}

void RegisterDriverLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAgcDriver", 1, "libSceAgcDriver");
    lib.Export<&sceAgcDriverSubmitDcb>("UglJIZjGssM");
    lib.Export<&sceAgcDriverSubmitMultiDcbs>("6UzEidRZwkg");
    // sceAgcDriverAgrSubmitDcb and sceAgcDriverAgrSubmitMultiDcbs.
    lib.Export<&sceAgcDriverSubmitDcb>("AhGvpITrf4M");
    lib.Export<&sceAgcDriverSubmitMultiDcbs>("+T8Xo6LtFJI");
    lib.Export<&sceAgcDriverQueryResourceRegistrationUserMemoryRequirements>("AOLcoIkQDgM");
    lib.Export<&sceAgcDriverSubmitAcb>("gSRnr79F8tQ");
    lib.Export<&sceAgcDriverAddEqEvent>("w2rJhmD+dsE");
    lib.Export<&sceAgcDriverDeleteEqEvent>("DL2RXaXOy88");
    lib.Export<&sceAgcDriverGetEqContextId>("Zw7uUVPulbw");
    lib.Export<&NoResourceRegistration>("F0Y42t-3e18"); // InitResourceRegistration
    lib.Export<&NoResourceRegistration>("uJziRsODk1c"); // GetResourceRegistrationMaxNameLength
    lib.Export<&NoResourceRegistration>("U9ueyEhSkF4"); // RegisterDefaultOwner
    lib.Export<&NoResourceRegistration>("F0ZXt5q0ZTA"); // GetDefaultOwner
    lib.Export<&NoResourceRegistration>("X-Nm5KLREeg"); // RegisterOwner
    lib.Export<&NoResourceRegistration>("ZLJk9r2+2Aw"); // UnregisterOwnerAndResources
    lib.Export<&NoResourceRegistration>("W5z4eZrjEas"); // RegisterResource
    lib.Export<&NoResourceRegistration>("pWLG7WOpVcw"); // UnregisterResource
}

} // namespace Libraries::Agc
