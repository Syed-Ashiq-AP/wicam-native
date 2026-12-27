#!/usr/bin/env bash
set -euo pipefail

project_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build_dir="$project_root/build/linux-release"

cmake --preset linux-release >/dev/null
cmake --build --preset linux-release
install -Dm755 "$build_dir/wicam-receiver" "$HOME/.local/bin/wicam-receiver"
install -Dm755 "$project_root/scripts/setup-virtual-camera.sh" "$HOME/.local/bin/wicam-setup-virtual-camera"
install -Dm755 "$project_root/packaging/systemd/wicam-receiver.service" "$HOME/.config/systemd/user/wicam-receiver.service"
systemctl --user daemon-reload

printf 'Receiver installed as a user service. Start with:\n'
printf '  systemctl --user enable --now wicam-receiver.service\n'
printf 'Virtual camera setup is separate and requires explicit approval; run:\n'
printf '  wicam-setup-virtual-camera\n'
