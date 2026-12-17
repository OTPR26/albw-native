#!/usr/bin/env bash
# Portable release AppImage: packs the current build (build/albw, from ./build.sh) inside an Ubuntu
# 22.04 container, so the bundled SDL3 and fallback libraries need glibc <= 2.35 and the AppImage
# runs on Ubuntu 22.04 / 24.04, Debian 12+, Fedora, Arch, SteamOS, ... (the game binary itself needs
# glibc <= 2.34: native/runtime/glibc_compat.c). Needs podman or docker (ALBW_CONTAINER=<path>: that one).
#
#   tools/make_release_appimage.sh [output]      default: build/release/ALBW-native-x86_64.AppImage
#
# The plain tools/make_appimage.sh packs with this machine's libraries: fine for this machine,
# not portable to systems with an older glibc.
set -euo pipefail
cd "$(dirname "$0")/.."
VER=$(cat VERSION 2>/dev/null || true)
OUT=${1:-build/release/ALBW-native${VER:+-v$VER}-x86_64.AppImage}
[[ -x build/albw ]] || { echo "build/albw not found: run ./build.sh first"; exit 1; }
CT=${ALBW_CONTAINER:-$(command -v podman || command -v docker || true)}
[[ -n $CT ]] || { echo "needs podman or docker"; exit 1; }
WORK=$(mktemp -d -p build appimage-release.XXXX)
trap 'rm -rf "${WORK:?}"' EXIT
mkdir -p "$(dirname "$OUT")"
tools/build_appimage_runtime.sh   # the start-up stub a release must carry (it runs from Steam)
cat > "$WORK/pack.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
cd /src
# Every step stops the release with its log. v0.4.0 shipped an SDL3 without its Wayland backend
# ("SDL_Init: wayland not available" on every Wayland desktop, GitHub #81): its configure had not found
# the Wayland development files, and the package step, the configure output and the checks were silent.
fail_log() { echo "== $1 (end of $2):"; tail -n 40 "$2"; exit 1; }
# build.sh's Ubuntu package list (in a bash of its own, so any failing step inside stops it)
bash -euo pipefail -c "$(sed -n '/^install_deps() {/,/^}/p' build.sh); install_deps" > /tmp/deps.log 2>&1 \
    || fail_log 'apt: build.sh install_deps failed' /tmp/deps.log
# what SDL3's configure needs, named here even where install_deps has it: X11 (32-bit libraries and
# headers), Wayland (wayland-scanner, the Wayland / EGL / xkbcommon headers and pkg-config files; SDL
# loads the 32-bit libraries at run time) and PulseAudio
apt-get install -y -qq curl file ca-certificates git cmake ninja-build gcc-multilib g++-multilib binutils pkg-config \
    libwayland-dev libwayland-bin libegl-dev libxkbcommon-dev libpulse-dev \
    libdecor-0-0:i386 libxss1:i386 libxinerama1:i386 libdbus-1-3:i386 \
    libx11-dev:i386 libxext-dev:i386 libxcursor-dev:i386 libxi-dev:i386 libxfixes-dev:i386 libxrandr-dev:i386 \
    libxss-dev:i386 libxrender-dev:i386 libxkbcommon-dev:i386 libxinerama-dev:i386 libxtst-dev:i386 x11proto-dev \
    > /tmp/apt.log 2>&1 || fail_log 'apt: could not install the SDL3 build packages' /tmp/apt.log
mkdir -p /work/build/deps && cd /work
echo "== building 32-bit SDL3 (Ubuntu 22.04)"
git -c advice.detachedHead=false clone -q --depth 1 --branch release-3.4.20 https://github.com/libsdl-org/SDL build/deps/SDL
CC=gcc CXX=g++ cmake -S build/deps/SDL -B build/deps/SDL/b -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS=-m32 -DCMAKE_CXX_FLAGS=-m32 -DCMAKE_SHARED_LINKER_FLAGS=-m32 \
    -DCMAKE_INSTALL_PREFIX=/work/build/deps/sdl3-i686 -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF -DSDL_X11=ON -DSDL_X11_SHARED=ON \
    -DSDL_WAYLAND=ON -DSDL_WAYLAND_SHARED=ON -DSDL_PULSEAUDIO=ON -DSDL_PULSEAUDIO_SHARED=ON \
    > /tmp/sdl-cmake.log 2>&1 || fail_log 'SDL3 configure failed' /tmp/sdl-cmake.log
grep -E '^--   SDL_(X11|WAYLAND|PULSEAUDIO)(_SHARED)? ' /tmp/sdl-cmake.log | sed 's/^--  /  /'
! grep -qE '^--   SDL_(X11|WAYLAND|PULSEAUDIO)(_SHARED)? +\(Wanted: ON\): OFF' /tmp/sdl-cmake.log \
    || fail_log 'SDL3 configure dropped X11, Wayland or PulseAudio' /tmp/sdl-cmake.log
{ cmake --build build/deps/SDL/b && cmake --install build/deps/SDL/b; } > /tmp/sdl-build.log 2>&1 \
    || fail_log 'SDL3 build failed' /tmp/sdl-build.log
