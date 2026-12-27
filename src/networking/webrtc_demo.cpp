#include "wicam/media/h264.hpp"
#include "wicam/media/opus.hpp"
#include "wicam/media/audio_output.hpp"
#include "wicam/linux/v4l2_writer.hpp"
#include "wicam/linux/pipewire_audio_source.hpp"
#include "wicam/networking/signaling.hpp"
#include "wicam/protocol/protocol.hpp"

#include <rtc/rtc.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {
std::atomic_bool stopped{false};
void on_signal(int) { stopped = true; }

uint64_t steady_milliseconds() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

class RtpReceiveCounter final : public rtc::MediaHandler {
public:
    void incoming(rtc::message_vector& messages, const rtc::message_callback&) override {
        for (const auto& message : messages) {
            if (message && message->size() >= 12 &&
                (static_cast<uint8_t>((*message)[0]) >> 6) == 2 && !rtc::IsRtcp(*message)) {
                const uint64_t count = ++packets;
                if (count <= 5 || count % 100 == 0)
                    std::cout << "role=receiver rtp_packet_rx=" << count
                              << " bytes=" << message->size() << '\n' << std::flush;
            }
        }
    }

    std::atomic_uint64_t packets{0};
};

class RtpSendCounter final : public rtc::MediaHandler {
public:
    void outgoing(rtc::message_vector& messages, const rtc::message_callback&) override {
        for (const auto& message : messages) {
            if (message && message->size() >= 12 &&
                (static_cast<uint8_t>((*message)[0]) >> 6) == 2 && !rtc::IsRtcp(*message))
                ++packets;
        }
    }

    std::atomic_uint64_t packets{0};
};

std::string receiver_id() {
    return "123e4567-e89b-12d3-a456-426614174000";
}

void log_sdp(const char* role, const char* operation, const rtc::PeerConnection& peer,
             const char* type) {
    std::cout << "role=" << role << " operation=" << operation << " sdp_type=" << type
              << " signaling=" << peer.signalingState() << '\n' << std::flush;
}

void dump_sdp(const char* role, const char* direction, const std::string& sdp) {
    if (!std::getenv("WICAM_DUMP_SDP")) return;
    std::cerr << "--- " << role << ' ' << direction << " SDP ---\n" << sdp
              << "--- end SDP ---\n" << std::flush;
}

