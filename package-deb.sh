#!/bin/sh
# Build from an existing stripped Debian 13 binary of the host architecture.
set -eu
src=${1:-./via-lite}
out=${2:-./via-lite_0.1.0_$(dpkg --print-architecture).deb}
arch=$(dpkg --print-architecture)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
chmod 0755 "$stage"
install -D -m 0755 "$src" "$stage/usr/bin/via-lite"
mkdir -m 0755 "$stage/DEBIAN"
printf '%s\n' 'Package: via-lite' 'Version: 0.1.0' "Architecture: $arch" 'Section: web' 'Priority: optional' 'Maintainer: Via Lite prototype' 'Depends: libc6, libglib2.0-0t64, libgtk-4-1, libwebkitgtk-6.0-4, ca-certificates' 'Suggests: xvfb, xauth, dbus-daemon' 'Description: Minimal single-view graphical WebKitGTK browser' > "$stage/DEBIAN/control"
dpkg-deb --root-owner-group --build "$stage" "$out"
