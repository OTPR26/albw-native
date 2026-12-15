#!/usr/bin/env bash
# Build the standalone render tests (64- and 32-bit): native/render/test/build.sh [outdir]
#   render_test{64,32} <screenshot dir>  nngx / gr / renderer path (any GL 3.3 driver, no ROM)
#   font_test{64,32} <screenshot dir>    nw::font / nw::lyt RectDrawer path with ROM data (ALBW_ROM)
#   prim_test{64,32} <screenshot dir>    sead PrimitiveRenderer path (sdk/prim.c, render/prim.c GLSL)
#   eft_test{64,32} <screenshot dir>     nw::eft particle GLSL (render/effects.c) with the game's registers
#   spec_key_test{64,32}                 spec_key canonicalizer & cache unit/fuzz tests (headless)
#   prog_cache_test{64,32}               prog_cache binary store unit tests (headless)
#   interp_sandbox_test{64,32}           frame interpolation replay sandbox-leak gate (headless mock GL)
#   interp_test{64,32}                   frame interpolation Phase 1 math core (TRS / SLERP / hierarchy / lights / UV)
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${1:-../build/render_test}"
mkdir -p "$OUT"
SRC=(platform/platform.c sdk/gfx.c sdk/gr.c render/render.c render/interp.c render/interp_math.c render/spec_key.c render/prog_cache.c render/fraglight.c render/prim.c render/effects.c render/font.c render/texdecode.c render/test/render_test.c runtime/pmem.c runtime/lowmem.c)
FSRC=(platform/platform.c sdk/lyt.c render/render.c render/interp.c render/interp_math.c render/spec_key.c render/prog_cache.c render/fraglight.c render/prim.c render/effects.c render/font.c render/texdecode.c render/test/font_test.c
      assets/romfs.c assets/yaz0.c assets/sarc.c assets/texture.c assets/png.c assets/dvlb.c)
PSRC=(platform/platform.c sdk/gr.c sdk/prim.c render/render.c render/interp.c render/interp_math.c render/spec_key.c render/prog_cache.c render/fraglight.c render/prim.c render/effects.c render/font.c
      render/texdecode.c assets/png.c render/test/prim_test.c)
ESRC=(platform/platform.c render/render.c render/interp.c render/interp_math.c render/spec_key.c render/prog_cache.c render/fraglight.c render/prim.c render/effects.c render/font.c
      render/texdecode.c assets/png.c render/test/eft_test.c)
# -ffp-contract=off: interp_math.c (linked into every test below) is built as tools/link.sh builds the game
CF=(-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -fms-extensions -ffp-contract=off)
# interp_sandbox_test runs platform.c's production gl_get_program_binary (its GL error bracket)
sed -n '/ALBW_PROGBIN_BLOCK_BEGIN/,/ALBW_PROGBIN_BLOCK_END/p' platform/platform.c > "$OUT/progbin_block.inc"
for m in 64 32; do
    PC=""; [[ $m == 32 ]] && PC=/usr/lib32/pkgconfig
    clang -m$m "${CF[@]}" $(PKG_CONFIG_PATH=$PC pkg-config --cflags sdl3) "${SRC[@]}" \
        $(PKG_CONFIG_PATH=$PC pkg-config --libs sdl3) -lm -lpthread -no-pie -o "$OUT/render_test$m"
    clang -m$m "${CF[@]}" $(PKG_CONFIG_PATH=$PC pkg-config --cflags sdl3) "${FSRC[@]}" \
        $(PKG_CONFIG_PATH=$PC pkg-config --libs sdl3) -lm -lpthread -no-pie -o "$OUT/font_test$m"
    clang -m$m "${CF[@]}" $(PKG_CONFIG_PATH=$PC pkg-config --cflags sdl3) "${PSRC[@]}" \
        $(PKG_CONFIG_PATH=$PC pkg-config --libs sdl3) -lm -lpthread -no-pie -o "$OUT/prim_test$m"
    clang -m$m "${CF[@]}" $(PKG_CONFIG_PATH=$PC pkg-config --cflags sdl3) "${ESRC[@]}" \
        $(PKG_CONFIG_PATH=$PC pkg-config --libs sdl3) -lm -lpthread -no-pie -o "$OUT/eft_test$m"
    clang -m$m -std=c11 -O2 -g -Wall -Wextra -Werror render/spec_key.c render/test/spec_key_test.c -lm -o "$OUT/spec_key_test$m"
    clang -m$m -std=c11 -O2 -g -Wall -Wextra -Werror render/prog_cache.c render/test/prog_cache_test.c -o "$OUT/prog_cache_test$m"
    FPM=(-ffp-contract=off); case $(clang -m$m -dumpmachine) in x86_64*|i?86*) FPM+=(-msse2 -mfpmath=sse) ;; esac
    clang -m$m -std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-strict-aliasing "${FPM[@]}" render/interp_math.c render/test/interp_test.c \
        -lm -o "$OUT/interp_test$m"
    clang -m$m -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -fno-strict-aliasing -fms-extensions -ffp-contract=off -Iinclude -I"$OUT" -DALBW_TEST_HOOKS \
        $(PKG_CONFIG_PATH=$PC pkg-config --cflags sdl3) render/render.c render/interp.c render/interp_math.c render/spec_key.c render/prog_cache.c \
        render/fraglight.c render/prim.c render/effects.c render/font.c render/texdecode.c render/h3d.c render/test/interp_sandbox_test.c \
        -lm -lpthread -o "$OUT/interp_sandbox_test$m"
done
echo "built $OUT/{render,font,prim,eft,spec_key,prog_cache,interp_sandbox,interp}_test{64,32}"
