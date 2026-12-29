// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Cut down from shadPS4's pm4_cmds.h to the packets the command processor reads
//               so far: the headers, register sets, index base and size, instances, the indexed
//               and auto draws, event writes and the base addresses. The PS5's register
//               indirect packets.
//   2026-12-18  shadPS4's DMA_DATA, WAIT_REG_MEM and RELEASE_MEM, and the PS5's WAIT_REG_MEM_64. A
//               release's performance counter and interrupts aren't kept: the command processor is
//               told of an interrupt. One with the context id only writes nothing.
//   2026-12-19  The waits read their memory through a non-const atomic_ref, which libc++ has.
//   2026-12-24  The PS5's branch, an INDIRECT_BUFFER of 14 dwords.
//   2026-12-25  The waits test a value of the caller's too.
//   2026-12-29  shadPS4's COPY_DATA.

#pragma once

#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <span>
#include "common/assert.h"
#include "common/bit_field.h"
#include "common/types.h"
#include "video_core/amdgpu/pm4_opcodes.h"

namespace AmdGpu {

enum class PM4ShaderType : u32 {
    ShaderGraphics = 0,
    ShaderCompute = 1,
};

enum class PM4Predicate : u32 {
    PredDisable = 0,
    PredEnable = 1,
};

union PM4Type0Header {
    u32 raw;
    BitField<0, 16, u32> base;   ///< DWORD Memory-mapped address
    BitField<16, 14, u32> count; ///< Count of DWORDs in the *information* body (N - 1 for N dwords)
    BitField<30, 2, u32> type;   ///< Packet identifier. It should be 0 for type 0 packets.

    u32 NumWords() const {
        return count + 1;
    }
};

union PM4Type3Header {
    static constexpr u32 TYPE = 3;

    constexpr PM4Type3Header(PM4ItOpcode code, u32 num_words_min_one,
                             PM4ShaderType stype = PM4ShaderType::ShaderGraphics,
                             PM4Predicate pred = PM4Predicate::PredDisable) {
        raw = 0;
        predicate.Assign(pred);
        shader_type.Assign(stype);
        opcode.Assign(code);
        count.Assign(num_words_min_one);
        type.Assign(3);
    }

    u32 NumWords() const {
        return (count + 1) & 0x3fff;
    }

    u32 raw;
    BitField<0, 1, PM4Predicate> predicate;    ///< Predicated version of packet when set
    BitField<1, 1, PM4ShaderType> shader_type; ///< 0: Graphics, 1: Compute Shader
    BitField<8, 8, PM4ItOpcode> opcode;        ///< IT opcode
    BitField<16, 14, u32> count;               ///< Number of DWORDs - 1 in the information body.
    BitField<30, 2, u32> type; ///< Packet identifier. It should be 3 for type 3 packets
};

union PM4Header {
    u32 raw;
    PM4Type0Header type0;
    PM4Type3Header type3;
    BitField<30, 2, u32> type;
};

// Write the PM4 header
template <PM4ItOpcode opcode>
constexpr u32* WriteHeader(u32* cmdbuf, u32 size,
                           PM4ShaderType type = PM4ShaderType::ShaderGraphics,
                           PM4Predicate predicate = PM4Predicate::PredDisable) {
    PM4Type3Header header{opcode, size - 1, type, predicate};
    std::memcpy(cmdbuf, &header, sizeof(header));
    return ++cmdbuf;
}

// Write arguments
template <typename... Args>
constexpr u32* WriteBody(u32* cmdbuf, Args... data) {
    const std::array<u32, sizeof...(Args)> args{data...};
    std::memcpy(cmdbuf, args.data(), sizeof(args));
    cmdbuf += args.size();
    return cmdbuf;
}

template <PM4ItOpcode opcode, typename... Args>
constexpr u32* WritePacket(u32* cmdbuf, PM4ShaderType type, Args... data) {
    cmdbuf = WriteHeader<opcode>(cmdbuf, sizeof...(Args), type);
    cmdbuf = WriteBody(cmdbuf, data...);
    return cmdbuf;
}

/**
 * PM4CMDSETDATA can be used with the following opcodes:
 *
 * - IT_SET_CONFIG_REG
 * - IT_SET_CONTEXT_REG
 * - IT_SET_CONTEXT_REG_INDIRECT
 * - IT_SET_SH_REG
 * - IT_SET_SH_REG_INDEX
 * - IT_SET_UCONFIG_REG
 */
struct PM4CmdSetData {
    PM4Type3Header header;
    union {
        u32 raw;
        BitField<0, 16, u32> reg_offset; ///< Offset in DWords from the register base address
        BitField<28, 4, u32> index;      ///< Index for UCONFIG/CONTEXT on CI+
                                         ///< Program to zero for other opcodes and on SI
    };
    u32 data[0];

