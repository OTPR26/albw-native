#!/usr/bin/env bash
# Build and run every native/gameplay unit test for -m32 and -m64 (from anywhere).
# Flags = the build's float model (SSE single precision, no FMA contraction); -no-pie so that
# test stubs called through 32-bit game vtable words have addresses below 4 GiB on -m64.
set -uo pipefail
cd "$(dirname "$0")/../../.."
OUT=${TMPDIR:-/tmp}/albw_gameplay_tests; mkdir -p "$OUT"
G=native/gameplay
fail=0
# -m64 sources of a P32=1 run: the decompiled-code files (native/compilefix, native/robust, ...) go
# through tools/ptr32.py --native first, as tools/link64.sh builds them (4-byte game pointer words)
p32() {
    local a d
    SRC64=(-include native/include/gptr.h)
    for a in "$@"; do
        case $a in
        native/compilefix/*.c|native/robust/*.c|native/game/*.c|native/framework/*.c|native/core/*.c|native/route/*.c|native/hot/*.c)
            d=$OUT/p32/$(dirname "$a"); mkdir -p "$d"
            python3 tools/ptr32.py --native "$a" "$d/$(basename "$a")" || return 1
            SRC64+=(-I"$(dirname "$a")" "$d/$(basename "$a")") ;;
        *) SRC64+=("$a") ;;
        esac
    done
}
run() {   # name sources...
    local name=$1; shift
    for m in 32 64; do
        local X="" SRC64=("$@"); [ $m = 64 ] && X=-fms-extensions
        if [ $m = 64 ] && [ "${P32:-0}" = 1 ] && ! p32 "$@"; then echo "BUILD FAILED: $name ptr32"; fail=1; continue; fi
        if ! clang -m$m $X -no-pie -fno-pic -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
                -msse2 -mfpmath=sse -ffp-contract=off -Inative/include -I$G -I$G/test \
                -I../albw-decomp-ai/shared/include "${SRC64[@]}" -lm -o "$OUT/$name$m"; then
            echo "BUILD FAILED: $name -m$m"; fail=1; continue
        fi
        "$OUT/$name$m" || { echo "TEST FAILED: $name -m$m"; fail=1; }
    done
}
bash $G/test/run_math_tests.sh || fail=1
run player $G/test/player_test.c $G/func_004CEAF0.c $G/func_0053EDD8.c $G/func_004C1388.c $G/func_002917AC.c
run collision $G/test/collision_test.c $G/func_0042DA98.c $G/func_0042D8F4.c $G/func_0042CF00.c
run residual $G/test/residual_test.c $G/func_0051D2F4.c $G/func_00581A18.c $G/func_00115960.c $G/func_0051E5F8.c
run kcl_box $G/test/kcl_box_test.c $G/func_0042EFB0.c $G/func_0043081C.c $G/func_004317D4.c
run knockback $G/test/knockback_test.c $G/func_002B0D7C.c $G/func_002AD8A0.c $G/func_002AEA54.c \
    $G/func_002AF4DC.c $G/func_002AF59C.c $G/func_002AE9F8.c $G/func_002ADF60.c $G/func_002ACBAC.c \
    $G/func_002B1710.c $G/func_002AEA9C.c $G/func_002AF624.c $G/func_002AE1BC.c $G/func_002AE214.c
run sweep $G/test/sweep_test.c $G/func_004A7620.c $G/func_004A9F98.c $G/func_00115C54.c \
    $G/func_00115C70.c $G/func_00115D70.c
run wall $G/test/wall_test.c $G/func_0038E13C.c $G/func_0038EA34.c $G/func_0038E8C8.c \
    $G/func_00115C54.c $G/func_00115C70.c $G/func_00115D70.c $G/func_00115DC8.c
run action $G/test/action_test.c $G/func_002908B8.c
run notice $G/test/notice_test.c native/compilefix/func_00339B54.c
run tanf -Inative/robust $G/test/tanf_test.c native/compilefix/func_00591804.c native/robust/func_005919C4.c
run icefloor $G/test/icefloor_test.c $G/func_001920E4.c
run selector383 -Idecomp/include $G/test/selector383_test.c native/compilefix/func_00383DF8.c
run argorder -Idecomp/include $G/test/argorder_test.c native/compilefix/func_002A52D8.c native/compilefix/func_00109D78.c
run selfret161 $G/test/selfret161_test.c native/compilefix/func_00161178.c
P32=1 run rtclear -Idecomp/include $G/test/rtclear_test.c native/game/func_002FF4C0.c
P32=1 run indirect_args -Idecomp/include $G/test/indirect_args_test.c native/compilefix/func_003103B4.c \
    native/robust/func_00625804.c native/robust/func_0060BC9C.c native/robust/func_0063A680.c
exit $fail
