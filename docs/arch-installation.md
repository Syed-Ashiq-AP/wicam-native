# Arch Linux Installation

## User receiver

```sh
./scripts/install-receiver.sh
systemctl --user enable --now wicam-receiver.service
systemctl --user status wicam-receiver.service
```

## Virtual camera

The setup script asks for approval before installing or loading v4l2loopback:

```sh
./scripts/setup-virtual-camera.sh
```

This requires administrator privileges and may require a reboot if the DKMS module is not loaded.

The setup script only performs installation/module loading after its interactive confirmation. Do not load kernel modules or alter Secure Boot settings without explicit approval. This project does not perform either operation automatically.

## Test decoded audio output

PipeWire is used directly; no custom kernel module is required.

Start the receiver with the virtual microphone source:

```sh
./build/linux-release/wicam-webrtc-demo --role receiver --pipewire-mic
```

Verify the node and record decoded mono audio:

```sh
pw-cli ls Node | grep -A12 -B2 wicam_microphone
pw-record --target wicam_microphone --rate 48000 --channels 1 --format f32 --raw -n 96000 /tmp/wicam-opus.raw
```

The sender demo uses the synthetic 48 kHz tone by default:

```sh
./build/linux-release/wicam-webrtc-demo --role sender --host 127.0.0.1
```

Use `--audio-stereo` on both sender and receiver for stereo SDP negotiation. The source remains bounded; slow consumers may produce underruns or ring drops, which are reported in receiver metrics.

## Test decoded video output

After creating the loopback device, identify its actual node and reported format:

```sh
v4l2-ctl --list-devices
v4l2-ctl --device=/dev/videoN --all
v4l2-ctl --device=/dev/videoN --list-formats-ext
```

Start the receiver output sink:

```sh
./build/linux-release/wicam-webrtc-demo --role receiver --v4l2-device /dev/videoN
```

Connect the Windows sender to the receiver's LAN address. The Linux sender demo can be used for localhost verification:

```sh
./build/linux-release/wicam-webrtc-demo --role sender --host 127.0.0.1
```

For local frame inspection, use a V4L2 consumer such as:

```sh
ffplay -f v4l2 -video_size 1280x720 -framerate 30 /dev/videoN
```

Chrome/Firefox selection must be checked separately after a real loopback device is available. A `/dev/video*` node alone is not proof of usable camera output. This host currently has `/dev/video0` as a UVC capture device and `/dev/video1` as its metadata node; no loopback output device is installed or loaded.

## Removal

```sh
systemctl --user disable --now wicam-receiver.service
rm -f ~/.local/bin/wicam-receiver ~/.local/bin/wicam-setup-virtual-camera
rm -f ~/.config/systemd/user/wicam-receiver.service
rm -rf ~/.config/wicam
systemctl --user daemon-reload
```
