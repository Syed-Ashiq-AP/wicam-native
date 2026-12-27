#pragma once

#include "wicam/media/audio_output.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace wicam::linux {

class PipeWireAudioSource final : public wicam::media::AudioFrameSink {
public:
    struct Options {
        uint32_t sample_rate{48000};
        uint16_t channels{1};
        uint32_t ring_buffer_ms{100};
        std::string node_name{"wicam_microphone"};
        std::string node_description{"WiCam Virtual Microphone"};
    };

    PipeWireAudioSource();
    explicit PipeWireAudioSource(Options options);
    ~PipeWireAudioSource();

    PipeWireAudioSource(const PipeWireAudioSource&) = delete;
    PipeWireAudioSource& operator=(const PipeWireAudioSource&) = delete;

    bool open();
    void close();
    bool write(const wicam::media::AudioFrame& frame, std::string& error) override;

    uint64_t underruns() const noexcept;
    uint64_t dropped_frames() const noexcept;
    uint64_t process_callbacks() const noexcept;
    bool is_driving() const noexcept;
    uint32_t node_id() const noexcept;
    std::string error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace wicam::linux
