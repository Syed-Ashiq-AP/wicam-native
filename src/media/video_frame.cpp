#include "wicam/media/video_frame.hpp"

namespace wicam::media {

bool VideoFrame::valid() const noexcept {
    if (!owner || width == 0 || height == 0 || (width & 1u) || (height & 1u)) return false;
    if (pixel_format != PixelFormat::Yuv420p) return false;

    const uint32_t expected_row_bytes[3]{width, width / 2, width / 2};
    const uint32_t expected_rows[3]{height, height / 2, height / 2};
    for (size_t plane = 0; plane < planes.size(); ++plane) {
        const auto& item = planes[plane];
        const uint64_t absolute_stride = item.stride < 0
            ? static_cast<uint64_t>(-static_cast<int64_t>(item.stride))
            : static_cast<uint64_t>(item.stride);
        if (!item.data || item.row_bytes < expected_row_bytes[plane] ||
            item.rows < expected_rows[plane] ||
            absolute_stride < item.row_bytes) return false;
    }
    return true;
}

} // namespace wicam::media
