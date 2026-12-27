#include <gtest/gtest.h>

#include "wicam/media/opus.hpp"
#include "wicam/media/audio_output.hpp"

#include <cmath>
#include <condition_variable>
#include <cmath>
#include <mutex>
#include <vector>

using namespace std::chrono_literals;

namespace {

wicam::media::AudioFrame make_test_audio(uint32_t frames, uint64_t timestamp) {
    auto values = std::make_shared<std::vector<float>>(frames, 0.125f);
    wicam::media::AudioFrame output;
    output.sample_rate = 48000;
    output.channels = 1;
    output.frame_count = frames;
    output.timestamp_ns = timestamp;
    output.samples = values;
    return output;
}

class AudioCaptureSink final : public wicam::media::AudioFrameSink {
public:
    bool write(const wicam::media::AudioFrame& frame, std::string&) override {
        std::lock_guard lock(mutex);
        received.push_back(frame);
        written.notify_all();
        return true;
    }

    bool wait_for_frame() {
        std::unique_lock lock(mutex);
        return written.wait_for(lock, 2s, [&] { return !received.empty(); });
    }

    std::mutex mutex;
    std::condition_variable written;
    std::vector<wicam::media::AudioFrame> received;
};

class AudioGateSink final : public wicam::media::AudioFrameSink {
public:
    bool write(const wicam::media::AudioFrame& frame, std::string&) override {
        std::unique_lock lock(mutex);
        entered = true;
        entered_cv.notify_all();
        release_cv.wait(lock, [&] { return released; });
        timestamps.push_back(frame.timestamp_ns);
        return true;
    }

    bool wait_until_entered() {
        std::unique_lock lock(mutex);
        return entered_cv.wait_for(lock, 2s, [&] { return entered; });
    }

    void release() {
        std::lock_guard lock(mutex);
        released = true;
        release_cv.notify_all();
    }

    std::mutex mutex;
    std::condition_variable entered_cv;
    std::condition_variable release_cv;
    bool entered{false};
    bool released{false};
    std::vector<uint64_t> timestamps;
};

} // namespace

TEST(AudioTransport, OpusMono48kEncodesAndDecodesActualSamples) {
    wicam::media::OpusEncoder encoder(1);
    ASSERT_TRUE(encoder.open()) << (encoder.error() ? encoder.error() : "unknown encoder error");
    EXPECT_EQ(encoder.frame_samples(), 960u);

    wicam::media::OpusDecoder decoder(1);
    ASSERT_TRUE(decoder.open()) << (decoder.error() ? decoder.error() : "unknown decoder error");

    std::optional<wicam::media::AudioFrame> decoded;
    uint64_t packet_timestamp = 0;
    for (uint64_t packet_index = 0; packet_index < 4 && !decoded; ++packet_index) {
        auto encoded = encoder.encode_test_tone(packet_index);
        if (!encoded) continue;
        ASSERT_FALSE(encoded->data.empty());
        packet_timestamp = encoded->timestamp_samples;
        decoded = decoder.decode(encoded->data.data(), encoded->data.size(), packet_timestamp);
    }

    ASSERT_TRUE(decoded.has_value());
    ASSERT_TRUE(decoded->valid());
    EXPECT_EQ(decoded->sample_rate, 48000u);
    EXPECT_EQ(decoded->channels, 1u);
    EXPECT_EQ(decoded->frame_count, 960u);
    EXPECT_EQ(decoded->timestamp_ns, packet_timestamp * 1000000000ULL / 48000);

    double energy = 0.0;
    for (float sample : *decoded->samples) energy += sample * sample;
    const double rms = std::sqrt(energy / decoded->samples->size());
    EXPECT_GT(rms, 0.03);
    EXPECT_LT(rms, 0.3);
}