# the libraries SDL loads at run time: without X11 every X11 / XWayland system says "x11 not available"
# (GitHub #8), without Wayland every Wayland session "wayland not available" (#81)
SDL_LIB=/work/build/deps/sdl3-i686/lib/libSDL3.so.0
strings -a "$SDL_LIB" > /tmp/sdl.strings   # (a file: grep -q on a pipe would cut strings off, a pipefail error)
for so in libX11.so.6 libwayland-client.so.0 libwayland-egl.so.1 libwayland-cursor.so.0 libxkbcommon.so.0 libpulse.so.0; do
    grep -qx "$so" /tmp/sdl.strings || { echo "SDL3 was built WITHOUT $so support"; exit 1; }
done
cat > /tmp/sdl_drivers.c <<'C'
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
int main(void) {   /* the video drivers compiled in: wayland and x11 must both be there */
    int wl = 0, x11 = 0;
    printf("   SDL %d video drivers:", SDL_GetVersion());
    for (int i = 0; i < SDL_GetNumVideoDrivers(); i++) {
        const char *d = SDL_GetVideoDriver(i);
        printf(" %s", d);
        wl |= !strcmp(d, "wayland");
        x11 |= !strcmp(d, "x11");
    }
    printf("\n");
    return wl && x11 ? 0 : 1;
}
C
gcc -m32 -I/work/build/deps/sdl3-i686/include /tmp/sdl_drivers.c -L/work/build/deps/sdl3-i686/lib -lSDL3 -o /tmp/sdl_drivers \
    && LD_LIBRARY_PATH=/work/build/deps/sdl3-i686/lib /tmp/sdl_drivers || { echo "SDL3 lacks the wayland or x11 video driver"; exit 1; }
cp -r /src/tools /src/packaging /work/
# the licence texts (packaging/copy_licenses.sh)
cp /src/LICENSE /src/LICENSE.MIT /work/
mkdir -p /work/third_party/wayland /work/native/render
cp /src/third_party/wayland/COPYING-* /work/third_party/wayland/
cp /src/native/render/stb_image.h /work/native/render/
cp /src/VERSION /work/ 2>/dev/null || true
cp /src/build/albw /work/build/
# the game must not export native/platform/gl.h's GL function pointers: they would interpose libGL for
# Steam's overlay, which then crashes calling one (GitHub #82; tools/link.sh checks this as well)
leak=$(readelf -W --dyn-syms /work/build/albw 2>/dev/null | awk '$7 != "UND" && $8 ~ /^(gl|egl|glX)[A-Z]/ {print $8}')
[[ -z $leak ]] || { echo "build/albw exports GL symbols (GitHub #82): $(echo $leak | head -c 300)"; exit 1; }
# glibc: the game <= 2.34 (runtime/glibc_compat.c), the bundled SDL3 <= 2.35 (this container). (binutils
# 2.38 cannot read the newer clang's DWARF: its warnings go to /dev/null, the symbol tables read fine)
glibc_max() { objdump -T "$1" 2>/dev/null | grep -o 'GLIBC_[0-9.]*' | sed 's/GLIBC_//' | sort -uV | tail -1; }
for f in /work/build/albw:2.34 "$SDL_LIB":2.35; do
    v=$(glibc_max "${f%:*}") lim=${f##*:}
    [[ $(printf '%s\n%s\n' "$v" "$lim" | sort -V | tail -1) == "$lim" ]] || { echo "${f%:*} needs glibc $v (> $lim)"; exit 1; }
    echo "   $(basename "${f%:*}"): glibc $v (<= $lim)"
done
mkdir -p /work/build/appimage-tools
cp /src/build/appimage-tools/runtime-x86_64 /src/build/appimage-tools/runtime-x86_64.key /work/build/appimage-tools/
[[ -f /src/build/albw.ssmap ]] && cp /src/build/albw.ssmap /work/build/
export LD_LIBRARY_PATH=/work/build/deps/sdl3-i686/lib
tools/make_appimage.sh /out/ALBW-native-x86_64.AppImage > /tmp/appimage.log 2>&1 || fail_log 'make_appimage.sh failed' /tmp/appimage.log
grep -E '^==|not bundled' /tmp/appimage.log
EOF
"$CT" run --rm -v "$PWD":/src:ro,z -v "$PWD/$WORK":/out:Z docker.io/library/ubuntu:22.04 bash /out/pack.sh
mv "$WORK/ALBW-native-x86_64.AppImage" "$OUT"
echo "== release AppImage: $OUT"
