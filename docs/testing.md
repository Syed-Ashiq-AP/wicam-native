# Build and test notes

## Linux

```sh
cmake --preset linux-release
cmake --build --preset linux-release --parallel 2
ctest --preset linux-release --output-on-failure
```

The full suite includes `wicam_core_tests`, `wicam_webrtc_tests`, `wicam_video_output_tests`, and `wicam_audio_tests`. The WebRTC test uses libdatachannel's default ICE bind configuration and the signaling timeout test binds port zero, allowing the OS to allocate an ephemeral TCP port.

In restricted containers that deny socket creation, both network tests fail before negotiation or listener binding. The observed errors are libjuice UDP socket creation `errno=1` and signaling `socket failed: Operation not permitted`. These are environment failures, not reasons to skip or weaken the tests. The Linux CI job runs the unchanged full preset five times on a GitHub-hosted runner with local socket access.

## Windows x64

The Windows CI job uses the Visual Studio 2022 x64 toolchain, Ninja, and the pinned vcpkg registry baseline in `vcpkg-configuration.json`. The vcpkg manifest supplies OpenSSL, libdatachannel/SRTP, GoogleTest, and FFmpeg with OpenH264, Opus, and swscale. It configures `WICAM_BUILD_WINDOWS_SENDER=ON`, builds `wicam-sender`, then runs the portable `wicam_core_tests` target.

Portable test success does not verify Media Foundation or WASAPI runtime access. Device enumeration, actual capture, and Windows-to-Arch transmission still require a Windows 11 device and receiver.
