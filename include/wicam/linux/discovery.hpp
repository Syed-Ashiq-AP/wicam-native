#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace wicam::linux {

class DiscoveryServer {
public:
    struct Options {
        uint16_t port{48123};
        std::string name{"WiCam Receiver"};
        std::string instance_id;
    };

    explicit DiscoveryServer(Options options);
    ~DiscoveryServer();

    DiscoveryServer(const DiscoveryServer&) = delete;
    DiscoveryServer& operator=(const DiscoveryServer&) = delete;

    bool start();
    void stop();

private:
    Options options_;
    int socket_{-1};
    std::atomic_bool running_{false};
};

} // namespace wicam::linux
