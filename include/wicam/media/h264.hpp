#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "wicam/media/video_frame.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}

namespace wicam::media {

struct EncodedVideo {
    std::vector<uint8_t> data;
    uint64_t timestamp_ns{0};
    bool keyframe{false};
};

class H264Encoder {
public:
    H264Encoder(uint32_t width, uint32_t height, uint32_t fps);
    ~H264Encoder();

    bool open();
    std::optional<EncodedVideo> encode_synthetic(uint64_t frame_index);
    std::optional<EncodedVideo> encode_frame(const VideoFrame& frame);

private:
    uint32_t width_; uint32_t height_; uint32_t fps_;
    AVCodecContext* context_{nullptr};
    AVFrame* frame_{nullptr};
};

class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();

    bool open();
    std::optional<VideoFrame> decode(const uint8_t* data, size_t size, uint64_t timestamp_ns = 0);

private:
    AVCodecContext* context_{nullptr};
};

} // namespace wicam::media
