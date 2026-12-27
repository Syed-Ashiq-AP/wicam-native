#include "wicam/networking/signaling.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#define close_socket(fd) ::closesocket(static_cast<SOCKET>(fd))
#define wait_for_poll(fd, timeout_ms) ::WSAPoll(&(fd), 1, (timeout_ms))
using NativePollFd = WSAPOLLFD;
using NativeAddressLength = int;
static bool ws_initialized() {
    static WSADATA data{};
    static bool initialized = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    return initialized;
}
#else
#define close_socket(fd) ::close(fd)
#define wait_for_poll(fd, timeout_ms) ::poll(&(fd), 1, (timeout_ms))
using NativePollFd = pollfd;
using NativeAddressLength = socklen_t;
#endif

namespace wicam::networking {

namespace {
bool invalid_socket(NativeSocket socket) { return socket == kInvalidSocket; }
std::string socket_error_message(const char* operation) {
#ifdef _WIN32
    return std::string(operation) + " failed with Winsock error " + std::to_string(WSAGetLastError());
#else
    return std::string(operation) + " failed: " + std::strerror(errno);
#endif
}
bool recv_exact(NativeSocket fd, void* output, size_t size) {
    auto* bytes = static_cast<uint8_t*>(output);
    size_t done = 0;
    while (done < size) {
#ifdef _WIN32
        int n = ::recv(static_cast<SOCKET>(fd), reinterpret_cast<char*>(bytes + done),
                       static_cast<int>(size - done), 0);
        int error_code = WSAGetLastError();
#else
        ssize_t n = ::recv(fd, bytes + done, size - done, 0);
        int error_code = errno;
#endif
        if (n == 0) return false;
        if (n < 0) {
#ifdef _WIN32
            if (error_code == WSAEINTR) continue;
#else
            if (error_code == EINTR) continue;
#endif
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool send_exact(NativeSocket fd, const void* input, size_t size) {
    auto* bytes = static_cast<const uint8_t*>(input);
    size_t done = 0;
    while (done < size) {
#ifdef _WIN32
        int n = ::send(static_cast<SOCKET>(fd), reinterpret_cast<const char*>(bytes + done),
                       static_cast<int>(size - done), 0);
        int error_code = WSAGetLastError();
#else
        ssize_t n = ::send(fd, bytes + done, size - done, MSG_NOSIGNAL);
        int error_code = errno;
#endif
        if (n == 0) return false;
        if (n < 0) {
#ifdef _WIN32
            if (error_code == WSAEINTR) continue;
#else
            if (error_code == EINTR) continue;
#endif
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}
}

bool read_framed_message(NativeSocket socket, std::string& message) {
    uint32_t length = 0;
    if (!recv_exact(socket, &length, sizeof(length))) return false;
    length = ntohl(length);
    if (length == 0 || length > 65536) return false;
    message.resize(length);
    return recv_exact(socket, message.data(), length);
}

bool write_framed_message(NativeSocket socket, const std::string& message) {
    if (message.empty() || message.size() > 65536) return false;
    uint32_t length = htonl(static_cast<uint32_t>(message.size()));
    return send_exact(socket, &length, sizeof(length)) && send_exact(socket, message.data(), message.size());
}

SignalingServer::SignalingServer(Options options) : options_(options) {}
SignalingServer::~SignalingServer() { stop(); }

bool SignalingServer::start(SignalingCallback receive) {
#ifdef _WIN32
    if (!ws_initialized()) return false;
#endif
    receive_ = std::move(receive);
    connection_timed_out_ = false;
    last_error_.clear();
    local_port_ = 0;
    socket_ = static_cast<NativeSocket>(::socket(AF_INET, SOCK_STREAM, 0));
    if (invalid_socket(socket_)) { last_error_ = socket_error_message("socket"); return false; }
    int reuse = 1;
#ifdef _WIN32
    ::setsockopt(static_cast<SOCKET>(socket_), SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#else
    ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(options_.port);
    if (::bind(static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_), reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        last_error_ = socket_error_message("bind");
        close_socket(socket_); socket_ = kInvalidSocket;
        return false;
    }
    if (::listen(static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_), 4) < 0) {
        last_error_ = socket_error_message("listen");
        close_socket(socket_); socket_ = kInvalidSocket;
        return false;
    }
    sockaddr_in bound{};
    NativeAddressLength bound_size = sizeof(bound);
    if (::getsockname(static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_),
                      reinterpret_cast<sockaddr*>(&bound), &bound_size) == 0)
        local_port_ = ntohs(bound.sin_port);

    running_ = true;
    thread_ = std::thread([this]() {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(options_.timeout_ms);
        while (running_ && std::chrono::steady_clock::now() < deadline) {
            NativePollFd accept_poll{static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_), POLLIN, 0};
            if (wait_for_poll(accept_poll, 100) <= 0) continue;
            sockaddr_in peer{};
            NativeAddressLength peer_size = sizeof(peer);
            NativeSocket accepted = static_cast<NativeSocket>(::accept(
                static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_),
                reinterpret_cast<sockaddr*>(&peer), &peer_size));
            {
                std::lock_guard lock(send_mutex_);
                client_ = accepted;
            }
            break;
        }
        if (invalid_socket(client_)) {
            if (running_) {
                connection_timed_out_ = true;
                running_ = false;
                std::cerr << "signaling connection timeout after " << options_.timeout_ms << " ms\n";
            }
            return;
        }
        while (running_) {
            NativePollFd input{static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(client_), POLLIN, 0};
            if (wait_for_poll(input, 100) <= 0) continue;
            std::string message;
            if (!read_framed_message(client_, message)) break;
            if (receive_) receive_(message);
        }
    });
    return true;
}

bool SignalingServer::send(const std::string& message) {
    std::lock_guard lock(send_mutex_);
    return client_ != kInvalidSocket && write_framed_message(client_, message);
}

bool SignalingServer::connection_timed_out() const {
    return connection_timed_out_;
}

std::string SignalingServer::last_error() const { return last_error_; }
uint16_t SignalingServer::local_port() const { return local_port_; }

void SignalingServer::stop() {
    running_ = false;
    {
        std::lock_guard lock(send_mutex_);
#ifdef _WIN32
        if (client_ != kInvalidSocket) ::shutdown(static_cast<SOCKET>(client_), SD_BOTH);
#else
        if (client_ != kInvalidSocket) ::shutdown(client_, SHUT_RDWR);
#endif
    }
    if (thread_.joinable()) thread_.join();
    {
        std::lock_guard lock(send_mutex_);
        if (client_ != kInvalidSocket) { close_socket(client_); client_ = kInvalidSocket; }
        if (socket_ != kInvalidSocket) { close_socket(socket_); socket_ = kInvalidSocket; }
    }
}

SignalingClient::SignalingClient(uint32_t timeout_ms) : timeout_ms_(timeout_ms) {}
SignalingClient::~SignalingClient() { close(); }

bool SignalingClient::connect(const std::string& host, uint16_t port, SignalingCallback receive) {
#ifdef _WIN32
    if (!ws_initialized()) return false;
#endif
    receive_ = std::move(receive);
    socket_ = static_cast<NativeSocket>(::socket(AF_INET, SOCK_STREAM, 0));
    if (invalid_socket(socket_)) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1) {
        close_socket(socket_); socket_ = kInvalidSocket;
        return false;
    }
    if (::connect(static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_),
                  reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        close_socket(socket_); socket_ = kInvalidSocket;
        return false;
    }

    running_ = true;
    thread_ = std::thread([this]() {
        while (running_) {
            NativePollFd input{static_cast<decltype(::socket(AF_INET, SOCK_STREAM, 0))>(socket_), POLLIN, 0};
            if (wait_for_poll(input, 100) <= 0) continue;
            std::string message;
            if (!read_framed_message(socket_, message)) break;
            if (receive_) receive_(message);
        }
    });
    return true;
}

bool SignalingClient::send(const std::string& message) {
    std::lock_guard lock(send_mutex_);
    return socket_ != kInvalidSocket && write_framed_message(socket_, message);
}

void SignalingClient::close() {
    running_ = false;
    {
        std::lock_guard lock(send_mutex_);
#ifdef _WIN32
        if (socket_ != kInvalidSocket) ::shutdown(static_cast<SOCKET>(socket_), SD_BOTH);
#else
        if (socket_ != kInvalidSocket) ::shutdown(socket_, SHUT_RDWR);
#endif
    }
    if (thread_.joinable()) thread_.join();
    {
        std::lock_guard lock(send_mutex_);
        if (socket_ != kInvalidSocket) { close_socket(socket_); socket_ = kInvalidSocket; }
    }
}

} // namespace wicam::networking
