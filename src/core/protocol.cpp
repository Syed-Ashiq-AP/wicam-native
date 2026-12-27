#include "wicam/protocol/protocol.hpp"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <array>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace wicam::protocol {

namespace {

std::string escape(std::string_view value) {
    std::string out;
    for (char c : value) {
        if (c == '\\' || c == '\n' || c == '\r' || c == '|') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string unescape(std::string_view value) {
    std::string out;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            out.push_back(value[++i]);
        } else {
            out.push_back(value[i]);
        }
    }
    return out;
}

std::optional<std::string> field(std::string_view message, std::string_view key) {
    const std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while (pos <= message.size()) {
        size_t end = pos;
        bool escaped = false;
        for (; end < message.size(); ++end) {
            if (message[end] == '\\' && end + 1 < message.size()) {
                ++end;
                continue;
            }
            if (message[end] == '|') break;
        }
        std::string_view part = message.substr(pos, end - pos);
        if (part.starts_with(needle)) return unescape(part.substr(needle.size()));
        if (end == message.size()) break;
        pos = end + 1;
    }
    return std::nullopt;
}

std::string hex(const unsigned char* data, size_t size) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (size_t i = 0; i < size; ++i) out << std::setw(2) << static_cast<unsigned>(data[i]);
    return out.str();
}

std::string hmac_sha256(std::string_view key, std::string_view value) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    unsigned char* result = HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
                                 reinterpret_cast<const unsigned char*>(value.data()), value.size(),
                                 digest.data(), &size);
    if (!result) return {};
    return hex(digest.data(), size);
}

bool valid_ice_candidate(std::string_view value) {
    if (value.starts_with("a=")) value.remove_prefix(2);
    if (!value.starts_with("candidate:")) return false;

    std::array<std::string_view, 16> tokens{};
    size_t count = 0;
    size_t pos = 0;
    while (pos < value.size()) {
        while (pos < value.size() && value[pos] == ' ') ++pos;
        if (pos == value.size()) break;
        size_t end = value.find(' ', pos);
        if (end == std::string_view::npos) end = value.size();
        if (count == tokens.size()) return false;
        tokens[count++] = value.substr(pos, end - pos);
        pos = end;
    }
    if (count < 8 || tokens[0].size() <= 10 || tokens[1].empty() || tokens[3].empty() ||
        tokens[4].empty() || tokens[6] != "typ" || tokens[7].empty()) return false;
    if (tokens[2] != "UDP" && tokens[2] != "TCP" && tokens[2] != "udp" && tokens[2] != "tcp")
        return false;
    if (tokens[7] != "host" && tokens[7] != "srflx" && tokens[7] != "prflx" && tokens[7] != "relay")
        return false;
    if (count % 2 != 0) return false;
    for (size_t i : {size_t{1}, size_t{3}, size_t{5}}) {
        if (tokens[i].empty()) return false;
        for (char c : tokens[i]) if (c < '0' || c > '9') return false;
    }
    return true;
}

std::string base(std::string_view type) {
    std::ostringstream out;
    out << kSignalingMagic << "|v=" << kProtocolVersion << "|type=" << escape(type);
    return out.str();
}

} // namespace

std::string make_discovery_request(std::string_view sender_id) {
    std::ostringstream out;
    out << kDiscoveryMagic << "|type=DISCOVER|sender=" << escape(sender_id);
    return out.str();
}

std::optional<ReceiverAdvertisement> parse_discovery_response(std::string_view message) {
    if (!message.starts_with(kDiscoveryMagic) || message.find("|type=PRESENT|") == std::string_view::npos)
        return std::nullopt;
    auto name = field(message, "name");
    auto id = field(message, "id");
    auto address = field(message, "address");
    if (!name || !id || !address || !validate_instance_id(*id)) return std::nullopt;
    if (name->empty() || name->size() > 64 || address->empty() || address->size() > 128)
        return std::nullopt;
    return ReceiverAdvertisement{*name, *id, *address};
}

