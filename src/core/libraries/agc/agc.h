// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-25  libSceAgc's initialisation and register defaults.
//   2026-12-07  The shader header and sceAgcCreateShader.
//   2026-12-07  The command buffer, special registers and semantics, and the functions that
//               write and patch register packets.
//   2026-12-16  The flip, index and draw packets, the submit packet, and libSceAgcDriver.
//   2026-12-16  AgcDriverSubmitMultiDcbs.
//   2026-12-18  The opcodes for draws, event writes and memory acquires,
//               their names, and the packet writers for draws, events and memory acquires.
//   2026-12-18  The queue reset bits for the state it clears. RunFlip, Gpu, ResetGpu, which stops
//               the GPU and drops what's queued, and WaitGpuIdle.
//   2026-12-18  The context state operations, the tag that carries them and the queue reset's
//               PopContext bit.
//   2026-12-18  The opcodes, R bits and USERDATA_2 tags of the NOP, DMA, end-of-pipe and wait
//               packets, and their writers and patch functions, as libSceAgc has them.
//   2026-12-18  sceAgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate.
//   2026-12-24  sceAgcCbBranch, sceAgcDcbSetIndexCount and sceAgcDcbSetMarker.
//   2026-12-25  sceAgcDcbSetIndexSize_0600, and the driver's resource registration.
//   2026-12-25  The compute command buffers' packet writers and submit, the driver's events with
//               SignalInterrupt, which triggers them, and sceAgcGetIsTrinityMode.
//   2026-12-25  sceAgcWriteDataPatchSetAddressOrOffset and sceAgcBranchPatchSetThenTarget.
//   2026-12-25  sceAgcCreateInterpolantMapping2.
//   2026-12-25  The indirect draws and dispatches.
//   2026-12-25  sceAgcGetFusedShaderSize and sceAgcFuseShaderHalves.
//   2026-12-29  sceAgcDcbCopyData and its size.
//   2026-12-29  sceAgcGetGsOversubscription and sceAgcDcbSetCxRegisterDirect.
//   2026-12-29  sceAgcDcbDrawIndirectMulti and sceAgcDcbDrawIndexIndirectMulti.
//   2027-01-01  sceAgcJumpPatchSetTarget.

#pragma once

#include <cstddef>
#include "common/types.h"

namespace AmdGpu {
struct Oberon;
}

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Kernel {
struct ProsperoKernelEvent;
}

namespace Libraries::Agc {

struct ShaderRegister {
    u32 offset;
    u32 value;
};

// The GPU's default registers, as libSceAgc gives them to the game: four tables of pointers to
// registers, and entries of three words that find a register in them.
struct RegisterDefaults {
    ShaderRegister** tbl0;
    ShaderRegister** tbl1;
    ShaderRegister** tbl2;
    ShaderRegister** tbl3;
    u32 tbl0_register_count;
    u32 tbl1_register_count;
    u32 tbl2_register_count;
    u32 tbl3_register_count;
    u32* types;
    u32 count;
};
// Where the game reads the number of entries.
static_assert(offsetof(RegisterDefaults, count) == 0x38);

// What a shader binary's type is: which stage it runs in.
enum class ShaderType : u8 {
    Cs = 0,
    Ps = 1,
    Gs = 2,
    Hs = 3,
    GsFront = 4,
    HsFront = 5,
    GsBack = 6,
    HsBack = 7,
    Fs = 8,
};

// Where a shader's resources are in its user data.
struct ShaderUserData {
    u16* direct_resource_offset;
    u16* sharp_resource_offset[4];
    u16 eud_size_dw;
    u16 srt_size_dw;
    u16 direct_resource_count;
    u16 sharp_resource_count[4];
};
static_assert(offsetof(ShaderUserData, eud_size_dw) == 0x28);

// The registers a shader sets for its stage.
struct ShaderSpecialRegs {
    ShaderRegister ge_cntl;
    ShaderRegister vgt_shader_stages_en;
    u32 dispatch_modifier;
    u16 user_data_start;
    u16 user_data_end;
    u32 draw_modifier[2];
    ShaderRegister vgt_gs_out_prim_type;
    ShaderRegister ge_user_vgpr_en;
};
static_assert(offsetof(ShaderSpecialRegs, vgt_gs_out_prim_type) == 0x20);
static_assert(sizeof(ShaderSpecialRegs) == 0x30);

// A shader input or output: the semantic in bits 0 to 7, its hardware slot in 8 to 15, then
// the size, 16-bit, flat, linear, custom and default value flags.
struct ShaderSemantic {
    u32 word;

