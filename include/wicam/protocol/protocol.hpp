#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <chrono>

namespace wicam::protocol {

inline constexpr uint16_t kDiscoveryPort = 48123;
inline constexpr uint16_t kReceiverControlPort = 48124;
inline constexpr std::string_view kDiscoveryMagic = "WICAM1";
inline constexpr std::string_view kSignalingMagic = "WICAM2";
inline constexpr uint32_t kProtocolVersion = 1;

struct ReceiverAdvertisement {
    std::string name;
    std::string instance_id;
    std::string address;
};

struct SignalingMessage {
    std::string type;
    uint32_t version{kProtocolVersion};
    std::string sender_id;
    std::string receiver_id;
    std::string nonce;
    std::string pairing_code;
    std::string proof;
    std::string session_id;
    std::string sdp;
    std::string candidate;
    std::string sdp_mid;
    std::string error;
};

std::string make_discovery_request(std::string_view sender_id);
std::optional<ReceiverAdvertisement> parse_discovery_response(std::string_view message);

std::string make_pair_request(std::string_view sender_id,
                              std::string_view pairing_code,
                              std::string_view nonce);
std::string make_pair_response(std::string_view receiver_id,
                               std::string_view sender_id,
                               std::string_view nonce,
                               std::string_view session_id,
                               std::string_view proof,
                               bool approved);
std::string make_signaling_offer(std::string_view session_id,
                                 std::string_view sender_id,
                                 std::string_view receiver_id,
                                 std::string_view sdp);
std::string make_signaling_answer(std::string_view session_id,
                                  std::string_view receiver_id,
                                  std::string_view sender_id,
                                  std::string_view sdp);
std::string make_ice_candidate(std::string_view session_id,
                               std::string_view peer_id,
                               std::string_view candidate,
                               std::string_view sdp_mid);
std::string make_signaling_error(std::string_view session_id,
                                 std::string_view peer_id,
                                 std::string_view error);

std::optional<SignalingMessage> parse_signaling_message(std::string_view message);
std::string make_pairing_proof(std::string_view pairing_code,
                               std::string_view nonce,
                               std::string_view sender_id,
                               std::string_view receiver_id);
std::string make_session_proof(std::string_view pairing_proof,
                               std::string_view session_id,
                               std::string_view nonce);
bool constant_time_equal(std::string_view left, std::string_view right);

bool validate_instance_id(std::string_view id);
bool validate_pairing_code(std::string_view code);

std::optional<std::string> generate_secure_nonce(size_t bytes = 16);
bool validate_nonce(std::string_view nonce);

class PairingAttemptPolicy {
public:
    struct AttemptResult { bool accepted{false}; uint32_t remaining_attempts{0}; };

    explicit PairingAttemptPolicy(uint32_t maximum_attempts = 5,
                                  std::chrono::seconds timeout = std::chrono::seconds(60));
    AttemptResult record_attempt();
    bool expired(std::chrono::steady_clock::time_point now) const;
    void reset();

private:
    uint32_t maximum_attempts_;
    std::chrono::seconds timeout_;
    uint32_t attempts_{0};
    std::chrono::steady_clock::time_point expires_at_;
};

} // namespace wicam::protocol
