#!/usr/bin/env bash
# Build the WINDOWS version from Linux (cross-compile). Read windows/README.md for how it works.
#
#   windows/build_windows.sh            -> build/windows-release/ and build/ALBW-windows.zip
#
# Contents of the package (everything Windows needs; no installer):
#   ALBW.exe       the loader (windows/loader.c): maps the game program and starts it
#   albw           the game program (the Linux i386 build, variant without thread-local %gs data)
#   albw.ssmap     its save-state map
#   SDL3.dll       window, input, audio, OpenGL context (official 32-bit MinGW build)
#   mesa/          software OpenGL (Mesa llvmpipe, mesa-dist-win), used only when the PC has no
#                  real OpenGL 3.3 driver (virtual machine, Remote Desktop, missing GPU driver)
#   HOW TO PLAY.txt
# The player supplies their own decrypted .3ds (a file dialog asks on the first start).
#
# Needs: the normal Linux build (./build.sh) done once, the MinGW-w64 cross compiler
# (i686-w64-mingw32-gcc; Arch: mingw-w64-gcc, Debian/Ubuntu: gcc-mingw-w64-i686, Fedora:
# mingw32-gcc), curl, make, 7z (p7zip) for Mesa. SDL3, zlib and Mesa are downloaded into
# build/win-deps the first time.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
SDL_VER=3.4.20
ZLIB_VER=1.3.1
MESA_VER=26.2.1
CC=i686-w64-mingw32-gcc
DEPS=$ROOT/build/win-deps
OUT=$ROOT/build/windows-release
# SHA-256 of the downloads (change together with the versions above; sha256sum build/win-deps/*)
SDL_SHA=d2d3bf3fb97a90b22e908a306d7362631ef1bab229d988fe6669595dc29cd9ed
ZLIB_SHA=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
MESA_SHA=cbc2679d25a513ce02c79957f3c3eb9061ccf286dfd6495388687dc8a445964e
for t in $CC i686-w64-mingw32-objdump curl make 7z; do
    command -v $t >/dev/null || { echo "Missing tool: $t (MinGW-w64 i686 cross compiler + binutils, curl, make, 7z / p7zip)."; exit 1; }
done
mkdir -p "$DEPS" build/win
fetch() {   # fetch <url> <file> <sha256>: download once, refuse a file whose checksum differs
    if [[ ! -f $2 ]]; then
        curl -fsSL -o "$2.part" "$1" || { echo "download failed: $1"; exit 1; }
        mv "$2.part" "$2"
    fi
    echo "$3  $2" | sha256sum -c --quiet - || { echo "checksum mismatch: $2 (delete it to download again)"; exit 1; }
}

# --- 1. the game program: the Linux build with native code that does not use %gs ------------------
# (-femulated-tls: thread-local variables through pthread keys; -fno-stack-protector for the native
#  layer; the decompiled objects' canary reads are patched by the loader)
echo "== game program (Windows variant)"
LOG=build/win/link.log
if ! ALBW_LINK_OUT=build/win/albw ALBW_NOBJ=build/nobj-win \
     ALBW_EXTRA_CFLAGS="-femulated-tls -fno-stack-protector -DALBW_WINDOWS" \
     ALBW_FCONV_INTERIM=${ALBW_FCONV_INTERIM:-0} ALBW_JOBS=${ALBW_JOBS:-2} tools/link.sh >"$LOG" 2>&1; then
    tail -30 "$LOG"; echo "link failed (full log: $LOG)"; exit 1
fi
tail -1 "$LOG"

# --- 2. SDL3 (official MinGW development package) ------------------------------------------------
SDL=$DEPS/SDL3-$SDL_VER/i686-w64-mingw32
if [[ ! -f $SDL/bin/SDL3.dll ]]; then
    echo "== downloading SDL3 $SDL_VER"
    fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL3-devel-$SDL_VER-mingw.tar.gz" \
        "$DEPS/sdl3.tgz" $SDL_SHA
    tar -C "$DEPS" -xzf "$DEPS/sdl3.tgz"
fi

# --- 2b. every function the game program imports must exist on Windows ------------------------------
# (v0.2.7 shipped a loader without 5 C-library functions the game called: it refused to start). The
# game's undefined, non-weak dynamic symbols must be in windows/loader.c's import table (I("name", ...))
# or, for SDL_*, exported by SDL3.dll.
echo "== checking the game's imports against the loader and SDL3.dll"
LLVM_BIN=$( [[ -f build/llvm_bin ]] && cat build/llvm_bin || true )
READELF=$(command -v llvm-readelf || command -v readelf || echo "$LLVM_BIN/llvm-readelf")
need=$("$READELF" --dyn-syms -W build/win/albw | awk '$7 == "UND" && $5 != "WEAK" && $8 != "" { sub(/@.*/, "", $8); print $8 }' | sort -u)
have_loader=$(grep -oE 'I\("[A-Za-z0-9_]+"' windows/loader.c | sed -E 's/I\("//; s/"$//' | sort -u)
have_sdl=$(i686-w64-mingw32-objdump -p "$SDL/bin/SDL3.dll" | awk '/\[Ordinal\/Name Pointer\] Table/ {t = 1; next} t && NF == 0 {t = 0} t {print $NF}' | sort -u)
missing=$(comm -23 <(echo "$need") <(printf '%s\n%s\n' "$have_loader" "$have_sdl" | sort -u))
[[ -z $missing ]] || { echo "The Windows loader / SDL3.dll lack functions the game imports:"; echo "$missing" | sed 's/^/    /'; exit 1; }
echo "   $(echo "$need" | wc -l) imports, all provided"

