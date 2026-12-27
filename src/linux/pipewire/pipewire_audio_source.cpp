#include "wicam/linux/pipewire_audio_source.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <vector>

#ifdef WICAM_HAS_PIPEWIRE
extern "C" {
#include <pipewire/pipewire.h>
#include <pipewire/keys.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/buffers.h>
}
#endif

namespace wicam::linux {

struct PipeWireAudioSource::Impl {
    explicit Impl(Options value)
        : options(std::move(value)), capacity_frames(
              static_cast<size_t>(options.sample_rate) * options.ring_buffer_ms / 1000),
          ring(capacity_frames * options.channels, 0.0f) {}

    Options options;
    size_t capacity_frames;
    std::vector<float> ring;
    std::atomic_uint64_t read_index{0};
    std::atomic_uint64_t write_index{0};
    std::atomic_uint64_t underrun_count{0};
    std::atomic_uint64_t dropped_count{0};
    std::atomic_uint64_t process_count{0};
    std::atomic_bool running{false};
    mutable std::mutex error_mutex;
    std::string last_error;

#ifdef WICAM_HAS_PIPEWIRE
    pw_main_loop* loop{nullptr};
    pw_stream* stream{nullptr};
    std::thread loop_thread;
    std::mutex state_mutex;
    std::condition_variable state_changed;
    pw_stream_state state{PW_STREAM_STATE_UNCONNECTED};
    uint32_t node{PW_ID_ANY};
    bool startup_complete{false};

    void set_error(std::string message) {
        std::lock_guard lock(error_mutex);
        last_error = std::move(message);
    }

    static void on_state_changed(void* userdata, pw_stream_state, pw_stream_state next,
                                 const char* message) {
        auto& self = *static_cast<Impl*>(userdata);
        {
            std::lock_guard lock(self.state_mutex);
            self.state = next;
            if (next == PW_STREAM_STATE_PAUSED || next == PW_STREAM_STATE_STREAMING ||
                next == PW_STREAM_STATE_ERROR) self.startup_complete = true;
        }
        if (next == PW_STREAM_STATE_ERROR)
            self.set_error(message ? message : "PipeWire audio source entered error state");
        if (std::getenv("WICAM_PIPEWIRE_DEBUG"))
            std::cerr << "PipeWire stream state=" << pw_stream_state_as_string(next)
                      << (message ? std::string(" error=") + message : std::string{}) << '\n';
        self.state_changed.notify_all();
    }

    void consume_output(float* destination, uint32_t requested_frames) noexcept {
        const uint64_t read = read_index.load(std::memory_order_relaxed);
        const uint64_t write = write_index.load(std::memory_order_acquire);
        const uint64_t available64 = write - read;
        const size_t available = static_cast<size_t>(std::min<uint64_t>(available64, requested_frames));
        const size_t first_frames = std::min(available, capacity_frames - static_cast<size_t>(read % capacity_frames));
        const size_t first_samples = first_frames * options.channels;
        const size_t available_samples = available * options.channels;
        if (first_samples != 0)
            std::memcpy(destination, ring.data() + (read % capacity_frames) * options.channels,
                        first_samples * sizeof(float));
        if (available_samples > first_samples)
            std::memcpy(destination + first_samples, ring.data(),
                        (available_samples - first_samples) * sizeof(float));
        const size_t requested_samples = static_cast<size_t>(requested_frames) * options.channels;
        if (available_samples < requested_samples) {
            std::fill(destination + available_samples, destination + requested_samples, 0.0f);
            underrun_count.fetch_add(1, std::memory_order_relaxed);
        }
        read_index.store(read + available, std::memory_order_release);
    }

    static void on_process(void* userdata) {
        auto& self = *static_cast<Impl*>(userdata);
        self.process_count.fetch_add(1, std::memory_order_relaxed);
        pw_buffer* buffer = pw_stream_dequeue_buffer(self.stream);
        if (!buffer) return;
        spa_buffer* spa_buffer = buffer->buffer;
        if (!spa_buffer || spa_buffer->n_datas == 0 || !spa_buffer->datas[0].chunk) {
            pw_stream_queue_buffer(self.stream, buffer);
            return;
        }
        spa_data& data = spa_buffer->datas[0];
        const uint32_t bytes_per_frame = sizeof(float) * self.options.channels;
        if (!data.data || data.maxsize < bytes_per_frame) {
            data.chunk->offset = 0;
            data.chunk->stride = static_cast<int32_t>(bytes_per_frame);
            data.chunk->size = 0;
            pw_stream_queue_buffer(self.stream, buffer);
            return;
        }
        const uint32_t max_frames = data.maxsize / bytes_per_frame;
        const uint64_t requested = buffer->requested ? buffer->requested : max_frames;
        const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(requested, max_frames));
        self.consume_output(static_cast<float*>(data.data), frames);
        data.chunk->offset = 0;
        data.chunk->stride = static_cast<int32_t>(bytes_per_frame);
        data.chunk->flags = SPA_CHUNK_FLAG_NONE;
        data.chunk->size = frames * bytes_per_frame;
        buffer->size = frames;
        pw_stream_queue_buffer(self.stream, buffer);
    }