    u32 Semantic() const {
        return word & 0xFF;
    }
};
static_assert(sizeof(ShaderSemantic) == 4);

// A shader's header, as the game's shader binaries hold it. Until sceAgcCreateShader, its
// pointers are offsets from where they're stored.
struct Shader {
    u32 file_header;
    u32 version;
    ShaderUserData* user_data;
    const volatile void* code;
    ShaderRegister* cx_registers;
    ShaderRegister* sh_registers;
    ShaderSpecialRegs* specials;
    ShaderSemantic* input_semantics;
    ShaderSemantic* output_semantics;
    u32 header_size;
    u32 shader_size;
    u32 embedded_constant_buffer_size_dqw;
    u32 target;
    u32 num_input_semantics;
    u16 scratch_size_dw_per_thread;
    u16 num_output_semantics;
    u16 special_sizes_bytes;
    u8 type;
    u8 num_cx_registers;
    u8 num_sh_registers;
};
// Where the game reads the input semantics.
static_assert(offsetof(Shader, input_semantics) == 0x30);
static_assert(offsetof(Shader, type) == 0x5A);
static_assert(sizeof(Shader) == 0x60);

constexpr u32 ShaderFileHeader = 0x34333231;
constexpr u32 ShaderVersion = 0x18;

// The low register of each type's program address: the high one is next to it.
constexpr u32 SPI_SHADER_PGM_LO_PS = 0x8;
constexpr u32 SPI_SHADER_PGM_LO_GS = 0x88;
constexpr u32 SPI_SHADER_PGM_LO_ES = 0xC8;
constexpr u32 SPI_SHADER_PGM_LO_HS = 0x108;
constexpr u32 SPI_SHADER_PGM_LO_LS = 0x148;
constexpr u32 COMPUTE_PGM_LO = 0x20C;
// The rest of the registers that a shader's two halves share: its checksum, and its resources.
constexpr u32 SPI_SHADER_PGM_CHKSUM_GS = 0x80;
constexpr u32 SPI_SHADER_PGM_RSRC4_GS = 0x81;
constexpr u32 SPI_SHADER_PGM_RSRC1_GS = 0x8A;
constexpr u32 SPI_SHADER_PGM_RSRC2_GS = 0x8B;
constexpr u32 SPI_SHADER_PGM_CHKSUM_HS = 0x100;
constexpr u32 SPI_SHADER_PGM_RSRC1_HS = 0x10A;
constexpr u32 SPI_SHADER_PGM_RSRC2_HS = 0x10B;

constexpr s32 PROSPERO_AGC_ERROR_INVALID_SHADER_PROGRAM = static_cast<s32>(0x8A6C0005);
constexpr s32 PROSPERO_AGC_ERROR_INVALID_SHADER_HALVES = static_cast<s32>(0x8A6C0008);
constexpr s32 PROSPERO_AGC_ERROR_INVALID_PACKET = static_cast<s32>(0x8A6C000C);
// What the resource registration, which is for debugging, gives on a console without it.
constexpr s32 PROSPERO_AGC_DRIVER_ERROR_NO_RESOURCE_REGISTRATION = static_cast<s32>(0x8A6C9018);

// A command buffer the game fills: packets go up from the bottom. When there's no room, the
// game's callback is asked for at least the given number of dwords.
struct CommandBuffer {
    using Callback = bool(PS5_SYSV_ABI*)(CommandBuffer*, u32, void*);

