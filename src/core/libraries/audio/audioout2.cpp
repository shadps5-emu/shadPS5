// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  The part of libSceAudioOut2 that FMOD uses. A context's ports are mixed into one
//               7.1 buffer, which goes to a main port of libSceAudioOut. Object ports are only
//               panned left and right. Voice, personal and aux ports are silent. Error codes other
//               than the two FMOD checks are libSceAudioOut's.
//   2026-12-24  Ports of 16 bit samples. The controller speaker is mixed with the rest, at the
//               level of libSceAudioOut's when the speaker has no device of its own.
//   2026-12-24  sceAudioOut2ContextGetQueueLevel: the pushes the output has not taken yet.
//   2026-12-25  sceAudioOut2PortGetState: every port goes to the main output at full volume.
//   2026-12-26  The vibration ports of a user, mixed into one, play on the user's controller.
//   2026-12-26  8 channels in the standard order.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/audio/audioout2.h"
#include "core/libraries/audio/audioout_backend.h"
#include "core/libraries/audio/audioout_error.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

namespace Libraries::AudioOut2 {

// The order of a Float_8CH port: left, right, center, LFE, then the side pair and the back pair.
constexpr u32 NUM_CHANNELS = 8;
constexpr u32 SAMPLE_RATE = 48000;
constexpr u32 DEFAULT_GRAINS = 256;

namespace {

struct Port {
    u64 context{};
    u16 type{};
    s32 user_id{-1};
    u32 num_channels{};
    bool is_std{}; // 8 channels in the standard order
    bool is_float{};
    // The next samples, until an advance takes them.
    const void* pcm{};
    float gain = 1.0f;
    std::array<float, 3> position{};

