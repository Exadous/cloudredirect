#!/usr/bin/env bash
# Copy the built library and CLI into flatpak/ for the Flatpak manifest.
#   scripts/stage-flatpak.sh                       x86-64, from build-steamrt64
#   scripts/stage-flatpak.sh build-arm64 aarch64   arm64
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
cr_build_dir="${1:-build-steamrt64}"
cr_arch="${2:-x86_64}"
python3 scripts/check-linux64-abi.py "$cr_build_dir/cloud_redirect.so" --cli "$cr_build_dir/cloud_redirect_cli" --arch "$cr_arch"
install -m755 "$cr_build_dir/cloud_redirect.so" flatpak/cloud_redirect.so
install -m755 "$cr_build_dir/cloud_redirect_cli" flatpak/cloud_redirect_cli
