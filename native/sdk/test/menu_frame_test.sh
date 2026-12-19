#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=decomp/src/ghidra_fallback/ghidra_analyzed5_v4
flags=(-m32 -O1 -fno-strict-aliasing -fwrapv -ftrivial-auto-var-init=zero -ffunction-sections)
for addr in 002BFB44 002BFB90 002BF98C; do
    file=decomp/src/src/work7/ds3/func_${addr}_nw.cpp
    if [[ $addr == 002BF98C ]]; then file=decomp/src/src/work8/sol1/$addr.cpp; fi
    clang++ "${flags[@]}" -c "$file" -o "$tmp/$addr.o"
    name=$(nm "$tmp/$addr.o" | awk '/ T .*func_00/{print $3}')
    objcopy --redefine-sym "$name=func_$addr" "$tmp/$addr.o"
done
clang "${flags[@]}" -Idecomp/include -std=gnu11 -c "$d/001/func_00166720.c" \
    -o "$tmp/hits.o"
clang "${flags[@]}" -Idecomp/include -Wno-error=int-conversion -c "$d/004/func_0048F7D4.c" -o "$tmp/edges.o"
clang "${flags[@]}" -Idecomp/include -std=gnu11 -Wl,--gc-sections \
    native/sdk/{menu_control,menu_gesture,hits,services}.c native/sdk/test/menu_frame_test.c \
    decomp/src/src/work8/lead/matched_1020/0048BDDC.c \
    "$d"/001/func_{0019ADE8,0012E878}.c "$d"/002/func_{002BFF00,002C0174}.c \
    "$d"/004/func_{0048D210,00489B3C,0048D4B4,004AB57C,0048F6C4,004946A4,0048F3D8}.c \
    "$tmp"/*.o -lm -o "$tmp/frame"
"$tmp/frame"
clang "${flags[@]}" -Idecomp/include -std=gnu11 \
    "$d"/004/func_{0045B84C,00458694,004576CC,00450178,00450180}.c native/sdk/test/file_cursor_test.c -o "$tmp/file"
args=()
if [[ -f build/data/gamedata.o ]]; then
    grep -A1 '^DAT_00458a10:' build/data/gamedata.s | grep -qi 'albw_ro + 0x12db0'
    objcopy --dump-section .albw_ro="$tmp/ro" build/data/gamedata.o "$tmp/copy.o"
    args+=("$tmp/ro")
fi
"$tmp/file" "${args[@]}"