    bool IsObject() const {
        return type == PROSPERO_AUDIO_OUT2_PORT_TYPE_OBJECT;
    }
    bool IsVibration() const {
        return type == PROSPERO_AUDIO_OUT2_PORT_TYPE_VIBRATION;
    }
    bool IsHeard() const {
        return IsObject() || type == PROSPERO_AUDIO_OUT2_PORT_TYPE_MAIN ||
               type == PROSPERO_AUDIO_OUT2_PORT_TYPE_BGM ||
               type == PROSPERO_AUDIO_OUT2_PORT_TYPE_PADSPK;
    }
    float Gain() const {
        if (type != PROSPERO_AUDIO_OUT2_PORT_TYPE_PADSPK) {
            return gain;
        }
        return gain * static_cast<float>(AudioOut::PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_DEFAULT) /
               static_cast<float>(AudioOut::PROSPERO_AUDIO_OUT_MIXLEVEL_PADSPK_0DB);
    }
    float Sample(u64 index) const {
        return is_float ? static_cast<const float*>(pcm)[index]
                        : static_cast<const s16*>(pcm)[index] / 32768.0f;
    }
};

// A user's controller, which gets what all the vibration ports of the user in a context have.
struct Vibration {
    std::shared_ptr<AudioOut::PortBackend> output;
    // What the last advance mixed: the left and the right actuator.
    std::vector<float> mix;
};

struct Context {
    u32 num_grains{};
    u32 queue_depth{};
    s32 output{}; // libSceAudioOut's handle, or an error: then there's no sound
    // What the last advance mixed.
    std::vector<float> mix;
    std::map<s32, Vibration> vibrations; // by user
};

} // namespace

// Holds everything below. Not held while a push waits.
static std::mutex mutex;
static bool initialized = false;
static u64 next_handle = 1;
static std::map<u64, std::shared_ptr<Context>> contexts;
static std::map<u64, Port> ports;
static std::map<u64, s32> users;

static void MixPort(const Port& port, std::vector<float>& mix, u32 num_grains) {
    if (!port.IsObject()) {
        const u32 channels = std::min(port.num_channels, NUM_CHANNELS);
        const float gain = port.Gain();
        for (u32 i = 0; i < num_grains; i++) {
            const u64 in = u64{i} * port.num_channels;
            float* out = &mix[u64{i} * NUM_CHANNELS];
            if (port.num_channels == 1) {
                out[0] += port.Sample(in) * gain;
                out[1] += port.Sample(in) * gain;
                continue;
            }
            for (u32 channel = 0; channel < channels; channel++) {
                // The mix has the side pair, then the back one; the standard order is the other.
                const bool is_swapped = port.is_std && channel >= 4;
                out[is_swapped ? channel ^ 2 : channel] += port.Sample(in + channel) * gain;
            }
        }
        return;
    }
    // From all the way left (-1) to all the way right (1), at constant power.
    const auto& [x, y, z] = port.position;
    const float distance = std::sqrt(x * x + y * y + z * z);
    const float pan = distance > 0.0f ? x / distance : 0.0f;
    const float angle = (pan + 1.0f) * std::numbers::pi_v<float> / 4.0f;
    const float left = std::cos(angle) * port.gain;
    const float right = std::sin(angle) * port.gain;
    for (u32 i = 0; i < num_grains; i++) {
        const float sample = port.Sample(u64{i} * port.num_channels);
        mix[u64{i} * NUM_CHANNELS] += sample * left;
        mix[u64{i} * NUM_CHANNELS + 1] += sample * right;
    }
}

// The first two channels, or one for both sides.
static void MixVibration(const Port& port, std::vector<float>& mix, u32 num_grains) {
    const u32 right = port.num_channels > 1 ? 1 : 0;
    for (u32 i = 0; i < num_grains; i++) {
        const u64 in = u64{i} * port.num_channels;
        mix[u64{i} * 2] += port.Sample(in) * port.gain;
        mix[u64{i} * 2 + 1] += port.Sample(in + right) * port.gain;
    }
}

static std::shared_ptr<AudioOut::PortBackend> OpenVibration(s32 user_id, u32 num_grains) {
    AudioOut::PortOut port{};
    port.type = AudioOut::ProsperoAudioOutPort::Vibration;
    port.format_info = {.is_float = true,
                        .sample_size = sizeof(float),
                        .num_channels = 2,
                        .channel_layout = {0, 1},
                        .is_std = false};
    port.sample_rate = SAMPLE_RATE;
    port.buffer_frames = num_grains;
    port.userId = user_id;
    return AudioOut::VibrationAudioOut{}.Open(port);
}

s32 PS5_SYSV_ABI sceAudioOut2Initialize() {
    std::scoped_lock lock{mutex};
    if (initialized) {
        return PROSPERO_AUDIO_OUT2_ERROR_ALREADY_INIT;
    }
    initialized = true;
    AudioOut::InitForAudioOut2();
    LOG_INFO(Lib_AudioOut, "called");
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextResetParam(ProsperoAudioOut2ContextParam* param) {
    LOG_DEBUG(Lib_AudioOut, "called");
    if (!param) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    *param = {};
    param->max_ports = 1;
    param->queue_depth = 1;
    param->num_grains = DEFAULT_GRAINS;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextQueryMemory(const ProsperoAudioOut2ContextParam* param,
                                                u64* memory_size) {
    LOG_DEBUG(Lib_AudioOut, "called");
    if (!param || !memory_size) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    // The game's memory isn't used, but a game may not allocate 0 bytes.
    *memory_size = 0x10000;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextCreate(const ProsperoAudioOut2ContextParam* param, void* memory,
                                           u64 memory_size,
                                           ProsperoAudioOut2ContextHandle* context) {
    if (!param || !context) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    LOG_INFO(Lib_AudioOut,
             "max_ports = {}, max_object_ports = {}, queue_depth = {}, num_grains = {}, "
             "flags = {:#x}, memory_size = {:#x}",
             param->max_ports, param->max_object_ports, param->queue_depth, param->num_grains,
             param->flags, memory_size);
    std::scoped_lock lock{mutex};
    if (!initialized) {
        return PROSPERO_AUDIO_OUT_ERROR_NOT_INIT;
    }
    // A libSceAudioOut port's sizes.
    if (param->num_grains == 0 || param->num_grains > 2048 || param->num_grains % 256 != 0) {
        LOG_ERROR(Lib_AudioOut, "Unsupported num_grains {}", param->num_grains);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_SIZE;
    }

    auto created = std::make_shared<Context>();
    created->num_grains = param->num_grains;
    created->queue_depth = std::max(param->queue_depth, 1u);
    created->mix.resize(u64{param->num_grains} * NUM_CHANNELS);
    AudioOut::ProsperoAudioOutParamExtendedInformation format{};
    format.data_format.Assign(AudioOut::ProsperoAudioOutParamFormat::Float_8CH);
    created->output = AudioOut::sceAudioOutOpen(UserService::PROSPERO_USER_SERVICE_USER_ID_SYSTEM,
                                                AudioOut::ProsperoAudioOutPort::Main, 0,
                                                param->num_grains, SAMPLE_RATE, format);
    if (created->output < 0) {
        LOG_ERROR(Lib_AudioOut, "No output, the game goes on without sound: {:#x}",
                  static_cast<u32>(created->output));
    }
    *context = next_handle++;
    contexts.emplace(*context, std::move(created));
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextDestroy(ProsperoAudioOut2ContextHandle context) {
    LOG_INFO(Lib_AudioOut, "context = {:#x}", context);
    std::shared_ptr<Context> removed;
    {
        std::scoped_lock lock{mutex};
        const auto it = contexts.find(context);
        if (it == contexts.end()) {
            return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
        }
        removed = std::move(it->second);
        contexts.erase(it);
        std::erase_if(ports, [&](const auto& port) { return port.second.context == context; });
    }
    if (removed->output >= 0) {
        AudioOut::ForceClosePort(removed->output);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextAdvance(ProsperoAudioOut2ContextHandle context) {
    LOG_TRACE(Lib_AudioOut, "context = {:#x}", context);
    std::scoped_lock lock{mutex};
    const auto it = contexts.find(context);
    if (it == contexts.end()) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }
    auto& mix = it->second->mix;
    std::ranges::fill(mix, 0.0f);
    auto& vibrations = it->second->vibrations;
    for (auto& [user_id, vibration] : vibrations) {
        std::ranges::fill(vibration.mix, 0.0f);
    }
    for (auto& [handle, port] : ports) {
        if (port.context != context) {
            continue;
        }
        if (port.pcm && port.IsHeard()) {
            MixPort(port, mix, it->second->num_grains);
        }
        if (port.pcm && port.IsVibration()) {
            MixVibration(port, vibrations.at(port.user_id).mix, it->second->num_grains);
        }
        // Played once: the game reuses the buffer.
        port.pcm = nullptr;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextPush(ProsperoAudioOut2ContextHandle context, u32 blocking) {
    LOG_TRACE(Lib_AudioOut, "context = {:#x}, blocking = {}", context, blocking);
    std::shared_ptr<Context> pushed;
    std::vector<float> mix;
    std::vector<Vibration> vibrations;
    {
        std::scoped_lock lock{mutex};
        const auto it = contexts.find(context);
        if (it == contexts.end()) {
            return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
        }
        pushed = it->second;
        mix = pushed->mix;
        for (const auto& [user_id, vibration] : pushed->vibrations) {
            vibrations.push_back(vibration);
        }
    }
    // These don't wait: the main output keeps the pace.
    for (auto& vibration : vibrations) {
        vibration.output->Output(vibration.mix.data());
    }
    // Waits for the samples before to be taken, also when the game asked not to wait.
    if (pushed->output < 0 || AudioOut::sceAudioOutOutput(pushed->output, mix.data()) < 0) {
        // Without an output the game still has to keep the pace.
        Kernel::sceKernelUsleep(static_cast<u32>(u64{pushed->num_grains} * 1000000 / SAMPLE_RATE));
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2ContextGetQueueLevel(ProsperoAudioOut2ContextHandle context,
                                                  u32* queue_level, u32* available_queues) {
    LOG_TRACE(Lib_AudioOut, "context = {:#x}", context);
    std::shared_ptr<Context> queried;
    {
        std::scoped_lock lock{mutex};
        const auto it = contexts.find(context);
        if (it == contexts.end()) {
            return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
        }
        queried = it->second;
    }
    // Without an output a push has been played when it returns.
    const u32 pending = queried->output >= 0 ? AudioOut::PendingOutputs(queried->output) : 0;
    const u32 level = std::min(pending, queried->queue_depth);
    if (queue_level) {
        *queue_level = level;
    }
    if (available_queues) {
        *available_queues = queried->queue_depth - level;
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2UserCreate(s32 user_id, ProsperoAudioOut2UserHandle* user) {
    LOG_INFO(Lib_AudioOut, "user_id = {}", user_id);
    if (!user) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    std::scoped_lock lock{mutex};
    *user = next_handle++;
    users.emplace(*user, user_id);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2UserDestroy(ProsperoAudioOut2UserHandle user) {
    LOG_INFO(Lib_AudioOut, "user = {:#x}", user);
    std::scoped_lock lock{mutex};
    return users.erase(user) != 0 ? PROSPERO_OK : PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
}

s32 PS5_SYSV_ABI sceAudioOut2PortCreate(ProsperoAudioOut2ContextHandle context,
                                        const ProsperoAudioOut2PortParam* param,
                                        ProsperoAudioOut2PortHandle* port) {
    if (!param || !port) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    LOG_INFO(Lib_AudioOut,
             "context = {:#x}, port_type = {:#x}, data_format = {:#x}, sampling_freq = {}, "
             "flags = {:#x}, user = {:#x}",
             context, param->port_type, param->data_format, param->sampling_freq, param->flags,
             param->user);
    std::scoped_lock lock{mutex};
    const auto it = contexts.find(context);
    if (it == contexts.end()) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }
    Port created{};
    created.context = context;
    created.type = param->port_type;
    created.num_channels = (param->data_format >> 8) & 0xff;
    created.is_std = (param->data_format & PROSPERO_AUDIO_OUT2_DATA_FORMAT_STD) != 0;
    const u32 sample_type = param->data_format & 0x7f;
    created.is_float = sample_type == PROSPERO_AUDIO_OUT2_SAMPLE_TYPE_FLOAT;
    if ((!created.is_float && sample_type != PROSPERO_AUDIO_OUT2_SAMPLE_TYPE_S16) ||
        created.num_channels == 0) {
        LOG_ERROR(Lib_AudioOut, "Unsupported data_format {:#x}", param->data_format);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_FORMAT;
    }
    if (param->sampling_freq != SAMPLE_RATE) {
        LOG_ERROR(Lib_AudioOut, "Unsupported sampling_freq {}", param->sampling_freq);
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_SAMPLE_FREQ;
    }
    if (const auto user = users.find(param->user); user != users.end()) {
        created.user_id = user->second;
    }
    if (created.IsVibration()) {
        const u32 num_grains = it->second->num_grains;
        auto& vibration = it->second->vibrations[created.user_id];
        if (!vibration.output) {
            vibration = {.output = OpenVibration(created.user_id, num_grains),
                         .mix = std::vector<float>(u64{num_grains} * 2)};
        }
    } else if (!created.IsHeard()) {
        LOG_WARNING(Lib_AudioOut, "Ports of type {} aren't played yet", param->port_type);
    }
    *port = next_handle++;
    ports.emplace(*port, created);
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2PortDestroy(ProsperoAudioOut2PortHandle port) {
    LOG_INFO(Lib_AudioOut, "port = {:#x}", port);
    std::shared_ptr<AudioOut::PortBackend> unused; // closed outside the lock
    std::scoped_lock lock{mutex};
    const auto it = ports.find(port);
    if (it == ports.end()) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }
    const Port removed = it->second;
    ports.erase(it);
    // The user's last vibration port in the context stops the controller.
    if (removed.IsVibration() && std::ranges::none_of(ports, [&](const auto& other) {
            return other.second.IsVibration() && other.second.context == removed.context &&
                   other.second.user_id == removed.user_id;
        })) {
        auto& vibrations = contexts.at(removed.context)->vibrations;
        const auto vibration = vibrations.find(removed.user_id);
        unused = std::move(vibration->second.output);
        vibrations.erase(vibration);
    }
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2PortGetState(ProsperoAudioOut2PortHandle port,
                                          ProsperoAudioOut2PortState* state) {
    LOG_TRACE(Lib_AudioOut, "port = {:#x}", port);
    if (!state) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    std::scoped_lock lock{mutex};
    const auto it = ports.find(port);
    if (it == ports.end()) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }
    *state = {};
    state->output = 1;
    state->num_channels = static_cast<u8>(it->second.num_channels);
    state->volume = 127;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceAudioOut2PortSetAttributes(ProsperoAudioOut2PortHandle port,
                                               const ProsperoAudioOut2Attribute* attributes,
                                               u32 num) {
    LOG_TRACE(Lib_AudioOut, "port = {:#x}, num = {}", port, num);
    if (!attributes && num != 0) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_POINTER;
    }
    std::scoped_lock lock{mutex};
    const auto it = ports.find(port);
    if (it == ports.end()) {
        return PROSPERO_AUDIO_OUT_ERROR_INVALID_PORT;
    }
    const auto read = [](const ProsperoAudioOut2Attribute& attribute, auto& value) {
        if (attribute.value && attribute.value_size >= sizeof(value)) {
            std::memcpy(&value, attribute.value, sizeof(value));
        }
    };
    for (u32 i = 0; i < num; i++) {
        switch (attributes[i].attribute_id) {
        case PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_PCM:
            read(attributes[i], it->second.pcm);
            break;
        case PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_GAIN:
            read(attributes[i], it->second.gain);
            break;
        case PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_POSITION:
            read(attributes[i], it->second.position);
            break;
        case PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_PRIORITY:
        case PROSPERO_AUDIO_OUT2_PORT_ATTRIBUTE_SPREAD:
            break;
        default:
            LOG_DEBUG(Lib_AudioOut, "Unknown attribute {:#x}", attributes[i].attribute_id);
            break;
        }
    }
    return PROSPERO_OK;
}

void Reset() {
    std::scoped_lock lock{mutex};
    contexts.clear();
    ports.clear();
    users.clear();
    initialized = false;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceAudioOut2", 1, "libSceAudioOut");
    lib.Export<&sceAudioOut2Initialize>("g2tViFIohHE");
    lib.Export<&sceAudioOut2ContextResetParam>("t5YrizufpQc");
    lib.Export<&sceAudioOut2ContextQueryMemory>("pDmme7Bgm6E");
    lib.Export<&sceAudioOut2ContextCreate>("0x6o1VVAYSY");
    lib.Export<&sceAudioOut2ContextDestroy>("on6ZH7Abo10");
    lib.Export<&sceAudioOut2ContextAdvance>("PE2zHMqLSHs");
    lib.Export<&sceAudioOut2ContextPush>("aII9h5nli9U");
    lib.Export<&sceAudioOut2ContextGetQueueLevel>("R7d0F1g2qsU");
    lib.Export<&sceAudioOut2UserCreate>("xywYcRB7nbQ");
    lib.Export<&sceAudioOut2UserDestroy>("IaZXJ9M79uo");
    lib.Export<&sceAudioOut2PortCreate>("JK2wamZPzwM");
    lib.Export<&sceAudioOut2PortDestroy>("cd+Rtw+D1x8");
    lib.Export<&sceAudioOut2PortSetAttributes>("8XTArSPyWHk");
    lib.Export<&sceAudioOut2PortGetState>("gatEUKG+Ea4");
}

} // namespace Libraries::AudioOut2
