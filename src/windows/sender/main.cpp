#include "wicam/windows/capture.hpp"

#include <iostream>
#include <memory>
#include <string>

int main(int argc, char** argv) {
    bool list_cameras = false;
    bool list_microphones = false;
    std::string camera_id;
    std::string microphone_id;
    std::string receiver = "127.0.0.1";
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t fps = 30;

    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--list-cameras") list_cameras = true;
        else if (arg == "--list-microphones") list_microphones = true;
        else if (arg == "--camera" && i + 1 < argc) camera_id = argv[++i];
        else if (arg == "--microphone" && i + 1 < argc) microphone_id = argv[++i];
        else if (arg == "--receiver" && i + 1 < argc) receiver = argv[++i];
        else if (arg == "--width" && i + 1 < argc) width = std::stoul(argv[++i]);
        else if (arg == "--height" && i + 1 < argc) height = std::stoul(argv[++i]);
        else if (arg == "--fps" && i + 1 < argc) fps = std::stoul(argv[++i]);
        else if (arg == "--help") {
            std::cout
                << "wicam-sender options:\n"
                << "  --list-cameras\n"
                << "  --list-microphones\n"
                << "  --camera <stable-device-id>\n"
                << "  --microphone <stable-device-id>\n"
                << "  --receiver <IPv4-address>\n"
                << "  --width 1280 --height 720 --fps 30\n";
            return 0;
        }
    }

    if (list_cameras) {
        std::cout << "Cameras:\n";
        for (const auto& camera : wicam::windows::enumerate_video_devices())
            std::cout << (camera.is_default ? "[default] " : "") << camera.name
                      << " id=" << camera.id << '\n';
    }
    if (list_microphones) {
        std::cout << "Microphones:\n";
        for (const auto& microphone : wicam::windows::enumerate_audio_devices())
            std::cout << (microphone.is_default ? "[default] " : "") << microphone.name
                      << " id=" << microphone.id << '\n';
    }

    std::cout << "Receiver: " << receiver
              << " resolution=" << width << 'x' << height
              << " fps=" << fps << '\n';
    std::cout << "Real Media Foundation/WASAPI/WebRTC sender startup is not yet executed in this Linux build.\n";
    return list_cameras || list_microphones ? 0 : 1;
}
