#pragma once

#include "wicam/media/audio_frame.hpp"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace wicam::media {

class AudioFrameSink {
public:
    virtual ~AudioFrameSink() = default;
    virtual bool write(const AudioFrame& frame, std::string& error) = 0;
};

class AsyncAudioOutput {
public:
    struct Metrics {
        uint64_t submitted_frames{0};
        uint64_t written_frames{0};
        uint64_t dropped_frames{0};
        uint64_t failed_frames{0};
        size_t queue_frames{0};
    };

    explicit AsyncAudioOutput(std::shared_ptr<AudioFrameSink> sink,
                              size_t maximum_queued_frames = 4800);
    ~AsyncAudioOutput();

    AsyncAudioOutput(const AsyncAudioOutput&) = delete;
    AsyncAudioOutput& operator=(const AsyncAudioOutput&) = delete;

    bool start();
    bool submit(AudioFrame frame);
    void stop();
    Metrics metrics() const;
    std::string last_error() const;

private:
    void run();

    std::shared_ptr<AudioFrameSink> sink_;
    const size_t maximum_queued_frames_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<AudioFrame> queue_;
    size_t queued_frames_{0};
    std::thread worker_;
    bool running_{false};
    Metrics metrics_;
    std::string last_error_;
};

} // namespace wicam::media
