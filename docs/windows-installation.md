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

Ordinary capture does not require administrator privileges. Windows Privacy settings must allow camera and microphone access for Desktop apps.

## Build

```powershell
cmake --preset windows-x64-sender
cmake --build --preset windows-x64-sender --config Release
```

The target output is `wicam-sender.exe`.

## Device discovery

```powershell
wicam-sender.exe --list-cameras
wicam-sender.exe --list-microphones
```

Select stable device IDs and start the receiver address:

```powershell
wicam-sender.exe --camera <camera-symbolic-link> --microphone <microphone-endpoint-id> --receiver <arch-ipv4> --width 1280 --height 720 --fps 30
```

When IDs are omitted, the Windows default camera/microphone is selected and the first active device is used as fallback.

## Networking and security

Receiver TCP signaling uses port 48124. UDP discovery uses port 48123. Operation remains LAN-only. The six-digit code is human-approved and is never used as the DTLS-SRTP media key. Pairing proofs use HMAC-SHA256 over the nonce, sender ID, and receiver ID. Session proofs expire and pairing attempts are bounded. Do not expose these ports publicly.

Media is protected by libdatachannel DTLS/SRTP after pairing. The TCP framing channel itself is not TLS-encrypted. Firewall rules are not changed automatically.

## Remaining Windows validation

The Linux environment cannot enumerate or capture Windows devices or verify Windows SDK linking. Real validation requires Windows 11 plus the Arch receiver:

1. Enumerate cameras and microphones.
2. Capture 1280×720 30 FPS video and 48 kHz WASAPI audio.
3. Connect to the Arch receiver.
4. Verify H.264 reaches V4L2.
5. Verify Opus reaches PipeWire.
6. Verify real microphone and camera content, timestamps, frame loss, and recovery.
