#!/usr/bin/env bash
# Launch the native ALBW port.
#
#   ./run.sh                 run the last built game (says so when sources changed since the last link)
#   ./run.sh --link          relink first (after code changes; a few minutes), then run
#   ./run.sh --gdb           run under gdb (shows where it stops)
#   ./run.sh --usa | --eu    play the American / European ROM: ALBW_ROM when set, else the one recorded in
#                            ~/.config/albw-port/rom_path_usa / rom_path; the other region's file is refused,
#                            and --usa needs the American product code (CTR-P-BZLE).
#                            Default: the American one when its path is in rom_path_usa, else the European one.
#                            The game keeps the American ROM's save states in states-usa by itself (states only
#                            load with the ROM they were saved with; ALBW_STATE_DIR overrides). Saves are shared.
#   ./run.sh --viewer [model [index]]   asset viewer: draws a model + texture decoded from your ROM
#                            e.g. the title tree (textures in a second file):
#   ALBW_VIEWER_TEXFILE=World/Course/fld_o_Common.bch ./run.sh --viewer 'Archive/FieldLight10.szs#c640797a'
#   ./run.sh --scale 3       window size multiplier (default 2), other args are passed through
#   ./run.sh --qt [--demo | viewer args]   Qt frontend (64-bit) with the asset viewer as content
#                            (or the platform test scene); the game attaches to it once 64-bit
#
# Environment (defaults shown):
#   ALBW_ROM        path to your decrypted .3ds (RomFS is read from it)
#   ALBW_SAVE_DIR   save folder            (~/.local/share/albw-port/save)
#   ALBW_GFX_TRACE=1  print frame/swap counters once a second
#   ALBW_GL_DEBUG=1   OpenGL debug messages
#   ALBW_TRACE_CTORS=1  print every static constructor during startup
#   ALBW_WINDOWS=separate|joined   one window per screen (default) or both screens in one window,
#                   for this run (F5 toggles at runtime and saves the choice in layout.cfg)
#
# Controls: arrows = circle pad, X = A, Z = B, S = X, A = Y, Q/W = L/R, Enter = Start,
#           Backspace = Select, IJKL = D-pad, mouse on the bottom screen = touch,
#           Esc = menu (zoom out: Esc > Display > Camera zoom out), PageDown / PageUp = zoom out / back in.
#           The full list is in README.md, "Controls".
set -euo pipefail
cd "$(dirname "$0")"

# which ROM: --usa / --eu, else the American one when recorded; ALBW_ROM from the environment wins over the default
CFG="${XDG_CONFIG_HOME:-$HOME/.config}/albw-port"
REGION=
KEEP=()
for a in "$@"; do
    case "$a" in
        --usa) REGION=usa ;;
        --eu) REGION=eu ;;
        *) KEEP+=("$a") ;;
    esac
