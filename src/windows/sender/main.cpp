#include "wicam/windows/capture.hpp"
#include "wicam/media/h264.hpp"
#include "wicam/media/opus.hpp"
#include "wicam/networking/signaling.hpp"
#include "wicam/protocol/protocol.hpp"

#include <rtc/rtc.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace {
std::atomic_bool stopped{false};
void on_signal(int) { stopped = true; }

// Capture callbacks only copy a shared frame handle into these bounded queues.
template<class T> class BoundedQueue {
public:
    explicit BoundedQueue(size_t capacity) : capacity_(capacity) {}
    void push(T value) {
        std::lock_guard lock(mutex_);
        if (queue_.size() == capacity_) queue_.pop_front();
        queue_.push_back(std::move(value));
    }
    bool pop(T& value) {
        std::lock_guard lock(mutex_);
        if (queue_.empty()) return false;
        value = std::move(queue_.front()); queue_.pop_front(); return true;
    }
    void clear() { std::lock_guard lock(mutex_); queue_.clear(); }
private:
    size_t capacity_;
    std::mutex mutex_;
    std::deque<T> queue_;
};

uint64_t now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::string sender_id() { return "wicam-windows-sender"; }
std::string receiver_id() { return "123e4567-e89b-12d3-a456-426614174000"; }

void usage() {
    std::cout << "wicam-sender [--list-cameras] [--list-microphones]\n"
                 "  --receiver <Arch IPv4> [--pairing-code 123456] [--camera ID] [--microphone ID]\n"
                 "  [--width 1280 --height 720 --fps 30] [--audio-stereo] [--synthetic]\n"
                 "Streaming runs until Ctrl+C. IDs come from the list commands.\n";
}

