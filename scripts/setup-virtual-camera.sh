#!/usr/bin/env bash
set -euo pipefail

printf 'This will request administrator privileges to install/load v4l2loopback.\n'
read -r -p 'Proceed? [y/N] ' answer
[[ "$answer" =~ ^[Yy]$ ]] || exit 0

if command -v pacman >/dev/null; then
    sudo pacman -S --needed v4l2loopback-dkms
fi
sudo modprobe v4l2loopback card_label='WiCam Native Virtual Camera' exclusive_caps=1

for dev in /sys/class/video4linux/video*; do
    [[ -e "$dev" ]] || continue
    name=$(cat "$dev/name" 2>/dev/null || true)
    if [[ "$name" == *"WiCam Native Virtual Camera"* ]]; then
        echo "${dev##*/}"
    fi
done
