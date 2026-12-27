#include "wicam/media/opus.hpp"

#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libavcodec/version.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

namespace wicam::media {

namespace {
constexpr uint32_t kOpusSampleRate = 48000;
constexpr double kToneHz = 440.0;
constexpr float kToneAmplitude = 0.2f;

bool supports_sample_format(const AVCodec* codec, AVSampleFormat format) {
#if LIBAVCODEC_VERSION_MAJOR >= 61
    const void* configs = nullptr;
    int count = 0;
    if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT,
                                     0, &configs, &count) < 0 || !configs) return true;
    const auto* formats = static_cast<const AVSampleFormat*>(configs);
    for (int i = 0; i < count; ++i) if (formats[i] == format) return true;
    return false;
#else
    if (!codec->sample_fmts) return true;
    for (const AVSampleFormat* item = codec->sample_fmts; *item != AV_SAMPLE_FMT_NONE; ++item)
        if (*item == format) return true;
    return false;
#endif
}

float read_sample(const AVFrame* frame, uint32_t sample, uint16_t channel, int channels) {
    const auto format = static_cast<AVSampleFormat>(frame->format);
    const bool planar = av_sample_fmt_is_planar(format) != 0;
    const auto packed_format = av_get_packed_sample_fmt(format);
    const uint8_t* plane = frame->extended_data[planar ? channel : 0];
    const uint32_t index = planar ? sample : sample * static_cast<uint32_t>(channels) + channel;
    switch (packed_format) {
    case AV_SAMPLE_FMT_FLT:
        return reinterpret_cast<const float*>(plane)[index];
    case AV_SAMPLE_FMT_DBL:
        return static_cast<float>(reinterpret_cast<const double*>(plane)[index]);
    case AV_SAMPLE_FMT_S16:
        return static_cast<float>(reinterpret_cast<const int16_t*>(plane)[index]) / 32768.0f;
    case AV_SAMPLE_FMT_S32:
        return static_cast<float>(reinterpret_cast<const int32_t*>(plane)[index] / 2147483648.0);
    default:
        return 0.0f;
    }
}
}

OpusEncoder::OpusEncoder(uint16_t channels) : channels_(channels) {}

OpusEncoder::~OpusEncoder() {
    if (frame_) av_frame_free(&frame_);
    if (context_) avcodec_free_context(&context_);
}

bool OpusEncoder::open() {
    if (channels_ == 0 || channels_ > 2) {
        error_ = "Opus encoder supports one or two channels";
        return false;
    }
    const AVCodec* codec = avcodec_find_encoder_by_name("libopus");
    if (!codec) codec = avcodec_find_encoder(AV_CODEC_ID_OPUS);
    if (!codec) {
        error_ = "FFmpeg has no Opus encoder";
        return false;
    }
    context_ = avcodec_alloc_context3(codec);
    if (!context_) {
        error_ = "could not allocate Opus encoder context";
        return false;
    }
    context_->sample_rate = kOpusSampleRate;
    context_->sample_fmt = supports_sample_format(codec, AV_SAMPLE_FMT_FLT)
        ? AV_SAMPLE_FMT_FLT : AV_SAMPLE_FMT_S16;
    if (!supports_sample_format(codec, context_->sample_fmt)) {
        error_ = "Opus encoder does not support packed float or signed 16-bit PCM";
        return false;
    }
    context_->time_base = AVRational{1, static_cast<int>(kOpusSampleRate)};
    context_->bit_rate = channels_ == 1 ? 32000 : 64000;
    av_channel_layout_default(&context_->ch_layout, channels_);

    AVDictionary* options = nullptr;
    av_dict_set(&options, "application", "audio", 0);
    av_dict_set(&options, "frame_duration", "20", 0);
    av_dict_set(&options, "vbr", "off", 0);
    const int result = avcodec_open2(context_, codec, &options);
    av_dict_free(&options);
    if (result < 0) {
        error_ = "FFmpeg failed to open Opus encoder";
        return false;
    }

    frame_samples_ = static_cast<uint32_t>(context_->frame_size);
    if (frame_samples_ == 0) frame_samples_ = 960;
    frame_ = av_frame_alloc();
    if (!frame_) {
        error_ = "could not allocate Opus input frame";
        return false;
    }
    frame_->format = context_->sample_fmt;
    frame_->sample_rate = kOpusSampleRate;
    frame_->nb_samples = static_cast<int>(frame_samples_);
    if (av_channel_layout_copy(&frame_->ch_layout, &context_->ch_layout) < 0 ||
        av_frame_get_buffer(frame_, 0) < 0) {
        error_ = "could not allocate Opus input samples";
        return false;
    }
    error_ = nullptr;
    return true;
}

