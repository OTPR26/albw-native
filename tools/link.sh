#!/usr/bin/env bash
# Link the native game: decomp objects + game data + native runtime/platform/SDK + tripwire stubs.
#   tools/link.sh            (after tools/build_decomp.py and tools/gen_data.py)
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${ALBW_ARCH:-} == android-arm64 ]]; then
    # (the experimental ARM64 link takes this tree's build lock itself, as this script does below:
    # tools/arm64/link.py take_tree_lock; ALBW_TREE_LOCK set by a build that already holds it is honoured)
    exec python3 tools/arm64/link.py
fi
B=build
# float model = the 3DS VFP: IEEE single precision in SSE registers (no x87 excess precision),
# no FMA contraction (VFPv2 vmla rounds the product), see native/gameplay/AUDIT.md
FPFLAGS=(-msse2 -mfpmath=sse -ffp-contract=off)
# ALBW_ARCH=armhf: 32-bit ARM Linux, run on a 32-bit ARM system or container (ARMv8 in AArch32: the
# VFP is the float model itself, char stays signed as on i386). Decomp objects from
# build_decomp.py --arch armhf (build/decomp-armhf).
ARCH=${ALBW_ARCH:-x86}
MFLAGS=(-m32) DEC=$B/decomp ASFLAGS=(--target=i686-linux-gnu) LDEMU=elf_i386
if [[ $ARCH == armhf ]]; then
    FPFLAGS=(-march=armv8-a -mfpu=neon-fp-armv8 -mfloat-abi=hard -fsigned-char -ffp-contract=off)
    MFLAGS=() DEC=$B/decomp-armhf ASFLAGS=(-march=armv8-a -mfpu=neon-fp-armv8 -mfloat-abi=hard) LDEMU=armelf_linux_eabi
fi
# ALBW_ARCH=android: 32-bit ARM Android (armeabi-v7a) -> build/android/libmain.so, loaded by SDL's Java
# activity (packaging/android/build_apk.sh). Built hard-float like armhf (the game's ABI; see
# build_decomp.py ANDROID_FLAGS) with the NDK's headers; Android's soft-float libraries are reached
# through pcs("aapcs") declarations (SDL: SDLCALL, OpenGL: GLPCS in platform/gl.h) and, for the C
# library's float functions, tools/hf_thunks.py. Position-independent, OpenGL ES 3.2.
NDK=${ANDROID_NDK_HOME:-$HOME/Android/Sdk/ndk/30.0.14904198}
NDK_HOST=linux-x86_64; [[ $(uname -s) == Darwin ]] && NDK_HOST=darwin-x86_64   # as build_apk.sh
NDK_SYSROOT=$NDK/toolchains/llvm/prebuilt/$NDK_HOST/sysroot
ANDROID_TRIPLE=armv7a-linux-androideabi24
if [[ $ARCH == android ]]; then
    FPFLAGS=(-march=armv8-a -mfpu=neon-fp-armv8 -mfloat-abi=hard -fsigned-char -ffp-contract=off -fPIC -femulated-tls)
    MFLAGS=(--target=armv7a-linux-gnueabihf --sysroot=$NDK_SYSROOT -isystem $NDK_SYSROOT/usr/include/arm-linux-androideabi
            -D__ANDROID__ -D__ANDROID_API__=24 -D__ANDROID_MIN_SDK_VERSION__=24)
    DEC=$B/decomp-android LDEMU=armelf_linux_eabi
    ASFLAGS=(--target=armv7a-linux-gnueabihf -march=armv8-a -mfpu=neon-fp-armv8 -mfloat-abi=hard -fPIC)
fi
export ALBW_ARCH=$ARCH
CFLAGS=("${MFLAGS[@]}" -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing "${FPFLAGS[@]}")
# ALBW_SANITIZE=1: AddressSanitizer + UndefinedBehaviorSanitizer on the native layer (platform,
# runtime, SDK replacements, native game functions) -> build/albw-san, objects in build/nobj-san;
# the decompiled objects stay uninstrumented (ASan still checks their malloc / memcpy / memset
# calls). The normal build/albw is untouched.
NOBJ=$B/nobj OUT=$B/albw LDSAN=()
[[ $ARCH == armhf ]] && NOBJ=$B/nobj-armhf
[[ $ARCH == android ]] && NOBJ=$B/nobj-android OUT=$B/android/libmain.so
[[ $ARCH == android ]] && CFLAGS+=(-DALBW_ANDROID -DALBW_GLES -include native/include/android_compat.h
                                   '-DSDLCALL=__attribute__((pcs("aapcs")))')
# ALBW_LINK_OUT=<path>: link a debug / experimental binary there instead of build/albw (the binary the
# player runs: relinking it mid-session means save states taken meanwhile come from a build that
# later disappears; its <path>.ssmap is written next to it)
[[ -n "${ALBW_LINK_OUT:-}" ]] && OUT=$ALBW_LINK_OUT
# ALBW_NOBJ=<dir> + ALBW_EXTRA_CFLAGS="...": native objects built with other flags in their own directory
# (the Windows variant: windows/build_windows.sh, -femulated-tls -fno-stack-protector -DALBW_WINDOWS)
[[ -n "${ALBW_NOBJ:-}" ]] && NOBJ=$ALBW_NOBJ
[[ -n "${ALBW_EXTRA_CFLAGS:-}" ]] && CFLAGS+=($ALBW_EXTRA_CFLAGS)
if [[ "${ALBW_SANITIZE:-0}" == 1 ]]; then
    # globals not instrumented: the link renames / patches objects after compilation and ASan's global
    # registration then reads a broken descriptor at start-up (odr-violation + nested crash)
    SAN=(-fsanitize=address,undefined -fno-sanitize=alignment,function,vptr -fno-sanitize-recover=address -fno-omit-frame-pointer -mllvm -asan-globals=0)
    CFLAGS+=("${SAN[@]}")
    LDSAN=("${SAN[@]}")
    NOBJ=$B/nobj-san OUT=$B/albw-san