std::string make_pair_request(std::string_view sender_id,
                              std::string_view pairing_code,
                              std::string_view nonce) {
    std::ostringstream out;
    out << kSignalingMagic << "|v=" << kProtocolVersion << "|type=PAIR_REQUEST"
        << "|sender=" << escape(sender_id)
        << "|code=" << escape(pairing_code)
        << "|nonce=" << escape(nonce);
    return out.str();
}

std::string make_pair_response(std::string_view receiver_id,
                               std::string_view sender_id,
                               std::string_view nonce,
                               std::string_view session_id,
                               std::string_view proof,
                               bool approved) {
    std::ostringstream out;
    out << base(approved ? "PAIR_ACCEPT" : "PAIR_REJECT")
        << "|receiver=" << escape(receiver_id)
        << "|sender=" << escape(sender_id)
        << "|nonce=" << escape(nonce)
        << "|session=" << escape(session_id)
        << "|proof=" << escape(proof);
    return out.str();
}

std::string make_signaling_offer(std::string_view session_id,
                                 std::string_view sender_id,
                                 std::string_view receiver_id,
                                 std::string_view sdp) {
    std::ostringstream out;
    out << base("SDP_OFFER") << "|session=" << escape(session_id)
        << "|sender=" << escape(sender_id) << "|receiver=" << escape(receiver_id)
        << "|sdp=" << escape(sdp);
    return out.str();
}

std::string make_signaling_answer(std::string_view session_id,
                                  std::string_view receiver_id,
                                  std::string_view sender_id,
                                  std::string_view sdp) {
    std::ostringstream out;
    out << base("SDP_ANSWER") << "|session=" << escape(session_id)
        << "|receiver=" << escape(receiver_id) << "|sender=" << escape(sender_id)
        << "|sdp=" << escape(sdp);
    return out.str();
}

std::string make_ice_candidate(std::string_view session_id,
                               std::string_view peer_id,
                               std::string_view candidate,
                               std::string_view sdp_mid) {
    std::ostringstream out;
    out << base("ICE_CANDIDATE") << "|session=" << escape(session_id)
        << "|peer=" << escape(peer_id) << "|candidate=" << escape(candidate)
        << "|mid=" << escape(sdp_mid);
    return out.str();
}

std::string make_signaling_error(std::string_view session_id,
                                 std::string_view peer_id,
                                 std::string_view error) {
    std::ostringstream out;
    out << base("SIGNAL_ERROR") << "|session=" << escape(session_id)
        << "|peer=" << escape(peer_id) << "|error=" << escape(error);
    return out.str();
}

std::optional<SignalingMessage> parse_signaling_message(std::string_view message) {
    if (!message.starts_with(kSignalingMagic)) return std::nullopt;
    auto version = field(message, "v");
    auto type = field(message, "type");
    if (!version || !type) return std::nullopt;

    char* end = nullptr;
    unsigned long parsed = std::strtoul(version->c_str(), &end, 10);
    if (!end || *end != '\0' || parsed != kProtocolVersion) return std::nullopt;

    const std::string& t = *type;
    if (t != "PAIR_REQUEST" && t != "PAIR_ACCEPT" && t != "PAIR_REJECT" &&
        t != "SDP_OFFER" && t != "SDP_ANSWER" && t != "ICE_CANDIDATE" &&
        t != "SIGNAL_ERROR") return std::nullopt;

    SignalingMessage result;
    result.type = t;
    result.version = kProtocolVersion;
    if (auto x = field(message, "sender")) result.sender_id = *x;
    if (auto x = field(message, "receiver")) result.receiver_id = *x;
    if (auto x = field(message, "nonce")) result.nonce = *x;
    if (auto x = field(message, "code")) result.pairing_code = *x;
    if (auto x = field(message, "proof")) result.proof = *x;
    if (auto x = field(message, "session")) result.session_id = *x;
    if (auto x = field(message, "sdp")) result.sdp = *x;
    if (auto x = field(message, "candidate")) result.candidate = *x;
    if (auto x = field(message, "mid")) result.sdp_mid = *x;
    if (auto x = field(message, "error")) result.error = *x;
    if (auto x = field(message, "peer")) {
        if (result.sender_id.empty()) result.sender_id = *x;
    }

    if (t == "PAIR_REQUEST") {
        if (result.sender_id.empty() || !validate_pairing_code(result.pairing_code) ||
            result.nonce.empty() || result.nonce.size() > 128) return std::nullopt;
    }
    if (t == "SDP_OFFER" || t == "SDP_ANSWER") {
        if (result.session_id.empty() || result.sdp.empty() || result.sdp.size() > 65536)
            return std::nullopt;
    }
    if (t == "ICE_CANDIDATE") {
        if (result.session_id.empty() || result.candidate.size() > 4096 ||
            !valid_ice_candidate(result.candidate))
            return std::nullopt;
    }
    return result;
}

