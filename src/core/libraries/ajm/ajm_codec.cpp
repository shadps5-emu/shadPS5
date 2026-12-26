// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  libSceAjm's decoders: AAC and MP3 on FFmpeg, and ATRAC9 on LibAtrac9. The parsing
//   of an MP3's
//               headers, of an ATRAC9's configuration and of its RIFF file is shadPS4's.
//   2026-12-26  Opus, on FFmpeg.

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

#include <libatrac9.h>

#include <fmt/ranges.h>

#include "common/logging/log.h"
#include "core/libraries/ajm/ajm_codec.h"
#include "core/libraries/ajm/ajm_error.h"
#include "core/libraries/kernel/prospero_error.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
}

namespace Libraries::Ajm {

namespace {

constexpr s32 DecodeFailed =
    PROSPERO_AJM_RESULT_CODEC_ERROR | static_cast<s32>(PROSPERO_AJM_RESULT_FATAL);

template <typename T>
bool WritePart(std::span<u8> out, const T& part) {
    std::memcpy(out.data(), &part, std::min(out.size(), sizeof(T)));
    return out.size() >= sizeof(T);
}

template <typename T>
T Read(std::span<const u8> data) {
    T value{};
    std::memcpy(&value, data.data(), std::min(data.size(), sizeof(T)));
    return value;
}

class FFmpegDecoder {
public:
    bool Open(AVCodecID id, std::span<const u8> extradata = {}) {
        context.reset();
        const AVCodec* codec = avcodec_find_decoder(id);
        if (codec == nullptr) {
            LOG_ERROR(Lib_Ajm, "FFmpeg has no decoder for {}", avcodec_get_name(id));
            return false;
        }
        context.reset(avcodec_alloc_context3(codec));
        if (!frame) {
            frame.reset(av_frame_alloc());
        }
        if (!context || !frame) {
            return false;
        }
        // A frame is output for the data that it's decoded from, not later.
        context->thread_count = 1;
        if (!extradata.empty()) {
            context->extradata =
                static_cast<u8*>(av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
            if (context->extradata == nullptr) {
                context.reset();
                return false;
            }
            std::memcpy(context->extradata, extradata.data(), extradata.size());
            context->extradata_size = static_cast<int>(extradata.size());
        }
        if (const int result = avcodec_open2(context.get(), codec, nullptr); result < 0) {
            LOG_ERROR(Lib_Ajm, "Could not open the {} decoder: {}", codec->name, result);
            context.reset();
            return false;
        }
        return true;
    }

    // Whether FFmpeg logs what is wrong with the data.
    void SetQuiet(bool is_quiet) {
        if (context) {
            context->log_level_offset = is_quiet ? AV_LOG_TRACE : 0;
        }
    }

    void Flush() {
        if (context) {
            avcodec_flush_buffers(context.get());
        }
    }

    // Returns FFmpeg's error, or 0. No samples isn't one.
    int Decode(std::span<const u8> input, Pcm& pcm) {
        pcm.num_channels = 0;
        pcm.num_samples = 0;
        if (!context) {
            return AVERROR(EINVAL);
        }
        // What is left of the last input isn't decoded.
        while (avcodec_receive_frame(context.get(), frame.get()) >= 0) {
        }
        // A copy, as FFmpeg reads past the end.
        AVPacket* packet = av_packet_alloc();
        int error = packet != nullptr ? av_new_packet(packet, static_cast<int>(input.size()))
                                      : AVERROR(ENOMEM);
        if (error >= 0) {
            std::memcpy(packet->data, input.data(), input.size());
            error = avcodec_send_packet(context.get(), packet);
        }
        av_packet_free(&packet);
        if (error >= 0) {
            error = avcodec_receive_frame(context.get(), frame.get());
        }
        if (error < 0) {
            return error == AVERROR(EAGAIN) ? 0 : error;
        }
        return Take(pcm);
    }

    const AVCodecContext* Context() const {
        return context.get();
    }

private:
    struct ContextDeleter {
        void operator()(AVCodecContext* value) const {
            avcodec_free_context(&value);
        }
    };
    struct FrameDeleter {
        void operator()(AVFrame* value) const {
            av_frame_free(&value);
        }
    };

    int Take(Pcm& pcm) const {
        const u32 channels = frame->ch_layout.nb_channels;
        const u32 samples = frame->nb_samples;
        pcm.samples.resize(size_t{channels} * samples);
        for (u32 channel = 0; channel < channels; ++channel) {
            const u8* const in = frame->extended_data[channel];
            float* const out = pcm.samples.data() + size_t{channel} * samples;
            if (frame->format == AV_SAMPLE_FMT_FLTP) {
                std::memcpy(out, in, samples * sizeof(float));
            } else if (frame->format == AV_SAMPLE_FMT_S16P) {
                const auto* const values = reinterpret_cast<const s16*>(in);
                std::transform(values, values + samples, out,
                               [](s16 value) { return static_cast<float>(value) / 32768.0f; });
            } else {
                LOG_ERROR(Lib_Ajm, "Unexpected samples: {}", frame->format);
                return AVERROR(ENOSYS);
            }
        }
        pcm.num_channels = channels;
        pcm.num_samples = samples;
        return 0;
    }

    std::unique_ptr<AVCodecContext, ContextDeleter> context;
    std::unique_ptr<AVFrame, FrameDeleter> frame;
};

class AacCodec final : public Codec {
public:
    AacCodec(u32 flags_, u32 max_channels_) : flags{flags_}, max_channels{max_channels_} {}