    u32* bottom;
    u32* top;
    u32* cursor_up;
    u32* cursor_down;
    Callback callback;
    void* user_data;
    u32 reserved_dw;
};
static_assert(offsetof(CommandBuffer, reserved_dw) == 0x30);

// A PM4 type 3 packet's first dword: its length in dwords, its opcode and its R bits.
constexpr u32 Pm4Header(u32 length_dw, u32 opcode, u32 r) {
    return 0xC0000000u | (((static_cast<u16>(length_dw) - 2u) & 0x3FFFu) << 16) |
           ((opcode & 0xFFu) << 8) | ((r & 0x3Fu) << 2);
}

// A type 3 packet's length in dwords, from its first. A NOP with the largest count is a single
// dword of filler.
constexpr u32 Pm4PacketSizeDw(u32 header) {
    return (header & 0x3FFFFF00u) == 0x3FFF1000u ? 1u : ((header >> 16) & 0x3FFFu) + 2u;
}

// A type 3 packet's opcode's name, or "" for one that isn't known.
const char* Pm4OpcodeName(u32 opcode);

namespace Pm4 {
constexpr u32 IT_NOP = 0x10;
constexpr u32 IT_SET_BASE = 0x11;
constexpr u32 IT_SET_PREDICATION = 0x20;
constexpr u32 IT_PFP_SYNC_ME = 0x42;
constexpr u32 IT_INDEX_BUFFER_SIZE = 0x13;
constexpr u32 IT_DISPATCH_DIRECT = 0x15;
constexpr u32 IT_DISPATCH_INDIRECT = 0x16;
constexpr u32 IT_DRAW_INDIRECT = 0x24;
constexpr u32 IT_DRAW_INDEX_INDIRECT = 0x25;
constexpr u32 IT_DRAW_INDIRECT_MULTI = 0x2C;
constexpr u32 IT_DRAW_INDEX_INDIRECT_MULTI = 0x38;
constexpr u32 IT_INDEX_BASE = 0x26;
constexpr u32 IT_DRAW_INDEX_2 = 0x27;
constexpr u32 IT_DRAW_INDEX_AUTO = 0x2D;
constexpr u32 IT_NUM_INSTANCES = 0x2F;
constexpr u32 IT_DRAW_INDEX_OFFSET_2 = 0x35;
constexpr u32 IT_WRITE_DATA = 0x37;
constexpr u32 IT_WAIT_REG_MEM = 0x3C;
constexpr u32 IT_INDIRECT_BUFFER = 0x3F;
constexpr u32 IT_EVENT_WRITE = 0x46;
constexpr u32 IT_RELEASE_MEM = 0x49;
constexpr u32 IT_COPY_DATA = 0x40;
constexpr u32 IT_DMA_DATA = 0x50;
constexpr u32 IT_ACQUIRE_MEM = 0x58;
constexpr u32 IT_SET_SH_REG_INDIRECT = 0x63;
constexpr u32 IT_SET_UCONFIG_REG_INDIRECT = 0x64;
constexpr u32 IT_SET_CONTEXT_REG = 0x69;
constexpr u32 IT_SET_SH_REG = 0x76;
constexpr u32 IT_SET_UCONFIG_REG = 0x79;
constexpr u32 IT_SET_UCONFIG_REG_INDEX = 0x7A;
constexpr u32 IT_WAIT_REG_MEM_64 = 0x93;
constexpr u32 IT_SET_CONTEXT_REG_INDIRECT = 0x9F;

constexpr u32 SPI_PS_INPUT_CNTL_0 = 0x191;
constexpr u32 VGT_PRIMITIVE_TYPE = 0x242;
constexpr u32 VGT_INDEX_TYPE = 0x243;
constexpr u32 GE_CNTL = 0x25B;
constexpr u32 GE_PC_ALLOC = 0x260;
constexpr u32 GE_USER_VGPR_EN = 0x262;
constexpr u32 VGT_GS_OUT_PRIM_TYPE = 0x29B;
constexpr u32 VGT_SHADER_STAGES_EN = 0x2D5;
constexpr u32 SQ_THREAD_TRACE_USERDATA_2 = 0x342;
// A tag written to SQ_THREAD_TRACE_USERDATA_2 names an operation in bits 24 to 31. A flip opens
// a block of fixed size; a reset carries its operations in bits 0 to 15.
constexpr u32 USERDATA_TAG_FLIP = 0xC7000000;
constexpr u32 USERDATA_TAG_RESET_QUEUE = 0xCE000000;
// sceAgcDcbContextStateOp_0100's operation is in bits 0 to 7.
constexpr u32 USERDATA_TAG_CONTEXT_STATE = 0xCA000000;
constexpr u32 FLIP_PACKET_DW = 64;
// A wait for a flip to be done opens a block of fixed size; bits 0 to 4 hold the buffer index,
// and the closing tag has bit 5 set too.
constexpr u32 USERDATA_TAG_WAIT_FLIP_DONE = 0xCB000000;
constexpr u32 WAIT_FLIP_DONE_PACKET_DW = 32;
// A wait on memory sits between a 4-dword tag, which holds the address's high 16 bits and the
// low 32 after it, and a 3-dword closing tag.
constexpr u32 USERDATA_TAG_WAIT_BEGIN_32 = 0xC8010000;
constexpr u32 USERDATA_TAG_WAIT_BEGIN_64 = 0xC8020000;
constexpr u32 USERDATA_TAG_WAIT_END = 0xC8000000;
constexpr u32 WAIT_BEGIN_DW = 4;
// A branch is an INDIRECT_BUFFER of this size: a comparison and two targets.
constexpr u32 BRANCH_PACKET_DW = 14;
constexpr u32 JUMP_PACKET_DW = 4;
// The driver's own data: a SET_UCONFIG_REG of a tag to USERDATA_2.
constexpr u32 INTERNAL_DATA_PACKET_DW = 3;

// The R bits of a NOP that clears a compute queue's registers.
constexpr u32 R_RESET_COMPUTE = 0x09;
// The R bits of a NOP that pushes or pops a debug marker.
constexpr u32 R_PUSH_MARKER = 0x0B;
constexpr u32 R_POP_MARKER = 0x0C;

// What sceAgcDcbResetQueue resets.
namespace ResetQueueOp {
constexpr u32 CxState = 1u << 0;
constexpr u32 ShState = 1u << 1;
constexpr u32 UcState = 1u << 2;
constexpr u32 InstanceCount = 1u << 3;
constexpr u32 IndexAttributes = 1u << 4;
constexpr u32 BaseIndirectPointers = 1u << 5;
constexpr u32 FlushCaches = 1u << 6;
constexpr u32 PopContext = 1u << 10;
} // namespace ResetQueueOp

// What sceAgcDcbContextStateOp_0100 does with the context registers. One context can be pushed.
namespace ContextStateOp {
constexpr u32 Clear = 0;
constexpr u32 Push = 1;
constexpr u32 Pop = 2;
constexpr u32 PushClear = 3;
} // namespace ContextStateOp
} // namespace Pm4

// The dwords of a register indirect packet.
constexpr u32 RegIndirectPacketSizeDw = 5;

// A guessed name: the NID's isn't known.
s32 PS5_SYSV_ABI sceAgcInit(void* state, u32 version);
RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2(u32 version);
RegisterDefaults* PS5_SYSV_ABI sceAgcGetRegisterDefaults2Internal(u32 version);
s32 PS5_SYSV_ABI sceAgcCreateShader(Shader** dst, void* header, const volatile void* code);
s32 PS5_SYSV_ABI sceAgcCreatePrimState(ShaderRegister* cx_regs, ShaderRegister* uc_regs,
                                       const Shader* hs, const Shader* gs, u32 prim_type);
// A geometry or hull shader made of two halves, a front and a back one: the memory it takes, and
// the shader itself, whose registers go to that memory.
struct SizeAlign {
    u64 size;
    u64 align;
};
/// The uconfig and the SH register, in this order, of how far a geometry shader gets ahead.
void PS5_SYSV_ABI sceAgcGetGsOversubscription(ShaderRegister* regs, const Shader* gs, u32 unknown,
                                              float factor);
s32 PS5_SYSV_ABI sceAgcGetFusedShaderSize(SizeAlign* size, const Shader* front, const Shader* back);
s32 PS5_SYSV_ABI sceAgcFuseShaderHalves(Shader* fused, const Shader* front, const Shader* back,
                                        void* memory);
s32 PS5_SYSV_ABI sceAgcCreateInterpolantMapping2(ShaderRegister* regs, const Shader* gs,
                                                 const Shader* ps);
s32 PS5_SYSV_ABI sceAgcCreateInterpolantMapping(ShaderRegister* regs, const Shader* gs,
                                                const Shader* ps);
s32 PS5_SYSV_ABI sceAgcGetDataPacketPayloadAddress(u32** addr, u32* cmd, s32 type);
u32* PS5_SYSV_ABI sceAgcDcbSetFlip(CommandBuffer* buf, u32 video_out_handle,
                                   s32 display_buffer_index, u32 flip_mode, s64 flip_arg);
s32 PS5_SYSV_ABI sceAgcSuspendPoint();
u32* PS5_SYSV_ABI sceAgcDcbContextStateOp_0100(CommandBuffer* buf, u32 op);
u64 PS5_SYSV_ABI sceAgcDcbContextStateOpGetSize(u32 op);
u32* PS5_SYSV_ABI sceAgcDcbSetIndexSize(CommandBuffer* buf, u8 index_size, u8 cache_policy);
u32* PS5_SYSV_ABI sceAgcDcbSetIndexSize_0600(CommandBuffer* buf, u32 index_size, u32 cache_policy,
                                             u32 flag);
u32* PS5_SYSV_ABI sceAgcDcbSetIndexBuffer(CommandBuffer* buf, u64 index_addr);
u32* PS5_SYSV_ABI sceAgcDcbSetIndexCount(CommandBuffer* buf, u32 index_count);
u64 PS5_SYSV_ABI sceAgcDcbSetIndexCountGetSize();
u32* PS5_SYSV_ABI sceAgcDcbDrawIndex(CommandBuffer* buf, u32 index_count, u64 index_addr,
                                     u64 modifier);
u64 PS5_SYSV_ABI sceAgcDcbDrawIndexGetSize();
u32* PS5_SYSV_ABI sceAgcDcbDrawIndexOffset(CommandBuffer* buf, u32 index_offset, u32 index_count,
                                           u64 modifier);
u64 PS5_SYSV_ABI sceAgcDcbDrawIndexOffsetGetSize();
u32* PS5_SYSV_ABI sceAgcDcbSetNumInstances(CommandBuffer* buf, u32 num_instances);
u64 PS5_SYSV_ABI sceAgcDcbSetNumInstancesGetSize();
u32* PS5_SYSV_ABI sceAgcDcbDrawIndexAuto(CommandBuffer* buf, u32 index_count, u64 modifier);
u64 PS5_SYSV_ABI sceAgcDcbDrawIndexAutoGetSize();
u32* PS5_SYSV_ABI sceAgcDcbEventWrite(CommandBuffer* buf, u8 event_type,
                                      const volatile void* address);
u64 PS5_SYSV_ABI sceAgcDcbEventWriteGetSize(u8 event_type);
u32* PS5_SYSV_ABI sceAgcDcbAcquireMem(CommandBuffer* buf, u8 engine, u32 cb_db_op, u32 gcr_cntl,
                                      const volatile void* base, u64 size_bytes, u32 poll_cycles);
u64 PS5_SYSV_ABI sceAgcDcbAcquireMemGetSize();

u32* PS5_SYSV_ABI sceAgcCbNop(CommandBuffer* buf, u32 size_in_dwords);
u64 PS5_SYSV_ABI sceAgcCbNopGetSize(u32 size_in_dwords);
u32* PS5_SYSV_ABI sceAgcCbBranch(CommandBuffer* buf, u8 mode, u8 compare_function,
                                 const volatile u64* compare_addr, u64 mask, u64 reference,
                                 u8 then_cache_policy, const volatile u32* then_buffer, u32 then_dw,
                                 u8 else_cache_policy, const volatile u32* else_buffer,
                                 u32 else_dw);
u64 PS5_SYSV_ABI sceAgcCbBranchGetSize();
u32* PS5_SYSV_ABI sceAgcDcbJump(CommandBuffer* buf, u8 mode, u8 cache_policy,
                                const volatile u32* target, u32 size_dw);
u64 PS5_SYSV_ABI sceAgcDcbJumpGetSize();
u32* PS5_SYSV_ABI sceAgcDcbSetPredication(CommandBuffer* buf, u8 condition, u8 operation,
                                          u8 wait_operation, const volatile void* address,
                                          u32 count);
s32 PS5_SYSV_ABI sceAgcSetPacketPredication(u32* packet, u8 is_predicated);
u32* PS5_SYSV_ABI sceAgcDcbStallCommandBufferParser(CommandBuffer* buf);
u32* PS5_SYSV_ABI sceAgcCbReleaseMem(CommandBuffer* buf, u8 action, u16 gcr_cntl, u8 dst,
                                     u8 cache_policy, const volatile u64* address, u8 data_sel,
                                     u64 data, u16 gds_offset, u16 gds_size, u8 interrupt,
                                     u32 interrupt_ctx_id);
u32* PS5_SYSV_ABI sceAgcDcbDmaData(CommandBuffer* buf, u8 engine, u8 dst, u8 dst_cache_policy,
                                   u64 dst_address_or_offset, u8 src, u8 src_cache_policy,
                                   u64 src_address_or_offset_or_immediate, u32 num_bytes,
                                   u8 wait_for_previous, u8 write_confirm, u8 block_engine);
u32* PS5_SYSV_ABI sceAgcDcbCopyData(CommandBuffer* buf, u8 dst, u8 dst_cache_policy,
                                    u64 dst_address, u8 src, u8 src_cache_policy,
                                    u64 src_address_or_immediate, u8 item_size, u8 write_confirm);
u64 PS5_SYSV_ABI sceAgcDcbCopyDataGetSize();
u32* PS5_SYSV_ABI sceAgcCbSetShRegistersDirect(CommandBuffer* buf,
                                               const volatile ShaderRegister* regs, u32 num_regs);
u32* PS5_SYSV_ABI sceAgcCbSetUcRegistersDirect(CommandBuffer* buf,
                                               const volatile ShaderRegister* regs, u32 num_regs);
u32* PS5_SYSV_ABI sceAgcDcbSetShRegisterDirect(CommandBuffer* buf, ShaderRegister reg);
u32* PS5_SYSV_ABI sceAgcDcbSetCxRegisterDirect(CommandBuffer* buf, ShaderRegister reg);
u64 PS5_SYSV_ABI sceAgcDcbWaitOnAddressGetSize(u8 size);
u64 PS5_SYSV_ABI sceAgcAcbWaitOnAddressGetSize(u8 size);
u32* PS5_SYSV_ABI sceAgcCbDispatch(CommandBuffer* buf, u32 x, u32 y, u32 z, u32 modifier);
u32* PS5_SYSV_ABI sceAgcDcbWriteData(CommandBuffer* buf, u8 dst, u8 cache_policy,
                                     u64 address_or_offset, const void* data, u32 num_dwords,
                                     u8 increment, u8 write_confirm);
u32* PS5_SYSV_ABI sceAgcDcbWaitRegMem(CommandBuffer* buf, u8 size, u8 compare_function, u8 op,
                                      u8 cache_policy, const volatile void* address, u64 reference,
                                      u64 mask, u32 poll_cycles);
u32* PS5_SYSV_ABI sceAgcDcbPushMarker(CommandBuffer* buf, const char* str, u32 color);
u32* PS5_SYSV_ABI sceAgcDcbPopMarker(CommandBuffer* buf);
u32* PS5_SYSV_ABI sceAgcDcbSetMarker(CommandBuffer* buf, const char* str, u32 color);
u32* PS5_SYSV_ABI sceAgcDcbWaitUntilSafeForRendering(CommandBuffer* buf, u32 video_out_handle,
                                                     s32 display_buffer_index);
s32 PS5_SYSV_ABI sceAgcDmaDataPatchSetDstAddressOrOffset(u32* cmd, u64 dst_address_or_offset);
s32 PS5_SYSV_ABI sceAgcDmaDataPatchSetSrcAddressOrOffsetOrImmediate(
    u32* cmd, u64 src_address_or_offset_or_immediate);
s32 PS5_SYSV_ABI sceAgcWriteDataPatchSetAddressOrOffset(u32* cmd, u64 address_or_offset);
s32 PS5_SYSV_ABI sceAgcBranchPatchSetThenTarget(u32* cmd, u8 cache_policy,
                                                const volatile u32* target, u32 size_dw);
s32 PS5_SYSV_ABI sceAgcJumpPatchSetTarget(u32* cmd, u8 cache_policy, const volatile u32* target,
                                          u32 size_dw);
s32 PS5_SYSV_ABI sceAgcWaitRegMemPatchAddress(u32* cmd, const volatile void* address);
s32 PS5_SYSV_ABI sceAgcQueueEndOfPipeActionPatchAddress(u32* cmd, const volatile u64* address);

// Draws and dispatches with arguments in memory, at an offset from an address set before:
// shader_type is 0 for the draws' and 1 for the dispatches'.
u32* PS5_SYSV_ABI sceAgcDcbSetBaseIndirectArgs(CommandBuffer* buf, u32 shader_type,
                                               const volatile void* address);
u32* PS5_SYSV_ABI sceAgcDcbDrawIndirect(CommandBuffer* buf, u32 offset, u64 modifier);
u64 PS5_SYSV_ABI sceAgcDcbDrawIndirectGetSize();
u32* PS5_SYSV_ABI sceAgcDcbDrawIndexIndirect(CommandBuffer* buf, u32 offset, u64 modifier);
u32* PS5_SYSV_ABI sceAgcDcbDrawIndirectMulti(CommandBuffer* buf, u32 offset, u32 has_count_address,
                                             u32 count, const volatile void* count_address,
                                             u32 stride, u64 modifier);
u32* PS5_SYSV_ABI sceAgcDcbDrawIndexIndirectMulti(CommandBuffer* buf, u32 offset,
                                                  u32 has_count_address, u32 count,
                                                  const volatile void* count_address, u32 stride,
                                                  u64 modifier);
u64 PS5_SYSV_ABI sceAgcDcbDrawIndexIndirectMultiGetSize();
u32* PS5_SYSV_ABI sceAgcDcbDispatchIndirect(CommandBuffer* buf, u32 offset, u32 modifier);
u64 PS5_SYSV_ABI sceAgcDcbDispatchIndirectGetSize();
u64 PS5_SYSV_ABI sceAgcDcbAtomicMemGetSize();
u64 PS5_SYSV_ABI sceAgcDcbCondExecGetSize();
u64 PS5_SYSV_ABI sceAgcDcbRewindGetSize();
u64 PS5_SYSV_ABI sceAgcDcbStallCommandBufferParserGetSize();
u64 PS5_SYSV_ABI sceAgcCbQueueEndOfPipeActionGetSize();
u32* PS5_SYSV_ABI sceAgcAcbDispatchIndirect(CommandBuffer* buf, const volatile void* address,
                                            u32 modifier);

// The compute command buffers' own writers of the same packets.
u32* PS5_SYSV_ABI sceAgcAcbAcquireMem(CommandBuffer* buf, u32 gcr_cntl, const volatile void* base,
                                      u64 size_bytes, u32 poll_cycles);
u32* PS5_SYSV_ABI sceAgcAcbDmaData(CommandBuffer* buf, u8 dst, u8 dst_cache_policy,
                                   u64 dst_address_or_offset, u8 src, u8 src_cache_policy,
                                   u64 src_address_or_offset_or_immediate, u32 num_bytes,
                                   u8 wait_for_previous, u8 write_confirm);
u32* PS5_SYSV_ABI sceAgcAcbEventWrite(CommandBuffer* buf, u8 event_type,
                                      const volatile void* address);
u32* PS5_SYSV_ABI sceAgcAcbPopMarker(CommandBuffer* buf);
u32* PS5_SYSV_ABI sceAgcAcbPushMarker(CommandBuffer* buf, const char* str, u32 color);
u32* PS5_SYSV_ABI sceAgcAcbResetQueue(CommandBuffer* buf, u32 op);
u32* PS5_SYSV_ABI sceAgcAcbWaitRegMem(CommandBuffer* buf, u8 size, u8 compare_function,
                                      u8 cache_policy, const volatile void* address, u64 reference,
                                      u64 mask, u32 poll_cycles);
u32* PS5_SYSV_ABI sceAgcAcbWriteData(CommandBuffer* buf, u8 dst, u8 cache_policy,
                                     u64 address_or_offset, const void* data, u32 num_dwords,
                                     u8 increment, u8 write_confirm);
// Whether the console is a PS5 Pro.
void PS5_SYSV_ABI sceAgcGetIsTrinityMode(u8* result);

struct Packet {
    u32* addr;
    u32 dw_num;
    u8 flags;
    u8 reserved[3];
};
static_assert(sizeof(Packet) == 0x10);

s32 PS5_SYSV_ABI sceAgcDriverSubmitDcb(const Packet* packet);
s32 PS5_SYSV_ABI sceAgcDriverSubmitAcb(u32 queue, const Packet* packet);
// The GPU's end-of-pipe interrupts as events: id is 0 for the graphics queue, or a compute queue's
// number.
s32 PS5_SYSV_ABI sceAgcDriverAddEqEvent(s64 eq, s32 id, void* udata);
s32 PS5_SYSV_ABI sceAgcDriverDeleteEqEvent(s64 eq, s32 id);
// The context ID of the packet that raised an event's interrupt.
u32 PS5_SYSV_ABI sceAgcDriverGetEqContextId(const Kernel::ProsperoKernelEvent* event);
s32 PS5_SYSV_ABI sceAgcDriverSubmitMultiDcbs(u32* const* dcbs, const u32* sizes_dw, u32 count);
s32 PS5_SYSV_ABI sceAgcDriverQueryResourceRegistrationUserMemoryRequirements(u64* size);

void RegisterLib(HleModuleDefinition& module);
void RegisterDriverLib(HleModuleDefinition& module);

// Runs the flip block at the start of block, which holds size_dw dwords: the flip goes to video
// out, and the label write is done as the GPU would do it at the end of the pipe. False if it's
// cut short or broken.
bool RunFlip(const u32* block, size_t size_dw);

// Triggers the events of an interrupt with the context id the game gave it.
void SignalInterrupt(u32 id, u32 context_id);

// The GPU's command processor, made if there's none.
AmdGpu::Oberon& Gpu();
// The GPU stops, and what's queued is dropped: a later submit makes it again.
void ResetGpu();
// Returns when the GPU has run every submitted command buffer.
void WaitGpuIdle();

} // namespace Libraries::Agc
