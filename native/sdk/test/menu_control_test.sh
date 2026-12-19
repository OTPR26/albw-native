#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags=(-m"$1" -O2 -Wall -Wextra -Werror -fno-strict-aliasing)
clang++ "${flags[@]}" -c decomp/src/src/work8/lead/matched_1020/0048F4E4.cpp -o "$tmp/stick.o"
name=$(nm "$tmp/stick.o" | awk '/ T .*func_0048F4E4/{print $3}')
atan=$(nm "$tmp/stick.o" | awk '/ U .*func_004905E0/{print $2}')
objcopy --redefine-sym "$atan=func_004905E0" --redefine-sym "$name=func_0048F4E4" "$tmp/stick.o"
extra=()
if [[ $1 == 32 ]]; then
    d=decomp/src/ghidra_fallback/ghidra_analyzed5_v4
    clang++ -m32 -O1 -c decomp/src/src/work8/lead/matched_1020/0046A1D4_replace_donor_alias.cpp -o "$tmp/gate.o"
    objcopy --redefine-sym _ZN3Cls1fEi=switch_gate "$tmp/gate.o"
    # the game's hit handler, through which the test sends the contact the game reads
    clang -m32 -O1 -fno-strict-aliasing -Idecomp/include -std=gnu11 -c "$d"/002/func_002BFF00.c -o "$tmp/hit.o"
    extra=(-Idecomp/include -Wno-unused-parameter "$tmp/gate.o" "$tmp/hit.o" "$d"/004/func_{00467900,0046776C}.c)
fi
# menu_control.o's statics in one section (ss_menu_control): the test saves and restores them as a save state does
clang "${flags[@]}" -std=gnu11 -fno-zero-initialized-in-bss -c native/sdk/menu_control.c -o "$tmp/menu_control.o"
if nm "$tmp/menu_control.o" | grep -qE ' [bBcC] '; then echo "menu_control.o: statics outside .data" >&2; exit 1; fi
objcopy --rename-section .data=ss_menu_control "$tmp/menu_control.o"
clang "${flags[@]}" -std=gnu11 -no-pie "$tmp/menu_control.o" native/sdk/{menu_gesture,hits}.c \
    native/sdk/test/menu_control_test.c "$tmp/stick.o" "${extra[@]}" -lm -o "$tmp/test"
"$tmp/test"
