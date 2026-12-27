#pragma once

#include <cstdint>
#include <string>

namespace wicam::media {

enum class Resolution : uint8_t { P720, P1080 };
enum class AudioChannels : uint8_t { Mono, Stereo };

struct VideoProfile {
    uint32_t width{1280};
    uint32_t height{720};
    uint32_t fps{30};
    uint32_t start_bitrate_kbps{2500};
    uint32_t max_bitrate_kbps{6000};

    static VideoProfile balanced720();
    static VideoProfile balanced1080();
};

struct AudioProfile {
    uint32_t sample_rate{48000};
    AudioChannels channels{AudioChannels::Mono};

    static AudioProfile mono48k();
    static AudioProfile stereo48k();
};

struct MediaProfile {
    VideoProfile video{VideoProfile::balanced720()};
    AudioProfile audio{AudioProfile::mono48k()};
};

void set_resolution(MediaProfile& profile, Resolution resolution);
const char* resolution_name(Resolution resolution);

} // namespace wicam::media
