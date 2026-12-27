# Architecture

`Laptop A` captures and encodes media using Windows APIs and sends it using encrypted WebRTC. `Laptop B` negotiates the peer connection, decodes media, writes YUYV frames to v4l2loopback, and creates a PipeWire audio source.

The UDP discovery service is LAN-only and responds only with a receiver name, stable instance ID, and address. It does not open a media endpoint. Media starts only after pairing and WebRTC DTLS/SRTP negotiation.

## Bounded media policy

- Video queues: at most 8 frames
- Audio queues: at most 100 ms
- Network jitter and congestion do not accumulate unbounded history
- Receiver reconnect replaces stale peer state

## Current implementation

Implemented and built on Linux: shared media profiles, protocol validation, HMAC pairing response proofs, TCP framed signaling transport, UDP discovery responder, FFmpeg H.264 encode/decode, libdatachannel media transport, owned decoded YUV420P frame views, stride-aware YUYV conversion, V4L2 writer, bounded asynchronous frame output, and systemd packaging. The demo uses a five-second WebRTC data-channel heartbeat to detect remote loss independently of local shutdown. The current six-digit pairing code travels in cleartext on TCP; see [protocol.md](protocol.md) for its limits.

The Windows sender source now connects Media Foundation and WASAPI capture to the shared encoders and signaling lifecycle. It has not been built or run on Windows 11 in this workspace.

Confirmed on localhost: SDP/ICE negotiation, connected H.264 and Opus tracks, RTP receive, 1280x720 H.264 decoding, 48 kHz mono/stereo Opus decoding, and frame delivery through conversion/async-output paths. A native PipeWire `Audio/Source` named `wicam_microphone` is implemented and successfully linked to `pw-record` for PCM capture. A live 96,000-sample F32 capture measured peak -13.43 dB and RMS -17.46 dB. The current host has only a UVC capture device and no v4l2loopback module/device, so writes to a real virtual camera and browser consumption have not been tested. The production `wicam-receiver` executable still runs discovery only; media output currently uses `wicam-webrtc-demo`.

Decoded-frame output is YUV420P with owned AVFrame-backed planes, independent per-plane strides, and a timestamp derived from the 90 kHz RTP clock. The output worker has a bounded three-frame queue and drops the oldest queued frame under pressure. YUYV conversion honors source plane strides and the V4L2 device's negotiated bytes-per-line and sizeimage values.