std::optional<EncodedAudio> OpusEncoder::encode_test_tone(uint64_t frame_index) {
    if (!context_ || !frame_) return std::nullopt;
    if (av_frame_make_writable(frame_) < 0) {
        error_ = "Opus input frame is not writable";
        return std::nullopt;
    }

    const uint64_t first_sample = frame_index * frame_samples_;
    const double phase_step = 2.0 * std::numbers::pi * kToneHz / kOpusSampleRate;
    if (context_->sample_fmt == AV_SAMPLE_FMT_FLT) {
        auto* samples = reinterpret_cast<float*>(frame_->data[0]);
        for (uint32_t i = 0; i < frame_samples_; ++i) {
            const float value = kToneAmplitude * static_cast<float>(std::sin((first_sample + i) * phase_step));
            for (uint16_t channel = 0; channel < channels_; ++channel)
                samples[static_cast<size_t>(i) * channels_ + channel] = value;
        }
    } else {
        auto* samples = reinterpret_cast<int16_t*>(frame_->data[0]);
        for (uint32_t i = 0; i < frame_samples_; ++i) {
            const auto value = static_cast<int16_t>(kToneAmplitude * 32767.0 *
                std::sin((first_sample + i) * phase_step));
            for (uint16_t channel = 0; channel < channels_; ++channel)
                samples[static_cast<size_t>(i) * channels_ + channel] = value;
        }
    }
    frame_->pts = static_cast<int64_t>(first_sample);
    if (avcodec_send_frame(context_, frame_) < 0) {
        error_ = "FFmpeg rejected an Opus input frame";
        return std::nullopt;
    }

    AVPacket* packet = av_packet_alloc();
    if (!packet) {
        error_ = "could not allocate Opus packet";
        return std::nullopt;
    }
    const int result = avcodec_receive_packet(context_, packet);
    if (result < 0) {
        av_packet_free(&packet);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return std::nullopt;
        error_ = "FFmpeg failed to encode Opus frame";
        return std::nullopt;
    }

    EncodedAudio output;
        output.data.assign(packet->data, packet->data + packet->size);
        output.timestamp_samples = first_sample;
    av_packet_free(&packet);
    error_ = nullptr;
    return output;
}

std::optional<EncodedAudio> OpusEncoder::encode_pcm(const float* samples, uint32_t frame_count,
                                                     uint64_t timestamp_ns) {
    if (!context_ || !frame_ || !samples) {
        error_ = "Opus encoder is not initialized or PCM buffer is null";
        return std::nullopt;
    }
    if (frame_count != frame_samples_) {
        error_ = "Opus encoder requires exactly one 20 ms frame (960 samples at 48 kHz)";
        return std::nullopt;
    }
    if (av_frame_make_writable(frame_) < 0) {
        error_ = "Opus PCM input frame is not writable";
        return std::nullopt;
    }

    if (context_->sample_fmt == AV_SAMPLE_FMT_FLT) {
        auto* pcm = reinterpret_cast<float*>(frame_->data[0]);
        std::memcpy(pcm, samples, static_cast<size_t>(frame_count) * channels_ * sizeof(float));
    } else {
        auto* pcm = reinterpret_cast<int16_t*>(frame_->data[0]);
        for (uint32_t i = 0; i < frame_count * channels_; ++i)
            pcm[i] = static_cast<int16_t>(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f);
    }

    frame_->pts = static_cast<int64_t>(timestamp_ns * kOpusSampleRate / 1000000000ULL);
    if (avcodec_send_frame(context_, frame_) < 0) {
        error_ = "FFmpeg rejected real PCM Opus input";
        return std::nullopt;
    }

    AVPacket* packet = av_packet_alloc();
    if (!packet) {
        error_ = "could not allocate real PCM Opus packet";
        return std::nullopt;
    }
    const int result = avcodec_receive_packet(context_, packet);
    if (result < 0) {
        av_packet_free(&packet);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return std::nullopt;
        error_ = "FFmpeg failed to encode real PCM Opus frame";
        return std::nullopt;
    }

    EncodedAudio output;
    output.data.assign(packet->data, packet->data + packet->size);
    output.timestamp_samples = timestamp_ns * kOpusSampleRate / 1000000000ULL;
    av_packet_free(&packet);
    error_ = nullptr;
    return output;
}

