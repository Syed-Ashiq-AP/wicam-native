#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "wicam/media/audio_frame.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}

namespace wicam::media {

struct EncodedAudio {
    std::vector<uint8_t> data;
    uint64_t timestamp_samples{0};
};

class OpusEncoder {
public:
    explicit OpusEncoder(uint16_t channels = 1);
    ~OpusEncoder();

    OpusEncoder(const OpusEncoder&) = delete;
    OpusEncoder& operator=(const OpusEncoder&) = delete;

    bool open();
    std::optional<EncodedAudio> encode_test_tone(uint64_t frame_index);
    std::optional<EncodedAudio> encode_pcm(const float* samples, uint32_t frame_count,
                                           uint64_t timestamp_ns);
    uint32_t frame_samples() const noexcept;
    const char* error() const noexcept { return error_; }

private:
    uint16_t channels_;
    uint32_t frame_samples_{0};
    AVCodecContext* context_{nullptr};
    AVFrame* frame_{nullptr};
    const char* error_{nullptr};
};

class OpusDecoder {
public:
    explicit OpusDecoder(uint16_t channels = 1);
    ~OpusDecoder();

    OpusDecoder(const OpusDecoder&) = delete;
    OpusDecoder& operator=(const OpusDecoder&) = delete;

    bool open();
    std::optional<AudioFrame> decode(const uint8_t* data, size_t size,
                                     uint64_t timestamp_samples);
    const char* error() const noexcept { return error_; }

private:
    uint16_t channels_;
    AVCodecContext* context_{nullptr};
    const char* error_{nullptr};
};

} // namespace wicam::media