int stream(const std::string& host, const std::string& code, const std::string& camera_id,
           const std::string& microphone_id, uint32_t width, uint32_t height, uint32_t fps,
           bool stereo, bool synthetic) {
    if (fps == 0 || width < 16 || height < 16 || (width & 1) || (height & 1)) {
        std::cerr << "resolution must be even and FPS must be greater than zero\n"; return 2;
    }
    const uint16_t channels = stereo ? 2 : 1;
    wicam::media::H264Encoder video_encoder(width, height, fps);
    wicam::media::OpusEncoder audio_encoder(channels);
    if (!video_encoder.open()) { std::cerr << "H.264 encoder initialization failed\n"; return 1; }
    if (!audio_encoder.open()) { std::cerr << "Opus encoder initialization failed: " << audio_encoder.error() << '\n'; return 1; }

    BoundedQueue<wicam::media::VideoFrame> video_queue(3);
    BoundedQueue<wicam::media::AudioFrame> audio_queue(12);
    auto camera = wicam::windows::create_media_foundation_capture();
    auto microphone = wicam::windows::create_wasapi_capture();
    if (!synthetic) {
        if (!camera->start({camera_id, width, height, fps}, [&](auto frame) { video_queue.push(std::move(frame)); })) {
            std::cerr << "camera start failed: " << camera->last_error().value_or("unknown error") << '\n'; return 1;
        }
        if (!microphone->start({microphone_id, 48000, channels}, [&](auto frame) { audio_queue.push(std::move(frame)); })) {
            std::cerr << "microphone start failed: " << microphone->last_error().value_or("unknown error") << '\n';
            camera->stop(); return 1;
        }
    } else std::cout << "synthetic demo mode enabled\n";

    wicam::networking::SignalingClient signaling(30000);
    rtc::Configuration config; config.disableAutoNegotiation = true;
    auto peer = std::make_shared<rtc::PeerConnection>(config);
    auto heartbeat = peer->createDataChannel("wicam-control");
    std::atomic_uint64_t last_pong{0}, last_ping{0};
    heartbeat->onOpen([&] { last_pong = now_ms(); std::cout << "heartbeat channel open\n" << std::flush; });
    heartbeat->onMessage([&](rtc::message_variant message) {
        if (const auto* value = std::get_if<std::string>(&message); value && value->starts_with("pong:")) last_pong = now_ms();
    });

    rtc::Description::Video video("video", rtc::Description::Direction::SendOnly);
    video.addH264Codec(96, rtc::DEFAULT_H264_VIDEO_PROFILE); video.addSSRC(12345678, "wicam-sender");
    auto video_track = peer->addTrack(video);
    auto video_config = std::make_shared<rtc::RtpPacketizationConfig>(12345678, "wicam-sender", 96,
                                                                       rtc::RtpPacketizer::VideoClockRate);
    video_track->setMediaHandler(std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence, video_config));
    rtc::Description::Audio audio("audio", rtc::Description::Direction::SendOnly);
    audio.addOpusCodec(111, stereo ? rtc::DEFAULT_OPUS_AUDIO_PROFILE : "minptime=10;useinbandfec=1;stereo=0;sprop-stereo=0");
    audio.addSSRC(87654321, "wicam-audio");
    auto audio_track = peer->addTrack(audio);
    auto audio_config = std::make_shared<rtc::RtpPacketizationConfig>(87654321, "wicam-audio", 111,
                                                                       rtc::OpusRtpPacketizer::DefaultClockRate);
    audio_track->setMediaHandler(std::make_shared<rtc::OpusRtpPacketizer>(audio_config));

    std::string session;
    auto request_nonce = wicam::protocol::generate_secure_nonce();
    if (!request_nonce) { std::cerr << "secure pairing nonce generation failed\n"; return 1; }
    std::atomic_bool paired{false}, answered{false};
    std::mutex candidates_mutex; std::vector<rtc::Candidate> candidates; bool remote_ready = false;
    peer->onLocalDescription([&](rtc::Description d) {
        if (d.type() == rtc::Description::Type::Offer)
            signaling.send(wicam::protocol::make_signaling_offer(session, sender_id(), receiver_id(), std::string(d)));
    });
    peer->onLocalCandidate([&](rtc::Candidate c) {
        signaling.send(wicam::protocol::make_ice_candidate(session, sender_id(), std::string(c), c.mid()));
    });
    peer->onStateChange([](rtc::PeerConnection::State state) { std::cout << "WebRTC state=" << state << '\n' << std::flush; });
    auto receive = [&](const std::string& message) {
        auto parsed = wicam::protocol::parse_signaling_message(message); if (!parsed) return;
        if (parsed->type == "PAIR_ACCEPT") {
            if (parsed->nonce != *request_nonce || parsed->receiver_id != receiver_id() ||
                parsed->sender_id != sender_id() || parsed->session_id.empty()) {
                std::cerr << "pairing response identity or nonce mismatch\n"; stopped = true; return;
            }
            auto p = wicam::protocol::make_pairing_proof(code, parsed->nonce, parsed->sender_id, parsed->receiver_id);
            auto expected = wicam::protocol::make_session_proof(p, parsed->session_id, parsed->nonce);
            if (!wicam::protocol::constant_time_equal(expected, parsed->proof)) { std::cerr << "pairing proof rejected\n"; stopped = true; return; }
            session = parsed->session_id;
            paired = true; peer->setLocalDescription(rtc::Description::Type::Offer);
        } else if (parsed->type == "SDP_ANSWER") {
            bool expected = false; if (!answered.compare_exchange_strong(expected, true)) return;
            try {
                peer->setRemoteDescription(rtc::Description(parsed->sdp, "answer"));
                std::vector<rtc::Candidate> queued;
                { std::lock_guard lock(candidates_mutex); remote_ready = true; queued.swap(candidates); }
                for (auto& candidate : queued) peer->addRemoteCandidate(candidate);
            } catch (const std::exception& error) { std::cerr << "SDP answer error: " << error.what() << '\n'; stopped = true; }
        } else if (parsed->type == "ICE_CANDIDATE") {
            try {
                rtc::Candidate candidate(parsed->candidate, parsed->sdp_mid); bool apply;
                { std::lock_guard lock(candidates_mutex); apply = remote_ready; if (!apply && candidates.size() < 128) candidates.push_back(candidate); }
                if (apply) peer->addRemoteCandidate(candidate);
            } catch (const std::exception& error) { std::cerr << "ICE candidate error: " << error.what() << '\n'; }
        } else if (parsed->type == "PAIR_REJECT" || parsed->type == "SIGNAL_ERROR") {
            std::cerr << "receiver rejected signaling request\n"; stopped = true;
        }
    };
    if (!signaling.connect(host, wicam::protocol::kReceiverControlPort, receive)) {
        std::cerr << "could not connect to receiver signaling at " << host << '\n';
        if (camera) camera->stop(); if (microphone) microphone->stop(); return 1;
    }
    signaling.send(wicam::protocol::make_pair_request(sender_id(), code, *request_nonce));

    while (!stopped && !paired) std::this_thread::sleep_for(20ms);
    if (stopped) { signaling.close(); if (camera) camera->stop(); if (microphone) microphone->stop(); peer->close(); return 1; }

    std::jthread audio_worker([&](std::stop_token token) {
        std::vector<float> pending; pending.reserve(960 * channels * 4); uint64_t timestamp = 0;
        uint64_t expected_capture_ns = 0;
        uint64_t synthetic_audio_index = 0;
        while (!token.stop_requested() && !stopped) {
            if (!synthetic && (peer->state() != rtc::PeerConnection::State::Connected || !audio_track->isOpen())) {
                wicam::media::AudioFrame discarded;
                audio_queue.pop(discarded);
                pending.clear();
                std::this_thread::sleep_for(5ms);
                continue;
            }
            wicam::media::AudioFrame frame;
            if (!synthetic && audio_queue.pop(frame)) {
                if (!pending.empty() && frame.timestamp_ns > expected_capture_ns + 50000000ULL) {
                    pending.clear();
                    timestamp = frame.timestamp_ns;
                }
                if (pending.empty()) timestamp = frame.timestamp_ns;
                pending.insert(pending.end(), frame.samples->begin(), frame.samples->end());
                expected_capture_ns = frame.timestamp_ns +
                    static_cast<uint64_t>(frame.frame_count) * 1000000000ULL / frame.sample_rate;
            } else if (synthetic && pending.empty()) {
                pending.assign(960 * channels, 0.0f); timestamp = now_ms() * 1000000ULL;
            }
            while (pending.size() >= 960 * channels && peer->state() == rtc::PeerConnection::State::Connected && audio_track->isOpen()) {
                auto encoded = synthetic ? audio_encoder.encode_test_tone(synthetic_audio_index++)
                                         : audio_encoder.encode_pcm(pending.data(), 960, timestamp);
                if (encoded) {
                    rtc::binary payload; payload.reserve(encoded->data.size());
                    for (auto byte : encoded->data) payload.push_back(static_cast<std::byte>(byte));
                    try { audio_track->sendFrame(std::move(payload), rtc::FrameInfo(static_cast<uint32_t>(encoded->timestamp_samples))); }
                    catch (const std::exception& error) { std::cerr << "Opus send error: " << error.what() << '\n'; }
                }
                pending.erase(pending.begin(), pending.begin() + 960 * channels);
                timestamp += 20000000ULL;
            }
            if (synthetic) std::this_thread::sleep_for(20ms);
            else std::this_thread::sleep_for(2ms);
        }
    });

    uint64_t frame_index = 0, last_ping = 0, last_pong_seen = now_ms();
    const auto period = std::chrono::microseconds(1000000 / fps);
    auto next_frame = std::chrono::steady_clock::now();
    bool connected_once = false;
    while (!stopped) {
        auto state = peer->state();
        if (state == rtc::PeerConnection::State::Connected) connected_once = true;
        if (connected_once && (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Disconnected)) break;
        if (state == rtc::PeerConnection::State::Connected && heartbeat->isOpen()) {
            auto now = now_ms(); if (now - last_ping >= 1000) { heartbeat->send("ping:" + std::to_string(now)); last_ping = now; }
            if (last_pong.load() != 0) last_pong_seen = last_pong.load();
            if (now - last_pong_seen > 5000) { std::cerr << "remote peer heartbeat timed out\n"; break; }
        }
        if (state == rtc::PeerConnection::State::Connected && video_track->isOpen()) {
            wicam::media::VideoFrame frame;
            if (synthetic) {
                auto encoded = video_encoder.encode_synthetic(frame_index++);
                if (encoded) {
                    rtc::binary data; for (auto b : encoded->data) data.push_back(static_cast<std::byte>(b));
                    auto ts = static_cast<uint32_t>(encoded->timestamp_ns * rtc::RtpPacketizer::VideoClockRate / 1000000000ULL);
                    video_track->sendFrame(std::move(data), rtc::FrameInfo(ts));
                }
            } else if (video_queue.pop(frame)) {
                auto encoded = video_encoder.encode_frame(frame);
                if (encoded) {
                    rtc::binary data; data.reserve(encoded->data.size()); for (auto b : encoded->data) data.push_back(static_cast<std::byte>(b));
                    auto ts = static_cast<uint32_t>(encoded->timestamp_ns * rtc::RtpPacketizer::VideoClockRate / 1000000000ULL);
                    try { video_track->sendFrame(std::move(data), rtc::FrameInfo(ts)); }
                    catch (const std::exception& error) { std::cerr << "H.264 send error: " << error.what() << '\n'; }
                    ++frame_index;
                }
            }
        }
        if (!synthetic && camera && !camera->is_running()) { std::cerr << "camera capture stopped: " << camera->last_error().value_or("device lost") << '\n'; break; }
        if (!synthetic && microphone && !microphone->is_running()) { std::cerr << "microphone capture stopped: " << microphone->last_error().value_or("device lost") << '\n'; break; }
        next_frame += period; std::this_thread::sleep_until(next_frame);
    }
    stopped = true; audio_worker.request_stop(); audio_worker.join();
    if (camera) camera->stop(); if (microphone) microphone->stop();
    signaling.close(); peer->resetCallbacks(); peer->close();
    std::cout << "sender stopped; encoded video frames=" << frame_index << '\n';
    return 0;
}
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::string receiver, code = "123456", camera, microphone;
    uint32_t width = 1280, height = 720, fps = 30;
    bool list_cameras = false, list_microphones = false, stereo = false, synthetic = false, help = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        auto take = [&](std::string& value) { if (i + 1 >= argc) { help = true; return; } value = argv[++i]; };
        if (arg == "--list-cameras") list_cameras = true;
        else if (arg == "--list-microphones") list_microphones = true;
        else if (arg == "--receiver") take(receiver);
        else if (arg == "--pairing-code") take(code);
        else if (arg == "--camera") take(camera);
        else if (arg == "--microphone") take(microphone);
        else if (arg == "--width") { std::string v; take(v); if (!help) width = std::stoul(v); }
        else if (arg == "--height") { std::string v; take(v); if (!help) height = std::stoul(v); }
        else if (arg == "--fps") { std::string v; take(v); if (!help) fps = std::stoul(v); }
        else if (arg == "--audio-stereo") stereo = true;
        else if (arg == "--synthetic") synthetic = true;
        else if (arg == "--help") help = true;
        else { std::cerr << "unknown option " << arg << '\n'; help = true; }
    }
    if (help) { usage(); return 0; }
    if (list_cameras) {
        auto devices = wicam::windows::enumerate_video_devices();
        if (devices.empty()) std::cout << "No cameras found; check Windows camera privacy permission.\n";
        for (auto& d : devices) std::cout << (d.is_default ? "[fallback] " : "") << d.name << " id=" << d.id << '\n';
    }
    if (list_microphones) {
        auto devices = wicam::windows::enumerate_audio_devices();
        if (devices.empty()) std::cout << "No microphones found; check Windows microphone privacy permission.\n";
        for (auto& d : devices) std::cout << (d.is_default ? "[default] " : "") << d.name << " id=" << d.id << '\n';
    }
    if (list_cameras || list_microphones) return 0;
    if (receiver.empty()) { usage(); return 2; }
    if (!wicam::protocol::validate_pairing_code(code)) { std::cerr << "pairing code must contain six digits\n"; return 2; }
    return stream(receiver, code, camera, microphone, width, height, fps, stereo, synthetic);
}