int run_receiver(const std::string& output_device, bool pipewire_output, bool stereo_audio) {
    wicam::networking::SignalingServer signaling({wicam::protocol::kReceiverControlPort, 30000});
    std::shared_ptr<rtc::PeerConnection> peer;
    std::shared_ptr<rtc::Track> track;
    auto rtp_counter = std::make_shared<RtpReceiveCounter>();
    auto audio_rtp_counter = std::make_shared<RtpReceiveCounter>();
    std::atomic_uint64_t decoded_frames{0};
    std::atomic_uint64_t decode_errors{0};
    std::atomic_uint64_t decoded_audio_frames{0};
    std::atomic_uint64_t decoded_audio_errors{0};
    std::atomic<double> audio_energy{0.0};
    const uint16_t audio_channels = stereo_audio ? 2 : 1;
    wicam::media::H264Decoder decoder;
    if (!decoder.open()) {
        std::cerr << "failed to open H264 decoder\n";
        return 1;
    }
    wicam::media::OpusDecoder audio_decoder(audio_channels);
    if (!audio_decoder.open()) {
        std::cerr << "failed to open Opus decoder: "
                  << (audio_decoder.error() ? audio_decoder.error() : "unknown") << '\n';
        return 1;
    }

    std::shared_ptr<wicam::linux::V4L2FrameSink> video_sink;
    std::unique_ptr<wicam::media::AsyncFrameOutput> frame_output;
    if (!output_device.empty()) {
        video_sink = std::make_shared<wicam::linux::V4L2FrameSink>(output_device, 1280, 720);
        if (!video_sink->open()) {
            std::cerr << "failed to open V4L2 output " << output_device << ": "
                      << video_sink->error() << '\n';
            return 1;
        }
        frame_output = std::make_unique<wicam::media::AsyncFrameOutput>(video_sink, 3);
        if (!frame_output->start()) {
            std::cerr << "failed to start V4L2 frame output worker\n";
            return 1;
        }
        std::cout << "role=receiver v4l2_output=" << output_device
              << " format=YUYV " << video_sink->width() << 'x' << video_sink->height()
              << " stride=" << video_sink->bytes_per_line()
              << " sizeimage=" << video_sink->size_image() << '\n';
    }

    std::shared_ptr<wicam::linux::PipeWireAudioSource> pipewire_sink;
    std::unique_ptr<wicam::media::AsyncAudioOutput> audio_output;
    if (pipewire_output) {
        wicam::linux::PipeWireAudioSource::Options options;
        options.sample_rate = 48000;
        options.channels = audio_channels;
        pipewire_sink = std::make_shared<wicam::linux::PipeWireAudioSource>(options);
        if (!pipewire_sink->open()) {
            std::cerr << "failed to create PipeWire virtual microphone: " << pipewire_sink->error() << '\n';
            return 1;
        }
        audio_output = std::make_unique<wicam::media::AsyncAudioOutput>(pipewire_sink, 4800);
        if (!audio_output->start()) {
            std::cerr << "failed to start PipeWire audio output worker\n";
            return 1;
        }
        std::cout << "role=receiver pipewire_source=wicam_microphone rate=48000 channels="
                  << audio_channels << " sample_format=F32_LE node_id=" << pipewire_sink->node_id() << '\n';
    }

    rtc::Configuration peer_config;
    peer_config.disableAutoNegotiation = true;
    peer = std::make_shared<rtc::PeerConnection>(peer_config);
    std::atomic_uint64_t last_heartbeat_ms{0};
    std::atomic_bool remote_peer_lost{false};
    std::cout << "role=receiver auto_negotiation_disabled="
              << peer->config()->disableAutoNegotiation << '\n';
    peer->onStateChange([](rtc::PeerConnection::State state) {
        std::cout << "connection state=" << state << '\n';
    });
    peer->onDataChannel([&](std::shared_ptr<rtc::DataChannel> channel) {
        last_heartbeat_ms = steady_milliseconds();
        std::cout << "role=receiver heartbeat_channel=opened label=" << channel->label() << '\n' << std::flush;
        channel->onOpen([&] { last_heartbeat_ms = steady_milliseconds(); });
        std::weak_ptr<rtc::DataChannel> weak_channel = channel;
        channel->onMessage([&, weak_channel](rtc::message_variant message) {
            const auto* text = std::get_if<std::string>(&message);
            if (!text || !text->starts_with("ping:")) return;
            last_heartbeat_ms = steady_milliseconds();
            if (auto current = weak_channel.lock()) current->send("pong:" + text->substr(5));
        });
    });
    rtc::Description::Video video("video", rtc::Description::Direction::RecvOnly);
    video.addH264Codec(96, rtc::DEFAULT_H264_VIDEO_PROFILE);
    track = peer->addTrack(video);
    track->onOpen([] { std::cout << "role=receiver video_track_open=true\n" << std::flush; });
    track->setMediaHandler(std::make_shared<rtc::H264RtpDepacketizer>(rtc::NalUnit::Separator::StartSequence));
    track->chainMediaHandler(rtp_counter);
    track->chainMediaHandler(std::make_shared<rtc::RtcpReceivingSession>());
    track->onFrame([&](rtc::binary data, rtc::FrameInfo info) {
        const uint64_t timestamp_ns = static_cast<uint64_t>(info.timestamp) * 1000000000ULL / 90000ULL;
        auto decoded = decoder.decode(reinterpret_cast<const uint8_t*>(data.data()), data.size(), timestamp_ns);
        if (decoded) {
            const uint64_t count = ++decoded_frames;
            if (frame_output && !frame_output->submit(*decoded))
                std::cerr << "role=receiver decoded_frame_output=queue-rejected\n";
            if (count <= 5 || count % 30 == 0)
                std::cout << "role=receiver decoded_frame=" << count
                          << " size=" << decoded->width << 'x' << decoded->height
                          << " rtp_timestamp=" << info.timestamp
                          << " bytes=" << data.size() << '\n' << std::flush;
        } else {
            const uint64_t count = ++decode_errors;
            if (count <= 5 || count % 30 == 0)
                std::cerr << "role=receiver decode_no_frame=" << count
                          << " access_unit_bytes=" << data.size() << '\n' << std::flush;
        }
    });

    rtc::Description::Audio audio("audio", rtc::Description::Direction::RecvOnly);
    const std::string opus_profile = stereo_audio ? rtc::DEFAULT_OPUS_AUDIO_PROFILE
        : "minptime=10;useinbandfec=1;stereo=0;sprop-stereo=0";
    audio.addOpusCodec(111, opus_profile);
    auto audio_track = peer->addTrack(audio);
    audio_track->onOpen([] { std::cout << "role=receiver audio_track_open=true\n" << std::flush; });
    audio_track->setMediaHandler(std::make_shared<rtc::OpusRtpDepacketizer>());
    audio_track->chainMediaHandler(audio_rtp_counter);
    audio_track->chainMediaHandler(std::make_shared<rtc::RtcpReceivingSession>());
    audio_track->onFrame([&](rtc::binary data, rtc::FrameInfo info) {
        auto decoded = audio_decoder.decode(reinterpret_cast<const uint8_t*>(data.data()), data.size(), info.timestamp);
        if (!decoded) {
            ++decoded_audio_errors;
            return;
        }
        double energy = 0.0;
        for (float sample : *decoded->samples) energy += sample * sample;
        const uint64_t count = ++decoded_audio_frames;
        audio_energy = energy / decoded->samples->size();
        if (audio_output && !audio_output->submit(std::move(*decoded)))
            std::cerr << "role=receiver audio_output=queue-rejected\n";
        if (count <= 3 || count % 50 == 0)
            std::cout << "role=receiver decoded_audio_frame=" << count
                      << " rate=48000 channels=" << audio_channels
                      << " samples=" << data.size() << " rtp_timestamp=" << info.timestamp
                      << " mean_square=" << audio_energy.load() << '\n' << std::flush;
    });

    bool remote_offer_applied = false;
    std::atomic_bool offer_processed{false};
    std::mutex candidate_mutex;
    std::vector<rtc::Candidate> pending_candidates;
    wicam::protocol::PairingAttemptPolicy pairing_policy(5, 60s);
    std::set<std::string> seen_nonces;
    std::string active_session;
    auto session_expires = std::chrono::steady_clock::time_point{};
    const char* configured_pairing_code = std::getenv("WICAM_PAIRING_CODE");

    auto receive = [&](const std::string& message) {
        auto parsed = wicam::protocol::parse_signaling_message(message);
        if (!parsed) {
            std::cerr << "invalid signaling message\n";
            return;
        }
        if (parsed->type == "PAIR_REQUEST") {
            const auto attempt = pairing_policy.record_attempt();
            if (!attempt.accepted || !configured_pairing_code ||
                !wicam::protocol::validate_pairing_code(configured_pairing_code) ||
                !wicam::protocol::validate_nonce(parsed->nonce) ||
                !seen_nonces.insert(parsed->nonce).second ||
                !wicam::protocol::constant_time_equal(parsed->pairing_code, configured_pairing_code)) {
                std::cerr << "role=receiver pairing_rejected remaining_attempts="
                          << attempt.remaining_attempts << '\n' << std::flush;
                signaling.send(wicam::protocol::make_pair_response(
                    receiver_id(), parsed->sender_id, parsed->nonce, "", "", false));
                return;
            }
            const std::string pairing = wicam::protocol::make_pairing_proof(
                configured_pairing_code, parsed->nonce, parsed->sender_id, receiver_id());
            auto generated_session = wicam::protocol::generate_secure_nonce();
            if (!generated_session) return;
            const std::string session = *generated_session;
            active_session = session;
            session_expires = std::chrono::steady_clock::now() + 10min;
            const std::string proof = wicam::protocol::make_session_proof(pairing, session, parsed->nonce);
            signaling.send(wicam::protocol::make_pair_response(
                receiver_id(), parsed->sender_id, parsed->nonce, session, proof, true));
        } else if (parsed->type == "SDP_OFFER") {
            if (parsed->session_id != active_session ||
                std::chrono::steady_clock::now() >= session_expires) {
                std::cerr << "role=receiver signaling_rejected=invalid-or-expired-session\n";
                return;
            }
            bool expected = false;
            if (!offer_processed.compare_exchange_strong(expected, true)) {
                std::cerr << "role=receiver negotiation_error=duplicate-offer\n";
                return;
            }
            try {
                std::cout << "role=receiver message=SDP_OFFER direction=RX\n" << std::flush;
                dump_sdp("receiver", "RX-offer", parsed->sdp);
                log_sdp("receiver", "RX", *peer, "offer");
                rtc::Description remote(parsed->sdp, "offer");
                peer->setRemoteDescription(remote);
                log_sdp("receiver", "setRemoteDescription-after", *peer, "offer");
                if (peer->signalingState() != rtc::PeerConnection::SignalingState::HaveRemoteOffer) {
                    std::cerr << "role=receiver negotiation_error=expected-have-remote-offer actual="
                              << peer->signalingState() << '\n';
                    return;
                }
                const std::string session_id = parsed->session_id;
                const std::string sender_id = parsed->sender_id;
                peer->onLocalDescription([&, session_id, sender_id](rtc::Description description) {
                    log_sdp("receiver", "local-description", *peer, description.typeString().c_str());
                    dump_sdp("receiver", "TX-answer", std::string(description));
                    if (description.type() != rtc::Description::Type::Answer) {
                        std::cerr << "role=receiver negotiation_error=unexpected-local-sdp-type\n";
                        return;
                    }
                    signaling.send(wicam::protocol::make_signaling_answer(
                        session_id, receiver_id(), sender_id, std::string(description)));
                    std::cout << "role=receiver message=SDP_ANSWER direction=TX\n" << std::flush;
                });
                peer->onLocalCandidate([&, session_id](rtc::Candidate candidate) {
                    std::cout << "role=receiver message=ICE_CANDIDATE direction=TX mid="
                              << candidate.mid() << '\n' << std::flush;
                    signaling.send(wicam::protocol::make_ice_candidate(
                        session_id, receiver_id(), std::string(candidate), candidate.mid()));
                });
                log_sdp("receiver", "setLocalDescription-before", *peer, "answer");
                peer->setLocalDescription(rtc::Description::Type::Answer);
                log_sdp("receiver", "setLocalDescription-after", *peer, "answer");
                std::vector<rtc::Candidate> queued;
                {
                    std::lock_guard lock(candidate_mutex);
                    remote_offer_applied = true;
                    queued.swap(pending_candidates);
                }
                for (const auto& candidate : queued) peer->addRemoteCandidate(candidate);
            } catch (const std::exception& error) {
                std::cerr << "role=receiver negotiation_error=" << error.what() << '\n';
                return;
            }
        } else if (parsed->type == "ICE_CANDIDATE") {
            if (parsed->session_id != active_session ||
                std::chrono::steady_clock::now() >= session_expires) return;
            try {
                rtc::Candidate candidate(parsed->candidate, parsed->sdp_mid);
                bool add_now = false;
                size_t queued_count = 0;
                {
                    std::lock_guard lock(candidate_mutex);
                    add_now = remote_offer_applied;
                    if (!add_now) pending_candidates.push_back(candidate);
                    queued_count = pending_candidates.size();
                }
                if (add_now) {
                    std::cout << "role=receiver message=ICE_CANDIDATE direction=RX\n" << std::flush;
                    peer->addRemoteCandidate(std::move(candidate));
                } else {
                    std::cout << "role=receiver buffered_remote_ice count=" << queued_count << '\n';
                }
            } catch (const std::exception& error) {
                std::cerr << "role=receiver invalid_remote_ice error=" << error.what() << '\n';
            }
        }
    };

    if (!signaling.start(receive)) {
        std::cerr << "failed to listen on signaling port 48124\n";
        return 1;
    }
    std::cout << "receiver waiting for pairing and WebRTC on port 48124\n";
    bool connected_once = false;
    while (!stopped && !signaling.connection_timed_out() && !remote_peer_lost) {
        const auto state = peer->state();
        if (state == rtc::PeerConnection::State::Connected) connected_once = true;
        if (connected_once && (state == rtc::PeerConnection::State::Failed ||
                               state == rtc::PeerConnection::State::Disconnected)) {
            remote_peer_lost = true;
            std::cerr << "role=receiver remote_peer_lost state=" << state << '\n';
            break;
        }
        const uint64_t last_heartbeat = last_heartbeat_ms.load();
        if (connected_once && last_heartbeat != 0 &&
            steady_milliseconds() - last_heartbeat > 5000) {
            remote_peer_lost = true;
            std::cerr << "role=receiver remote_peer_lost heartbeat_timeout_ms=5000\n";
            break;
        }
        std::this_thread::sleep_for(100ms);
    }
    const bool connection_timed_out = signaling.connection_timed_out();
    signaling.stop();
    peer->resetCallbacks();
    peer->close();
    if (frame_output) frame_output->stop();
    if (audio_output) audio_output->stop();
    if (pipewire_sink) pipewire_sink->close();
    std::cout << "role=receiver summary rtp_packets=" << rtp_counter->packets.load()
              << " decoded_frames=" << decoded_frames.load()
              << " decode_no_frame=" << decode_errors.load()
              << " audio_rtp_packets=" << audio_rtp_counter->packets.load()
              << " decoded_audio_frames=" << decoded_audio_frames.load()
              << " audio_decode_errors=" << decoded_audio_errors.load() << '\n';
    if (frame_output) {
        const auto output_metrics = frame_output->metrics();
        std::cout << "role=receiver output_frames_submitted=" << output_metrics.submitted
                  << " written=" << output_metrics.written << " dropped=" << output_metrics.dropped
                  << " failures=" << output_metrics.failed << '\n';
        if (!frame_output->last_error().empty())
            std::cerr << "role=receiver output_error=" << frame_output->last_error() << '\n';
    }
    if (audio_output) {
        const auto audio_metrics = audio_output->metrics();
        std::cout << "role=receiver audio_output_frames_submitted=" << audio_metrics.submitted_frames
                  << " written=" << audio_metrics.written_frames
                  << " dropped=" << audio_metrics.dropped_frames
                  << " failures=" << audio_metrics.failed_frames
                  << " underruns=" << pipewire_sink->underruns()
                  << " pw_process_callbacks=" << pipewire_sink->process_callbacks()
                  << " pw_driving=" << pipewire_sink->is_driving() << '\n';
        if (!audio_output->last_error().empty())
            std::cerr << "role=receiver audio_output_error=" << audio_output->last_error() << '\n';
    }
    if (pipewire_sink && pipewire_sink->dropped_frames() != 0)
        std::cerr << "role=receiver pipewire_ring_dropped_frames=" << pipewire_sink->dropped_frames() << '\n';
    return connection_timed_out ? 2 : (remote_peer_lost ? 3 : 0);
}