    [[nodiscard]] u32 Size() const {
        return header.count << 2u;
    }

    template <PM4ShaderType type = PM4ShaderType::ShaderGraphics, typename... Args>
    static constexpr u32* SetContextReg(u32* cmdbuf, Args... data) {
        return WritePacket<PM4ItOpcode::SetContextReg>(cmdbuf, type, data...);
    }

    template <PM4ShaderType type = PM4ShaderType::ShaderGraphics, typename... Args>
    static constexpr u32* SetShReg(u32* cmdbuf, Args... data) {
        return WritePacket<PM4ItOpcode::SetShReg>(cmdbuf, type, data...);
    }

    template <PM4ShaderType type = PM4ShaderType::ShaderGraphics, typename... Args>
    static constexpr u32* SetUconfigReg(u32* cmdbuf, Args... data) {
        return WritePacket<PM4ItOpcode::SetUconfigReg>(cmdbuf, type, data...);
    }
};

struct PM4CmdDrawIndex2 {
    PM4Type3Header header;
    u32 max_size;       ///< Maximum number of indices
    u32 index_base_lo;  ///< Low bits of the index buffer's address
    u32 index_base_hi;  ///< High bits of the index buffer's address
    u32 index_count;    ///< Number of indices in the Index Buffer
    u32 draw_initiator; ///< Draw Initiator Register
};

struct PM4CmdDrawIndexOffset2 {
    PM4Type3Header header;
    u32 max_size;       ///< Maximum number of indices
    u32 index_offset;   ///< Zero based starting index number in the index buffer
    u32 index_count;    ///< number of indices in the Index Buffer
    u32 draw_initiator; ///< draw Initiator Register
};

struct PM4CmdDrawIndexAuto {
    PM4Type3Header header;
    u32 index_count;
    u32 draw_initiator;
};

// VGT_EVENT_INITIATOR.EVENT_TYPE
enum class EventType : u32 {
    SampleStreamoutStats1 = 1,
    SampleStreamoutStats2 = 2,
    SampleStreamoutStats3 = 3,
    CacheFlushTs = 4,
    ContextDone = 5,
    CacheFlush = 6,
    CsPartialFlush = 7,
    VgtStreamoutSync = 8,
    VgtStreamoutReset = 10,
    EndOfPipeIncrDe = 11,
    EndOfPipeIbEnd = 12,
    RstPixCnt = 13,
    VsPartialFlush = 15,
    PsPartialFlush = 16,
    FlushHsOutput = 17,
    FlushLsOutput = 18,
    CacheFlushAndInvTsEvent = 20,
    ZpassDone = 21,
    CacheFlushAndInvEvent = 22,
    PerfcounterStart = 23,
    PerfcounterStop = 24,
    PipelineStatStart = 25,
    PipelineStatStop = 26,
    PerfcounterSample = 27,
    FlushEsOutput = 28,
    FlushGsOutput = 29,
    SamplePipelineStat = 30,
    SoVgtStreamoutFlush = 31,
    SampleStreamoutStats = 32,
    ResetVtxCnt = 33,
    VgtFlush = 36,
    ScSendDbVpz = 39,
    BottomOfPipeTs = 40,
    DbCacheFlushAndInv = 42,
    FlushAndInvDbDataTs = 43,
    FlushAndInvDbMeta = 44,
    FlushAndInvCbDataTs = 45,
    FlushAndInvCbMeta = 46,
    CsDone = 47,
    PsDone = 48,
    FlushAndInvCbPixelData = 49,
    ThreadTraceStart = 51,
    ThreadTraceStop = 52,
    ThreadTraceFlush = 54,
    ThreadTraceFinish = 55,
    PixelPipeStatControl = 56,
    PixelPipeStatDump = 57,
    PixelPipeStatReset = 58,
};

enum class EventIndex : u32 {
    Other = 0,
    ZpassDone = 1,
    SamplePipelineStat = 2,
    SampleStreamoutStatSx = 3,
    CsVsPsPartialFlush = 4,
    EopReserved = 5,
    EosReserved = 6,
    CacheFlush = 7,
};

struct PM4CmdEventWrite {
    PM4Type3Header header;
    union {
        u32 event_control;
        BitField<0, 6, EventType> event_type;   ///< Event type written to VGT_EVENT_INITIATOR
        BitField<8, 4, EventIndex> event_index; ///< Event index
        BitField<20, 1, u32> inv_l2; ///< Send WBINVL2 op to the TC L2 cache when EVENT_INDEX = 0111
    };
    u32 address[];