    static uint32_t stream_node_id(const Impl& self) {
        return self.stream ? pw_stream_get_node_id(self.stream) : PW_ID_ANY;
    }

    static int cleanup_stream(spa_loop*, bool, uint32_t, const void*, size_t, void* userdata) {
        auto& self = *static_cast<Impl*>(userdata);
        if (self.stream) {
            pw_stream_disconnect(self.stream);
            pw_stream_destroy(self.stream);
            self.stream = nullptr;
        }
        return 0;
    }

    static const pw_stream_events events;
#endif
};

#ifdef WICAM_HAS_PIPEWIRE
const pw_stream_events PipeWireAudioSource::Impl::events = [] {
    pw_stream_events result{};
    result.version = PW_VERSION_STREAM_EVENTS;
    result.state_changed = &PipeWireAudioSource::Impl::on_state_changed;
    result.process = &PipeWireAudioSource::Impl::on_process;
    return result;
}();
#endif

PipeWireAudioSource::PipeWireAudioSource() : PipeWireAudioSource(Options{}) {}

PipeWireAudioSource::PipeWireAudioSource(Options options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

PipeWireAudioSource::~PipeWireAudioSource() { close(); }

bool PipeWireAudioSource::open() {
#ifdef WICAM_HAS_PIPEWIRE
    if (impl_->running) return false;
    if (impl_->options.sample_rate != 48000 || impl_->options.channels == 0 ||
        impl_->options.channels > 2 || impl_->capacity_frames == 0) {
        impl_->set_error("PipeWire source requires 48 kHz mono or stereo and a nonzero ring buffer");
        return false;
    }

    int argc = 0;
    char** argv = nullptr;
    pw_init(&argc, &argv);
    impl_->loop = pw_main_loop_new(nullptr);
    if (!impl_->loop) {
        impl_->set_error("could not create PipeWire main loop");
        pw_deinit();
        return false;
    }

    pw_properties* properties = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Communication",
        PW_KEY_MEDIA_CLASS, "Audio/Source",
        PW_KEY_NODE_VIRTUAL, "true",
        PW_KEY_NODE_NAME, impl_->options.node_name.c_str(),
        PW_KEY_NODE_DESCRIPTION, impl_->options.node_description.c_str(),
        nullptr);
    if (!properties) {
        impl_->set_error("could not allocate PipeWire source properties");
        close();
        return false;
    }
    impl_->stream = pw_stream_new_simple(pw_main_loop_get_loop(impl_->loop),
        impl_->options.node_name.c_str(), properties, &Impl::events, impl_.get());
    if (!impl_->stream) {
        impl_->set_error("could not create PipeWire source stream");
        close();
        return false;
    }

    uint8_t pod_buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod_buffer, sizeof(pod_buffer));
    spa_audio_info_raw audio_info = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_F32_LE,
        .rate = impl_->options.sample_rate,
        .channels = impl_->options.channels);
    audio_info.position[0] = impl_->options.channels == 1 ? SPA_AUDIO_CHANNEL_MONO : SPA_AUDIO_CHANNEL_FL;
    if (impl_->options.channels == 2) audio_info.position[1] = SPA_AUDIO_CHANNEL_FR;
    const spa_pod* params[]{spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &audio_info)};
    if (!params[0]) {
        impl_->set_error("could not build PipeWire audio format pod");
        close();
        return false;
    }

    const int result = pw_stream_connect(impl_->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
                         PW_STREAM_FLAG_RT_PROCESS),
        params, 1);
    if (result < 0) {
        impl_->set_error("could not connect PipeWire source stream: " + std::to_string(result));
        close();
        return false;
    }

    impl_->running = true;
    impl_->loop_thread = std::thread([this] {
        const int loop_result = pw_main_loop_run(impl_->loop);
        if (loop_result < 0 && impl_->running)
            impl_->set_error("PipeWire main loop failed: " + std::to_string(loop_result));
    });
    {
        std::unique_lock lock(impl_->state_mutex);
        if (!impl_->state_changed.wait_for(lock, std::chrono::seconds(5), [&] {
                return impl_->startup_complete;
            })) {
            impl_->set_error("timed out waiting for PipeWire source format negotiation");
            lock.unlock();
            close();
            return false;
        }
        if (impl_->state == PW_STREAM_STATE_ERROR) {
            lock.unlock();
            close();
            return false;
        }
    }
    impl_->node = Impl::stream_node_id(*impl_);
    if (std::getenv("WICAM_PIPEWIRE_DEBUG"))
        std::cerr << "PipeWire source node_id=" << impl_->node
                  << " driving=" << pw_stream_is_driving(impl_->stream) << '\n';
    return true;
