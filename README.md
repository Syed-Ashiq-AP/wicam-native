# WiCam Native

WiCam Native turns a Windows laptop's physical camera and microphone into native virtual devices on an Arch Linux laptop over the local network.

## Current status

The localhost two-process libdatachannel audio/video transport is verified. H.264 frames are decoded as owned YUV420P plane views and sent to V4L2. Opus audio is encoded at 48 kHz, packetized with RTP, received and decoded, then delivered through a bounded async audio queue. The receiver can expose decoded audio as a native PipeWire `Audio/Source` named `wicam_microphone`. The receiver has a five-second WebRTC data-channel heartbeat timeout.

Run the transport receiver with `--pipewire-mic --v4l2-device /dev/videoN` to enable both outputs. A live PipeWire capture produced a 96,000-sample F32 mono recording with a peak level of -13.43 dB. The source is linkable by `pw-record --target wicam_microphone`; bounded ring pressure may drop/underfill frames when consumer scheduling is slow. Real V4L2 loopback output remains hardware-dependent. Windows capture/GUI remains incomplete.

## Build on Arch

```sh
cmake --preset linux-release
cmake --build --preset linux-release
ctest --test-dir build/linux-release --output-on-failure
```

## Requirements

- CMake 3.25+, Ninja, C++20 compiler
- GoogleTest for shared-core tests
- Arch packages: `v4l-utils`, `libdatachannel`, FFmpeg development libraries; optional virtual output requires `v4l2loopback-dkms`

Never install kernel drivers or create virtual devices without explicit user approval.