fi
# 32-bit SDL3: the distribution's (Arch lib32: /usr/lib32/pkgconfig) or build.sh's own (build/deps)
# the clang build.sh chose (Debian/Ubuntu: /usr/lib/llvm-N/bin, newer than the default clang)
[[ -f build/llvm_bin && -d $(cat build/llvm_bin) ]] && export PATH="$(cat build/llvm_bin):$PATH"
PCP=${ALBW_PKG_CONFIG_PATH:-$PWD/build/deps/sdl3-i686/lib/pkgconfig:/usr/lib32/pkgconfig:/usr/lib/i386-linux-gnu/pkgconfig:/usr/lib/pkgconfig:/usr/share/pkgconfig}
SDL=$(PKG_CONFIG_LIBDIR=$PCP pkg-config --cflags --libs sdl3)
# SDL3 built by build.sh: found at run time without installing it
[[ -d build/deps/sdl3-i686/lib ]] && SDL+=" -Wl,-rpath,$PWD/build/deps/sdl3-i686/lib"
# Android: SDL3 cross-built for armeabi-v7a (packaging/android/build_apk.sh builds it)
[[ $ARCH == android ]] && PCP=$PWD/build/deps/sdl3-android-armeabi-v7a/lib/pkgconfig
[[ $ARCH == android ]] && SDL="-I$PWD/build/deps/sdl3-android-armeabi-v7a/include -L$PWD/build/deps/sdl3-android-armeabi-v7a/lib -lSDL3"
# game inputs: the decomp repository next to this one (development) or the in-repo snapshot +
# the .code extracted from your ROM (tools/extract_code.py, build.sh)
DECOMP_MAP=../albw-decomp-ai/shared/eu_usa_map.json; [[ -f $DECOMP_MAP ]] || DECOMP_MAP=decomp/eu_usa_map.json
CODE_BIN=${ALBW_CODE_BIN:-build/rom/eu_code.bin}; [[ -f $CODE_BIN ]] || CODE_BIN=../albw-decomp-ai/rom/eu_code.bin

# ---- content-keyed step cache (tools/buildcache.py; x86 links: build/albw, the Windows and sanitizer
# variants). A step whose inputs (files by content, flags, environment switches, tool versions) are all
# the ones of an earlier run restores that run's outputs and prints its console output again instead of
# running; anything else runs it. Entries of several variants are kept side by side (build/.cache/steps).
# ALBW_BUILD_CACHE=0: every step runs.
BC=0
BC_LOCKED=0   # 1: this run took the tree lock (bc_locked checks its helper)
[[ $ARCH == x86 && "${ALBW_BUILD_CACHE:-1}" != 0 ]] && BC=1
BCLOG=$B/.cache/log
BCIN=$B/.cache/inputs
bc_key() {        # bc_key VAR <buildcache.py key arguments>: VAR = the key of those inputs (their state
    local -n bc_key_var=$1   # now is recorded in $BCIN/VAR, for bc_store)
    local bc_key_rec=$BCIN/$1
    shift
    bc_key_var=
    bc_locked || return 0   # lock gone: no record written (another build may own $BCIN now), no key
    mkdir -p "$BCIN"
    bc_key_var=$(python3 tools/buildcache.py key --record "$bc_key_rec" "$@")
}
bc_locked() {     # true while this run's lock helper lives (and so holds the tree's lock). Once it is gone
    (( BC_LOCKED )) || return 0   # (killed on its own), the tree is unlocked and another build may write
    [[ -n ${BC_LOCK_PID:-} ]] && kill -0 "$BC_LOCK_PID" 2>/dev/null && return 0   # any output: no step
    echo "link: WARNING: the build lock helper (tools/buildcache.py lock) has ended: no step is restored or stored for the rest of this link" >&2
    BC=0 BC_LOCKED=0     # is restored or stored for the rest of the run (bash unsets BC_LOCK_PID once it
    return 1             # has reaped the helper)
}
bc_restore() {    # bc_restore STEP KEY: true when STEP's outputs for KEY were restored
    (( BC )) && [[ -n $2 ]] && bc_locked && python3 tools/buildcache.py restore "$1" "$2"
}
bc_log_start() {  # bc_log_start STEP: a fresh console-output record for STEP's run
    if (( BC )); then mkdir -p "$BCLOG"; : > "$BCLOG/$1"; fi
}
bc_tee() {        # cmd | bc_tee STEP: cmd's output shown and recorded for STEP
    if (( BC )); then tee -a "$BCLOG/$1"; else cat; fi
}
bc_store() {      # bc_store STEP KEY RECORD OUT...: remember STEP's outputs (and its console output) under
    local s=$1 k=$2 r=$3   # KEY, unless an input changed while the step ran: RECORD = the VAR of the
    shift 3                # bc_key taken before the step (its inputs then; a step only reads its inputs
    (( BC )) || return 0   # once it runs, so an edit after the key was taken may or may not be in its outputs)
    bc_locked || return 0
    python3 tools/buildcache.py store --record "$BCIN/$r" "$s" "$k" "$BCLOG/$s" "$@"
}
# ---- one build at a time in this tree (cache on): another link.sh or tools/build_decomp.py of this tree
# at the same time could store its outputs under this run's keys or the other way round. A helper process
# (tools/buildcache.py lock) holds the tree's lock (build/.cache/lock) until this script ends, however it
# ends (its pipe from this shell is closed on exec: no program started here keeps it); while another
# build holds it, the helper says so and this script waits. Other trees are not affected. Every arch takes
# it (the ARM and Android links cache no step, but write the same build/ files as the x86 link). The helper
# is no job of this shell (disown): a bare `wait -n` (the native compiles) never waits for it.
if [[ "${ALBW_BUILD_CACHE:-1}" != 0 ]]; then
    coproc BC_LOCK { exec python3 tools/buildcache.py lock --pid $$ --who tools/link.sh; }
    disown "$BC_LOCK_PID" 2>/dev/null || true
    BC_LOCK_OUT=${BC_LOCK[0]}
    BC_LOCK_STATE=
    read -r BC_LOCK_STATE BC_LOCK_PATH <&"$BC_LOCK_OUT" || true
    case $BC_LOCK_STATE in
        locked) export ALBW_TREE_LOCK=$BC_LOCK_PATH; BC_LOCKED=1 ;;
        held | unlocked) ;;
        *) echo "link: could not take the build lock (tools/buildcache.py lock)" >&2; exit 1 ;;
    esac
