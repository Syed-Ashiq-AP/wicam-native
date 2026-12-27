#include "wicam/media/media_profile.hpp"

namespace wicam::media {

VideoProfile VideoProfile::balanced720() {
    return VideoProfile{1280, 720, 30, 2500, 6000};
}

VideoProfile VideoProfile::balanced1080() {
    return VideoProfile{1920, 1080, 30, 4000, 9000};
}

AudioProfile AudioProfile::mono48k() {
    return AudioProfile{48000, AudioChannels::Mono};
}

AudioProfile AudioProfile::stereo48k() {
    return AudioProfile{48000, AudioChannels::Stereo};
}

void set_resolution(MediaProfile& profile, Resolution resolution) {
    profile.video = resolution == Resolution::P1080
        ? VideoProfile::balanced1080()
        : VideoProfile::balanced720();
}

const char* resolution_name(Resolution resolution) {
    return resolution == Resolution::P1080 ? "1920x1080" : "1280x720";
}

} // namespace wicam::media