std::string make_pairing_proof(std::string_view pairing_code,
                               std::string_view nonce,
                               std::string_view sender_id,
                               std::string_view receiver_id) {
    const std::string key(pairing_code);
    std::ostringstream value;
    value << nonce << '|' << sender_id << '|' << receiver_id;
    return hmac_sha256(key, value.str());
}

std::string make_session_proof(std::string_view pairing_proof,
                               std::string_view session_id,
                               std::string_view nonce) {
    std::ostringstream value;
    value << pairing_proof << '|' << session_id << '|' << nonce;
    return hmac_sha256(pairing_proof, value.str());
}

bool constant_time_equal(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    return CRYPTO_memcmp(left.data(), right.data(), left.size()) == 0;
}

bool validate_instance_id(std::string_view id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return false;
        } else if (!((id[i] >= '0' && id[i] <= '9') ||
                     (id[i] >= 'a' && id[i] <= 'f') ||
                     (id[i] >= 'A' && id[i] <= 'F'))) {
            return false;
        }
    }
    return true;
}

bool validate_pairing_code(std::string_view code) {
    if (code.size() != 6) return false;
    for (char c : code) if (c < '0' || c > '9') return false;
    return true;
}

std::optional<std::string> generate_secure_nonce(size_t bytes) {
    if (bytes < 16 || bytes > 64) return std::nullopt;
    std::array<unsigned char, 64> random{};
    if (RAND_bytes(random.data(), static_cast<int>(bytes)) != 1) return std::nullopt;
    static constexpr char hex_chars[] = "0123456789abcdef";
    std::string nonce(bytes * 2, '\0');
    for (size_t i = 0; i < bytes; ++i) {
        nonce[i * 2] = hex_chars[random[i] >> 4];
        nonce[i * 2 + 1] = hex_chars[random[i] & 0x0f];
    }
    return nonce;
}

bool validate_nonce(std::string_view nonce) {
    if (nonce.size() < 32 || nonce.size() > 128) return false;
    for (char c : nonce)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    return true;
}

PairingAttemptPolicy::PairingAttemptPolicy(uint32_t maximum_attempts,
                                           std::chrono::seconds timeout)
    : maximum_attempts_(maximum_attempts), timeout_(timeout),
      expires_at_(std::chrono::steady_clock::now() + timeout) {}

PairingAttemptPolicy::AttemptResult PairingAttemptPolicy::record_attempt() {
    const auto now = std::chrono::steady_clock::now();
    if (expired(now)) reset();
    if (attempts_ >= maximum_attempts_) return {false, 0};
    ++attempts_;
    const uint32_t remaining = maximum_attempts_ > attempts_
        ? maximum_attempts_ - attempts_ : 0;
    return {true, remaining};
}

bool PairingAttemptPolicy::expired(std::chrono::steady_clock::time_point now) const {
    return now >= expires_at_;
}

void PairingAttemptPolicy::reset() {
    attempts_ = 0;
    expires_at_ = std::chrono::steady_clock::now() + timeout_;
}
} // namespace wicam::protocol