fi

mkdir -p $B/native
# link-time tripwire: reject raw 3DS EU addresses in native decomp/initializer C sources
# (cached: a pass on the same directories' files and the same script is not repeated)
ARMPTR_KEY=
if (( BC )); then
    bc_key ARMPTR_KEY --str "armptrs 1" --file tools/link.sh --file tools/check_arm_ptrs.py --tree native/game --tree native/compilefix \
        --tree native/hot --tree native/robust --tree native/route --tree native/gameplay --tree native/framework \
        --tree native/core --tool python3
fi
if ! bc_restore armptrs "$ARMPTR_KEY"; then
    bc_log_start armptrs
    python3 tools/check_arm_ptrs.py -q 2>&1 | bc_tee armptrs
    bc_store armptrs "$ARMPTR_KEY" ARMPTR_KEY
fi
# round 3 stage 1 builds lack FCONV (float<->int Ghidra copies as bit copies): rebuild the affected
# objects with it in place, once per decomp build, until the stage-2 rebuild (tools/fconv_interim.py)
if [[ $ARCH == x86 && "${ALBW_FCONV_INTERIM:-1}" == 1 && ( ! -f $B/fconv_interim.stamp || $B/decomp/report.json -nt $B/fconv_interim.stamp ) ]]; then
    python3 tools/fconv_interim.py | tail -1
fi
if [[ $ARCH == android && "${ALBW_FCONV_INTERIM:-1}" == 1 && ( ! -f $B/fconv_interim_android.stamp || $DEC/report.json -nt $B/fconv_interim_android.stamp ) ]]; then
    python3 tools/fconv_interim.py --arch android | tail -1
fi
NATIVE=()
# the Arabic text hooks: per target in $NOBJ like the other native objects (each target's own flags,
# e.g. -femulated-tls for Windows / Android); tools/gen_ssmap.py keeps native/arabic*.o out of save states
mkdir -p "$NOBJ/native"
clang "${CFLAGS[@]}" -c native/arabic/archive.c -o "$NOBJ/native/arabic_archive.o"
NATIVE+=("$NOBJ/native/arabic_archive.o")
clang "${CFLAGS[@]}" -std=c++17 -fno-exceptions -fno-rtti -c native/arabic/hooks.cpp -o "$NOBJ/native/arabic.o"
NATIVE+=("$NOBJ/native/arabic.o")
PLATFORM_SRC="native/platform/platform.c native/platform/drmlease.c native/platform/lease_touch.c third_party/wayland/drm-lease-v1-protocol.c"
[[ $ARCH == android ]] && PLATFORM_SRC="native/platform/platform.c native/platform/android.c"
if [[ $ARCH == android ]]; then
    SDL_CFLAGS=("-I$PWD/build/deps/sdl3-android-armeabi-v7a/include")
else
    SDL_CFLAGS=($(PKG_CONFIG_LIBDIR=$PCP pkg-config --cflags sdl3))
