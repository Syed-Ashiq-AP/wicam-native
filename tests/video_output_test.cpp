#include <gtest/gtest.h>

#include "wicam/media/frame_output.hpp"
#include "wicam/media/h264.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>

using namespace std::chrono_literals;

namespace {

wicam::media::VideoFrame make_yuv420_frame(uint32_t width, uint32_t height,
                                           uint32_t y_stride, uint32_t uv_stride,
                                           uint8_t y_value, uint8_t uv_value,
                                           uint64_t timestamp) {
    const size_t y_size = static_cast<size_t>(y_stride) * height;
    const size_t uv_size = static_cast<size_t>(uv_stride) * (height / 2);
    auto storage = std::make_shared<std::vector<uint8_t>>(y_size + 2 * uv_size, 0);
    for (uint32_t row = 0; row < height; ++row)
        std::fill_n(storage->data() + row * y_stride, width, y_value);
    for (uint32_t row = 0; row < height / 2; ++row) {
        std::fill_n(storage->data() + y_size + row * uv_stride, width / 2, uv_value);
        std::fill_n(storage->data() + y_size + uv_size + row * uv_stride, width / 2, uv_value);
    }

    wicam::media::VideoFrame frame;
    frame.width = width;
    frame.height = height;
    frame.pixel_format = wicam::media::PixelFormat::Yuv420p;
    frame.timestamp_ns = timestamp;
    frame.owner = storage;
    frame.planes = {{
        {storage->data(), static_cast<int32_t>(y_stride), width, height},
        {storage->data() + y_size, static_cast<int32_t>(uv_stride), width / 2, height / 2},
        {storage->data() + y_size + uv_size, static_cast<int32_t>(uv_stride), width / 2, height / 2}
    }};
    return frame;
}

class RecordingSink final : public wicam::media::VideoFrameSink {
public:
    bool write(const wicam::media::VideoFrame& frame, std::string& error) override {
        wicam::media::YuyvFrame converted;
        if (!converter.convert(frame, frame.width, frame.height, frame.width * 2,
                               static_cast<size_t>(frame.width) * frame.height * 2,
                               converted, error)) return false;
        {
            std::lock_guard lock(mutex);
            output = std::move(converted);
            ++writes;
        }
        ready.notify_all();
        return true;
    }

    bool wait_for_write() {
        std::unique_lock lock(mutex);
        return ready.wait_for(lock, 2s, [&] { return writes > 0; });
    }

    std::mutex mutex;
    std::condition_variable ready;
    unsigned writes{0};
    wicam::media::YuyvFrame output;
    wicam::media::YuyvConverter converter;
};

class BlockingSink final : public wicam::media::VideoFrameSink {
public:
    bool write(const wicam::media::VideoFrame& frame, std::string&) override {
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

TEST(VideoOutput, ConvertsPaddedYuv420PlanesAndHonorsDestinationStride) {
    auto source = make_yuv420_frame(4, 2, 8, 4, 16, 128, 987654321);
    ASSERT_TRUE(source.valid());

    wicam::media::YuyvFrame output;
    std::string error;
    ASSERT_TRUE(wicam::media::convert_to_yuyv(source, 4, 2, 12, 24, output, error)) << error;
    EXPECT_EQ(output.timestamp_ns, source.timestamp_ns);
    EXPECT_EQ(output.stride, 12u);
    ASSERT_EQ(output.bytes.size(), 24u);
    for (uint32_t row = 0; row < output.height; ++row) {
        const uint8_t expected[]{16, 128, 16, 128, 16, 128, 16, 128};
        EXPECT_TRUE(std::equal(std::begin(expected), std::end(expected),
                               output.bytes.begin() + row * output.stride));
    }
}

TEST(VideoOutput, BoundedQueueDropsOldestFrameWithoutBlockingProducer) {
    auto sink = std::make_shared<BlockingSink>();
    wicam::media::AsyncFrameOutput output(sink, 2);
    ASSERT_TRUE(output.start());
    ASSERT_TRUE(output.submit(make_yuv420_frame(4, 2, 4, 2, 30, 128, 1)));
    ASSERT_TRUE(sink->wait_until_entered());
    ASSERT_TRUE(output.submit(make_yuv420_frame(4, 2, 4, 2, 40, 128, 2)));
    ASSERT_TRUE(output.submit(make_yuv420_frame(4, 2, 4, 2, 50, 128, 3)));
    ASSERT_TRUE(output.submit(make_yuv420_frame(4, 2, 4, 2, 60, 128, 4)));
    EXPECT_EQ(output.metrics().dropped, 1u);
    EXPECT_EQ(output.metrics().queue_depth, 2u);

    sink->release();
    output.stop();
    EXPECT_EQ(output.metrics().written, 3u);
    ASSERT_EQ(sink->timestamps.size(), 3u);
    EXPECT_EQ(sink->timestamps[1], 3u);
    EXPECT_EQ(sink->timestamps[2], 4u);
}

TEST(VideoOutput, DecodedH264FrameReachesMockYuyvSink) {
    wicam::media::H264Encoder encoder(64, 48, 30);
    if (!encoder.open()) GTEST_SKIP() << "No FFmpeg H.264 encoder is available";
    wicam::media::H264Decoder decoder;
    ASSERT_TRUE(decoder.open());

    auto encoded = encoder.encode_synthetic(0);
    ASSERT_TRUE(encoded.has_value());
    auto frame = decoder.decode(encoded->data.data(), encoded->data.size(), 50000000);
    ASSERT_TRUE(frame.has_value());
    ASSERT_TRUE(frame->valid());
    EXPECT_EQ(frame->width, 64u);
    EXPECT_EQ(frame->height, 48u);
    EXPECT_EQ(frame->timestamp_ns, 50000000u);

    auto sink = std::make_shared<RecordingSink>();
    wicam::media::AsyncFrameOutput output(sink, 2);
    ASSERT_TRUE(output.start());
    ASSERT_TRUE(output.submit(std::move(*frame)));
    ASSERT_TRUE(sink->wait_for_write());
    output.stop();

    const auto metrics = output.metrics();
    EXPECT_EQ(metrics.submitted, 1u);
    EXPECT_EQ(metrics.written, 1u);
    EXPECT_EQ(metrics.failed, 0u);
    EXPECT_EQ(sink->output.width, 64u);
    EXPECT_EQ(sink->output.height, 48u);
    EXPECT_EQ(sink->output.bytes.size(), 64u * 48u * 2u);
}

TEST(VideoOutput, RealYuv420pCaptureFrameEncodes) {
    wicam::media::H264Encoder encoder(64, 48, 30);
    ASSERT_TRUE(encoder.open());

    auto frame = make_yuv420_frame(64, 48, 64, 32, 100, 128, 50000000);
    ASSERT_TRUE(frame.valid());
    auto encoded = encoder.encode_frame(frame);
    ASSERT_TRUE(encoded.has_value());
    EXPECT_FALSE(encoded->data.empty());
    EXPECT_EQ(encoded->timestamp_ns, 50000000u);
}