# --- 3. zlib (static) ------------------------------------------------------------------------------
ZL=$DEPS/zlib-i686
if [[ ! -f $ZL/lib/libz.a ]]; then
    echo "== building zlib $ZLIB_VER"
    fetch "https://github.com/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz" "$DEPS/zlib.tgz" $ZLIB_SHA
    tar -C "$DEPS" -xzf "$DEPS/zlib.tgz"
    make -s -C "$DEPS/zlib-$ZLIB_VER" -f win32/Makefile.gcc PREFIX=i686-w64-mingw32- libz.a >/dev/null
    mkdir -p "$ZL/include" "$ZL/lib"
    cp "$DEPS/zlib-$ZLIB_VER"/{zlib.h,zconf.h} "$ZL/include/"
    cp "$DEPS/zlib-$ZLIB_VER/libz.a" "$ZL/lib/"
fi

# --- 4. Mesa (software OpenGL fallback) ------------------------------------------------------------
MESA=$DEPS/mesa-$MESA_VER
if [[ ! -f $MESA/x86/opengl32.dll ]]; then   # (was skipped without 7z: a package without the fallback)
    echo "== downloading Mesa $MESA_VER (software OpenGL fallback)"
    fetch "https://github.com/pal1000/mesa-dist-win/releases/download/$MESA_VER/mesa3d-$MESA_VER-release-mingw.7z" \
        "$DEPS/mesa.7z" $MESA_SHA
    mkdir -p "$MESA" && 7z x -y -o"$MESA" "$DEPS/mesa.7z" >/dev/null
fi
[[ -f $MESA/x86/opengl32.dll ]] || { echo "Mesa unpacked without x86/opengl32.dll: $MESA"; exit 1; }

# --- 5. the loader ---------------------------------------------------------------------------------
echo "== ALBW.exe"
mkdir -p build/win
# --stack reserve,commit: the game program is Linux code, which takes a large stack frame in one step
# (main: 17 KB) without touching the pages on the way, as Windows code would. With the default 4 KB
# committed, about one start in forty crashed there. Everything up to 128 KB is committed from the start.
# --image-base 0x02000000 (was the MinGW default 0x00400000): the 3DS game's code addresses are 0x00100000..0x007FFFFF,
# and a function pointer the decompiled code never relocated then jumped into the loader's own code instead of
# faulting with a clear "called un-relocated 3DS address" (windows/loader.c bad_pc). The exe keeps ASLR
# (--dynamicbase, default since binutils 2.36, .reloc kept): Windows loads a dynamic-base EXE at a random 64 KB
# step within 16 MB of its image base, so it lands in 0x01000000..0x03000000 (+ its ~1.5 MB image), clear of the
# 3DS code range and below the loader's fixed ranges (g_fixed[] in windows/loader.c, lowest 0x08000000):
#   0x00100000..0x007FFFFF  3DS code addresses (must stay unmapped or non-executable)
#   0x01000000..0x0320FFFF  ALBW.exe, any ASLR slot (image base 0x02000000 +- 16 MB, SizeOfImage < 2 MB)
#   0x08000000..0x09FFFFFF  g_fixed: the game program's image (ELF at 0x08048000)
#   0x1F000000..0x1F5FFFFF  g_fixed: VRAM
#   0x30000000..0x303FFFFF  g_fixed: game data (.albw_ro / _rw / _zi)
#   0x40000000..0x5BFFFFFF  g_fixed: pmem areas
# The loader logs where Windows put the exe ("albw: ALBW.exe at ...") and says so if it is ever inside 0x00100000..0x007FFFFF.
$CC -O2 -mstackrealign -Wall -Wno-unused-function -I"$ZL/include" windows/loader.c -o build/win/ALBW.exe \
    -L"$ZL/lib" -lz -lcomdlg32 -lwinmm -lsynchronization -mwindows -static -static-libgcc \
    -Wl,--large-address-aware -Wl,--image-base,0x02000000 -Wl,--dynamicbase -Wl,--nxcompat -Xlinker --stack=0x200000,0x20000

# --- 6. package ------------------------------------------------------------------------------------
rm -rf "${OUT:?}"
mkdir -p "$OUT"
cp build/win/ALBW.exe build/win/albw build/win/albw.ssmap "$SDL/bin/SDL3.dll" "$OUT/"
mkdir -p "$OUT/mesa"
cp "$MESA"/x86/{opengl32.dll,libgallium_wgl.dll} "$OUT/mesa/" 2>/dev/null || cp "$MESA"/x86/*.dll "$OUT/mesa/"
cp windows/HOW_TO_PLAY.txt "$OUT/HOW TO PLAY.txt"
[[ -f VERSION ]] && cp VERSION "$OUT/VERSION"
bash packaging/copy_licenses.sh "$OUT/licenses"
cp packaging/recomplauncher.json "$OUT/recomplauncher.json"   # RecompLauncher: at the top of the zip (issue 20)
mkdir -p "$OUT/roms"
printf "Put your decrypted .3ds file (European or American release) in this folder, then double-click ALBW.exe.\r\n" > "$OUT/roms/PUT YOUR 3DS FILE HERE.txt"
rm -f build/ALBW-windows.zip
(cd "$OUT" && 7z a -tzip -mx=9 "$ROOT/build/ALBW-windows.zip" . >/dev/null 2>&1 || zip -qr "$ROOT/build/ALBW-windows.zip" .)
echo "== done: $OUT/ and build/ALBW-windows.zip"
