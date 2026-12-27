#include "wicam/media/frame_output.hpp"

extern "C" {
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <iostream>
#include <limits>

namespace wicam::media {

bool convert_to_yuyv(const VideoFrame& source, uint32_t width, uint32_t height,
                     uint32_t stride, size_t size_image, YuyvFrame& destination,
                     std::string& error) {
    YuyvConverter converter;
    return converter.convert(source, width, height, stride, size_image, destination, error);
}

YuyvConverter::~YuyvConverter() {
    if (context_) sws_freeContext(static_cast<SwsContext*>(context_));
}

bool YuyvConverter::convert(const VideoFrame& source, uint32_t width, uint32_t height,
                            uint32_t stride, size_t size_image, YuyvFrame& destination,
                            std::string& error) {
    if (!source.valid()) {
        error = "invalid source frame or unsupported pixel format";
        return false;
    }
    if (width == 0 || height == 0 || (width & 1u) || stride < width * 2u) {
        error = "invalid YUYV output dimensions or stride";
        return false;
    }
    const uint64_t required = static_cast<uint64_t>(stride) * height;
    if (required > std::numeric_limits<size_t>::max() || size_image < required) {
        error = "V4L2 sizeimage is smaller than stride times height";
        return false;
    }

    context_ = sws_getCachedContext(static_cast<SwsContext*>(context_),
        static_cast<int>(source.width), static_cast<int>(source.height), AV_PIX_FMT_YUV420P,
        static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_YUYV422,
        SWS_BILINEAR, nullptr, nullptr, nullptr);
    auto* context = static_cast<SwsContext*>(context_);
    if (!context) {
        error = "libswscale could not create YUV420P-to-YUYV conversion";
        return false;
    }

    const uint8_t* source_planes[4]{source.planes[0].data, source.planes[1].data,
                                    source.planes[2].data, nullptr};
    const int source_strides[4]{source.planes[0].stride, source.planes[1].stride,
                                source.planes[2].stride, 0};
    destination.bytes.assign(size_image, 0);
    uint8_t* destination_planes[4]{destination.bytes.data(), nullptr, nullptr, nullptr};
    int destination_strides[4]{static_cast<int>(stride), 0, 0, 0};
    const int rows = sws_scale(context, source_planes, source_strides, 0,
                               static_cast<int>(source.height), destination_planes,
                               destination_strides);
    if (rows != static_cast<int>(height)) {
        error = "libswscale did not produce the requested output height";
        destination.bytes.clear();
        return false;
    }

    destination.width = width;
    destination.height = height;
    destination.stride = stride;
    destination.timestamp_ns = source.timestamp_ns;
    error.clear();
    return true;
}

AsyncFrameOutput::AsyncFrameOutput(std::shared_ptr<VideoFrameSink> sink, size_t capacity)
    : sink_(std::move(sink)), capacity_(std::max<size_t>(1, capacity)) {}

AsyncFrameOutput::~AsyncFrameOutput() { stop(); }

bool AsyncFrameOutput::start() {
    std::lock_guard lock(mutex_);
    if (running_ || !sink_) return false;
    running_ = true;
    worker_ = std::thread(&AsyncFrameOutput::run, this);
    return true;
}

bool AsyncFrameOutput::submit(VideoFrame frame) {
    if (!frame.valid()) {
        std::lock_guard lock(mutex_);
        ++metrics_.failed;
        last_error_ = "refused invalid decoded video frame";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!running_) return false;
    ++metrics_.submitted;
    if (queue_.size() == capacity_) {
        queue_.pop_front();
        ++metrics_.dropped;
    }
    queue_.push_back(std::move(frame));
    metrics_.queue_depth = queue_.size();
    ready_.notify_one();
    return true;
}

void AsyncFrameOutput::stop() {
    {
        std::lock_guard lock(mutex_);
        if (!running_ && !worker_.joinable()) return;
        running_ = false;
    }
    ready_.notify_all();
    if (worker_.joinable()) worker_.join();
}

AsyncFrameOutput::Metrics AsyncFrameOutput::metrics() const {
    std::lock_guard lock(mutex_);
    Metrics result = metrics_;
    result.queue_depth = queue_.size();
    return result;
}

std::string AsyncFrameOutput::last_error() const {
    std::lock_guard lock(mutex_);
    return last_error_;
}

void AsyncFrameOutput::run() {
    for (;;) {
        VideoFrame frame;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (queue_.empty() && !running_) return;
            frame = std::move(queue_.front());
            queue_.pop_front();
            metrics_.queue_depth = queue_.size();
        }

        std::string error;
        if (sink_->write(frame, error)) {
            std::lock_guard lock(mutex_);
            ++metrics_.written;
        } else {
            const std::string failure = error.empty() ? "video frame sink write failed" : error;
            bool new_failure = false;
            {
                std::lock_guard lock(mutex_);
                ++metrics_.failed;
                new_failure = last_error_ != failure;
                last_error_ = failure;
            }
            if (new_failure) std::cerr << "video output write failed: " << failure << '\n';
        }
    }
}

} // namespace wicam::media