done
set -- "${KEEP[@]+"${KEEP[@]}"}"
# the product code of a ROM (NCCH +0x150; in a .3ds the first partition, from NCSD +0x120); empty when unreadable.
# A relative name gets ./ (a name starting with '-' is no option to od), and the little-endian u32 is put together
# from bytes (od --endian is GNU-only; busybox and BSD od lack it).
rom_code() {
    local f=$1 base=0 b
    [[ $f == /* ]] || f=./$f
    if [[ $(dd if="$f" bs=1 skip=256 count=4 status=none 2>/dev/null) == NCSD ]]; then
        read -r -a b < <(od -An -tu1 -j288 -N4 "$f" 2>/dev/null) || true
        [[ ${#b[@]} == 4 ]] && base=$(( (b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24) * 512 ))
    fi
    [[ $(dd if="$f" bs=1 skip=$((base + 256)) count=4 status=none 2>/dev/null) == NCCH ]] || return 0
    dd if="$f" bs=1 skip=$((base + 336)) count=10 status=none 2>/dev/null | tr -d '\0'
}
# --usa only for a file whose product code says so: the game plays a file without one (a rebuilt image) as the
# European ROM, with the European states folder. --eu refuses only the American file; any other code is the game's
# to judge (it says why in a popup).
region_check() {
    local code
    code=$(rom_code "$ALBW_ROM")
    if [[ $REGION == usa && $code == CTR-P-BZLP ]]; then
        echo "--usa: '$ALBW_ROM' is the European ROM ($code). Put the American ROM's path in $CFG/rom_path_usa, or use --eu"
        exit 1
    elif [[ $REGION == usa && $code != CTR-P-BZLE ]]; then
        echo "--usa: '$ALBW_ROM' is not the American ROM (product code: ${code:-none}, CTR-P-BZLE expected); the game" \
             "would play it as the European one. Put its path in $CFG/rom_path and use --eu, or remove $CFG/rom_path_usa"
        exit 1
    elif [[ $REGION == eu && $code == CTR-P-BZLE ]]; then
        echo "--eu: '$ALBW_ROM' is the American ROM ($code). Put the European ROM's path in $CFG/rom_path, or use --usa"
        exit 1
    fi
}
USA_ROM=$(cat "$CFG/rom_path_usa" 2>/dev/null || true)
[[ -z "$REGION" && -z "${ALBW_ROM:-}" && -f "$USA_ROM" ]] && REGION=usa
if [[ "$REGION" == usa ]]; then
    : "${ALBW_ROM:=$USA_ROM}"
    [[ -f "$ALBW_ROM" ]] || { echo "American ROM not found: '$ALBW_ROM'. Put its path in $CFG/rom_path_usa"; exit 1; }
    export ALBW_ROM
    region_check   # the game picks states-usa itself (native/runtime/state_dir.h), after portable mode
elif [[ "$REGION" == eu ]]; then
    # checked here, before --qt, like --usa (ALBW_ROM when set, else rom_path)
    : "${ALBW_ROM:=$(cat "$CFG/rom_path" 2>/dev/null || true)}"
    if [[ -n "$ALBW_ROM" ]]; then
        export ALBW_ROM
        [[ -f "$ALBW_ROM" ]] && region_check
    else
        unset ALBW_ROM
    fi
fi

if [[ "${1:-}" == "--qt" ]]; then
    shift   # ALBW_ROM from the environment, else the ROM chosen in File > Open ROM
    native/frontend/qt/build.sh build/frontend-qt >/dev/null
    exec build/frontend-qt/albw-qt "$@"
fi
: "${ALBW_ROM:=$(cat "${XDG_CONFIG_HOME:-$HOME/.config}/albw-port/rom_path" 2>/dev/null || echo rom.3ds)}"
export ALBW_ROM
# prefer native Wayland when available (the 32-bit SDL needs lib32-libxkbcommon + lib32-libdecor);
# fall back to X11 otherwise. On NVIDIA, 32-bit EGL on Wayland also needs the 32-bit egl-wayland
# platform library: without it EGL falls back to Mesa's software rasteriser (llvmpipe, ~25 fps,
# all CPU cores busy), while X11/XWayland gets the GPU through the 32-bit NVIDIA GLX.
# 32-bit library folders: Arch /usr/lib32, Debian/Ubuntu /usr/lib/i386-linux-gnu, Fedora/openSUSE /usr/lib
lib32_has() {
    local d
    local dirs=(/usr/lib32 /usr/lib/i386-linux-gnu /lib/i386-linux-gnu)
    [[ -d /usr/lib64 && ! -d /usr/lib32 ]] && dirs+=(/usr/lib)   # /usr/lib is 64-bit on Arch
    for d in "${dirs[@]}"; do
        compgen -G "$d/$1" >/dev/null && return 0
    done
    return 1
}
WAYLAND_GL_OK=1
if [[ -e /proc/driver/nvidia/version ]] && ! lib32_has "libnvidia-egl-wayland.so*"; then
    WAYLAND_GL_OK=0
fi
# Wayland GL needs the 32-bit libEGL (GitHub #33); with an X display too, x11 follows wayland in the list so
# SDL falls back by itself when its Wayland backend cannot start (GitHub #81). Same choice as the AppImage's AppRun.
if [[ -n "${WAYLAND_DISPLAY:-}" && -z "${SDL_VIDEO_DRIVER:-}${SDL_VIDEODRIVER:-}" && $WAYLAND_GL_OK == 1 ]] &&
   lib32_has "libxkbcommon.so.0" && lib32_has "libEGL.so.1"; then
    export SDL_VIDEO_DRIVER=wayland${DISPLAY:+,x11}
fi

LINK=0 GDB=0 ARGS=()
if [[ "${1:-}" == "--viewer" ]]; then
    shift
    : "${ALBW_ROM:=$(cat "${XDG_CONFIG_HOME:-$HOME/.config}/albw-port/rom_path" 2>/dev/null || echo rom.3ds)}"
    export ALBW_ROM
    native/assets/build.sh "$PWD/build/assets" >/dev/null   # (the script cd's into native/assets)
    exec build/assets/viewer64 "$@"
fi
for a in "$@"; do
    case "$a" in
        --link) LINK=1 ;;
        --gdb) GDB=1 ;;
        *) ARGS+=("$a") ;;
    esac
done

if [[ ! -f "$ALBW_ROM" ]]; then
    echo "ROM not found: $ALBW_ROM"
    echo "Set ALBW_ROM=/path/to/your/decrypted.3ds"
    exit 1
fi
# only a note when a source of the port changed after build/albw was linked (./run.sh --link relinks)
if [[ $LINK -eq 0 && -x build/albw ]]; then
    newer=$(find native third_party/wayland tools/link.sh build/decomp/report.json -newer build/albw -type f \
                 \( -name '*.c' -o -name '*.h' -o -name '*.json' -o -name '*.txt' -o -name '*.sh' \) 2>/dev/null | head -1)
    [[ -n "$newer" ]] && echo "== note: sources changed since build/albw was linked (./run.sh --link to rebuild)"
fi
# a build/albw linked before the game picked states-usa itself (no "states-usa" in it) needed run.sh's
# ALBW_STATE_DIR, which is gone: with the American ROM it would save into the European states. Relink it first.
if [[ $REGION == usa && $LINK -eq 0 && -x build/albw ]] && ! grep -qaF states-usa build/albw; then
    echo "== build/albw is older than the American ROM's own save-state folder (states-usa): relinking"
    LINK=1
fi
if [[ $LINK -eq 1 || ! -x build/albw ]]; then
    if [[ ! -f build/decomp/report.json ]]; then
        echo "No build yet. Full build (about 20-30 min):"
        echo "  python3 tools/build_decomp.py && python3 tools/resolve_names.py && ./run.sh --link"
        exit 1
    fi
    echo "== linking"
    tools/link.sh
fi

echo "== running build/albw (ROM: $ALBW_ROM)"
if [[ $GDB -eq 1 ]]; then
    exec gdb -q -ex run -ex bt --args ./build/albw "${ARGS[@]+"${ARGS[@]}"}"
fi
exec ./build/albw "${ARGS[@]+"${ARGS[@]}"}"
