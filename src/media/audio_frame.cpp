#include "wicam/media/audio_frame.hpp"

#include <limits>

namespace wicam::media {

bool AudioFrame::valid() const noexcept {
    if (!samples || sample_rate == 0 || channels == 0 || channels > 2 || frame_count == 0 ||
        sample_format != AudioSampleFormat::Float32Interleaved) return false;
    const uint64_t expected = static_cast<uint64_t>(frame_count) * channels;
    return expected <= std::numeric_limits<size_t>::max() && samples->size() == expected;
}

} // namespace wicam::media