    template <typename T>
    T Address() const {
        ASSERT(event_index.Value() >= EventIndex::ZpassDone &&
               event_index.Value() <= EventIndex::SampleStreamoutStatSx);
        return std::bit_cast<T>((u64(address[1]) << 32u) | u64(address[0]));
    }
};

struct PM4CmdDrawNumInstances {
    PM4Type3Header header;
    u32 num_instances;
};

struct PM4CmdDrawIndexBase {
    PM4Type3Header header;
    u32 addr_lo;
    u32 addr_hi;
};

struct PM4CmdDrawIndexBufferSize {
    PM4Type3Header header;
    u32 num_indices;
};

struct PM4CmdSetBase {
    enum class BaseIndex : u32 {
        DisplayListPatchTable = 0b0000,
        DrawIndexIndirPatchTable = 0b0001,
        GdsPartition = 0b0010,
        CePartition = 0b0011,
    };

    PM4Type3Header header;
    union {
        BitField<0, 4, BaseIndex> base_index;
        u32 dw1;
    };
    u32 address0;
    u32 address1;

    template <typename T>
    T Address() const {
        ASSERT(base_index == BaseIndex::DisplayListPatchTable ||
               base_index == BaseIndex::DrawIndexIndirPatchTable);
        return reinterpret_cast<T>(address0 | (u64(address1 & 0xffff) << 32u));
    }
};

// A PS5 register indirect packet (SET_CONTEXT_REG_INDIRECT, SET_SH_REG_INDIRECT and
// SET_UCONFIG_REG_INDIRECT): an array of offset and value pairs in memory.
struct PM4CmdSetRegIndirect {
    PM4Type3Header header;
    u32 address_lo; ///< Bits 2 to 31 of the array's address
    u32 address_hi;
    u32 control;
    union {
        u32 raw;
        BitField<0, 14, u32> num_regs;
    };

    template <typename T>
    T Address() const {
        return std::bit_cast<T>(u64(address_lo & 0xFFFFFFFCu) | (u64(address_hi) << 32u));
    }
};

enum class DmaDataDst : u32 {
    Memory = 0,
    Gds = 1,
    MemoryUsingL2 = 3,
};

enum class DmaDataSrc : u32 {
    Memory = 0,
    Gds = 1,
    Data = 2,
    MemoryUsingL2 = 3,
};

struct PM4DmaData {
    PM4Type3Header header;
    struct {
        u32 engine : 1;
        u32 reserved1 : 11;
        u32 src_atc : 1;
        u32 src_cache_policy : 2;
        u32 src_volatile : 1;
        u32 reserved2 : 4;
        DmaDataDst dst_sel : 2;
        u32 reserved3 : 2;
        u32 dst_atc : 1;
        u32 dst_cache_policy : 2;
        u32 dst_volatile : 1;
        u32 reserved4 : 1;
        DmaDataSrc src_sel : 2;
        u32 cp_sync : 1;
    };
    union {
        u32 src_addr_lo;
        u32 data;
    };
    u32 src_addr_hi;
    u32 dst_addr_lo;
    u32 dst_addr_hi;
    struct {
        u32 num_bytes : 21;
        u32 dis_wc : 1;
        u32 src_swap : 2;
        u32 dst_swap : 2;
        u32 sas : 1;
        u32 das : 1;
        u32 saic : 1;
        u32 daic : 1;
        u32 raw_wait : 1;
        u32 reserved5 : 1;
    } command;

