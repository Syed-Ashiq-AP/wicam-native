#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace wicam::media {

enum class PixelFormat : uint8_t {
    Yuv420p
};

struct VideoPlane {
    const uint8_t* data{nullptr};
    int32_t stride{0};
    uint32_t row_bytes{0};
    uint32_t rows{0};
};

struct VideoFrame {
    uint32_t width{0};
    uint32_t height{0};
    PixelFormat pixel_format{PixelFormat::Yuv420p};
    std::array<VideoPlane, 3> planes{};
    uint64_t timestamp_ns{0};
    std::shared_ptr<const void> owner;

    bool valid() const noexcept;
};

} // namespace wicam::media
