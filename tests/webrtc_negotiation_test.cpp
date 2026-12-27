#include <gtest/gtest.h>
#include <rtc/rtc.hpp>
#include "wicam/networking/signaling.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

TEST(WebRtcNegotiation, AppliesOneOfferAndOneAnswer) {
    if (std::getenv("WICAM_RTC_DEBUG")) rtc::InitLogger(rtc::LogLevel::Debug);
    rtc::Configuration configuration;
    configuration.disableAutoNegotiation = true;
    auto sender = std::make_shared<rtc::PeerConnection>(configuration);
    auto receiver = std::make_shared<rtc::PeerConnection>(configuration);

    rtc::Description::Video send_video("video", rtc::Description::Direction::SendOnly);
    send_video.addH264Codec(96, rtc::DEFAULT_H264_VIDEO_PROFILE);
    auto sender_track = sender->addTrack(send_video);

    rtc::Description::Video receive_video("video", rtc::Description::Direction::RecvOnly);
    receive_video.addH264Codec(96, rtc::DEFAULT_H264_VIDEO_PROFILE);
    auto receiver_track = receiver->addTrack(receive_video);

    std::atomic_uint offers{0};
    std::atomic_uint answers{0};
    std::atomic_uint sender_candidate_count{0};
    std::atomic_uint receiver_candidate_count{0};
    std::atomic_bool receiver_offer_applied{false};
    std::atomic_bool sender_answer_applied{false};
    std::mutex candidate_mutex;
    std::condition_variable connected_cv;
    std::vector<rtc::Candidate> early_sender_candidates;
    std::vector<rtc::Candidate> early_receiver_candidates;
    bool receiver_has_remote_offer = false;
    bool sender_has_remote_answer = false;
    bool sender_connected = false;
    bool receiver_connected = false;
    bool sender_track_open = false;
    bool receiver_track_open = false;

    sender_track->onOpen([&] {
        std::lock_guard lock(candidate_mutex);
        sender_track_open = true;
        connected_cv.notify_all();
    });
    receiver_track->onOpen([&] {
        std::lock_guard lock(candidate_mutex);
        receiver_track_open = true;
        connected_cv.notify_all();
    });

    sender->onStateChange([&](rtc::PeerConnection::State state) {
        if (state == rtc::PeerConnection::State::Connected) {
            std::lock_guard lock(candidate_mutex);
            sender_connected = true;
            connected_cv.notify_all();
        }
    });
    receiver->onStateChange([&](rtc::PeerConnection::State state) {
        if (state == rtc::PeerConnection::State::Connected) {
            std::lock_guard lock(candidate_mutex);
            receiver_connected = true;
            connected_cv.notify_all();
        }
    });

    receiver->onLocalDescription([&](rtc::Description description) {
        ASSERT_EQ(description.type(), rtc::Description::Type::Answer);
        ++answers;
        // libdatachannel dispatches this callback before setLocalDescription's final
        // stable-state notification. The stable state is asserted after connectivity below.
        sender->setRemoteDescription(description);
        std::vector<rtc::Candidate> queued;
        {
            std::lock_guard lock(candidate_mutex);
            sender_has_remote_answer = true;
            queued.swap(early_receiver_candidates);
        }
        for (const auto& candidate : queued) sender->addRemoteCandidate(candidate);
        sender_answer_applied = true;
    });

    sender->onLocalDescription([&](rtc::Description description) {
        ASSERT_EQ(description.type(), rtc::Description::Type::Offer);
        ++offers;
        receiver->setRemoteDescription(description);
        EXPECT_EQ(receiver->signalingState(), rtc::PeerConnection::SignalingState::HaveRemoteOffer);
        receiver_offer_applied = true;
        std::vector<rtc::Candidate> queued;
        {
            std::lock_guard lock(candidate_mutex);
            receiver_has_remote_offer = true;
            queued.swap(early_sender_candidates);
        }
        for (const auto& candidate : queued) receiver->addRemoteCandidate(candidate);
        receiver->setLocalDescription(rtc::Description::Type::Answer);
    });

    sender->onLocalCandidate([&](rtc::Candidate candidate) {
        ++sender_candidate_count;
        bool apply = false;
        {
            std::lock_guard lock(candidate_mutex);
            apply = receiver_has_remote_offer;
            if (!apply) early_sender_candidates.push_back(candidate);
        }
        if (apply) receiver->addRemoteCandidate(std::move(candidate));
    });
    receiver->onLocalCandidate([&](rtc::Candidate candidate) {
        ++receiver_candidate_count;
        bool apply = false;
        {
            std::lock_guard lock(candidate_mutex);
            apply = sender_has_remote_answer;
            if (!apply) early_receiver_candidates.push_back(candidate);
        }
        if (apply) sender->addRemoteCandidate(std::move(candidate));
    });

    try {
        sender->setLocalDescription(rtc::Description::Type::Offer);
    } catch (const std::exception& error) {
        sender->resetCallbacks();
        receiver->resetCallbacks();
        sender->close();
        receiver->close();
        FAIL() << "setLocalDescription(Offer) failed during ICE gathering: " << error.what()
               << "; sender_candidates=" << sender_candidate_count.load()
               << "; receiver_candidates=" << receiver_candidate_count.load()
               << "; default libdatachannel ICE bind policy was used";
        return;
    }

    {
        std::unique_lock lock(candidate_mutex);
        const bool connected = connected_cv.wait_for(lock, 8s, [&] {
            return sender_connected && receiver_connected && sender_track_open && receiver_track_open;
        });
        EXPECT_TRUE(connected) << "sender_candidates=" << sender_candidate_count.load()
                               << " receiver_candidates=" << receiver_candidate_count.load();
    }

    EXPECT_EQ(offers.load(), 1u);
    EXPECT_EQ(answers.load(), 1u);
    EXPECT_TRUE(receiver_offer_applied.load());
    EXPECT_TRUE(sender_answer_applied.load());
    EXPECT_EQ(sender->signalingState(), rtc::PeerConnection::SignalingState::Stable);
    EXPECT_EQ(receiver->signalingState(), rtc::PeerConnection::SignalingState::Stable);
    EXPECT_TRUE(sender_track_open);
    EXPECT_TRUE(receiver_track_open);

    sender->resetCallbacks();
    receiver->resetCallbacks();
    sender->close();
    receiver->close();
}

TEST(WebRtcNegotiation, RejectsMalformedRemoteSdp) {
    rtc::Configuration configuration;
    configuration.disableAutoNegotiation = true;
    auto peer = std::make_shared<rtc::PeerConnection>(configuration);

    EXPECT_THROW({
        rtc::Description malformed("not an SDP description", "offer");
        peer->setRemoteDescription(std::move(malformed));
    }, std::exception);
    EXPECT_EQ(peer->signalingState(), rtc::PeerConnection::SignalingState::Stable);

    peer->resetCallbacks();
    peer->close();
}

TEST(Signaling, ReportsConnectionTimeout) {
    wicam::networking::SignalingServer server({0, 50});
    ASSERT_TRUE(server.start([](const std::string&) {})) << server.last_error();
    ASSERT_NE(server.local_port(), 0u) << "listener did not receive an ephemeral port";

    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (!server.connection_timed_out() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);

    const bool timed_out = server.connection_timed_out();
    server.stop();
    EXPECT_TRUE(timed_out) << "listener did not report timeout before the test deadline";
}
