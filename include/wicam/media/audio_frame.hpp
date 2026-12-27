#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace wicam::media {

enum class AudioSampleFormat : uint8_t {
    Float32Interleaved
};

struct AudioFrame {
    uint32_t sample_rate{0};
    uint16_t channels{0};
    AudioSampleFormat sample_format{AudioSampleFormat::Float32Interleaved};
    uint32_t frame_count{0};
    uint64_t timestamp_ns{0};
    std::shared_ptr<const std::vector<float>> samples;

    bool valid() const noexcept;
};

} // namespace wicam::media
