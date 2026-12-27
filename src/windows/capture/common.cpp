#include "wicam/windows/capture.hpp"

#include <algorithm>

namespace wicam::windows {

std::optional<CaptureDevice> select_device(const std::vector<CaptureDevice>& devices,
                                           std::string_view id) {
    if (!id.empty()) {
        for (const auto& device : devices)
            if (device.id == id) return device;
    }
    for (const auto& device : devices)
        if (device.is_default) return device;
    return devices.empty() ? std::nullopt : std::optional<CaptureDevice>{devices.front()};
}

wicam::media::AudioFrame convert_audio_samples(const float* input, uint32_t input_frames,
                                               uint32_t source_rate, uint16_t source_channels,
                                               uint32_t target_rate, uint16_t target_channels,
                                               uint64_t timestamp_ns) {
    wicam::media::AudioFrame output;
    if (!input || input_frames == 0 || source_rate == 0 || target_rate == 0 ||
        source_channels == 0 || target_channels == 0 || target_channels > 2) return output;
    const uint32_t output_frames = static_cast<uint32_t>(
        (static_cast<uint64_t>(input_frames) * target_rate + source_rate - 1) / source_rate);
    auto samples = std::make_shared<std::vector<float>>(static_cast<size_t>(output_frames) * target_channels);
    for (uint32_t frame = 0; frame < output_frames; ++frame) {
        const double position = static_cast<double>(frame) * source_rate / target_rate;
        const uint32_t first = std::min(static_cast<uint32_t>(position), input_frames - 1);
        const uint32_t second = std::min(first + 1, input_frames - 1);
        const float fraction = static_cast<float>(position - first);
        auto value = [&](uint32_t source_frame, uint16_t channel) {
            return input[static_cast<size_t>(source_frame) * source_channels + channel];
        };
        for (uint16_t channel = 0; channel < target_channels; ++channel) {
            auto interpolate = [&](uint16_t source_channel) {
                const float a = value(first, source_channel), b = value(second, source_channel);
                return a + (b - a) * fraction;
            };
            float sample;
            if (target_channels == 1 && source_channels > 1)
                sample = (interpolate(0) + interpolate(1)) * 0.5f;
            else sample = interpolate(source_channels == 1 ? 0 : std::min<uint16_t>(channel, source_channels - 1));
            (*samples)[static_cast<size_t>(frame) * target_channels + channel] = sample;
        }
    }
    output.sample_rate = target_rate;
    output.channels = target_channels;
    output.sample_format = wicam::media::AudioSampleFormat::Float32Interleaved;
    output.frame_count = output_frames;
    output.timestamp_ns = timestamp_ns;
    output.samples = std::move(samples);
    return output;
}

} // namespace wicam::windows
