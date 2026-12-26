// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  The part of libSceAudioOut2 that FMOD uses, with the structures as FMOD fills them.
//   2026-12-24  The sample types.
//   2026-12-24  sceAudioOut2ContextGetQueueLevel.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::AudioOut2 {

constexpr s32 PROSPERO_AUDIO_OUT2_ERROR_PORT_FULL = 0x80268002;
constexpr s32 PROSPERO_AUDIO_OUT2_ERROR_ALREADY_INIT = 0x80268004;

using ProsperoAudioOut2ContextHandle = u64;
using ProsperoAudioOut2PortHandle = u64;
using ProsperoAudioOut2UserHandle = u64;

// Port types. The object ports are mono sounds with a position.
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_MAIN = 0;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_BGM = 1;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_VOICE = 2;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_PADSPK = 3;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_PERSONAL = 4;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_AUX = 5;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_VIBRATION = 6;
constexpr u16 PROSPERO_AUDIO_OUT2_PORT_TYPE_OBJECT = 0x100;

// Sample types, in a port's data_format.
constexpr u32 PROSPERO_AUDIO_OUT2_SAMPLE_TYPE_FLOAT = 0;
constexpr u32 PROSPERO_AUDIO_OUT2_SAMPLE_TYPE_S16 = 1;
// With 8 channels: the back pair comes before the side one.
constexpr u32 PROSPERO_AUDIO_OUT2_DATA_FORMAT_STD = 1u << 7;

struct ProsperoAudioOut2ContextParam {
    u32 max_ports;
    u32 max_object_ports;
    u32 unknown8;
    u32 queue_depth;
    u32 num_grains; // samples per channel in each push
    u32 flags;
    u32 reserved[10];
};
static_assert(sizeof(ProsperoAudioOut2ContextParam) == 0x40);

struct ProsperoAudioOut2PortParam {
    u16 port_type;
    u16 reserved2;
    u32 data_format; // bits 0-7 the sample type, 8-15 the number of channels
    u32 sampling_freq;
    u32 flags;
    ProsperoAudioOut2UserHandle user;
    u64 reserved[5];
};
static_assert(sizeof(ProsperoAudioOut2PortParam) == 0x40);

constexpr u32 PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_PCM = 0; // the address of the next samples
constexpr u32 PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_GAIN = 1;
constexpr u32 PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_PRIORITY = 2;
constexpr u32 PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_POSITION = 3; // x to the right, y up, z ahead
constexpr u32 PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_SPREAD = 4;

struct ProsperoAudioOut2Attribute {
    u32 attribute_id;
    u32 reserved;
    const void* value;
    u64 value_size;
};
static_assert(sizeof(ProsperoAudioOut2Attribute) == 0x18);

struct ProsperoAudioOut2PortState {
    u16 output; // bit 0: the main output
    u8 num_channels;
    u8 reserved0;
    s16 volume; // up to 127
    u16 reroute_counter;
    u32 flags;
    u32 reserved1;
    u64 reserved2[6];
};
static_assert(sizeof(ProsperoAudioOut2PortState) == 0x40);

s32 PS5_SYSV_ABI sceAudioOut2Initialize();
s32 PS5_SYSV_ABI sceAudioOut2ContextResetParam(ProsperoAudioOut2ContextParam* param);
s32 PS5_SYSV_ABI sceAudioOut2ContextQueryMemory(const ProsperoAudioOut2ContextParam* param,
                                                u64* memory_size);
s32 PS5_SYSV_ABI sceAudioOut2ContextCreate(const ProsperoAudioOut2ContextParam* param, void* memory,
                                           u64 memory_size,
                                           ProsperoAudioOut2ContextHandle* context);
s32 PS5_SYSV_ABI sceAudioOut2ContextDestroy(ProsperoAudioOut2ContextHandle context);
s32 PS5_SYSV_ABI sceAudioOut2ContextAdvance(ProsperoAudioOut2ContextHandle context);
s32 PS5_SYSV_ABI sceAudioOut2ContextPush(ProsperoAudioOut2ContextHandle context, u32 blocking);
s32 PS5_SYSV_ABI sceAudioOut2ContextGetQueueLevel(ProsperoAudioOut2ContextHandle context,
                                                  u32* queue_level, u32* available_queues);
s32 PS5_SYSV_ABI sceAudioOut2UserCreate(s32 user_id, ProsperoAudioOut2UserHandle* user);
s32 PS5_SYSV_ABI sceAudioOut2UserDestroy(ProsperoAudioOut2UserHandle user);
s32 PS5_SYSV_ABI sceAudioOut2PortCreate(ProsperoAudioOut2ContextHandle context,
                                        const ProsperoAudioOut2PortParam* param,
                                        ProsperoAudioOut2PortHandle* port);
s32 PS5_SYSV_ABI sceAudioOut2PortDestroy(ProsperoAudioOut2PortHandle port);
s32 PS5_SYSV_ABI sceAudioOut2PortSetAttributes(ProsperoAudioOut2PortHandle port,
                                               const ProsperoAudioOut2Attribute* attributes,
                                               u32 num);
s32 PS5_SYSV_ABI sceAudioOut2PortGetState(ProsperoAudioOut2PortHandle port,
                                          ProsperoAudioOut2PortState* state);

// Forgets every context, port and user. AudioOut::Reset, which calls it, closes the outputs.
void Reset();
void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::AudioOut2