    template <typename T>
    T SrcAddress() const {
        return std::bit_cast<T>(src_addr_lo | u64(src_addr_hi) << 32);
    }

    template <typename T>
    T DstAddress() const {
        return std::bit_cast<T>(dst_addr_lo | u64(dst_addr_hi) << 32);
    }

    u32 NumBytes() const noexcept {
        return command.num_bytes;
    }
};

struct PM4CmdDispatchDirect {
    PM4Type3Header header;
    u32 dim_x;              ///< X dimensions of the array of thread groups to be dispatched
    u32 dim_y;              ///< Y dimensions of the array of thread groups to be dispatched
    u32 dim_z;              ///< Z dimensions of the array of thread groups to be dispatched
    u32 dispatch_initiator; ///< Dispatch Initiator Register
};

// A draw with its arguments in memory. The SH registers its first vertex and instance go to, and
// what's in the first index's, are numbers in the low bits of their halves.
struct PM4CmdDrawIndirect {
    PM4Type3Header header;
    u32 data_offset; ///< From the address SET_BASE set
    union {
        BitField<0, 16, u32> base_vtx_loc;
        BitField<16, 16, u32> start_index_loc;
        u32 dw2;
    };
    union {
        BitField<0, 16, u32> start_inst_loc;
        u32 dw3;
    };
    u32 draw_initiator;
};
static_assert(sizeof(PM4CmdDrawIndirect) == 0x14);

// Several of them, stride bytes apart: as many as count, or as the dword at the count's address
// when that's less.
struct PM4CmdDrawIndirectMulti {
    PM4Type3Header header;
    u32 data_offset; ///< From the address SET_BASE set
    union {
        BitField<0, 16, u32> base_vtx_loc;
        BitField<16, 16, u32> start_index_loc;
        u32 dw2;
    };
    union {
        BitField<0, 16, u32> start_inst_loc;
        u32 dw3;
    };
    union {
        BitField<0, 16, u32> draw_index_loc;
        BitField<30, 1, u32> count_indirect_enable;
        BitField<31, 1, u32> draw_index_enable;
        u32 dw4;
    };
    u32 count;
    u32 count_addr_lo;
    u32 count_addr_hi;
    u32 stride;
    u32 draw_initiator;

    VAddr CountAddress() const {
        return count_indirect_enable ? count_addr_lo | (u64{count_addr_hi} << 32) : 0;
    }
};
static_assert(sizeof(PM4CmdDrawIndirectMulti) == 0x28);

struct DrawIndirectArgs {
    u32 vertex_count_per_instance;
    u32 instance_count;
    u32 start_vertex_location;
    u32 start_instance_location;
};
static_assert(sizeof(DrawIndirectArgs) == 0x10);

struct DrawIndexedIndirectArgs {
    u32 index_count_per_instance;
    u32 instance_count;
    u32 start_index_location;
    u32 base_vertex_location;
    u32 start_instance_location;
};
static_assert(sizeof(DrawIndexedIndirectArgs) == 0x14);

struct PM4CmdDispatchIndirect {
    PM4Type3Header header;
    u32 data_offset; ///< From the address SET_BASE set
    u32 dispatch_initiator;
};

// A compute queue's, with the arguments' address.
struct PM4CmdDispatchIndirectMec {
    PM4Type3Header header;
    u32 address0;
    u32 address1;
    u32 dispatch_initiator;

    VAddr Address() const {
        return address0 | (u64(address1 & 0xffff) << 32u);
    }
};

struct PM4CmdWriteData {
    PM4Type3Header header;
    union {
        BitField<8, 4, u32> dst_sel;
        BitField<16, 1, u32> wr_one_addr;
        BitField<20, 1, u32> wr_confirm;
        u32 raw;
    };
    u32 dst_addr_lo;
    u32 dst_addr_hi;
    u32 data[0];

