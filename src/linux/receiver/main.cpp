#include "wicam/linux/discovery.hpp"

#include <csignal>
#include <cstdlib>
#include <atomic>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>

#include <unistd.h>

namespace {
std::atomic_bool stopped{false};
void on_signal(int) { stopped = true; }

std::string uuid() {
    std::random_device rd;
    std::uniform_int_distribution<uint32_t> d(0, 15);
    std::uniform_int_distribution<uint32_t> variant(8, 11);
    const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) out += '-';
        else if (i == 14) out += '4';
        else if (i == 19) out += hex[variant(rd)];
        else out += hex[d(rd)];
    }
    return out;
}

std::string config_path() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"))
        return std::string(xdg) + "/wicam/receiver.conf";
    if (const char* home = std::getenv("HOME"))
        return std::string(home) + "/.config/wicam/receiver.conf";
    return ".wicam-receiver.conf";
}

std::string read_instance_id() {
    if (const char* id = std::getenv("WICAM_INSTANCE_ID")) return id;
    std::ifstream file(config_path());
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind("instance_id=", 0) == 0) return line.substr(12);
    }
    return {};
}

void write_instance_id(const std::string& id) {
    std::string path = config_path();
    size_t slash = path.rfind('/');
    if (slash != std::string::npos) {
        std::string command = "mkdir -p '" + path.substr(0, slash) + "'";
        if (std::system(command.c_str()) != 0) return;
    }
    std::ofstream file(path, std::ios::trunc);
    if (file) file << "instance_id=" << id << '\n';
}
}

int main(int argc, char** argv) {
    bool status_only = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--status") status_only = true;
        if (arg == "--help") {
            std::cout << "wicam-receiver --status | (runs discovery service)\n"
                         "Environment: WICAM_INSTANCE_ID, XDG_CONFIG_HOME\n";
            return 0;
        }
    }

    std::string id = read_instance_id();
    if (id.empty()) {
        id = uuid();
        write_instance_id(id);
    }

    if (status_only) {
        std::cout << "WiCam Receiver\nStatus: discovery service not started in this process\n"
                  << "Instance ID: " << id << '\n'
                  << "Config: " << config_path() << '\n';
        return 0;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    wicam::linux::DiscoveryServer::Options options;
    options.instance_id = id;
    wicam::linux::DiscoveryServer server(options);
    if (!server.start()) {
        std::cerr << "failed to start WiCam discovery on UDP port 48123\n";
        return 1;
    }

    std::cout << "WiCam Receiver listening on UDP 48123\nInstance ID: " << id << '\n';
    while (!stopped) pause();
    server.stop();
    std::cout << "WiCam Receiver stopped\n";
    return 0;
}