int run_sender(const std::string& host, bool stereo_audio) {
    wicam::networking::SignalingClient signaling(30000);
    auto generated_nonce = wicam::protocol::generate_secure_nonce();
    if (!generated_nonce) {
        std::cerr << "secure pairing nonce generation failed\n";
        return 1;
    }
    const std::string pairing_nonce = *generated_nonce;
    std::string active_session;
    std::shared_ptr<rtc::PeerConnection> peer;
    std::shared_ptr<rtc::Track> track;
    wicam::media::H264Encoder encoder(1280, 720, 30);
    if (!encoder.open()) {
        std::cerr << "failed to open H264 encoder; libx264 or fallback H264 encoder unavailable\n";
        return 1;
    }
    const uint16_t audio_channels = stereo_audio ? 2 : 1;
    wicam::media::OpusEncoder audio_encoder(audio_channels);
    if (!audio_encoder.open()) {
        std::cerr << "failed to open Opus encoder: "
                  << (audio_encoder.error() ? audio_encoder.error() : "unknown") << '\n';
        return 1;
    }

    rtc::Configuration peer_config;
    peer_config.disableAutoNegotiation = true;
    peer = std::make_shared<rtc::PeerConnection>(peer_config);
    std::atomic_uint64_t last_pong_ms{0};
    std::atomic_uint64_t last_ping_ms{0};
    std::atomic_uint64_t ping_sequence{0};
    std::atomic_bool remote_peer_lost{false};
    std::mutex media_send_mutex;
    std::cout << "role=sender auto_negotiation_disabled="
              << peer->config()->disableAutoNegotiation << '\n';
    peer->onStateChange([](rtc::PeerConnection::State state) {
        std::cout << "connection state=" << state << '\n';
    });
    auto heartbeat = peer->createDataChannel("wicam-control");
    heartbeat->onOpen([&] {
        last_pong_ms = steady_milliseconds();
        std::cout << "role=sender heartbeat_channel=opened\n" << std::flush;
    });
    heartbeat->onMessage([&](rtc::message_variant message) {
        const auto* text = std::get_if<std::string>(&message);
        if (text && text->starts_with("pong:")) last_pong_ms = steady_milliseconds();
    });

    rtc::Description::Video video("video", rtc::Description::Direction::SendOnly);
    video.addH264Codec(96, rtc::DEFAULT_H264_VIDEO_PROFILE);
    video.addSSRC(12345678, "wicam-sender");
    track = peer->addTrack(video);
    track->onOpen([] { std::cout << "role=sender video_track_open=true\n" << std::flush; });
    track->onError([](std::string error) { std::cerr << "role=sender video_track_error=" << error << '\n'; });
    auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(
        12345678, "wicam-sender", 96, rtc::RtpPacketizer::VideoClockRate);
    auto h264_packetizer = std::make_shared<rtc::H264RtpPacketizer>(
        rtc::NalUnit::Separator::StartSequence, rtp);
    auto video_send_counter = std::make_shared<RtpSendCounter>();
    h264_packetizer->addToChain(video_send_counter);
    track->setMediaHandler(h264_packetizer);

    rtc::Description::Audio audio("audio", rtc::Description::Direction::SendOnly);
    const std::string opus_profile = stereo_audio ? rtc::DEFAULT_OPUS_AUDIO_PROFILE
        : "minptime=10;useinbandfec=1;stereo=0;sprop-stereo=0";
    audio.addOpusCodec(111, opus_profile);
    audio.addSSRC(87654321, "wicam-audio");
    auto audio_track = peer->addTrack(audio);
    audio_track->onOpen([] { std::cout << "role=sender audio_track_open=true\n" << std::flush; });
    audio_track->onError([](std::string error) { std::cerr << "role=sender audio_track_error=" << error << '\n'; });
    auto audio_rtp = std::make_shared<rtc::RtpPacketizationConfig>(
        87654321, "wicam-audio", 111, rtc::OpusRtpPacketizer::DefaultClockRate);
    auto opus_packetizer = std::make_shared<rtc::OpusRtpPacketizer>(audio_rtp);
    auto audio_send_counter = std::make_shared<RtpSendCounter>();
    audio_track->setMediaHandler(opus_packetizer);
    opus_packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(audio_rtp));
    opus_packetizer->addToChain(audio_send_counter);

    peer->onLocalDescription([&](rtc::Description description) {
        log_sdp("sender", "local-description", *peer, description.typeString().c_str());
        dump_sdp("sender", "TX-offer", std::string(description));
        if (description.type() != rtc::Description::Type::Offer) {
            std::cerr << "role=sender negotiation_error=unexpected-local-sdp-type\n";
            return;
        }
        signaling.send(wicam::protocol::make_signaling_offer(
            active_session, "sender-123", receiver_id(), std::string(description)));
        std::cout << "role=sender message=SDP_OFFER direction=TX\n" << std::flush;
    });
    peer->onLocalCandidate([&](rtc::Candidate candidate) {
        std::cout << "role=sender message=ICE_CANDIDATE direction=TX mid="
              << candidate.mid() << '\n' << std::flush;
        signaling.send(wicam::protocol::make_ice_candidate(
            active_session, "sender-123", std::string(candidate), candidate.mid()));
    });

    std::atomic_bool paired{false};
    std::atomic_bool pairing_failed{false};
    std::atomic_bool answer_received{false};
    bool remote_answer_applied = false;
    std::mutex candidate_mutex;
    std::vector<rtc::Candidate> pending_candidates;
    auto receive = [&](const std::string& message) {
        auto parsed = wicam::protocol::parse_signaling_message(message);
        if (!parsed) return;
        if (parsed->type == "PAIR_ACCEPT") {
            if (parsed->nonce != pairing_nonce || parsed->sender_id != "sender-123" ||
                parsed->receiver_id != receiver_id() || parsed->session_id.empty()) {
                std::cerr << "pairing response identity or nonce mismatch\n";
                pairing_failed = true;
                return;
            }
            const std::string pairing = wicam::protocol::make_pairing_proof(
                "123456", parsed->nonce, parsed->sender_id, parsed->receiver_id);
            const std::string proof = wicam::protocol::make_session_proof(
                pairing, parsed->session_id, parsed->nonce);
            if (!wicam::protocol::constant_time_equal(proof, parsed->proof)) {
                std::cerr << "pairing proof rejected\n";
                pairing_failed = true;
                return;
            }
            active_session = parsed->session_id;
            paired = true;
            log_sdp("sender", "setLocalDescription-before", *peer, "offer");
            peer->setLocalDescription(rtc::Description::Type::Offer);
            log_sdp("sender", "setLocalDescription-after", *peer, "offer");
        } else if (parsed->type == "PAIR_REJECT" || parsed->type == "SIGNAL_ERROR") {
            std::cerr << "receiver rejected pairing or signaling request\n";
            pairing_failed = true;
        } else if (parsed->type == "SDP_ANSWER") {
            if (parsed->session_id != active_session) {
                std::cerr << "role=sender signaling_rejected=wrong-session\n";
                return;
            }
            bool expected = false;
            if (!answer_received.compare_exchange_strong(expected, true)) {
                std::cerr << "role=sender negotiation_error=duplicate-answer\n";
                return;
            }
            std::cout << "role=sender message=SDP_ANSWER direction=RX\n" << std::flush;
            dump_sdp("sender", "RX-answer", parsed->sdp);
            log_sdp("sender", "setRemoteDescription-before", *peer, "answer");
            if (peer->signalingState() != rtc::PeerConnection::SignalingState::HaveLocalOffer) {
                std::cerr << "role=sender negotiation_error=answer-in-invalid-state actual="
                          << peer->signalingState() << '\n';
                return;
            }
            try {
                rtc::Description answer(parsed->sdp, "answer");
                peer->setRemoteDescription(answer);
                log_sdp("sender", "setRemoteDescription-after", *peer, "answer");
                std::vector<rtc::Candidate> queued;
                {
                    std::lock_guard lock(candidate_mutex);
                    remote_answer_applied = true;
                    queued.swap(pending_candidates);
                }
                for (const auto& candidate : queued) peer->addRemoteCandidate(candidate);
            } catch (const std::exception& error) {
                std::cerr << "role=sender invalid_remote_answer error=" << error.what() << '\n';
            }
        } else if (parsed->type == "ICE_CANDIDATE") {
            if (parsed->session_id != active_session) return;
            try {
                rtc::Candidate candidate(parsed->candidate, parsed->sdp_mid);
                bool add_now = false;
                size_t queued_count = 0;
                {
                    std::lock_guard lock(candidate_mutex);
                    add_now = remote_answer_applied;
                    if (!add_now) pending_candidates.push_back(candidate);
                    queued_count = pending_candidates.size();
                }
                if (add_now) {
                    std::cout << "role=sender message=ICE_CANDIDATE direction=RX\n" << std::flush;
                    peer->addRemoteCandidate(std::move(candidate));
                } else {
                    std::cout << "role=sender buffered_remote_ice count=" << queued_count << '\n';
                }
            } catch (const std::exception& error) {
                std::cerr << "role=sender invalid_remote_ice error=" << error.what() << '\n';
            }
        }
    };

    if (!signaling.connect(host, wicam::protocol::kReceiverControlPort, receive)) {
        std::cerr << "failed to connect to receiver\n";
        return 1;
    }

    signaling.send(wicam::protocol::make_pair_request("sender-123", "123456", pairing_nonce));

    while (!paired && !pairing_failed && !stopped) std::this_thread::sleep_for(10ms);
    if (!paired) {
        signaling.close();
        peer->resetCallbacks();
        peer->close();
        return 1;
    }
    std::atomic_uint64_t audio_packets_sent{0};
    std::jthread audio_sender([&, audio_track](std::stop_token stop_token) {
        auto next_frame_time = std::chrono::steady_clock::now();
        uint64_t frame_index = 0;
        while (!stop_token.stop_requested() && !stopped) {
            next_frame_time += 20ms;
            if (peer->state() == rtc::PeerConnection::State::Connected && audio_track->isOpen()) {
                auto encoded = audio_encoder.encode_test_tone(frame_index++);
                if (encoded) {
                    rtc::binary payload;
                    payload.reserve(encoded->data.size());
                    for (uint8_t byte : encoded->data)
                        payload.push_back(static_cast<std::byte>(byte));
                    {
                        try {
                            std::lock_guard lock(media_send_mutex);
                            audio_track->sendFrame(std::move(payload),
                                rtc::FrameInfo(static_cast<uint32_t>(encoded->timestamp_samples)));
                        } catch (const std::exception& error) {
                            std::cerr << "role=sender opus_send_error=" << error.what() << '\n';
                        }
                    }
                    const uint64_t sent = ++audio_packets_sent;
                    if (sent <= 3 || sent % 50 == 0)
                        std::cout << "role=sender opus_packet_tx=" << sent
                                  << " bytes=" << encoded->data.size()
                                  << " rtp_timestamp=" << encoded->timestamp_samples << '\n' << std::flush;
                } else if (audio_encoder.error()) {
                    std::cerr << "role=sender opus_encode_error=" << audio_encoder.error() << '\n';
                }
            }
            std::this_thread::sleep_until(next_frame_time);
        }
    });
    while (!stopped) {
        if (peer->state() == rtc::PeerConnection::State::Connected && heartbeat->isOpen()) {
            const uint64_t now = steady_milliseconds();
            if (now - last_ping_ms.load() >= 1000) {
                const uint64_t sequence = ++ping_sequence;
                heartbeat->send("ping:" + std::to_string(sequence));
                last_ping_ms = now;
            }
            const uint64_t last_pong = last_pong_ms.load();
            if (last_pong != 0 && now - last_pong > 5000) {
                remote_peer_lost = true;
                std::cerr << "role=sender remote_peer_lost heartbeat_timeout_ms=5000\n";
                break;
            }
        }
        if (peer->state() == rtc::PeerConnection::State::Connected && track && track->isOpen()) {
            static uint64_t frame_index = 0;
            auto encoded = encoder.encode_synthetic(frame_index++);
            if (encoded) {
                rtc::binary packet;
                packet.reserve(encoded->data.size());
                for (uint8_t byte : encoded->data)
                    packet.push_back(static_cast<std::byte>(byte));
                const uint32_t rtp_timestamp = static_cast<uint32_t>(
                    (encoded->timestamp_ns * rtc::RtpPacketizer::VideoClockRate + 500000000ULL) /
                    1000000000ULL);
                {
                    try {
                        std::lock_guard lock(media_send_mutex);
                        track->sendFrame(std::move(packet), rtc::FrameInfo(rtp_timestamp));
                    } catch (const std::exception& error) {
                        std::cerr << "role=sender video_send_error=" << error.what() << '\n';
                    }
                }
                if (frame_index <= 5 || frame_index % 30 == 0)
                    std::cout << "sent_encoded_frame=" << frame_index
                              << " bytes=" << encoded->data.size()
                              << " keyframe=" << encoded->keyframe << '\n';
            }
        }
        std::this_thread::sleep_for(33ms);
    }
    audio_sender.request_stop();
    audio_sender.join();
    std::cout << "role=sender media_rtp_packets video=" << video_send_counter->packets.load()
              << " audio=" << audio_send_counter->packets.load()
              << " opus_packets_sent=" << audio_packets_sent.load() << '\n';
    signaling.close();
    peer->resetCallbacks();
    peer->close();
    return remote_peer_lost ? 3 : 0;
}
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    if (std::getenv("WICAM_RTC_DEBUG")) rtc::InitLogger(rtc::LogLevel::Debug);
    std::string role = "receiver";
    std::string host = "127.0.0.1";
    std::string output_device;
    bool pipewire_output = false;
    bool stereo_audio = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--role" && i + 1 < argc) role = argv[++i];
        if (arg == "--host" && i + 1 < argc) host = argv[++i];
        if (arg == "--v4l2-device" && i + 1 < argc) output_device = argv[++i];
        if (arg == "--pipewire-mic") pipewire_output = true;
        if (arg == "--audio-stereo") stereo_audio = true;
    }
    if (role == "sender") return run_sender(host, stereo_audio);
    if (role == "receiver") return run_receiver(output_device, pipewire_output, stereo_audio);
    std::cerr << "usage: wicam-webrtc-demo --role receiver [--v4l2-device /dev/videoN] "
                 "[--pipewire-mic] [--audio-stereo] | --role sender "
                 "[--host 127.0.0.1] [--audio-stereo]\n";
    return 2;
}
