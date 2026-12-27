#pragma once

#include "wicam/media/video_frame.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wicam::media {

struct YuyvFrame {
    uint32_t width{0};
    uint32_t height{0};
    uint32_t stride{0};
    uint64_t timestamp_ns{0};
    std::vector<uint8_t> bytes;
};

bool convert_to_yuyv(const VideoFrame& source, uint32_t width, uint32_t height,
                     uint32_t stride, size_t size_image, YuyvFrame& destination,
                     std::string& error);

class YuyvConverter {
public:
    YuyvConverter() = default;
    ~YuyvConverter();
    YuyvConverter(const YuyvConverter&) = delete;
    YuyvConverter& operator=(const YuyvConverter&) = delete;

    bool convert(const VideoFrame& source, uint32_t width, uint32_t height,
                 uint32_t stride, size_t size_image, YuyvFrame& destination,
                 std::string& error);

private:
    void* context_{nullptr};
};

class VideoFrameSink {
public:
    virtual ~VideoFrameSink() = default;
    virtual bool write(const VideoFrame& frame, std::string& error) = 0;
};

class AsyncFrameOutput {
public:
    struct Metrics {
        uint64_t submitted{0};
        uint64_t written{0};
        uint64_t dropped{0};
        uint64_t failed{0};
        size_t queue_depth{0};
    };

    explicit AsyncFrameOutput(std::shared_ptr<VideoFrameSink> sink, size_t capacity = 3);
    ~AsyncFrameOutput();

    AsyncFrameOutput(const AsyncFrameOutput&) = delete;
    AsyncFrameOutput& operator=(const AsyncFrameOutput&) = delete;

    bool start();
    bool submit(VideoFrame frame);
    void stop();
    Metrics metrics() const;
    std::string last_error() const;

private:
    void run();

    std::shared_ptr<VideoFrameSink> sink_;
    const size_t capacity_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<VideoFrame> queue_;
    std::thread worker_;
    bool running_{false};
    Metrics metrics_;
    std::string last_error_;
};

} // namespace wicam::media
