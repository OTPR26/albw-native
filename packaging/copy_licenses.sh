#!/usr/bin/env bash
# packaging/copy_licenses.sh <folder>: the licence texts every package ships (GPL-2.0-or-later and the
# third-party parts). Called by windows/build_windows.sh, tools/make_appimage.sh and packaging/android/build_apk.sh.
set -euo pipefail
[[ $# -eq 1 ]] || { echo "usage: packaging/copy_licenses.sh <folder>"; exit 2; }
mkdir -p "$1"
OUT=$(cd "$1" && pwd)
cd "$(dirname "$0")/.."
cp LICENSE LICENSE.MIT packaging/licenses/*.txt "$OUT/"
cp third_party/wayland/COPYING-wayland "$OUT/Wayland.txt"
cp third_party/wayland/COPYING-wayland-protocols "$OUT/Wayland-protocols.txt"
# stb_image: its licence is the last comment of the header
sed -n '/^This software is available under 2 licenses/,/^\*\//p' native/render/stb_image.h | sed '$d' > "$OUT/stb_image.txt"
[[ -s $OUT/stb_image.txt ]] || { echo "copy_licenses: no licence text found in stb_image.h"; exit 1; }
