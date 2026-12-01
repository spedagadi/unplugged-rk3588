#!/bin/bash
# Install the host packages the SDK build needs.
# Target: Ubuntu 24.04 (the FriendlyElec base image).  Idempotent.
set -euo pipefail
[ "$(id -u)" -eq 0 ] && SUDO="" || SUDO="sudo"

$SUDO apt-get update
$SUDO apt-get install -y --no-install-recommends \
    build-essential git pkg-config meson ninja-build cmake python3 python3-setuptools \
    \
    `# FFmpeg: Rockchip MPP / RGA` \
    librockchip-mpp-dev librga-dev libdrm-dev libv4l-dev \
    \
    `# libplacebo` \
    libegl-dev libgles-dev libgbm-dev libdisplay-info-dev \
    \
    `# mpv: wayland, audio, subs, misc` \
    libwayland-dev libwayland-bin wayland-protocols libxkbcommon-dev \
    libasound2-dev libpipewire-0.3-dev libpulse-dev libsndio-dev \
    libass-dev libbluray-dev libarchive-dev libjpeg-dev liblcms2-dev \
    liblua5.2-dev libuchardet-dev libzimg-dev libsixel-dev \
    libva-dev libvdpau-dev zlib1g-dev \
    \
    `# video-device diagnostics` \
    v4l-utils

echo "deps installed."
echo "NOTE: distro package versions are recorded in the SDK manifest, not pinned."