    template <typename T>
    T Address() const {
        return std::bit_cast<T>(dst_addr_lo | u64(dst_addr_hi) << 32);
    }
};

enum class CopyDataSrc : u32 {
    MappedRegister = 0,
    Memory = 1,
    TCL2 = 2,
    Gds = 3,
    PfpClock = 4, // the PFP's: the same clock as GpuClock
    Immediate = 5,
    GpuClock = 9,
};

enum class CopyDataDst : u32 {
    MappedRegister = 0,
    MemorySync = 1,
    TCL2 = 2,
    Gds = 3,
    MemoryAsync = 5,
};

struct PM4CmdCopyData {
    PM4Type3Header header;
    union {
        BitField<0, 4, CopyDataSrc> src_sel;
        BitField<8, 4, CopyDataDst> dst_sel;
        BitField<16, 1, u32> count_sel; ///< 64 bits, or 32
        BitField<20, 1, u32> wr_confirm;
        BitField<30, 2, u32> engine_sel; ///< 0 the ME, 1 the PFP
        u32 control;
    };
    u32 src_addr_lo;
    u32 src_addr_hi;
    u32 dst_addr_lo;
    u32 dst_addr_hi;

    u32 NumBytes() const {
        return count_sel != 0 ? sizeof(u64) : sizeof(u32);
    }

    // The address, or the immediate.
    u64 Src() const {
        return src_addr_lo | u64(src_addr_hi) << 32;
    }

    u64 Dst() const {
        return dst_addr_lo | u64(dst_addr_hi) << 32;
    }
};

enum class WaitFunction : u32 {
    Always = 0u,
    LessThan = 1u,
    LessThanEqual = 2u,
    Equal = 3u,
    NotEqual = 4u,
    GreaterThanEqual = 5u,
    GreaterThan = 6u,
    Reserved = 7u
};

// shadPS4's comparison of a wait's value, under its mask, with its reference.
template <typename T>
bool WaitTest(WaitFunction function, T value, T mask, T ref) {
    switch (function) {
    case WaitFunction::Always: {
        return true;
    }
    case WaitFunction::LessThan: {
        return (value & mask) < ref;
    }
    case WaitFunction::LessThanEqual: {
        return (value & mask) <= ref;
    }
    case WaitFunction::Equal: {
        return (value & mask) == ref;
    }
    case WaitFunction::NotEqual: {
        return (value & mask) != ref;
    }
    case WaitFunction::GreaterThanEqual: {
        return (value & mask) >= ref;
    }
    case WaitFunction::GreaterThan: {
        return (value & mask) > ref;
    }
    case WaitFunction::Reserved:
        [[fallthrough]];
    default: {
        UNREACHABLE();
    }
    }
}

struct PM4CmdWaitRegMem {
    enum class Engine : u32 { Me = 0u, Pfp = 1u };
    enum class MemSpace : u32 { Register = 0u, Memory = 1u };
    using Function = WaitFunction;

    PM4Type3Header header;
    union {
        BitField<0, 3, Function> function;
        BitField<4, 1, MemSpace> mem_space;
        BitField<8, 1, Engine> engine;
        u32 raw;
    };
    union {
        BitField<0, 16, u32> reg;
        BitField<2, 30, u32> poll_addr_lo;
        BitField<0, 2, u32> swap;
        u32 poll_addr_lo_raw;
    };
    u32 poll_addr_hi;
    u32 ref;
    u32 mask;
    u32 poll_interval;

    template <typename T = u32*>
    T Address() const {
        return std::bit_cast<T>((uintptr_t(poll_addr_hi) << 32) | (poll_addr_lo << 2));
    }

    u32 Reg() const {
        return reg.Value();
    }

    bool Test(std::span<const u32> regs) const {
        const u32 value = mem_space.Value() == MemSpace::Memory
                              ? std::atomic_ref<u32>{*Address()}.load()
                              : regs[Reg()];
        return Test(value);
    }