uint32_t OpusEncoder::frame_samples() const noexcept { return frame_samples_; }

OpusDecoder::OpusDecoder(uint16_t channels) : channels_(channels) {}

OpusDecoder::~OpusDecoder() {
    if (context_) avcodec_free_context(&context_);
}

bool OpusDecoder::open() {
    if (channels_ == 0 || channels_ > 2) {
        error_ = "Opus decoder supports one or two channels";
        return false;
    }
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
    if (!codec) {
        error_ = "FFmpeg has no Opus decoder";
        return false;
    }
    context_ = avcodec_alloc_context3(codec);
    if (!context_) {
        error_ = "could not allocate Opus decoder context";
        return false;
    }
    context_->sample_rate = kOpusSampleRate;
    context_->pkt_timebase = AVRational{1, static_cast<int>(kOpusSampleRate)};
    av_channel_layout_default(&context_->ch_layout, channels_);
    if (avcodec_open2(context_, codec, nullptr) < 0) {
        error_ = "FFmpeg failed to open Opus decoder";
        return false;
    }
    error_ = nullptr;
    return true;
}

std::optional<AudioFrame> OpusDecoder::decode(const uint8_t* data, size_t size,
                                               uint64_t timestamp_samples) {
    if (!context_ || !data || size == 0 || size > static_cast<size_t>(std::numeric_limits<int>::max())) {
        error_ = "invalid Opus packet";
        return std::nullopt;
    }
    AVPacket* packet = av_packet_alloc();
    if (!packet) {
        error_ = "could not allocate Opus input packet";
        return std::nullopt;
    }
    if (av_new_packet(packet, static_cast<int>(size)) < 0) {
        av_packet_free(&packet);
        error_ = "could not allocate Opus packet payload";
        return std::nullopt;
    }
    std::memcpy(packet->data, data, size);
    packet->pts = static_cast<int64_t>(timestamp_samples);
    packet->duration = 960;
    if (avcodec_send_packet(context_, packet) < 0) {
        av_packet_free(&packet);
        error_ = "FFmpeg rejected an Opus packet";
        return std::nullopt;
    }
    av_packet_free(&packet);

    AVFrame* decoded = av_frame_alloc();
    if (!decoded) {
        error_ = "could not allocate decoded Opus frame";
        return std::nullopt;
    }
    const int result = avcodec_receive_frame(context_, decoded);
    if (result < 0) {
        av_frame_free(&decoded);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return std::nullopt;
        error_ = "FFmpeg failed to decode Opus packet";
        return std::nullopt;
    }

    const int decoded_channels = decoded->ch_layout.nb_channels;
    if (decoded->sample_rate != static_cast<int>(kOpusSampleRate) ||
        decoded_channels < 1 || decoded_channels > 2 ||
        (decoded->format != AV_SAMPLE_FMT_FLT && decoded->format != AV_SAMPLE_FMT_FLTP &&
         decoded->format != AV_SAMPLE_FMT_S16 && decoded->format != AV_SAMPLE_FMT_S16P &&
         decoded->format != AV_SAMPLE_FMT_S32 && decoded->format != AV_SAMPLE_FMT_S32P &&
         decoded->format != AV_SAMPLE_FMT_DBL && decoded->format != AV_SAMPLE_FMT_DBLP)) {
        av_frame_free(&decoded);
        error_ = "unsupported decoded Opus sample format, rate, or channel count";
        return std::nullopt;
    }

    auto samples = std::make_shared<std::vector<float>>(
        static_cast<size_t>(decoded->nb_samples) * decoded_channels);
    for (uint32_t sample = 0; sample < static_cast<uint32_t>(decoded->nb_samples); ++sample)
        for (uint16_t channel = 0; channel < static_cast<uint16_t>(decoded_channels); ++channel)
            (*samples)[static_cast<size_t>(sample) * decoded_channels + channel] =
                read_sample(decoded, sample, channel, decoded_channels);

    AudioFrame output;
    output.sample_rate = kOpusSampleRate;
    output.channels = static_cast<uint16_t>(decoded_channels);
    output.frame_count = static_cast<uint32_t>(decoded->nb_samples);
    output.timestamp_ns = timestamp_samples * 1000000000ULL / kOpusSampleRate;
    output.samples = std::move(samples);
    av_frame_free(&decoded);
    error_ = nullptr;
    return output;
}

} // namespace wicam::media