#else
    impl_->set_error("WiCam was built without PipeWire development headers");
    return false;
#endif
}

void PipeWireAudioSource::close() {
#ifdef WICAM_HAS_PIPEWIRE
    impl_->running = false;
    if (impl_->stream && impl_->loop_thread.joinable()) {
        pw_loop_invoke(pw_main_loop_get_loop(impl_->loop), &Impl::cleanup_stream,
                       0, nullptr, 0, true, impl_.get());
    }
    if (impl_->loop) pw_main_loop_quit(impl_->loop);
    if (impl_->loop_thread.joinable()) impl_->loop_thread.join();
    if (impl_->loop) {
        pw_main_loop_destroy(impl_->loop);
        impl_->loop = nullptr;
        pw_deinit();
    }
#endif
}

bool PipeWireAudioSource::write(const wicam::media::AudioFrame& frame, std::string& error) {
    if (!frame.valid() || frame.sample_format != wicam::media::AudioSampleFormat::Float32Interleaved ||
        frame.sample_rate != impl_->options.sample_rate || frame.channels != impl_->options.channels) {
        error = "PipeWire source received an unsupported or invalid audio frame";
        return false;
    }
    if (!impl_->running) {
        error = "PipeWire source is not running";
        return false;
    }
    if (frame.frame_count > impl_->capacity_frames) {
        impl_->dropped_count.fetch_add(frame.frame_count, std::memory_order_relaxed);
        error = "audio frame exceeds PipeWire source ring capacity";
        return false;
    }

    const uint64_t write = impl_->write_index.load(std::memory_order_relaxed);
    const uint64_t read = impl_->read_index.load(std::memory_order_acquire);
    const uint64_t used = write - read;
    if (frame.frame_count > impl_->capacity_frames - std::min<uint64_t>(used, impl_->capacity_frames)) {
        impl_->dropped_count.fetch_add(frame.frame_count, std::memory_order_relaxed);
        error = "PipeWire source ring is full";
        return false;
    }

    const size_t start_frame = static_cast<size_t>(write % impl_->capacity_frames);
    const size_t first_frames = std::min<size_t>(frame.frame_count, impl_->capacity_frames - start_frame);
    const size_t first_samples = first_frames * frame.channels;
    std::copy_n(frame.samples->data(), first_samples,
                impl_->ring.data() + start_frame * frame.channels);
    const size_t total_samples = static_cast<size_t>(frame.frame_count) * frame.channels;
    if (total_samples > first_samples)
        std::copy_n(frame.samples->data() + first_samples, total_samples - first_samples,
                    impl_->ring.data());
    impl_->write_index.store(write + frame.frame_count, std::memory_order_release);
    error.clear();
    return true;
}

uint64_t PipeWireAudioSource::underruns() const noexcept {
    return impl_->underrun_count.load(std::memory_order_relaxed);
}

uint64_t PipeWireAudioSource::dropped_frames() const noexcept {
    return impl_->dropped_count.load(std::memory_order_relaxed);
}

uint64_t PipeWireAudioSource::process_callbacks() const noexcept {
    return impl_->process_count.load(std::memory_order_relaxed);
}

bool PipeWireAudioSource::is_driving() const noexcept {
#ifdef WICAM_HAS_PIPEWIRE
    return impl_->stream && pw_stream_is_driving(impl_->stream);
#else
    return false;
#endif
}

uint32_t PipeWireAudioSource::node_id() const noexcept {
#ifdef WICAM_HAS_PIPEWIRE
    return impl_->node;
#else
    return PW_ID_ANY;
#endif
}

std::string PipeWireAudioSource::error() const {
    std::lock_guard lock(impl_->error_mutex);
    return impl_->last_error;
}

} // namespace wicam::linux
