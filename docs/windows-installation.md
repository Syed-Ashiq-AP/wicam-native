# Windows 11 Sender

## Native sender status

The Windows sender is implemented as a platform target for Windows 11 x64. It uses Media Foundation for camera capture and WASAPI for microphone capture. The first executable is CLI-based.

No Windows executable is claimed operational until built with the Windows SDK and exercised against real devices.

## Requirements

- Windows 11 x64
- Visual Studio 2022 with Desktop development with C++
- Windows 10/11 SDK
- CMake 3.25+
- libdatachannel, FFmpeg/libopus development libraries, OpenSSL, and H.264 support

The repository includes a vcpkg manifest for OpenSSL, libdatachannel with SRTP, GoogleTest, and FFmpeg with OpenH264, Opus, and swscale. Use a current vcpkg checkout with the x64-windows triplet. The manifest selects OpenH264 to avoid requiring an x264/GPL build; FFmpeg must expose an H.264 encoder and the libopus encoder at runtime.

The CMake target also accepts an x64 FFmpeg development package root with `include/libavcodec/avcodec.h` and import libraries for `avcodec`, `avutil`, and `swscale` through `-DWICAM_FFMPEG_ROOT=<package-root>`. Runtime DLLs must be beside the executable or on `PATH`.

Ordinary capture does not require administrator privileges. Windows Privacy settings must allow camera and microphone access for Desktop apps.

## Build

```powershell
cmake --preset windows-x64-sender -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows -DWICAM_FFMPEG_ROOT="$pwd/vcpkg_installed/x64-windows"
cmake --build --preset windows-x64-sender --config Release
ctest --preset windows-x64-sender
```

The target output is `wicam-sender.exe`.

The sender starts when invoked and runs until Ctrl+C. `--synthetic` keeps the generated demo input available for transport checks without camera or microphone capture.

## Device discovery

```powershell
wicam-sender.exe --list-cameras
wicam-sender.exe --list-microphones
```

Select stable device IDs and start the receiver address:

```powershell
wicam-sender.exe --camera <camera-symbolic-link> --microphone <microphone-endpoint-id> --receiver <arch-ipv4> --pairing-code <six-digits> --width 1280 --height 720 --fps 30
```

When IDs are omitted, the first enumerated camera and Windows default microphone are used. A missing explicitly selected device is reported as an error.

## Networking and security

Receiver TCP signaling uses port 48124. UDP discovery uses port 48123. Set `WICAM_PAIRING_CODE` to the same six digits before starting `wicam-webrtc-demo` on Arch; pass it with `--pairing-code` on Windows. The current protocol sends this code in cleartext over TCP and does not prompt for human approval. The receiver allows five attempts per connection window, rejects replayed nonces, and expires sessions after ten minutes. These measures do not prevent passive LAN observers from learning or offline-guessing the code. Keep both machines on a trusted private LAN and do not expose these ports publicly.

Media is protected by libdatachannel DTLS/SRTP after pairing. The TCP framing channel itself is not TLS-encrypted. Firewall rules are not changed automatically.

## Remaining Windows validation

The Linux environment cannot enumerate or capture Windows devices or verify Windows SDK linking. Real validation requires Windows 11 plus the Arch receiver:

1. Enumerate cameras and microphones.
2. Capture 1280×720 30 FPS video and 48 kHz WASAPI audio.
3. Connect to the Arch receiver.
4. Verify H.264 reaches V4L2.
5. Verify Opus reaches PipeWire.
6. Verify real microphone and camera content, timestamps, frame loss, and recovery.

No Windows build, device enumeration, or real-device streaming result is available from this Linux workspace. Compilation of the Linux receiver does not validate Windows SDK or FFmpeg package compatibility.
