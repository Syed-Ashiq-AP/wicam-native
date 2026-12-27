#include "wicam/media/h264.hpp"

#include <cstring>

namespace wicam::media {

H264Encoder::H264Encoder(uint32_t width, uint32_t height, uint32_t fps)
    : width_(width), height_(height), fps_(fps) {}

H264Encoder::~H264Encoder() {
    if (frame_) av_frame_free(&frame_);
    if (context_) avcodec_free_context(&context_);
}

bool H264Encoder::open() {
    const AVCodec* codec = avcodec_find_encoder_by_name("libx264");
    if (!codec) codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) return false;
    context_ = avcodec_alloc_context3(codec);
    if (!context_) return false;
    context_->width = static_cast<int>(width_);
    context_->height = static_cast<int>(height_);
    context_->pix_fmt = AV_PIX_FMT_YUV420P;
    context_->time_base = AVRational{1, static_cast<int>(fps_)};
    context_->framerate = AVRational{static_cast<int>(fps_), 1};
    context_->gop_size = 30;
    context_->max_b_frames = 0;
    context_->bit_rate = 2500000;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "preset", "ultrafast", 0);
    av_dict_set(&options, "tune", "zerolatency", 0);
    av_dict_set(&options, "x264-params", "repeat-headers=1:annexb=1:scenecut=0", 0);
    const int open_result = avcodec_open2(context_, codec, &options);
    av_dict_free(&options);
    if (open_result < 0) return false;

    frame_ = av_frame_alloc();
    if (!frame_) return false;
    frame_->format = AV_PIX_FMT_YUV420P;
    frame_->width = static_cast<int>(width_);
    frame_->height = static_cast<int>(height_);
    if (av_frame_get_buffer(frame_, 32) < 0) return false;
    return true;
}

std::optional<EncodedVideo> H264Encoder::encode_frame(const VideoFrame& frame) {
    if (!context_ || !frame_) return std::nullopt;
    if (!frame.valid() || frame.width != width_ || frame.height != height_) return std::nullopt;
    if (av_frame_make_writable(frame_) < 0) return std::nullopt;

    for (uint32_t y = 0; y < height_; ++y) {
        std::memcpy(frame_->data[0] + y * frame_->linesize[0],
                    frame.planes[0].data + y * frame.planes[0].stride, width_);
    }
    for (uint32_t y = 0; y < height_ / 2; ++y) {
        std::memcpy(frame_->data[1] + y * frame_->linesize[1],
                    frame.planes[1].data + y * frame.planes[1].stride, width_ / 2);
        std::memcpy(frame_->data[2] + y * frame_->linesize[2],
                    frame.planes[2].data + y * frame.planes[2].stride, width_ / 2);
    }

    frame_->pts = static_cast<int64_t>(frame.timestamp_ns * fps_ / 1000000000ULL);
    if (avcodec_send_frame(context_, frame_) < 0) return std::nullopt;

    AVPacket* packet = av_packet_alloc();
    if (!packet) return std::nullopt;
    const int result = avcodec_receive_packet(context_, packet);
    if (result < 0) {
        av_packet_free(&packet);
        return std::nullopt;
    }

    EncodedVideo output;
    output.data.assign(packet->data, packet->data + packet->size);
    output.timestamp_ns = frame.timestamp_ns;
    output.keyframe = (packet->flags & AV_PKT_FLAG_KEY) != 0;
    av_packet_free(&packet);
    return output;
}

std::optional<EncodedVideo> H264Encoder::encode_synthetic(uint64_t frame_index) {
    if (!context_ || !frame_) return std::nullopt;
    if (av_frame_make_writable(frame_) < 0) return std::nullopt;

    const uint32_t xphase = static_cast<uint32_t>(frame_index % width_);
    for (uint32_t y = 0; y < height_; ++y) {
        uint8_t* row = frame_->data[0] + y * frame_->linesize[0];
        for (uint32_t x = 0; x < width_; ++x) {
            row[x] = static_cast<uint8_t>((((x + xphase) * 255u) / width_) & 0xff);
        }
    }
    for (uint32_t y = 0; y < height_ / 2; ++y) {
        uint8_t* u = frame_->data[1] + y * frame_->linesize[1];
        uint8_t* v = frame_->data[2] + y * frame_->linesize[2];
        for (uint32_t x = 0; x < width_ / 2; ++x) {
            u[x] = static_cast<uint8_t>(128 + ((x + frame_index) & 63));
            v[x] = static_cast<uint8_t>(128 + ((y + frame_index) & 63));
        }
    }

    frame_->pts = static_cast<int64_t>(frame_index);
    if (avcodec_send_frame(context_, frame_) < 0) return std::nullopt;

    AVPacket* packet = av_packet_alloc();
    if (!packet) return std::nullopt;
    int result = avcodec_receive_packet(context_, packet);
    if (result < 0) {
        av_packet_free(&packet);
        return std::nullopt;
    }

    EncodedVideo output;
    output.data.assign(packet->data, packet->data + packet->size);
    output.timestamp_ns = frame_index * 1000000000ULL / fps_;
    output.keyframe = (packet->flags & AV_PKT_FLAG_KEY) != 0;
    av_packet_free(&packet);
    return output;
}

H264Decoder::H264Decoder() = default;
H264Decoder::~H264Decoder() {
    if (context_) avcodec_free_context(&context_);
}

bool H264Decoder::open() {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return false;
    context_ = avcodec_alloc_context3(codec);
    if (!context_) return false;
    if (avcodec_open2(context_, codec, nullptr) < 0) return false;
    return true;
}

std::optional<VideoFrame> H264Decoder::decode(const uint8_t* data, size_t size, uint64_t timestamp_ns) {
    if (!context_ || !data || size == 0) return std::nullopt;
    AVPacket* packet = av_packet_alloc();
    if (!packet) return std::nullopt;
    if (av_new_packet(packet, static_cast<int>(size)) < 0) {
        av_packet_free(&packet);
        return std::nullopt;
    }
    std::memcpy(packet->data, data, size);
    if (avcodec_send_packet(context_, packet) < 0) {
        av_packet_free(&packet);
        return std::nullopt;
    }

    AVFrame* frame = av_frame_alloc();
    if (!frame) {
        av_packet_free(&packet);
        return std::nullopt;
    }
    int result = avcodec_receive_frame(context_, frame);
    av_packet_free(&packet);
    if (result < 0) {
        av_frame_free(&frame);
        return std::nullopt;
    }

    if (frame->format != AV_PIX_FMT_YUV420P) {
        av_frame_free(&frame);
        return std::nullopt;
    }

    VideoFrame output;
    output.width = static_cast<uint32_t>(frame->width);
    output.height = static_cast<uint32_t>(frame->height);
    output.timestamp_ns = timestamp_ns;
    output.planes = {{
        {frame->data[0], frame->linesize[0], output.width, output.height},
        {frame->data[1], frame->linesize[1], output.width / 2, output.height / 2},
        {frame->data[2], frame->linesize[2], output.width / 2, output.height / 2}
    }};
    output.owner = std::shared_ptr<const void>(frame, [](const void* pointer) {
        AVFrame* owned = const_cast<AVFrame*>(static_cast<const AVFrame*>(pointer));
        av_frame_free(&owned);
    });
    if (!output.valid()) return std::nullopt;
    return output;
}

} // namespace wicam::media