TEST(AudioTransport, OpusStereo48kSupported) {
    wicam::media::OpusEncoder encoder(2);
    ASSERT_TRUE(encoder.open()) << (encoder.error() ? encoder.error() : "unknown encoder error");
    wicam::media::OpusDecoder decoder(2);
    ASSERT_TRUE(decoder.open()) << (decoder.error() ? decoder.error() : "unknown decoder error");

    std::optional<wicam::media::AudioFrame> decoded;
    for (uint64_t packet_index = 0; packet_index < 4 && !decoded; ++packet_index) {
        auto encoded = encoder.encode_test_tone(packet_index);
        if (encoded)
            decoded = decoder.decode(encoded->data.data(), encoded->data.size(), encoded->timestamp_samples);
    }
    ASSERT_TRUE(decoded.has_value());
    EXPECT_TRUE(decoded->valid());
    EXPECT_EQ(decoded->sample_rate, 48000u);
    EXPECT_EQ(decoded->channels, 2u);
    EXPECT_EQ(decoded->frame_count, 960u);
}

TEST(AudioOutput, DecodedOpusSamplesReachMockSink) {
    wicam::media::OpusEncoder encoder(1);
    ASSERT_TRUE(encoder.open());
    wicam::media::OpusDecoder decoder(1);
    ASSERT_TRUE(decoder.open());
    std::optional<wicam::media::AudioFrame> decoded;
    for (uint64_t index = 0; index < 4 && !decoded; ++index) {
        auto packet = encoder.encode_test_tone(index);
        if (packet) decoded = decoder.decode(packet->data.data(), packet->data.size(), packet->timestamp_samples);
    }
    ASSERT_TRUE(decoded.has_value());

    auto sink = std::make_shared<AudioCaptureSink>();
    wicam::media::AsyncAudioOutput output(sink, 4800);
    ASSERT_TRUE(output.start());
    ASSERT_TRUE(output.submit(std::move(*decoded)));
    ASSERT_TRUE(sink->wait_for_frame());
    output.stop();
    ASSERT_EQ(sink->received.size(), 1u);
    EXPECT_TRUE(sink->received[0].valid());
    EXPECT_EQ(sink->received[0].sample_rate, 48000u);
    EXPECT_EQ(sink->received[0].frame_count, 960u);
    double energy = 0.0;
    for (float sample : *sink->received[0].samples) energy += sample * sample;
    EXPECT_GT(std::sqrt(energy / sink->received[0].samples->size()), 0.03);
}

TEST(AudioOutput, QueueRemainsBoundedAndDropsOldAudioUnderBackpressure) {
    auto sink = std::make_shared<AudioGateSink>();
    wicam::media::AsyncAudioOutput output(sink, 960);
    ASSERT_TRUE(output.start());
    ASSERT_TRUE(output.submit(make_test_audio(960, 1)));
    ASSERT_TRUE(sink->wait_until_entered());
    ASSERT_TRUE(output.submit(make_test_audio(480, 2)));
    ASSERT_TRUE(output.submit(make_test_audio(480, 3)));
    ASSERT_TRUE(output.submit(make_test_audio(480, 4)));
    EXPECT_EQ(output.metrics().dropped_frames, 480u);
    EXPECT_EQ(output.metrics().queue_frames, 960u);

    sink->release();
    output.stop();
    EXPECT_EQ(output.metrics().written_frames, 1920u);
    ASSERT_EQ(sink->timestamps.size(), 3u);
    EXPECT_EQ(sink->timestamps[1], 3u);
    EXPECT_EQ(sink->timestamps[2], 4u);
}

TEST(AudioTransport, RealPcmInputEncodesAt48k) {
    wicam::media::OpusEncoder encoder(1);
    ASSERT_TRUE(encoder.open());

    std::vector<float> pcm(960, 0.0f);
    for (size_t i = 0; i < pcm.size(); ++i)
        pcm[i] = 0.1f * std::sin(2.0 * 3.141592653589793 * 440.0 * i / 48000.0);
    auto encoded = encoder.encode_pcm(pcm.data(), 960, 0);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_FALSE(encoded->data.empty());
    EXPECT_EQ(encoded->timestamp_samples, 0u);
}
