#pragma once

#include "wicam/media/frame_output.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace wicam::linux {

class V4L2Writer {
public:
    V4L2Writer(std::string device, uint32_t width, uint32_t height);
    ~V4L2Writer();

    V4L2Writer(const V4L2Writer&) = delete;
    V4L2Writer& operator=(const V4L2Writer&) = delete;

    bool open();
    void close();
    bool write_yuyv(const uint8_t* pixels, size_t size, uint32_t source_stride = 0);

    uint32_t width() const noexcept { return width_; }
    uint32_t height() const noexcept { return height_; }
    uint32_t bytes_per_line() const noexcept { return bytes_per_line_; }
    size_t size_image() const noexcept { return size_image_; }
    const std::string& error() const noexcept { return error_; }

private:
    bool fail(const std::string& message);

    std::string device_;
    uint32_t width_;
    uint32_t height_;
    uint32_t bytes_per_line_{0};
    size_t size_image_{0};
    int fd_{-1};
    std::string error_;
};

class V4L2FrameSink final : public wicam::media::VideoFrameSink {
public:
    V4L2FrameSink(std::string device, uint32_t width, uint32_t height);

    bool open();
    bool write(const wicam::media::VideoFrame& frame, std::string& error) override;
    const std::string& error() const noexcept { return writer_.error(); }
    uint32_t width() const noexcept { return writer_.width(); }
    uint32_t height() const noexcept { return writer_.height(); }
    uint32_t bytes_per_line() const noexcept { return writer_.bytes_per_line(); }
    size_t size_image() const noexcept { return writer_.size_image(); }

private:
    V4L2Writer writer_;
    wicam::media::YuyvConverter converter_;
};

} // namespace wicam::linux