fi
# EXTRA = the flags one native source gets besides CFLAGS; false (1) for a source this build leaves out
native_extra() {
    local f=$1
    EXTRA=()
    # decompiled code is built as tools/build_decomp.py builds the converted objects (-fwrapv, locals start at 0:
    # a value the converter never set reads as 0, not as leftover stack data; BOOT_LOG 182)
    [[ "$f" == native/game/* || "$f" == native/robust/* || "$f" == native/gameplay/* || "$f" == native/compilefix/* || "$f" == native/framework/* || "$f" == native/core/* || "$f" == native/hot/* || "$f" == native/route/* ]] && EXTRA=(-DALBW_LINK_GAME_003E6AA8 -DALBW_V4 -Inative/route -Inative/robust -Inative/gameplay -Inative/compilefix -Inative/framework -Inative/core -Inative/hot -include native/albw_native.h -I$DEC/shared/include -I../albw-decomp-ai/shared/include -w -Wno-error=implicit-function-declaration -Wno-error=int-conversion -Wno-error=incompatible-pointer-types -Wno-error=incompatible-function-pointer-types -Wno-error=return-type -fwrapv -ftrivial-auto-var-init=zero)  # decompiled code only
    # sound: the real nn::snd layer (native/sdk/snd.c + native/audio) by default; with
    # ALBW_REAL_SND=0 the silent stopgap in snd_silent.c instead (its dsp:: part is always used)
    if [[ "${ALBW_REAL_SND:-1}" == 0 && ( "$f" == native/sdk/snd.c || "$f" == native/audio/* ) ]]; then return 1; fi
    if [[ "$f" == native/sdk/snd_silent.c ]]; then
        [[ "${ALBW_REAL_SND:-1}" != 0 ]] && EXTRA+=(-DALBW_REAL_SND)
    fi
    # the leased panel (drmlease.c): Wayland's client headers and the drm-lease protocol, vendored
    [[ "$f" == native/platform/drmlease.c || "$f" == third_party/wayland/* ]] && EXTRA=(-Ithird_party/wayland)
    # the platform layer's PNG codec (save-state pictures, qol_plat.c): this link has zlib (-lz; the Windows
    # loader provides compress2 / uncompress); other builds of platform.c write stored deflate blocks
    [[ "$f" == native/platform/platform.c ]] && EXTRA+=(-DALBW_PLAT_ZLIB)
    # the compile command (its text, with the compiler's, is the object's command record)
    NCC=(clang "${CFLAGS[@]}" -Inative/include "${EXTRA[@]}" "${SDL_CFLAGS[@]}")
    return 0
}
JOBS=${ALBW_JOBS:-$(nproc 2>/dev/null || echo 4)}
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || JOBS=4
RUNNING=0
COMPILE_FAIL=0
# the compiler (its whole --version text) is part of each object's command record: another clang rebuilds;
# so are the variables clang reads besides its arguments when set (CPATH ...: buildcache.py ccenv)
CLANG_ID=$(clang --version 2>/dev/null | tr '\n\t' '  ')$(python3 tools/buildcache.py ccenv | tr '\n\t' '  ')
NSRC=() NOBJ_LIST=() NCMD=()
# native/assets/{romfs,yaz0,sarc,bch,texture}.c: the ROM readers runtime/neighbour_terrain.c uses (zoom-out
# neighbour terrain, native/NEIGHBOUR_TERRAIN.md); host side, left out of save states (tools/gen_ssmap.py)
for f in $PLATFORM_SRC native/runtime/*.c native/audio/mixer.c native/audio/fx.c native/audio/output.c native/assets/romfs.c native/assets/yaz0.c native/assets/sarc.c native/assets/bch.c native/assets/texture.c $(ls native/render/*.c native/sdk/*.c native/game/*.c native/robust/*.c native/gameplay/*.c native/compilefix/*.c native/framework/*.c native/core/*.c native/route/*.c 2>/dev/null) $(git ls-files native/hot | grep -E "^native/hot/[^/]+\.c$"); do
    # one object per source path (native/render/h3d.c and native/sdk/h3d.c share a basename)
    o=$NOBJ/${f%.c}.o
    native_extra "$f" || continue
    [[ "$f" == native/sdk/snd_silent.c ]] && rm -f "$o" "${o%.o}.d"
    NSRC+=("$f") NOBJ_LIST+=("$o") NCMD+=("$CLANG_ID | ${NCC[*]}")
    NATIVE+=("$o")
done
# which objects to (re)compile (tools/buildcache.py need, one process for all of them): a missing object,
# -MMD depfile or command record (<object>.cmd), a source or any -MMD header newer than the object, or
# another compile command or compiler than the object's record (-MMD tracks all local #includes,
# including platform.c's included .c/.h and shared render/platform headers)
mkdir -p "$NOBJ"
for i in "${!NSRC[@]}"; do printf '%s\t%s\t%s\n' "${NSRC[i]}" "${NOBJ_LIST[i]}" "${NCMD[i]}"; done > "$NOBJ/.native_list"
NEED=$(python3 tools/buildcache.py need "$NOBJ/.native_list")
for i in $NEED; do
    f=${NSRC[i]} o=${NOBJ_LIST[i]}
    native_extra "$f"
    [[ "$CLANG_ID | ${NCC[*]}" == "${NCMD[i]}" ]] || { echo "link: internal error: $f's command changed" >&2; exit 1; }
    mkdir -p "$(dirname "$o")"
    rm -f "${o%.o}.cmd"
    if (( JOBS <= 1 )); then
        "${NCC[@]}" -MMD -MF "${o%.o}.d" -MT "$o" -c "$f" -o "$o" || { rm -f "$o" "${o%.o}.d"; exit 1; }
        printf '%s' "${NCMD[i]}" > "${o%.o}.cmd"
    else
        while (( RUNNING >= JOBS )); do
            wait -n || COMPILE_FAIL=1
            RUNNING=$((RUNNING - 1))
        done
        if (( COMPILE_FAIL != 0 )); then break; fi
        (
            "${NCC[@]}" -MMD -MF "${o%.o}.d" -MT "$o" -c "$f" -o "$o" || { rm -f "$o" "${o%.o}.d"; exit 1; }
            printf '%s' "${NCMD[i]}" > "${o%.o}.cmd"
        ) &
        RUNNING=$((RUNNING + 1))
    fi
done
while (( RUNNING > 0 )); do
    wait -n || COMPILE_FAIL=1
    RUNNING=$((RUNNING - 1))
done
if (( COMPILE_FAIL != 0 )); then
    echo "link: native C compilation failed" >&2
    exit 1
fi
# data symbols the native code uses get defined by the data generator too
llvm-nm -u --format=just-symbols "${NATIVE[@]}" | sort -u > $B/native_syms.txt
python3 -c "import json;print('\n'.join(json.load(open('$DEC/report.json'))['objects']))" > $B/objs_pre.txt
# the native/ definitions alone, before the generated boolret.o / thunks.o adapters (which wrap a
# matched body instead of replacing it): the native overrides tools/matched_abi.py reads from the
# sources (tools/tests/decomp_tools_test.py compares the two)
llvm-nm --defined-only -g --format=just-symbols "${NATIVE[@]}" | sort -u > $B/native_overrides.txt
# (+ decomp/addr_taken.txt: the list the snapshot's build used. A fresh clone has no Ghidra dump and
# missed 18 entries, e.g. the strings "In" / "Out" of 00254EFC: data placed differently, crash at boot)
{ grep -rhoE "&DAT_00[1-6][0-9a-f]{5}\b" $DEC/ghidra_fallback $DEC/src native/game native/robust \
      native/gameplay native/sdk native/compilefix native/hot native/framework native/core native/route 2>/dev/null \
      | sed 's/^&//'; [[ -f decomp/addr_taken.txt ]] && cat decomp/addr_taken.txt; } | sort -u > $B/addr_taken_pool.txt
# ---- the game object (build/albw_game.o: data, partial link, adapters, renames) and the files made on the
# way. Cached (x86): its inputs are the native objects' symbol lists and the &DAT_ names of the sources
# (not their code: a change inside a native function reuses it), the decomp objects, report.json, the
# decomp sources boolret.py reads, the data files below, the scripts and the tools.
if (( BC )); then
    llvm-nm --defined-only --format=just-symbols "${NATIVE[@]}" | sort -u > $B/native_defs.txt
    bc_key GAME_KEY --str "game 1" --str "$ARCH $LDEMU ${ASFLAGS[*]}" \
        --file tools/link.sh --file tools/gen_data.py --file tools/not_functions.py --file tools/boolret.py \
        --file $B/native_syms.txt --file $B/native_defs.txt --file $B/addr_taken_pool.txt --files-from $B/objs_pre.txt \
        --tree $DEC --tree ../albw-decomp-ai/src --file "$CODE_BIN" --file "$DECOMP_MAP" --file native/extra_functions.json \
        --file decomp/addr_taken.txt --file "${ALBW_BOOLRET_LIST:-decomp/boolret.txt}" \
        --file native/symbol_aliases.txt --file native/symbol_aliases_manual.txt --file native/wraps.txt \
        --env ALBW_BOOLRET_LIST --env ALBW_SMALLRET --env ALBW_SMALLRET_KINDS --env LC_ALL --env LC_COLLATE --env LANG \
        --tool clang --tool ld.lld --tool llvm-nm --tool llvm-objcopy --tool llvm-objdump --tool python3
fi
if bc_restore game "${GAME_KEY:-}"; then
    NATIVE+=($B/native/boolret.o $B/native/thunks.o)
else
bc_log_start game
# game globals that a decomp object defines itself (C++ inline/static-init variables, weak 'V'):
# the generated data must define them too, or the object's copy and the literal-pool references
# (relocated into the generated data) are two different variables (data_00708A50, a singleton)
# (no {8} interval: mawk before 1.3.4-20200724, Ubuntu 22.04's, reads none and the list came out empty)
llvm-nm -A --defined-only @$B/objs_pre.txt 2>/dev/null \
    | awk '$3 ~ /^[VvWw]$/ && $4 ~ /^data_[0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F]$/ {print $4}' \
    | sort -u >> $B/native_syms.txt
python3 tools/gen_data.py --addr-taken $B/addr_taken_pool.txt --code "$CODE_BIN" --report $DEC/report.json \
    --map "$DECOMP_MAP" --extra $B/native_syms.txt >/dev/null
clang "${ASFLAGS[@]}" -c $B/data/gamedata.s -o $B/data/gamedata.o
# Android: a shared library is relocated at load time, and the game's read-only data (vtables, tables of
# function pointers) holds addresses: writable, so the loader can fill them in (no text relocations)
[[ $ARCH == android ]] && llvm-objcopy --set-section-flags .albw_ro=alloc,load,contents,data \
    --rename-section .rodata.albw_pool=.data.albw_pool,alloc,load,contents,data \
    --rename-section .rodata.albw_init=.data.albw_init,alloc,load,contents,data $B/data/gamedata.o
# exactly the objects of the current source selection (stale ones from older selections excluded)
python3 -c "import json;print('\n'.join(json.load(open('$DEC/report.json'))['objects']))" > $B/objs.txt
echo $B/data/gamedata.o >> $B/objs.txt
ld.lld -m $LDEMU -r -o $B/albw_game.o @$B/objs.txt
# bool results come back in %al only: zero-extending adapters for the decomp's bool functions
# (tools/boolret.py), the converted callers read the whole register (ARM: the callee extends, r0 = 0/1)
if [[ $ARCH == x86 ]]; then
    llvm-nm --defined-only --format=just-symbols "${NATIVE[@]}" | sort -u > $B/native_defs.txt
    python3 tools/boolret.py $B/albw_game.o $B/objs.txt $B/objs_bool.txt $B/boolret.s $B/native_defs.txt | bc_tee game
    ld.lld -m elf_i386 -r -o $B/albw_game.o @$B/objs_bool.txt
    clang --target=i686-linux-gnu -c $B/boolret.s -o $B/native/boolret.o
    NATIVE+=($B/native/boolret.o)
fi
# names the decomp calls by C++/ad-hoc names -> the function they are (tools/resolve_names.py +
# hand-verified ones)
cat native/symbol_aliases.txt native/symbol_aliases_manual.txt 2>/dev/null | grep -v '^#' | grep . > $B/aliases.txt || true
# a "function" name whose address lies in the data sections is data (prefix-based guesses like g_)
llvm-nm -u --format=just-symbols $B/albw_game.o | python3 -c "
import sys,re
for n in sys.stdin.read().split():
    m=re.match(r'^func_([0-9A-F]{8})$',n)
    if m and 0x693000<=int(m.group(1),16)<0x7AFE34: print(n,'data_'+m.group(1))" >> $B/aliases.txt
[[ -s $B/aliases.txt ]] && llvm-objcopy --redefine-syms=$B/aliases.txt $B/albw_game.o
# wrapped decomp functions (native/wraps.txt): the decompiled body stays reachable as
# func_<ADDR>__decomp (its -ffunction-sections section start) for a native func_<ADDR> wrapper,
# whose strong definition replaces the decomp's weak one for every caller (native/sdk/eft.c)
if [[ -s native/wraps.txt ]]; then
    WRAP=()
    for f in $(grep -v '^#' native/wraps.txt | awk '{print $1}'); do
        WRAP+=(--add-symbol "${f}__decomp=.text.${f}:0,global,function")
    done
    llvm-objcopy "${WRAP[@]}" $B/albw_game.o
fi
# the game runs its static constructors itself (albw_ctors, in its own order): drop the native
# constructor lists the C++ sources generated, so nothing game-side runs before main()
llvm-objcopy --remove-section=.init_array --remove-section=.rel.init_array \
             --remove-section=.ctors --remove-section=.rel.ctors $B/albw_game.o

# functions that return their first argument on ARM (tools/returns_this.py) but whose matched
# source is void: build_decomp exported them as func_<ADDR>__impl; the thunk calls the impl with
# the caller's argument words and returns the first argument (unless a native definition exists)
llvm-nm --defined-only --format=just-symbols "${NATIVE[@]}" | sort -u > $B/native_defs.txt
llvm-nm --defined-only --format=just-symbols $B/albw_game.o | grep '__impl$' | sort -u | python3 -c "
import sys
native = set(open('$B/native_defs.txt').read().split())
arm = '$ARCH' in ('armhf', 'android')
out = ['.text'] + (['.arm'] if arm else [])
for impl in sys.stdin.read().split():
    f = impl[:-len('__impl')]
    if f in native: continue
    if arm:   # AAPCS: r0-r3 pass through, 16 stack argument words copied below a saved r4 (= r0), lr
        out += ['.globl %s' % f, '.type %s,%%function' % f, '.p2align 4', '%s:' % f,
                '  push {r4, lr}', '  mov r4, r0', '  sub sp, sp, #64']
        for i in range(16):
            out += ['  ldr ip, [sp, #%d]' % (72 + 4 * i), '  str ip, [sp, #%d]' % (4 * i)]
        out += ['  bl %s' % impl, '  add sp, sp, #64', '  mov r0, r4', '  pop {r4, pc}']
        continue
    out += ['.globl %s' % f, '.type %s,@function' % f, '.p2align 4', '%s:' % f,
            '  push %ebx', '  push %esi', '  push %edi', '  mov 16(%esp), %ebx', '  sub \$64, %esp',
            '  lea 80(%esp), %esi', '  mov %esp, %edi', '  mov \$16, %ecx', '  cld', '  rep movsl',
            '  call %s' % impl, '  add \$64, %esp', '  mov %ebx, %eax', '  pop %edi', '  pop %esi',
            '  pop %ebx', '  ret']
print('\\n'.join(out))
print('.section .note.GNU-stack,\\\"\\\",%progbits')" > $B/thunks.s
clang "${ASFLAGS[@]}" -c $B/thunks.s -o $B/native/thunks.o
NATIVE+=($B/native/thunks.o)
if (( BC )); then
    # every file this step wrote (the boolret copies of the objects it renamed in too)
    GAME_OUTS=($B/native_syms.txt $B/data/gamedata.s $B/data/gamedata.o $B/objs.txt
               $B/albw_game.o $B/native_defs.txt $B/objs_bool.txt $B/boolret.s
               $B/native/boolret.o $B/aliases.txt $B/thunks.s $B/native/thunks.o)
    GAME_OUTS+=($(grep -F "/boolfix/" $B/objs_bool.txt || true))
    bc_store game "$GAME_KEY" GAME_KEY "${GAME_OUTS[@]}"
fi
fi
python3 tools/gen_stubs.py $B/albw_game.o "${NATIVE[@]}" > $B/stubs.c
# a port helper macro (ALBW_*), native port hook (albw_*) or frame-interpolation entry (interp_*) must never
# become a fatal tripwire stub
if grep -qE '__asm__\("(ALBW|albw|interp)_' $B/stubs.c; then
    echo "link: undefined port helper(s) stubbed:"; grep -oE '__asm__\("(ALBW|albw|interp)_[A-Za-z0-9_]*' $B/stubs.c | sort -u; exit 1
fi
clang "${CFLAGS[@]}" -w -c $B/stubs.c -o $B/native/stubs.o
# descriptive names (native/names.txt) as aliases of the func_<ADDR> they name
llvm-nm --defined-only --format=just-symbols "${NATIVE[@]}" $B/albw_game.o 2>/dev/null | sort -u > $B/defined_syms.txt
NAMES=($(python3 tools/gen_names.py native/names.txt $B/defined_syms.txt))
# the game's generated data at fixed addresses (tools/gen_data.py sections .albw_ro / .albw_rw /
# .albw_zi): pointers into it keep their values across builds (save states, runtime/ss_convert.c)
# (not in the sanitizer build: i386 ASan needs 0x20000000-0x3FFFFFFF for its shadow memory)
# (not on Android either: a shared library is placed where the system loads it)
[[ "${ALBW_SANITIZE:-0}" == 1 || $ARCH == android ]] || \
NAMES+=(-Wl,--section-start=.albw_ro=0x30000000 -Wl,--section-start=.albw_rw=0x30100000
        -Wl,--section-start=.albw_zi=0x30200000)
if [[ $ARCH == android ]]; then
    # a shared library for SDL's activity: every symbol stays visible (crash reports name functions via
    # dladdr) but binds inside the library (-Bsymbolic: the position-independent game objects may then
    # reach their own globals directly); the C++ runtime statically
    mkdir -p "$(dirname $OUT)"
    # hard-float code -> soft-float C library: every float function it calls goes through a thunk
    # (--wrap: the symbols our objects need and do not define)
    llvm-nm -u --format=just-symbols "${NATIVE[@]}" $B/native/stubs.o $B/albw_game.o 2>/dev/null | sort -u > $B/android_undef_all.txt
    comm -23 $B/android_undef_all.txt $B/defined_syms.txt > $B/android_undef.txt
    python3 tools/hf_thunks.py $B/android_undef.txt $B/hf_thunks.s $B/hf_wrap.txt
    clang "${ASFLAGS[@]}" -c $B/hf_thunks.s -o $B/native/hf_thunks.o
    # at a fixed address (--image-base; packaging/android/boot.c reserves it and loads the library
    # there): pointers into the game's code and data keep their values across runs (save states)
    $NDK/toolchains/llvm/prebuilt/$NDK_HOST/bin/clang --target=$ANDROID_TRIPLE --sysroot=$NDK_SYSROOT -fuse-ld=lld -shared \
        -Wl,-Bsymbolic -Wl,-soname,libmain.so -Wl,-z,max-page-size=16384 -Wl,--image-base=0x60000000 -Wl,--build-id=sha1 \
        -o $OUT "${NATIVE[@]}" $B/native/stubs.o $B/albw_game.o $B/native/hf_thunks.o $SDL -lm -lz -llog -landroid -lEGL -ldl \
        $(cat $B/hf_wrap.txt) "${NAMES[@]}" -Wl,-Map=$OUT.map
else
# ---- the program (i386: with its x87 pop adapters). Cached (x86) on everything the link and x87check.py
# read: the objects, the command line, the compiler driver's link plan (crt files, linker, library
# directories), the system files the last link of $OUT loaded (its map's LOAD lines), x87check's
# declared-return sources and the tools.
X87=0
[[ $ARCH == x86 && "${ALBW_X87FIX:-1}" != 0 ]] && X87=1
LINK_OUTS=("$OUT" "$OUT.map")
if (( X87 )); then LINK_OUTS+=($B/x87pop.s $B/native/x87pop.o); fi
link_key() {
    mkdir -p $B/.cache
    printf '%s\n' "${NATIVE[@]}" > $B/.cache/native_objs.txt
    bc_key LINK_KEY --str "link 1" --file tools/link.sh --file tools/x87check.py \
        --files-from $B/.cache/native_objs.txt --file $B/native/stubs.o --file $B/albw_game.o \
        --str "$OUT|${MFLAGS[*]}|${LDSAN[*]}|$SDL|${NAMES[*]}|x87=$X87" \
        --str "$(clang "${MFLAGS[@]}" -no-pie "${LDSAN[@]}" -### -o "$OUT" $B/native/stubs.o 2>&1)" \
        --map-loads "$OUT.map" --file $DEC/report.json --tree $DEC --glob 'native/*/func_*.c' \
        --env LIBRARY_PATH --env COMPILER_PATH --env GCC_EXEC_PREFIX --env LDEMULATION --env LD_RUN_PATH \
        --tool clang --tool ld --tool objdump --tool nm --tool llvm-readelf
}
LINK_KEY=
if (( BC )); then link_key; fi
if bc_restore link "$LINK_KEY"; then
    touch "$OUT"   # dated now, as a link would (run.sh: "sources changed since build/albw was linked")
else
bc_log_start link
clang "${MFLAGS[@]}" -no-pie "${LDSAN[@]}" -o $OUT "${NATIVE[@]}" $B/native/stubs.o $B/albw_game.o $SDL -lm -lz -rdynamic "${NAMES[@]}" -Wl,-Map=$OUT.map 2>&1 | bc_tee link
# i386 only: float results come back in x87 st(0); direct calls that ignore one (void/int
# prototype of a float-returning function) would leak x87 slots until every float is NaN.
# Relink with pop adapters and redirect those call sites (tools/x87check.py; ALBW_X87FIX=0: off)
if (( X87 )); then
    python3 tools/x87check.py --thunks $OUT > $B/x87pop.s 2>/dev/null
    clang --target=i686-linux-gnu -c $B/x87pop.s -o $B/native/x87pop.o
    clang -m32 -no-pie "${LDSAN[@]}" -o $OUT "${NATIVE[@]}" $B/native/stubs.o $B/albw_game.o $B/native/x87pop.o $SDL -lm -lz -rdynamic "${NAMES[@]}" -Wl,-Map=$OUT.map 2>&1 | bc_tee link
    python3 tools/x87check.py --patch $OUT | bc_tee link
fi
if (( BC )); then
    # keyed again with the map this link wrote (the system files it loaded); stored if the inputs of
    # the key taken before it are unchanged
    mv -f "$BCIN/LINK_KEY" "$BCIN/LINK_KEY.before" 2>/dev/null || rm -f "$BCIN/LINK_KEY.before"
    link_key
    bc_store link "$LINK_KEY" LINK_KEY.before "${LINK_OUTS[@]}"
fi
fi
fi
# Android: hard-float fixes patched into the linked library in place (an integer argument Ghidra typed
# float; tools/armpatch.py): nothing moves, so save states of the previous build keep loading
if [[ $ARCH == android ]]; then python3 tools/armpatch.py $OUT || exit 1; fi
# ---- the checks of the linked program (exported GL names, fall-through, save-state map, never_blocks).
# Cached (x86): a program and map identical to ones that passed (with the same check scripts, switches
# and tools) reuse that run's $OUT.ssmap and print its messages again; a failure is never cached.
CHECK_KEY=
if (( BC )); then
    bc_key CHECK_KEY --str "checks 1" --file tools/link.sh --file tools/fallthrough_bin.py --file tools/gen_ssmap.py \
        --file native/runtime/ss_convert.c --file "$OUT" --file "$OUT.map" \
        --env ALBW_STRICT_FALLTHROUGH --env ALBW_NO_STRICT_SSMAP --env ALBW_SANITIZE --env ALBW_NO_NEVER_BLOCKS_CHECK \
        --env LLVM_OBJDUMP ${LLVM_OBJDUMP:+--tool "$LLVM_OBJDUMP"} \
        --tool llvm-readelf --tool readelf --tool llvm-objdump --tool objdump --tool llvm-nm
fi
if bc_restore checks "$CHECK_KEY"; then
    :
else
bc_log_start checks
# GL function pointers (native/platform/gl.h, named like the GL functions) must stay out of .dynsym: there
# they interpose libGL for every library that calls GL by name, and Steam's overlay crashed calling
# &glGetString as code (GitHub #82). gl.h declares them hidden; this catches a definition that is not.
READELF=$(command -v llvm-readelf || command -v readelf || true)
if [[ -z $READELF ]]; then
    echo "link: WARNING: exported-GL-symbol check skipped (llvm-readelf not found)" | bc_tee checks >&2
else
    gl_leak=$("$READELF" -W --dyn-syms $OUT | awk '$7 != "UND" && $8 ~ /^(gl|egl|glX)[A-Z]/ {sub(/@.*/, "", $8); print $8}' | sort -u)
    if [[ -n $gl_leak ]]; then
        echo "link: ERROR: $OUT exports GL-named symbols (they interpose libGL, GitHub #82; declare them hidden):" >&2
        echo "$gl_leak" | head -20 | sed 's/^/    /' >&2
        exit 1
    fi
fi
# functions that run on into the next one (uninitialised Ghidra register stand-ins, BOOT_LOG 137)
# Warning-only by default; set ALBW_STRICT_FALLTHROUGH=1 to make failures fatal.
# (exit 2: the disassembler failed, the check did not run: never cached, see the store below)
FT_RC=0
python3 tools/fallthrough_bin.py "$OUT" | bc_tee checks || FT_RC=$?
if (( FT_RC != 0 )); then
    FT_WHAT="functions without a return"
    (( FT_RC == 2 )) && FT_WHAT="fall-through check not run"
    if [[ "${ALBW_STRICT_FALLTHROUGH:-0}" == 1 ]]; then
        echo "link: ERROR: $FT_WHAT (above)" >&2
        exit 1
    fi
    echo "link: WARNING: $FT_WHAT (above)" | bc_tee checks >&2
fi
# save states: the static ranges that hold game state (native/runtime/savestate.c, tools/gen_ssmap.py)
# Fatal by default; sanitizer debug builds warn unless ALBW_NO_STRICT_SSMAP=0, or set ALBW_NO_STRICT_SSMAP=1.
DEFAULT_SSMAP_STRICT=1
[[ "${ALBW_SANITIZE:-0}" == 1 ]] && DEFAULT_SSMAP_STRICT=0
if [[ -n "${ALBW_NO_STRICT_SSMAP:-}" ]]; then
    [[ "$ALBW_NO_STRICT_SSMAP" == 1 ]] && SSMAP_STRICT=0 || SSMAP_STRICT=1
else
    SSMAP_STRICT=$DEFAULT_SSMAP_STRICT
fi
SSMAP_OK=1
python3 tools/gen_ssmap.py "$OUT.map" "$OUT" > "$OUT.ssmap.tmp" 2> "$OUT.ssmap.err" || SSMAP_OK=0
bc_tee checks < "$OUT.ssmap.err" >&2
rm -f "$OUT.ssmap.err"
if (( SSMAP_OK )); then
    mv -f "$OUT.ssmap.tmp" "$OUT.ssmap"
else
    rm -f "$OUT.ssmap" "$OUT.ssmap.tmp"
    if [[ "$SSMAP_STRICT" == 1 ]]; then
        echo "link: ERROR: gen_ssmap failed (save states unavailable); set ALBW_NO_STRICT_SSMAP=1 to bypass" >&2
        exit 1
    fi
    echo "link: WARNING: gen_ssmap failed (save states unavailable)" | bc_tee checks >&2
fi
# save-state conversion: never_blocks[] (native/runtime/ss_convert.c) names the native functions a
# frame may be suspended in. A duplicate entry is a typo; a name defined more than once in the binary
# (two static functions in different files) makes the name ambiguous, so both are fatal. A name with
# no definition is fine: inlined helpers, other-platform code and older builds' functions stay listed
# so their save states keep converting. Skip with ALBW_NO_NEVER_BLOCKS_CHECK=1.
NM=$(command -v llvm-nm || true)
[[ -z "$NM" && -x $NDK/toolchains/llvm/prebuilt/$NDK_HOST/bin/llvm-nm ]] && NM=$NDK/toolchains/llvm/prebuilt/$NDK_HOST/bin/llvm-nm
if [[ "${ALBW_NO_NEVER_BLOCKS_CHECK:-0}" == 1 ]]; then
    echo "link: never_blocks check skipped (ALBW_NO_NEVER_BLOCKS_CHECK=1)" | bc_tee checks >&2
elif [[ -z "$NM" ]]; then
    echo "link: WARNING: never_blocks check skipped (llvm-nm not found)" | bc_tee checks >&2
else
    python3 - "$NM" "$OUT" native/runtime/ss_convert.c <<'PY' | bc_tee checks || exit 1
import collections, re, subprocess, sys

nm, out, src = sys.argv[1:4]
text = open(src, encoding="utf-8").read()
# comments out of the whole file first (string-aware: "//" or "/*" inside a literal stays), so a
# commented-out "};" or a commented-out second initializer cannot cut or duplicate the match
text = re.sub(r'"(?:[^"\\\n]|\\.)*"|/\*.*?\*/|//[^\n]*',
              lambda m: m.group(0) if m.group(0).startswith('"') else " ", text, flags=re.S)
blocks = re.findall(r"\bnever_blocks\s*\[\s*\]\s*=\s*\{(.*?)\};", text, re.S)
if len(blocks) != 1:
    sys.exit(f"link: ERROR: expected one never_blocks[] initializer in {src}, found {len(blocks)}")
items = [s.strip() for s in blocks[0].split(",")]
items = [s for s in items if s]
if not items or items[-1] != "NULL":
    sys.exit(f"link: ERROR: could not parse never_blocks[] in {src} (last entry is not NULL)")
# every entry one identifier literal: a missing comma makes C join two literals ("a" "b" -> "ab"),
# silently dropping both names from the list
names, malformed = [], []
for s in items[:-1]:
    m = re.fullmatch(r'"([A-Za-z_][A-Za-z0-9_]*)"', s)
    if m:
        names.append(m.group(1))
    else:
        malformed.append(s)
if malformed:
    for s in malformed:
        why = ("NULL before the end ends the list early" if s == "NULL"
               else "missing comma between two strings?")
        sys.stderr.write(f"link: ERROR: never_blocks[] entry {s!r} is not one \"identifier\" ({why})\n")
    sys.exit(1)
if not names:
    sys.exit(f"link: ERROR: never_blocks[] in {src} has no entries")

dups = sorted(n for n, c in collections.Counter(names).items() if c > 1)
r = subprocess.run([nm, "--defined-only", "--format=bsd", out], capture_output=True, text=True)
if r.returncode != 0:
    sys.exit(f"link: ERROR: {nm} failed on {out}: {r.stderr.strip()} "
             "(set ALBW_NO_NEVER_BLOCKS_CHECK=1 to bypass)")
# BSD lines "<addr> <type> <name>": only code symbols (T/t global/local, W/w weak) count, so a
# static variable that shares a function's name is no collision
defs = collections.Counter()
for line in r.stdout.splitlines():
    f = line.split()
    if len(f) == 3 and f[1] in ("T", "t", "W", "w"):
        defs[f[2]] += 1
if not defs:
    sys.exit(f"link: ERROR: {nm} listed no function symbols in {out} (stripped binary?) "
             "(set ALBW_NO_NEVER_BLOCKS_CHECK=1 to bypass)")
collisions = sorted(n for n in set(names) if defs[n] > 1)
if dups or collisions:
    for n in dups:
        sys.stderr.write(f"link: ERROR: never_blocks[] lists {n!r} more than once\n")
    for n in collisions:
        sys.stderr.write(f"link: ERROR: never_blocks[] entry {n!r} is defined {defs[n]} times in {out} "
                         "(ambiguous in save states: rename one of the definitions)\n")
    sys.exit(1)
defined = sum(1 for n in names if defs[n] == 1)
print(f"never_blocks: {len(names)} entries ({defined} defined, {len(names) - defined} inlined/platform, "
      "0 dups, 0 collisions)")
PY
fi
# (a run whose save-state map failed in a non-strict build, or whose fall-through check could not
# disassemble the program, is not remembered: it runs again)
if (( BC )) && [[ -f "$OUT.ssmap" ]] && (( FT_RC != 2 )); then bc_store checks "$CHECK_KEY" CHECK_KEY "$OUT.ssmap"; fi
fi
echo "linked $OUT ($(du -h $OUT | cut -f1))"
