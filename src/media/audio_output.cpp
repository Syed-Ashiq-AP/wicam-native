#include "wicam/media/audio_output.hpp"

#include <iostream>
#include <utility>

namespace wicam::media {

AsyncAudioOutput::AsyncAudioOutput(std::shared_ptr<AudioFrameSink> sink,
                                   size_t maximum_queued_frames)
    : sink_(std::move(sink)), maximum_queued_frames_(maximum_queued_frames) {}

AsyncAudioOutput::~AsyncAudioOutput() { stop(); }

bool AsyncAudioOutput::start() {
    std::lock_guard lock(mutex_);
    if (running_ || !sink_ || maximum_queued_frames_ == 0) return false;
    running_ = true;
    worker_ = std::thread(&AsyncAudioOutput::run, this);
    return true;
}

bool AsyncAudioOutput::submit(AudioFrame frame) {
    if (!frame.valid() || frame.frame_count > maximum_queued_frames_) {
        std::lock_guard lock(mutex_);
        ++metrics_.failed_frames;
        last_error_ = "refused invalid audio frame or frame larger than queue capacity";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!running_) return false;
    metrics_.submitted_frames += frame.frame_count;
    while (!queue_.empty() && queued_frames_ + frame.frame_count > maximum_queued_frames_) {
        queued_frames_ -= queue_.front().frame_count;
        metrics_.dropped_frames += queue_.front().frame_count;
        queue_.pop_front();
    }
    queued_frames_ += frame.frame_count;
    queue_.push_back(std::move(frame));
    metrics_.queue_frames = queued_frames_;
    ready_.notify_one();
    return true;
}

void AsyncAudioOutput::stop() {
    {
        std::lock_guard lock(mutex_);
        if (!running_ && !worker_.joinable()) return;
        running_ = false;
    }
    ready_.notify_all();
    if (worker_.joinable()) worker_.join();
}

AsyncAudioOutput::Metrics AsyncAudioOutput::metrics() const {
    std::lock_guard lock(mutex_);
    Metrics result = metrics_;
    result.queue_frames = queued_frames_;
    return result;
}

std::string AsyncAudioOutput::last_error() const {
    std::lock_guard lock(mutex_);
    return last_error_;
}

void AsyncAudioOutput::run() {
    for (;;) {
        AudioFrame frame;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (queue_.empty() && !running_) return;
            frame = std::move(queue_.front());
            queued_frames_ -= frame.frame_count;
            queue_.pop_front();
            metrics_.queue_frames = queued_frames_;
        }

        std::string error;
        if (sink_->write(frame, error)) {
            std::lock_guard lock(mutex_);
            metrics_.written_frames += frame.frame_count;
        } else {
            const std::string failure = error.empty() ? "audio frame sink write failed" : error;
            bool new_failure = false;
            {
                std::lock_guard lock(mutex_);
                metrics_.failed_frames += frame.frame_count;
                new_failure = last_error_ != failure;
                last_error_ = failure;
            }
            if (new_failure) std::cerr << "audio output write failed: " << failure << '\n';
        }
    }
}

} // namespace wicam::media