    bool Test(u32 value) const {
        return WaitTest<u32>(function.Value(), value, mask, ref);
    }
};

// The PS5's: a wait on a 64-bit value in memory, 8-byte aligned.
struct PM4CmdWaitRegMem64 {
    PM4Type3Header header;
    union {
        BitField<0, 3, WaitFunction> function;
        BitField<4, 1, u32> mem_space;
        u32 raw;
    };
    u32 poll_addr_lo;
    u32 poll_addr_hi;
    u32 ref_lo;
    u32 ref_hi;
    u32 mask_lo;
    u32 mask_hi;
    u32 poll_interval;

    u64* Address() const {
        return std::bit_cast<u64*>(u64(poll_addr_lo & ~0x7u) |
                                   (u64(poll_addr_hi & 0x3FFFFu) << 32));
    }

    bool Test() const {
        return Test(std::atomic_ref<u64>{*Address()}.load());
    }

    bool Test(u64 value) const {
        return WaitTest<u64>(function.Value(), value, mask_lo | u64(mask_hi) << 32,
                             ref_lo | u64(ref_hi) << 32);
    }
};

// Sends the GPU to another buffer, for good, or until its end.
struct PM4CmdJump {
    PM4Type3Header header;
    u32 addr_lo;
    u32 addr_hi;
    union {
        BitField<0, 20, u32> num_dw;
        BitField<20, 1, u32> is_chain;
        u32 raw;
    };

    std::span<const u32> Commands() const {
        return {std::bit_cast<const u32*>(u64(addr_lo & ~0x3u) | (u64(addr_hi) << 32)),
                num_dw.Value()};
    }
};

// What the packets with their predicate bit set depend on.
struct PM4CmdSetPredication {
    enum class Operation : u32 { Clear = 0u, ZPass = 1u, Bool64 = 3u };

    PM4Type3Header header;
    union {
        BitField<8, 1, u32> runs_if_set;
        BitField<16, 3, Operation> operation;
        u32 raw;
    };
    u32 addr_lo;
    u32 addr_hi;

    VAddr Address() const {
        return u64(addr_lo & ~0xFu) | (u64(addr_hi) << 32);
    }
};

// The PS5's: goes on in another buffer, if a 64-bit value in memory passes a comparison. This one
// isn't returned to.
struct PM4CmdBranch {
    enum class Mode : u32 { IfThen = 1u, IfThenElse = 2u };

    struct Target {
        u32 addr_lo;
        u32 addr_hi;
        BitField<0, 20, u32> num_dw;

        std::span<const u32> Commands() const {
            return {std::bit_cast<const u32*>(u64(addr_lo & ~0x3u) | (u64(addr_hi) << 32)),
                    num_dw.Value()};
        }
    };

    PM4Type3Header header;
    union {
        BitField<0, 2, Mode> mode;
        BitField<8, 3, WaitFunction> function;
        u32 raw;
    };
    u32 compare_addr_lo;
    u32 compare_addr_hi;
    u32 mask_lo;
    u32 mask_hi;
    u32 ref_lo;
    u32 ref_hi;
    Target then_target;
    Target else_target;

    bool Test() const {
        if (function.Value() == WaitFunction::Always) {
            // There may be no address.
            return true;
        }
        auto* address =
            std::bit_cast<u64*>(u64(compare_addr_lo & ~0x7u) | (u64(compare_addr_hi) << 32));
        ASSERT_MSG(address != nullptr, "A branch on a value at null");
        return WaitTest<u64>(function.Value(), std::atomic_ref<u64>{*address}.load(),
                             mask_lo | u64(mask_hi) << 32, ref_lo | u64(ref_hi) << 32);
    }

