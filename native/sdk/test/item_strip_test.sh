#!/usr/bin/env bash
# Only the local handlers, on a prepared i386 UI. No startup or scheduler.
set -euo pipefail
cd "$(dirname "$0")/../../.."
[[ -f build/llvm_bin ]] && export PATH="$(cat build/llvm_bin):$PATH"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=decomp/src/ghidra_fallback/ghidra_analyzed5_v4
src=decomp/src/src
matched=$src/work8/lead/matched_1020
flags=(-D__softfp= -D__weak= "-D__svc(x)=" "-D__schedule_barrier()=" -m32 -O1 -ffunction-sections -fno-strict-aliasing -fwrapv -ftrivial-auto-var-init=zero -Idecomp/include -Inative/include)
# Link the matched functions under their normal exported USA names.
cpp() {
    local file=$tmp/$1.o
    clang++ "${flags[@]}" -c "$src/$2.cpp" -o "$file"
    local sym
    sym=$(nm "$file" | awk '/ T /{print $3}')
    objcopy --redefine-sym "$sym=func_$1" "$file"
}
cpp 0051E300 work7/ds6/func_0051E300
cpp 004B99AC work8/lead/matched_1020/004B99AC
cpp 0045F614 work8/opus_tp3b/func_0045F614
cpp 0045FBC0 work5/templater/gen/func_0045FBC0
cpp 0046017C work7/ds5/func_0046017C_nw
cpp 0045FDF0 work7/ds5/func_0045FDF0
cpp 0055696C work7/gpt21/func_0055696C
cpp 00556AA8 work7/gpt21/func_00556AA8
cpp 003616D4 work7/gpt26/func_003616D4
cpp 002D455C work8/opus6/002D455C
cpp findSlot work4/agent5/func_001DDAF0
cpp 0048F4E4 work8/lead/matched_1020/0048F4E4
for pair in 004B99AC:0051E300 004B99AC:0012C85C 003616D4:002D455C 002D455C:findSlot 0048F4E4:004905E0; do
    file=$tmp/${pair%:*}.o
    sym=$(nm "$file" | awk '/ U /{print $2}' | grep "${pair#*:}")
    objcopy --redefine-sym "$sym=func_${pair#*:}" "$file"
done
clang++ "${flags[@]}" -c "$src/work7/gpt15/variants/0010B3EC/v0.cpp" -o "$tmp/list.o"
clang "${flags[@]}" -std=gnu11 -Wno-deprecated-non-prototype -Wno-error=int-conversion \
    -DG_0070FB60=data_0070FB60 -DFUN_0055696c=func_0055696C -DFUN_00427688=func_00427688 \
    -DFUN_0031bc9c=func_0031BC9C -DFUN_00537c00=func_00537C00 -DFUN_00231340=func_00231340 \
    -DFUN_001b6c2c=func_001B6C2C -DFUN_001b6b38=func_001B6B38 \
    -DFUN_001ddaf0=func_findSlot -DFUN_002d4460=func_002D4460 -DFUN_00540048=func_00540048 \
    -DFUN_0045fca4=func_0045FCA4 -DFUN_0066da28=func_0066DA28 \
    "$matched"/{001B6B38,001B6C2C,002D4460,0031BC9C,0045FCA4,00540048}_replace_pragma1126.c \
    "$src/work8/ds_srv/ds3/func_00427688.c" native/robust/func_0066DA28.c \
    native/hot/func_0012C790.c "$d"/001/func_{0012C85C,0012E878}.c native/compilefix/func_0046019C.c \
    "$d"/004/func_{004A59F8,0047A614,0047A69C,0047A098,0047B5E4,0045FFD4,0045F76C,0045F8B8,0045FA3C,0045FE0C,00460554,00460710,0045FCE4,0045FBD0,0045F574}.c \
    native/sdk/{item_strip,menu_control,menu_gesture,hits}.c native/sdk/test/item_strip_test.c "$tmp"/*.o \
    -Wl,--gc-sections -lm -o "$tmp/test"
args=()
if [[ -f build/data/gamedata.o ]]; then
    grep -A1 '^DAT_00460150:' build/data/gamedata.s | grep -qi 'albw_ro + 0x131e4'
    objcopy --dump-section .albw_ro="$tmp/ro" build/data/gamedata.o "$tmp/copy.o"
    args+=("$tmp/ro")
fi
"$tmp/test"
if (( ${#args[@]} )); then "$tmp/test" "${args[@]}"; fi
