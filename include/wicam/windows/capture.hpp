#pragma once

#include "wicam/media/audio_frame.hpp"
#include "wicam/media/video_frame.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wicam::windows {

struct CaptureDevice {
    std::string name;
    std::string id;
    bool is_default{false};
};

struct CaptureOptions {
    std::string device_id;
    uint32_t width{1280};
    uint32_t height{720};
    uint32_t fps{30};
};

struct AudioCaptureOptions {
    std::string device_id;
    uint32_t sample_rate{48000};
    uint16_t channels{1};
};

using VideoCaptureCallback = std::function<void(wicam::media::VideoFrame)>;
using AudioCaptureCallback = std::function<void(wicam::media::AudioFrame)>;

class VideoCapture {
public:
    virtual ~VideoCapture() = default;
    virtual bool start(const CaptureOptions& options, VideoCaptureCallback callback) = 0;
    virtual void stop() = 0;
    virtual bool is_running() const = 0;
    virtual std::optional<std::string> last_error() const = 0;
};

class AudioCapture {
public:
    virtual ~AudioCapture() = default;
    virtual bool start(const AudioCaptureOptions& options, AudioCaptureCallback callback) = 0;
    virtual void stop() = 0;
    virtual bool is_running() const = 0;
    virtual std::optional<std::string> last_error() const = 0;
};

std::vector<CaptureDevice> enumerate_video_devices();
std::vector<CaptureDevice> enumerate_audio_devices();
std::optional<CaptureDevice> select_device(const std::vector<CaptureDevice>& devices,
                                           std::string_view id);

} // namespace wicam::windows