    s32 Initialize(std::span<const u8> data) override {
        if (data.size() < sizeof(Parameters)) {
            return PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
        const auto value = Read<Parameters>(data);
        if ((value.framing != Framing::Raw && value.framing != Framing::Adts) ||
            (value.framing == Framing::Raw && value.frequency_index >= NumFrequencies)) {
            LOG_ERROR(Lib_Ajm, "Invalid AAC parameters: framing = {}, frequency index = {}",
                      static_cast<u32>(value.framing), value.frequency_index);
            return PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
        parameters = value;
        is_initialized = true;
        Reset();
        return 0;
    }

    void Reset() override {
        decoder = {};
        channel_config = 0;
        frame_samples = 0;
        num_channels = 0;
        frames_to_skip = (flags & NondelayOutput) != 0 ? 0 : 2;
        if (is_initialized && parameters.framing == Framing::Adts) {
            decoder.Open(AV_CODEC_ID_AAC);
        }
    }

    u32 MinimumInput() const override {
        return 1;
    }

    DecodeResult Decode(std::span<const u8> input, Gapless&, Pcm& pcm) override {
        if (!is_initialized) {
            return {.result = PROSPERO_AJM_RESULT_NOT_INITIALIZED};
        }
        if (parameters.framing == Framing::Adts) {
            constexpr u32 HeaderSize = 7;
            if (input.size() < HeaderSize) {
                return {.result = PROSPERO_AJM_RESULT_PARTIAL_INPUT};
            }
            const u32 size = (input[3] & 3u) << 11 | u32{input[4]} << 3 | input[5] >> 5;
            if (input[0] != 0xFF || (input[1] & 0xF6) != 0xF0 || size < HeaderSize) {
                return {.result = PROSPERO_AJM_RESULT_INVALID_DATA};
            }
            if (size > input.size()) {
                return {.result = PROSPERO_AJM_RESULT_PARTIAL_INPUT};
            }
            input = input.first(size);
        }

        const int error = parameters.framing == Framing::Adts ? decoder.Decode(input, pcm)
                                                              : DecodeRaw(input, pcm);
        if (error < 0) {
            LOG_ERROR(Lib_Ajm, "Could not decode {:#x} bytes of AAC: {}", input.size(), error);
            return {.result = DecodeFailed, .internal_result = error};
        }
        DecodeResult result{.input_consumed = static_cast<u32>(input.size())};
        if (pcm.num_samples != 0) {
            if (max_channels != 0 && pcm.num_channels > max_channels) {
                return {.result = PROSPERO_AJM_RESULT_TOO_MANY_CHANNELS};
            }
            frame_samples = pcm.num_samples;
            num_channels = pcm.num_channels;
            if (frames_to_skip != 0) {
                --frames_to_skip;
                pcm.num_samples = 0;
            }
        }
        return result;
    }

    u32 FrameSamples() const override {
        return frame_samples;
    }

    u32 NumChannels() const override {
        return num_channels;
    }

    AjmSidebandFormat Format() const override {
        const auto* const context = decoder.Context();
        return {.num_channels = num_channels,
                .channel_mask = ChannelMask(num_channels),
                .sampl_freq = context != nullptr ? static_cast<u32>(context->sample_rate) : 0,
                .sample_encoding = {},
                .bitrate = context != nullptr ? static_cast<u32>(context->bit_rate) : 0,
                .reserved = 0};
    }

    bool WriteInfo(std::span<u8> out) const override {
        struct Info {
            u32 is_heaac;
            u32 reserved;
        };
        return WritePart(out, Info{.is_heaac = frame_samples > 1024 ? 1u : 0u, .reserved = 0});
    }

private:
    enum class Framing : u32 {
        Adts = 1,
        Raw = 2,
    };
    struct Parameters {
        Framing framing;
        u32 frequency_index;
    };
    static constexpr u32 NumFrequencies = 12;
    static constexpr u32 SbrDecode = 1 << 0;
    static constexpr u32 NondelayOutput = 1 << 1;

    bool OpenRaw(u32 config) {
        // An AudioSpecificConfig: AAC-LC, the frequency, the channels and 3 bits of nothing. SBR is
        // found in the sound, unless an extension says that there is none.
        u64 bits = 2ull << 11 | u64{parameters.frequency_index} << 7 | config << 3;
        u32 size = 2;
        if ((flags & SbrDecode) == 0) {
            bits = bits << 24 | 0x2B7ull << 13 | 5ull << 8;
            size = 5;
        }
        std::array<u8, 5> data{};
        for (u32 i = 0; i < size; ++i) {
            data[i] = static_cast<u8>(bits >> (size - 1 - i) * 8);
        }
        return decoder.Open(AV_CODEC_ID_AAC, std::span{data}.first(size));
    }

    // Nothing says how many channels raw AAC has. The first element does for one and two; the
    // others start as one does, so the first configuration that decodes is it.
    int DecodeRaw(std::span<const u8> input, Pcm& pcm) {
        int error = AVERROR_INVALIDDATA;
        if (channel_config != 0) {
            error = decoder.Decode(input, pcm);
            if (error >= 0) {
                return error;
            }
        }
        for (const u32 config : {1u, 2u, 3u, 4u, 5u, 6u, 7u, 11u, 12u}) {
            if (config == channel_config) {
                continue;
            }
            FFmpegDecoder last = std::move(decoder);
            const bool is_open = OpenRaw(config);
            decoder.SetQuiet(true);
            if (is_open && decoder.Decode(input, pcm) >= 0 && pcm.num_samples != 0) {
                decoder.SetQuiet(false);
                LOG_DEBUG(Lib_Ajm, "Raw AAC of configuration {}, {} channels", config,
                          pcm.num_channels);
                channel_config = config;
                return 0;
            }
            decoder = std::move(last);
        }
        pcm.num_samples = 0;
        return error;
    }

    u32 flags;
    u32 max_channels;
    bool is_initialized{};
    Parameters parameters{};
    FFmpegDecoder decoder;
    u32 channel_config{}; // 0 until it's known
    u32 frame_samples{};
    u32 num_channels{};
    u32 frames_to_skip{};
};

// Packets of Opus, each after its size in 2 bytes.
class OpusCodec final : public Codec {
public:
    OpusCodec(u32 flags_, u32 max_channels_) : flags{flags_}, max_channels{max_channels_} {}

    s32 Initialize(std::span<const u8> data) override {
        struct Parameters {
            u32 num_channels;
            u32 sample_rate;
            u32 mapping_family;
        };
        decoder = {};
        num_channels = 0;
        frame_samples = 0;
        frames_per_packet = 0;
        if (data.size() < sizeof(Parameters)) {
            return PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
        const auto value = Read<Parameters>(data);
        LOG_INFO(Lib_Ajm, "Opus of {} channels at {} Hz, mapping family {}, flags {:#x}",
                 value.num_channels, value.sample_rate, value.mapping_family, flags);
        const auto head = MakeHead(value.num_channels, value.mapping_family);
        if (value.sample_rate != SampleRate || head.empty()) {
            LOG_ERROR(Lib_Ajm, "Unsupported Opus parameters");
            return PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
        if (max_channels != 0 && value.num_channels > max_channels) {
            return PROSPERO_AJM_RESULT_TOO_MANY_CHANNELS;
        }
        if (!decoder.Open(AV_CODEC_ID_OPUS, head)) {
            return DecodeFailed;
        }
        num_channels = value.num_channels;
        return 0;
    }

    void Reset() override {
        decoder.Flush();
        frame_samples = 0;
        frames_per_packet = 0;
    }

    u32 MinimumInput() const override {
        return SizeBytes + 1;
    }

    DecodeResult Decode(std::span<const u8> input, Gapless&, Pcm& pcm) override {
        if (num_channels == 0) {
            return {.result = PROSPERO_AJM_RESULT_NOT_INITIALIZED};
        }
        const u32 size = Read<u16>(input);
        if (size == 0) {
            return {.result = PROSPERO_AJM_RESULT_INVALID_DATA, .internal_result = InvalidPacket};
        }
        if (size > input.size() - SizeBytes) {
            return {.result = PROSPERO_AJM_RESULT_PARTIAL_INPUT};
        }
        input = input.subspan(SizeBytes, size);
        if (const int error = decoder.Decode(input, pcm); error < 0) {
            LOG_ERROR(Lib_Ajm, "Could not decode {:#x} bytes of Opus: {}", size, error);
            return {.result = PROSPERO_AJM_RESULT_INVALID_DATA, .internal_result = InvalidPacket};
        }
        // The lowest 2 bits of a packet say how many frames it has: one, two, or as many as the
        // next byte's 6 lowest bits.
        const u32 code = input[0] & 3;
        frames_per_packet = code == 0 ? 1 : code != 3 ? 2 : size > 1 ? input[1] & 0x3F : 0;
        frame_samples = pcm.num_samples;
        return {.input_consumed = SizeBytes + size};
    }

    u32 FrameSamples() const override {
        return frame_samples;
    }

    u32 NumChannels() const override {
        return num_channels;
    }

    AjmSidebandFormat Format() const override {
        return {.num_channels = num_channels,
                .channel_mask = ChannelMask(num_channels),
                .sampl_freq = num_channels != 0 ? SampleRate : 0,
                .sample_encoding = {},
                .bitrate = 0,
                .reserved = 0};
    }

    bool WriteInfo(std::span<u8> out) const override {
        return WritePart(out, frames_per_packet);
    }

private:
    static constexpr u32 SampleRate = 48000; // FFmpeg's decoder has no other
    static constexpr u32 SizeBytes = 2;
    static constexpr s32 InvalidPacket = 0x1043;
    static constexpr u32 OutputOrderBackThenSide = 1 << 2;
    static constexpr u32 OutputOrderSideThenBack = 1 << 3;

    // The header of an Ogg file of the stream, for FFmpeg. Empty if there can't be such a stream.
    std::vector<u8> MakeHead(u32 channels, u32 family) const {
        // Where the channels are, by RFC 7845 in Vorbis's order: a pair is coded together, and the
        // others alone.
        struct Layout {
            u8 streams;
            u8 pairs;
            std::array<u8, 8> mapping;
        };
        static constexpr std::array<Layout, 8> Vorbis{{
            {1, 0, {0}},
            {1, 1, {0, 1}},
            {2, 1, {0, 2, 1}},
            {2, 2, {0, 1, 2, 3}},
            {3, 2, {0, 4, 1, 2, 3}},
            {4, 2, {0, 4, 1, 2, 3, 5}},
            {4, 3, {0, 4, 1, 2, 3, 5, 6}},
            {5, 3, {0, 6, 1, 2, 3, 4, 5, 7}},
        }};
        // The outputs' order: left, right, centre, LFE and the others.
        static constexpr std::array<std::array<u8, 8>, 8> Output{{
            {0},
            {0, 1},
            {0, 2, 1},
            {0, 1, 2, 3},
            {0, 2, 1, 3, 4},
            {0, 2, 1, 5, 3, 4},
            {0, 2, 1, 6, 5, 3, 4},
            {0, 2, 1, 7, 5, 6, 3, 4},
        }};
        constexpr u32 MaxChannels = 12;
        // Every channel is coded alone, without an order.
        constexpr u32 FamilyDiscrete = 255;

        const bool is_discrete = family == FamilyDiscrete;
        if (channels == 0 || (!is_discrete && family > 1) ||
            channels > (is_discrete   ? MaxChannels
                        : family == 0 ? 2
                                      : Vorbis.size())) {
            return {};
        }
        // FFmpeg would put family 1's channels in an order of its own, and leaves these alone.
        std::vector<u8> head{'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1};
        head.resize(18);
        head[9] = static_cast<u8>(channels);
        head.push_back(FamilyDiscrete);
        const auto& layout = Vorbis[is_discrete ? 0 : channels - 1];
        head.push_back(is_discrete ? static_cast<u8>(channels) : layout.streams);
        head.push_back(is_discrete ? 0 : layout.pairs);
        for (u32 i = 0; i < channels; ++i) {
            u32 channel = i;
            if (!is_discrete) {
                if ((flags & (OutputOrderBackThenSide | OutputOrderSideThenBack)) != 0) {
                    channel = Output[channels - 1][i];
                    if (channels == 8 && i >= 4 && (flags & OutputOrderSideThenBack) != 0) {
                        channel = i - 1;
                    }
                }
                channel = layout.mapping[channel];
            }
            head.push_back(static_cast<u8>(channel));
        }
        return head;
    }

    u32 flags;
    u32 max_channels;
    FFmpegDecoder decoder;
    u32 num_channels{}; // 0 until it's initialized
    u32 frame_samples{};
    u32 frames_per_packet{};
};

// An MPEG audio header, from its lowest bits.
struct Mp3Header {
    explicit Mp3Header(std::span<const u8> data)
        : raw{std::byteswap(Read<u32>(data))}, emphasis{raw & 3}, original{raw >> 2 & 1},
          copyright{raw >> 3 & 1}, mode_extension{raw >> 4 & 3}, channel_mode{raw >> 6 & 3},
          padding{raw >> 9 & 1}, frequency{raw >> 10 & 3}, bitrate{raw >> 12 & 0xF},
          protection{raw >> 16 & 1}, layer{raw >> 17 & 3}, version{raw >> 19 & 3}, sync{raw >> 21} {
    }

    bool IsMono() const {
        return channel_mode == 3;
    }
    bool IsMpeg1() const {
        return version == 3;
    }

    u32 raw;
    u32 emphasis;
    u32 original;
    u32 copyright;
    u32 mode_extension;
    u32 channel_mode;
    u32 padding;
    u32 frequency;
    u32 bitrate;
    u32 protection; // 0 with a CRC
    u32 layer;      // 1 is 3
    u32 version;    // 0 is 2.5, 2 is 2, 3 is 1
    u32 sync;
};

class Mp3Codec final : public Codec {
public:
    explicit Mp3Codec(u32 flags_) : flags{flags_} {
        decoder.Open(AV_CODEC_ID_MP3);
    }

    s32 Initialize(std::span<const u8>) override {
        Reset();
        return 0;
    }

    void Reset() override {
        decoder.Flush();
        header = {};
        frame = {};
    }

    u32 MinimumInput() const override {
        return HeaderSize;
    }

    DecodeResult Decode(std::span<const u8> input, Gapless& gapless, Pcm& pcm) override {
        // What is before a frame, such as tags, is passed over.
        const auto start = input;
        AjmDecMp3ParseFrame info{};
        while (input.size() >= HeaderSize && ParseMp3Frame(input, false, info) != PROSPERO_OK) {
            input = input.subspan(1);
        }
        const u32 skipped = static_cast<u32>(start.size() - input.size());
        if (input.size() < HeaderSize || info.frame_size > input.size()) {
            return {.result = PROSPERO_AJM_RESULT_PARTIAL_INPUT, .input_consumed = skipped};
        }
        input = input.first(info.frame_size);
        ParseMp3Frame(input, (flags & IgnoreOfl) == 0, info);
        std::copy_n(input.begin(), HeaderSize, header.begin());
        frame = info;
        if (info.total_samples != 0 || info.encoder_delay != 0) {
            gapless.init = {.total_samples = info.total_samples,
                            .skip_samples = static_cast<u16>(info.encoder_delay),
                            .skipped_samples = 0};
            gapless.Reset();
        }

        const u32 consumed = skipped + static_cast<u32>(info.frame_size);
        if (const int error = decoder.Decode(input, pcm); error < 0) {
            LOG_ERROR(Lib_Ajm, "Could not decode {:#x} bytes of MP3: {}", input.size(), error);
            return {.result = DecodeFailed, .internal_result = error, .input_consumed = consumed};
        }
        return {.input_consumed = consumed};
    }

    u32 FrameSamples() const override {
        return frame.samples_per_channel;
    }

    u32 NumChannels() const override {
        return frame.num_channels;
    }

    AjmSidebandFormat Format() const override {
        return {.num_channels = frame.num_channels,
                .channel_mask = ChannelMask(frame.num_channels),
                .sampl_freq = frame.sample_rate,
                .sample_encoding = {},
                .bitrate = frame.bitrate,
                .reserved = 0};
    }

    bool WriteInfo(std::span<u8> out) const override {
        struct Info {
            u32 header;
            u8 has_crc;
            u8 channel_mode;
            u8 mode_extension;
            u8 copyright;
            u8 original;
            u8 emphasis;
            u16 reserved[3];
        };
        static_assert(sizeof(Info) == 16);
        Info info{};
        if (frame.frame_size != 0) {
            const Mp3Header fields{header};
            info = {.header = Read<u32>(header),
                    .has_crc = static_cast<u8>(fields.protection == 0),
                    .channel_mode = static_cast<u8>(fields.channel_mode),
                    .mode_extension = static_cast<u8>(fields.mode_extension),
                    .copyright = static_cast<u8>(fields.copyright),
                    .original = static_cast<u8>(fields.original),
                    .emphasis = static_cast<u8>(fields.emphasis),
                    .reserved = {}};
        }
        return WritePart(out, info);
    }

private:
    static constexpr size_t HeaderSize = 4;
    static constexpr u32 IgnoreOfl = 1 << 0;

    u32 flags;
    FFmpegDecoder decoder;
    std::array<u8, HeaderSize> header{}; // the last frame's
    AjmDecMp3ParseFrame frame{};
};

class At9Codec final : public Codec {
public:
    explicit At9Codec(u32 flags_) : flags{flags_} {}

    s32 Initialize(std::span<const u8> data) override {
        AjmDecAt9ConfigData value{};
        if (data.size() < config_data.size() ||
            ParseAt9Config(data.first<4>(), value) != PROSPERO_OK) {
            LOG_ERROR(Lib_Ajm, "Invalid ATRAC9 configuration");
            return PROSPERO_AJM_RESULT_INVALID_PARAMETER;
        }
        std::copy_n(data.begin(), config_data.size(), config_data.begin());
        config = value;
        Reset();
        return 0;
    }

    void Reset() override {
        frame_index = 0;
        bytes_left = config.superframe_bytes;
        if (config.channels == 0) {
            return;
        }
        decoder.reset(Atrac9GetHandle());
        if (const int error = Atrac9InitDecoder(decoder.get(), config_data.data()); error != 0) {
            LOG_ERROR(Lib_Ajm, "Could not open the ATRAC9 decoder: {:#x}", error);
            decoder.reset();
        }
    }

    u32 MinimumInput() const override {
        return std::max(bytes_left, 1u);
    }

    DecodeResult Decode(std::span<const u8> input, Gapless& gapless, Pcm& pcm) override {
        DecodeResult result{};
        const auto start = input;
        if ((flags & ParseRiff) != 0 && input.size() >= 4 && Read<u32>(input) == Tag("RIFF")) {
            if (!ParseRiffHeader(input, gapless)) {
                LOG_ERROR(Lib_Ajm, "Could not parse the RIFF header");
                return {.result = DecodeFailed};
            }
            result.is_restarted = true;
            result.input_consumed = static_cast<u32>(start.size() - input.size());
        }
        if (!decoder) {
            return {.result = PROSPERO_AJM_RESULT_NOT_INITIALIZED};
        }
        if (input.size() < bytes_left) {
            result.result = PROSPERO_AJM_RESULT_PARTIAL_INPUT;
            return result;
        }

        auto superframe = input.first(bytes_left);
        if (const int error = DecodeFrame(superframe, pcm); error != 0) {
            LOG_ERROR(Lib_Ajm,
                      "Could not decode an ATRAC9 frame: {:#x}, frame {} of {}, configuration "
                      "{:02x}, {} bytes left of {}, {} of input: {:02x}",
                      static_cast<u32>(error), frame_index, FramesInSuperframe(),
                      fmt::join(config_data, ""), bytes_left, config.superframe_bytes, input.size(),
                      fmt::join(input.first(std::min<size_t>(input.size(), 32)), ""));
            return {.result = DecodeFailed, .internal_result = error};
        }
        // What is after the stream's end in the superframe isn't output, but the decoder needs it.
        if (gapless.init.total_samples != 0 &&
            gapless.current.total_samples + gapless.current.skip_samples <= config.frame_samples) {
            Pcm rest;
            while (frame_index != FramesInSuperframe() && DecodeFrame(superframe, rest) == 0) {
            }
            frame_index = FramesInSuperframe();
        }
        if (frame_index == FramesInSuperframe()) {
            result.input_consumed += bytes_left;
            frame_index = 0;
            bytes_left = config.superframe_bytes;
        } else {
            result.input_consumed += bytes_left - static_cast<u32>(superframe.size());
            bytes_left = static_cast<u32>(superframe.size());
        }
        return result;
    }

    u32 FrameSamples() const override {
        return config.frame_samples;
    }

    u32 NumChannels() const override {
        return config.channels;
    }

    AjmSidebandFormat Format() const override {
        const u32 samples = std::max(config.superframe_samples, 1u);
        return {.num_channels = config.channels,
                .channel_mask = ChannelMask(config.channels),
                .sampl_freq = config.sample_rate,
                .sample_encoding = {},
                .bitrate = static_cast<u32>(u64{config.sample_rate} * config.superframe_bytes * 8 /
                                            samples),
                .reserved = 0};
    }

    bool WriteInfo(std::span<u8> out) const override {
        struct Info {
            u32 superframe_size;
            u32 frames_in_superframe;
            u32 next_frame_size;
            u32 frame_samples;
        };
        return WritePart(out, Info{.superframe_size = config.superframe_bytes,
                                   .frames_in_superframe = FramesInSuperframe(),
                                   .next_frame_size = bytes_left,
                                   .frame_samples = config.frame_samples});
    }

    bool IsPlanar() const override {
        return (flags & NonInterleavedOutput) != 0;
    }

private:
    static constexpr u32 ParseRiff = 1 << 0;
    static constexpr u32 NonInterleavedOutput = 1 << 8;

    static constexpr u32 Tag(const char (&name)[5]) {
        return static_cast<u32>(name[0]) | static_cast<u32>(name[1]) << 8 |
               static_cast<u32>(name[2]) << 16 | static_cast<u32>(name[3]) << 24;
    }

    // One frame from the start of the data, which is left after it.
    int DecodeFrame(std::span<const u8>& data, Pcm& pcm) {
        pcm.num_channels = config.channels;
        pcm.num_samples = config.frame_samples;
        pcm.samples.resize(size_t{config.channels} * config.frame_samples);
        int size = 0;
        constexpr int IsPlanarPcm = 1;
        const int error = Atrac9DecodeF32(decoder.get(), data.data(), static_cast<int>(data.size()),
                                          pcm.samples.data(), &size, IsPlanarPcm);
        if (error == 0) {
            data = data.subspan(std::min(static_cast<size_t>(size), data.size()));
            ++frame_index;
        }
        return error;
    }

    u32 FramesInSuperframe() const {
        return config.frame_samples != 0 ? config.superframe_samples / config.frame_samples : 0;
    }

    // Leaves the input at the first superframe.
    bool ParseRiffHeader(std::span<const u8>& input, Gapless& gapless) {
        constexpr size_t ChunkHeaderSize = 8;
        if (input.size() < 12 || Read<u32>(input.subspan(8)) != Tag("WAVE")) {
            return false;
        }
        input = input.subspan(12);
        bool has_format = false;
        while (input.size() >= ChunkHeaderSize) {
            const u32 tag = Read<u32>(input);
            const u32 size = Read<u32>(input.subspan(4));
            input = input.subspan(ChunkHeaderSize);
            if (tag == Tag("data")) {
                return has_format;
            }
            if (size > input.size()) {
                return false;
            }
            if (tag == Tag("fmt ")) {
                static constexpr std::array<u8, 16> Guid{0xD2, 0x42, 0xE1, 0x47, 0xBA, 0x36,
                                                         0x8D, 0x4D, 0x88, 0xFC, 0x61, 0x65,
                                                         0x4F, 0x8C, 0x83, 0x6C};
                constexpr size_t GuidOffset = 24;
                constexpr size_t ConfigOffset = 44;
                if (size != 52 || Read<u16>(input) != 0xFFFE ||
                    !std::ranges::equal(input.subspan(GuidOffset, Guid.size()), Guid) ||
                    Initialize(input.subspan(ConfigOffset, config_data.size())) != 0) {
                    return false;
                }
                has_format = true;
            } else if (tag == Tag("fact") && size == 12) {
                gapless.init = {.total_samples = Read<u32>(input),
                                .skip_samples = static_cast<u16>(Read<u32>(input.subspan(4))),
                                .skipped_samples = 0};
                gapless.Reset();
            }
            input = input.subspan(std::min<size_t>(input.size(), (size_t{size} + 1) & ~size_t{1}));
        }
        return false;
    }

    struct HandleDeleter {
        void operator()(void* handle) const {
            Atrac9ReleaseHandle(handle);
        }
    };

    u32 flags;
    std::unique_ptr<void, HandleDeleter> decoder;
    std::array<u8, 4> config_data{};
    AjmDecAt9ConfigData config{};
    u32 frame_index{}; // in the superframe
    u32 bytes_left{};  // of the superframe
};

class BitReader {
public:
    explicit BitReader(std::span<const u8> data_) : data{data_} {}

    u32 Read(u32 bits) {
        u32 value = 0;
        for (; bits != 0; --bits, ++position) {
            const u8 byte = position / 8 < data.size() ? data[position / 8] : 0;
            value = value << 1 | (byte >> (7 - position % 8) & 1);
        }
        return value;
    }
    void Skip(size_t bits) {
        position += bits;
    }
    size_t Bytes() const {
        return (position + 7) / 8;
    }

private:
    std::span<const u8> data;
    size_t position{};
};

u16 ReadBig16(std::span<const u8> data) {
    return std::byteswap(Read<u16>(data));
}

u32 ReadBig32(std::span<const u8> data) {
    return std::byteswap(Read<u32>(data));
}

// What encoders put in a frame of silence, after its data: the delay and the length of the sound.
void ParseMp3Ofl(std::span<const u8> stream, const Mp3Header& header, AjmDecMp3ParseFrame& out) {
    const auto frame = stream.first(std::min<size_t>(stream.size(), out.frame_size));
    auto data = frame.subspan(4);
    BitReader reader{data};
    reader.Skip(header.protection == 0 ? 16 : 0);
    reader.Skip(header.IsMpeg1() ? (header.IsMono() ? 18 : 20) : (header.IsMono() ? 9 : 10));
    u32 length = 0;
    for (u32 i = 0; i < (header.IsMpeg1() ? 2 : 1) * out.num_channels; ++i) {
        length += reader.Read(12);
        reader.Skip(header.IsMpeg1() ? 47 : 51);
    }
    reader.Skip(length);
    data = data.subspan(std::min(reader.Bytes(), data.size()));
    const auto starts_with = [](std::span<const u8> bytes, const char* name) {
        return bytes.size() >= 4 && std::memcmp(bytes.data(), name, 4) == 0;
    };

    if (data.size() >= 8 && (starts_with(data, "Xing") || starts_with(data, "Info"))) {
        const u8 fields = data[7];
        size_t offset = 8;
        if ((fields & 1) != 0) {
            if (data.size() < offset + 4) {
                return;
            }
            out.num_frames = ReadBig32(data.subspan(offset));
            offset += 4;
        }
        offset += ((fields & 2) != 0 ? 4 : 0) + ((fields & 4) != 0 ? 100 : 0) +
                  ((fields & 8) != 0 ? 4 : 0);
        if (data.size() < offset + 0x18) {
            return;
        }
        const auto lame = data.subspan(offset);
        if (starts_with(lame, "LAME")) {
            const u32 delay = u32{lame[0x15]} << 4 | lame[0x16] >> 4;
            const u32 padding = (lame[0x16] & 0xFu) << 8 | lame[0x17];
            const u32 samples = out.num_frames * out.samples_per_channel;
            out.total_samples = samples > delay + padding ? samples - (delay + padding) : 0;
            out.encoder_delay = out.samples_per_channel + delay + 529;
            out.ofl_type = AjmDecMp3OflType::Lame;
        }
    } else if (data.size() >= 26 && starts_with(data, "VBRI")) {
        out.encoder_delay = ReadBig16(data.subspan(6));
        out.ofl_type = AjmDecMp3OflType::Vbri;
        AjmDecMp3ParseFrame next{};
        if (ParseMp3Frame(stream.subspan(frame.size()), true, next) == PROSPERO_OK &&
            next.ofl_type == AjmDecMp3OflType::Fgh) {
            out.encoder_delay += next.encoder_delay;
            out.total_samples = next.total_samples;
            out.ofl_type = AjmDecMp3OflType::VbriAndFgh;
        }
    } else {
        constexpr u8 Indicator = 0xB4;
        const auto it = std::ranges::find(data, Indicator);
        const auto fgh = data.subspan(it - data.begin());
        if (fgh.size() < 10) {
            return;
        }
        u8 crc = 0xFF;
        for (u32 bit = 0; bit < 9 * 8; ++bit) {
            const bool is_set = ((crc >> 7) ^ (fgh[bit / 8] >> (7 - bit % 8) & 1)) != 0;
            crc = static_cast<u8>(crc << 1 ^ (is_set ? 0x45 : 0));
        }
        if (crc == fgh[9]) {
            out.encoder_delay = ReadBig16(fgh.subspan(1));
            out.total_samples = ReadBig32(fgh.subspan(3));
            out.ofl_type = AjmDecMp3OflType::Fgh;
        }
    }
}

} // namespace

u32 ChannelMask(u32 num_channels) {
    switch (num_channels) {
    case 1:
        return 0x0004;
    case 2:
        return 0x0003;
    case 4:
        return 0x0033;
    case 6:
        return 0x060F;
    case 8:
        return 0x063F;
    default:
        return (1u << num_channels) - 1;
    }
}

std::unique_ptr<Codec> CreateCodec(AjmCodecType type, u32 codec_flags, u32 max_channels) {
    switch (type) {
    case AjmCodecType::Mp3Dec:
        return std::make_unique<Mp3Codec>(codec_flags);
    case AjmCodecType::At9Dec:
        return std::make_unique<At9Codec>(codec_flags);
    case AjmCodecType::M4aacDec:
        return std::make_unique<AacCodec>(codec_flags, max_channels);
    case AjmCodecType::OpusDec:
        return std::make_unique<OpusCodec>(codec_flags, max_channels);
    default:
        return nullptr;
    }
}

s32 ParseAt9Config(std::span<const u8, 4> data, AjmDecAt9ConfigData& out) {
    static constexpr std::array<u32, 16> SampleRates{11025, 12000,  16000,  22050, 24000, 32000,
                                                     44100, 48000,  44100,  48000, 64000, 88200,
                                                     96000, 128000, 176400, 192000};
    static constexpr std::array<u32, 8> FrameSamples{64, 64, 128, 128, 128, 256, 256, 256};
    static constexpr std::array<u32, 6> Channels{1, 2, 2, 6, 8, 4};
    // From the highest bit: 8 of 0xFE, 4 of the rate, 3 of the channels, a 0, 11 of a frame's bytes
    // less one, 2 of the frames in a superframe and 3 of nothing.
    const u32 bits = std::byteswap(Read<u32>(data));
    const u32 rate = bits >> 20 & 0xF;
    const u32 channels = bits >> 17 & 7;
    if (bits >> 24 != 0xFE || channels >= Channels.size() || (bits >> 16 & 1) != 0) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const u32 num_frames = 1u << (bits >> 3 & 3);
    const u32 frame_samples = FrameSamples[rate % FrameSamples.size()];
    out = {.channels = Channels[channels],
           .sample_rate = SampleRates[rate],
           .frame_samples = frame_samples,
           .superframe_samples = frame_samples * num_frames,
           .superframe_bytes = ((bits >> 5 & 0x7FF) + 1) * num_frames};
    return PROSPERO_OK;
}

s32 ParseMp3Frame(std::span<const u8> stream, bool parse_ofl, AjmDecMp3ParseFrame& out) {
    static constexpr std::array<std::array<u32, 4>, 4> SampleRates{{
        {11025, 12000, 8000, 0},
        {0, 0, 0, 0},
        {22050, 24000, 16000, 0},
        {44100, 48000, 32000, 0},
    }};
    static constexpr std::array<std::array<u32, 16>, 4> Bitrates{{
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
        {},
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0},
    }};
    if (stream.size() < 4) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    const Mp3Header header{stream};
    const u32 sample_rate = SampleRates[header.version][header.frequency];
    const u32 bitrate = Bitrates[header.version][header.bitrate] * 1000;
    if (header.sync != 0x7FF || header.layer != 1 || sample_rate == 0 || bitrate == 0) {
        return PROSPERO_AJM_ERROR_INVALID_PARAMETER;
    }
    out = {.frame_size = (header.IsMpeg1() ? 144 : 72) * bitrate / sample_rate + header.padding,
           .num_channels = header.IsMono() ? 1u : 2u,
           .samples_per_channel = header.IsMpeg1() ? 1152u : 576u,
           .bitrate = bitrate,
           .sample_rate = sample_rate,
           .encoder_delay = 0,
           .num_frames = 0,
           .total_samples = 0,
           .ofl_type = AjmDecMp3OflType::None};
    if (parse_ofl) {
        ParseMp3Ofl(stream, header, out);
    }
    return PROSPERO_OK;
}

} // namespace Libraries::Ajm
