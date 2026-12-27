#include "wicam/linux/discovery.hpp"

#include "wicam/protocol/protocol.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <iostream>
#include <thread>

namespace wicam::linux {

DiscoveryServer::DiscoveryServer(Options options) : options_(std::move(options)) {}
DiscoveryServer::~DiscoveryServer() { stop(); }

bool DiscoveryServer::start() {
    if (!protocol::validate_instance_id(options_.instance_id)) {
        std::cerr << "invalid receiver instance ID\n";
        return false;
    }

    socket_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (socket_ < 0) return false;

    int reuse = 1;
    ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(options_.port);
    if (::bind(socket_, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0) {
        ::close(socket_);
        socket_ = -1;
        return false;
    }

    running_ = true;
    std::thread([this]() {
        while (running_) {
            char buffer[2048];
            sockaddr_in sender{};
            socklen_t sender_len = sizeof(sender);
            ssize_t length = ::recvfrom(socket_, buffer, sizeof(buffer) - 1, 0,
                                        reinterpret_cast<sockaddr*>(&sender), &sender_len);
            if (length <= 0) continue;
            buffer[length] = '\0';
            std::string message(buffer);
            if (message.rfind("WICAM1|type=DISCOVER|", 0) != 0) continue;

            char address[INET_ADDRSTRLEN];
            ::inet_ntop(AF_INET, &sender.sin_addr, address, sizeof(address));
            std::string response = "WICAM1|type=PRESENT|name=" + options_.name
                + "|id=" + options_.instance_id
                + "|address=" + address;
            ::sendto(socket_, response.data(), response.size(), 0,
                     reinterpret_cast<sockaddr*>(&sender), sender_len);
        }
    }).detach();
    return true;
}

void DiscoveryServer::stop() {
    running_ = false;
    if (socket_ >= 0) {
        ::shutdown(socket_, SHUT_RDWR);
        ::close(socket_);
        socket_ = -1;
    }
}

} // namespace wicam::linux
