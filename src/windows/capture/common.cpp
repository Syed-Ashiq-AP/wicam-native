#include "wicam/windows/capture.hpp"

namespace wicam::windows {

std::optional<CaptureDevice> select_device(const std::vector<CaptureDevice>& devices,
                                           std::string_view id) {
    if (!id.empty()) {
        for (const auto& device : devices)
            if (device.id == id) return device;
    }
    for (const auto& device : devices)
        if (device.is_default) return device;
    return devices.empty() ? std::nullopt : std::optional<CaptureDevice>{devices.front()};
}

} // namespace wicam::windows
