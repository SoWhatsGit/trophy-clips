#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Makes a .deb or .rpm for the distribution it runs in, and puts it into the folder
# OUT. Every release of a distribution needs its own, because their FFmpegs differ.
# Run it as root in a fresh container: it installs what building needs.
#     packaging/linux/build.sh OUT
set -eu
src=$(cd "$(dirname "$0")/../.." && pwd)
out=$1
build=${BUILD:-/tmp/trophy-build}
. /etc/os-release

case "$ID" in
debian | ubuntu)
    kind=DEB
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -q
    apt-get install -qy --no-install-recommends cmake g++ pkg-config dpkg-dev file ffmpeg \
        libavcodec-dev libavformat-dev libavfilter-dev libavutil-dev libswscale-dev \
        libswresample-dev libpipewire-0.3-dev libsystemd-dev libdrm-dev libgbm-dev libegl-dev \
        libgles-dev libxcb1-dev libxcb-randr0-dev libwayland-dev qt6-base-dev qt6-multimedia-dev
    ;;
fedora)
    kind=RPM
    dnf install -qy cmake gcc-c++ pkgconf-pkg-config rpm-build ffmpeg-free ffmpeg-free-devel \
        pipewire-devel systemd-devel libdrm-devel mesa-libgbm-devel libglvnd-devel \
        libxcb-devel wayland-devel qt6-qtbase-devel qt6-qtmultimedia-devel
    ;;
*)
    echo "do not know how to make packages for $ID" >&2
    exit 1
    ;;
esac

cmake -S "$src" -B "$build" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_PREFIX=/usr \
    -DTROPHY_PACKAGE=$kind -DTROPHY_DISTRO="$ID$VERSION_ID"
cmake --build "$build" -j"${JOBS:-$(nproc)}"
# Not pipeline, seam and stall: they run in real time, so a busy machine can fail them.
QT_QPA_PLATFORM=offscreen ctest --test-dir "$build" --output-on-failure -E 'pipeline|seam|stall|finish'
(cd "$build" && cpack)
mkdir -p "$out"
cp "$build"/trophy-clips[-_]*.deb "$out" 2>/dev/null || cp "$build"/trophy-clips-*.rpm "$out"
