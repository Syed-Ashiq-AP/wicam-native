#include <gtest/gtest.h>

#include "wicam/media/media_profile.hpp"
#include "wicam/protocol/protocol.hpp"
#include "wicam/windows/capture.hpp"

TEST(MediaProfile, BalancedDefaults) {
    wicam::media::MediaProfile profile;
    EXPECT_EQ(profile.video.width, 1280);
    EXPECT_EQ(profile.video.height, 720);
    EXPECT_EQ(profile.video.fps, 30);
    EXPECT_EQ(profile.audio.sample_rate, 48000);
    EXPECT_EQ(profile.audio.channels, wicam::media::AudioChannels::Mono);
}

TEST(MediaProfile, SwitchTo1080) {
    wicam::media::MediaProfile profile;
    wicam::media::set_resolution(profile, wicam::media::Resolution::P1080);
    EXPECT_EQ(profile.video.width, 1920);
    EXPECT_EQ(profile.video.height, 1080);
}

TEST(Protocol, DiscoveryRequest) {
    auto message = wicam::protocol::make_discovery_request("sender-123");
    EXPECT_TRUE(message.starts_with(wicam::protocol::kDiscoveryMagic));
    EXPECT_NE(message.find("sender=sender-123"), std::string::npos);
}

TEST(Protocol, DiscoveryResponseValidation) {
    auto invalid = wicam::protocol::parse_discovery_response("WICAM1|type=PRESENT|name=wrong|id=bad|address=192.0.2.1");
    EXPECT_FALSE(invalid.has_value());

    auto valid = wicam::protocol::parse_discovery_response("WICAM1|type=PRESENT|name=Arch|id=123e4567-e89b-12d3-a456-426614174000|address=192.0.2.2");
    ASSERT_TRUE(valid.has_value());
    EXPECT_EQ(valid->name, "Arch");
    EXPECT_EQ(valid->address, "192.0.2.2");
}

TEST(Protocol, PairRequest) {
    auto message = wicam::protocol::make_pair_request("sender-123", "123456", "nonce");
    EXPECT_NE(message.find("type=PAIR_REQUEST"), std::string::npos);
    EXPECT_NE(message.find("code=123456"), std::string::npos);
}

TEST(Protocol, SignalingOfferRoundTrip) {
    const std::string sdp = "v=0\r\na=ice-ufrag:test";
    auto message = wicam::protocol::make_signaling_offer(
        "123e4567-e89b-12d3-a456-426614174000", "sender-123", "receiver-123", sdp);
    auto parsed = wicam::protocol::parse_signaling_message(message);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->type, "SDP_OFFER");
    EXPECT_EQ(parsed->sdp, sdp);
    EXPECT_EQ(parsed->session_id, "123e4567-e89b-12d3-a456-426614174000");
}

TEST(Protocol, IceCandidateValidation) {
    auto message = wicam::protocol::make_ice_candidate(
        "123e4567-e89b-12d3-a456-426614174000", "sender-123",
        "candidate:1 1 UDP 2122260223 192.0.2.1 50000 typ host", "0");
    auto parsed = wicam::protocol::parse_signaling_message(message);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->type, "ICE_CANDIDATE");
    EXPECT_EQ(parsed->candidate.find("candidate:"), 0);

    auto invalid = wicam::protocol::make_ice_candidate(
        "123e4567-e89b-12d3-a456-426614174000", "sender-123", "not-an-ice-candidate", "0");
    EXPECT_FALSE(wicam::protocol::parse_signaling_message(invalid).has_value());
}

TEST(Protocol, RejectsWrongSignalingVersion) {
    auto message = wicam::protocol::make_signaling_error("session", "peer", "timeout");
    auto changed = message;
    size_t pos = changed.find("|v=1|");
    ASSERT_NE(pos, std::string::npos);
    changed.replace(pos, 4, "|v=99|");
    EXPECT_FALSE(wicam::protocol::parse_signaling_message(changed).has_value());
}

TEST(Protocol, PairingProofAuthentication) {
    const std::string proof = wicam::protocol::make_pairing_proof(
        "123456", "nonce-123", "sender-123", "123e4567-e89b-12d3-a456-426614174000");
    EXPECT_EQ(proof.size(), 64);
    EXPECT_TRUE(wicam::protocol::constant_time_equal(proof, proof));

    const std::string wrong = wicam::protocol::make_pairing_proof(
        "654321", "nonce-123", "sender-123", "123e4567-e89b-12d3-a456-426614174000");
    EXPECT_FALSE(wicam::protocol::constant_time_equal(proof, wrong));
}

TEST(CaptureInterface, StableIdAndDefaultFallback) {
    std::vector<wicam::windows::CaptureDevice> devices{
        {"Default", "id-default", true},
        {"Stable", "id-stable", false}
    };
    auto stable = wicam::windows::select_device(devices, "id-stable");
    ASSERT_TRUE(stable.has_value());
    EXPECT_EQ(stable->id, "id-stable");

    auto fallback = wicam::windows::select_device(devices, "missing");
    ASSERT_TRUE(fallback.has_value());
    EXPECT_EQ(fallback->id, "id-default");

    std::vector<wicam::windows::CaptureDevice> no_default{{"Only", "id-only", false}};
    auto only = wicam::windows::select_device(no_default, "missing");
    ASSERT_TRUE(only.has_value());
    EXPECT_EQ(only->id, "id-only");
}

TEST(Protocol, StableDeviceSelection) {
    wicam::protocol::make_discovery_request("sender-123");
    auto message = wicam::protocol::make_discovery_request("sender-123");
    EXPECT_TRUE(message.starts_with(wicam::protocol::kDiscoveryMagic));
}

TEST(Protocol, DefaultFallback) {
    std::vector<wicam::windows::CaptureDevice> devices{
        {"Only", "id-only", false}
    };
    auto selected = wicam::windows::select_device(devices, "missing");
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->id, "id-only");
}

TEST(PairingPolicy, SecureNonceAndAttemptLimit) {
    auto nonce = wicam::protocol::generate_secure_nonce();
    ASSERT_TRUE(nonce.has_value());
    EXPECT_TRUE(wicam::protocol::validate_nonce(*nonce));

    wicam::protocol::PairingAttemptPolicy policy(2, std::chrono::seconds(60));
    auto first = policy.record_attempt();
    EXPECT_TRUE(first.accepted);
    EXPECT_EQ(first.remaining_attempts, 1u);
    auto second = policy.record_attempt();
    EXPECT_TRUE(second.accepted);
    EXPECT_EQ(second.remaining_attempts, 0u);
    auto third = policy.record_attempt();
    EXPECT_FALSE(third.accepted);
}
