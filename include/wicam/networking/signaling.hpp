#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <cstddef>

namespace wicam::networking {

#ifdef _WIN32
using NativeSocket = uintptr_t;
inline constexpr NativeSocket kInvalidSocket = ~NativeSocket{0};
#else
using NativeSocket = int;
inline constexpr NativeSocket kInvalidSocket = -1;
#endif

using SignalingCallback = std::function<void(const std::string&)>;

class SignalingServer {
public:
    struct Options { uint16_t port{48124}; uint32_t timeout_ms{10000}; };
    explicit SignalingServer(Options options);
    ~SignalingServer();

    bool start(SignalingCallback receive);
    bool send(const std::string& message);
    bool connection_timed_out() const;
    std::string last_error() const;
    uint16_t local_port() const;
    void stop();

private:
    Options options_;
    SignalingCallback receive_;
    NativeSocket socket_{kInvalidSocket};
    NativeSocket client_{kInvalidSocket};
    std::atomic_bool running_{false};
    std::atomic_bool connection_timed_out_{false};
    std::mutex send_mutex_;
    std::thread thread_;
    std::string last_error_;
    uint16_t local_port_{0};
};

class SignalingClient {
public:
    explicit SignalingClient(uint32_t timeout_ms = 10000);
    ~SignalingClient();

    bool connect(const std::string& host, uint16_t port, SignalingCallback receive);
    bool send(const std::string& message);
    void close();

private:
    uint32_t timeout_ms_;
    SignalingCallback receive_;
    NativeSocket socket_{kInvalidSocket};
    std::atomic_bool running_{false};
    std::mutex send_mutex_;
    std::thread thread_;
};

bool read_framed_message(NativeSocket socket, std::string& message);
bool write_framed_message(NativeSocket socket, const std::string& message);

} // namespace wicam::networking