    // Where the GPU goes on, or an empty span for this buffer's next packet.
    std::span<const u32> Next() const {
        ASSERT_MSG(mode.Value() == Mode::IfThen || mode.Value() == Mode::IfThenElse,
                   "Branch mode {}", static_cast<u32>(mode.Value()));
        if (Test()) {
            return then_target.Commands();
        }
        return mode.Value() == Mode::IfThenElse ? else_target.Commands() : std::span<const u32>{};
    }
};
static_assert(sizeof(PM4CmdBranch) == 14 * sizeof(u32));

enum class DataSelect : u32 {
    None = 0,
    Data32Low = 1,
    Data64 = 2,
    GpuClock64 = 3,
    PerfCounter = 4,
    GdsMemStore = 5,
};

enum class InterruptSelect : u32 {
    None = 0,
    IrqOnly = 1,
    IrqWhenWriteConfirm = 2,
    DataAfterWriteConfirm = 3,
};

static u64 GetGpuClock64() {
    auto now = std::chrono::high_resolution_clock::now();
    auto duration = now.time_since_epoch();
    auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
    return static_cast<u64>(ticks);
}

struct PM4CmdReleaseMem {
    PM4Type3Header header;
    union {
        BitField<0, 6, u32> event_type;  ///< Event type written to VGT_EVENT_INITIATOR
        BitField<8, 4, u32> event_index; ///< Event index
        BitField<12, 1, u32> tcl1_vol_action_ena;
        BitField<13, 1, u32> tc_vol_action_ena;
        BitField<15, 1, u32> tc_wb_action_ena;
        BitField<16, 1, u32> tcl1__action_ena;
        BitField<17, 1, u32> tc_action_ena;
        BitField<25, 2, u32> cache_policy; ///< Cache Policy setting used for writing fences and
                                           ///< timestamps to the TCL2
        u32 dw1;
    };
    union {
        BitField<16, 2, u32> dst_sel;             ///< destination select
        BitField<24, 3, InterruptSelect> int_sel; ///< selects interrupt action for end-of-pipe
        BitField<29, 3, DataSelect> data_sel;     ///< selects source of data
        u32 dw2;
    };
    u32 address_lo; ///< low bits of address
    u32 address_hi; ///< high bits of address
    union {
        struct {
            u16 gds_index; ///< Byte offset into GDS to copy from
            u16 num_dw;    ///< Number of DWORDS of GDS to copy
        };
        u32 data_lo; ///< value that will be written to memory when event occurs
    };
    u32 data_hi;

    template <typename T>
    T Address() const {
        u64 full_address = address_lo | (u64(address_hi) << 32);
        return std::bit_cast<T>(full_address);
    }

    u32 DataDWord() const {
        return data_lo;
    }

    u64 DataQWord() const {
        return data_lo | u64(data_hi) << 32;
    }

    void SignalFence(auto&& signal_irq, auto&& gds_to_mem) const {
        // The PS5's 4, an interrupt with the context id only, writes nothing.
        const bool context_only = static_cast<u32>(int_sel.Value()) == 4;
        switch (context_only ? DataSelect::None : data_sel.Value()) {
        case DataSelect::None: {
            break;
        }
        case DataSelect::Data32Low: {
            std::atomic_ref<u32>{*Address<u32*>()}.store(DataDWord());
            break;
        }
        case DataSelect::Data64: {
            std::atomic_ref<u64>{*Address<u64*>()}.store(DataQWord());
            break;
        }
        case DataSelect::GpuClock64: {
            std::atomic_ref<u64>{*Address<u64*>()}.store(GetGpuClock64());
            break;
        }
        case DataSelect::GdsMemStore: {
            gds_to_mem(Address<VAddr>(), gds_index, num_dw);
            break;
        }
        default: {
            UNREACHABLE_MSG("RELEASE_MEM data select {}", static_cast<u32>(data_sel.Value()));
        }
        }

        switch (int_sel.Value()) {
        case InterruptSelect::None:
            [[fallthrough]];
        case InterruptSelect::DataAfterWriteConfirm: {
            // No interrupt
            break;
        }
        case InterruptSelect::IrqOnly:
            ASSERT(data_sel == DataSelect::None);
            [[fallthrough]];
        case InterruptSelect::IrqWhenWriteConfirm: {
            signal_irq();
            break;
        }
        default: {
            // The PS5's 4: an interrupt with the context id only.
            signal_irq();
            break;
        }
        }
    }
};

} // namespace AmdGpu
