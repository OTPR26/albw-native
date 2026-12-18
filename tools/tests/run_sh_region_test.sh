#!/usr/bin/env bash
# run.sh's ROM choice (--usa / --eu, rom_path_usa, ALBW_ROM): which file the game gets, that a switch refuses the other
# region's file, and that run.sh leaves the save-state folder to the game (native/runtime/state_dir.h picks states-usa
# for the American ROM; PR #168 G1): no ALBW_STATE_DIR of its own, no states-usa folder made. run.sh is copied into a scratch tree whose build/albw only prints
# what it was given; the ROMs are made-up headers (a .3ds with an NCSD header, a bare .cxi). No game or ROM needed.
#   bash tools/tests/run_sh_region_test.sh
set -uo pipefail
setup_failed() { echo "run_sh_region_test: setup failed: $*" >&2; exit 1; }
cd "$(dirname "$0")/../.." || setup_failed "cd to the repository"
# a failed mktemp would leave T empty and the paths below would be /tree, /cfg, ... (PR #168 review F6)
T=$(mktemp -d "${TMPDIR:-/tmp}/run_sh_region.XXXXXX") && [[ -d $T ]] || setup_failed "mktemp"
trap 'rm -rf "$T"' EXIT

W=$T/tree
mkdir -p "$W"/build/decomp "$W"/build/frontend-qt "$W"/native/frontend/qt "$W"/third_party/wayland "$W"/tools \
    "$T"/cfg/albw-port "$T"/data "$T"/home || setup_failed "mkdir"
cp run.sh "$W"/run.sh && touch "$W"/build/decomp/report.json || setup_failed "copy run.sh"
# build/<file> <name it prints> [old]: a stub game; a current one holds "states-usa" (the game picks that folder
# itself, native/runtime/state_dir.h), an old one (linked before PR #168 G1) does not
stub_game() {
    { printf '#!/bin/sh\n'
      [[ ${3:-} == old ]] || printf '# states-usa\n'
      printf 'echo "BIN=%s ROM=$ALBW_ROM STATES=${ALBW_STATE_DIR:-}"\n' "$2"; } > "$W/build/$1" && chmod +x "$W/build/$1"
}
for b in albw albw-usa; do
    stub_game "$b" "$b" || setup_failed "stub build/$b"
done
# tools/link.sh: links a current game that says so
{ printf '#!/bin/sh\n'
  printf 'printf "#!/bin/sh\\n# states-usa\\necho \\"BIN=relinked ROM=\\$ALBW_ROM\\"\\n" > build/albw && chmod +x build/albw\n'; } \
    > "$W"/tools/link.sh && chmod +x "$W"/tools/link.sh || setup_failed "stub tools/link.sh"
touch -d '2 days ago' "$W"/build/albw || setup_failed "touch"   # an older build/albw than build/albw-usa
# --qt: a stub Qt build and frontend
printf '#!/bin/sh\n' > "$W"/native/frontend/qt/build.sh &&
    printf '#!/bin/sh\necho "QT ROM=${ALBW_ROM:-} STATES=${ALBW_STATE_DIR:-}"\n' > "$W"/build/frontend-qt/albw-qt &&
    chmod +x "$W"/native/frontend/qt/build.sh "$W"/build/frontend-qt/albw-qt || setup_failed "stub Qt"

# <file> <product code> <ncsd|cxi>: a ROM header (partition 0 at 0x200 in the .3ds)
mkrom() {
    local f=$1 code=$2 base=0
    head -c 2048 /dev/zero > "$f"
    if [[ $3 == ncsd ]]; then
        printf 'NCSD' | dd of="$f" bs=1 seek=256 conv=notrunc status=none
        printf '\001\000\000\000' | dd of="$f" bs=1 seek=288 conv=notrunc status=none
        base=512
    fi
    printf 'NCCH' | dd of="$f" bs=1 seek=$((base + 256)) conv=notrunc status=none
    printf '%s' "$code" | dd of="$f" bs=1 seek=$((base + 336)) conv=notrunc status=none
}
mkrom "$T/eu.3ds" CTR-P-BZLP ncsd || setup_failed "eu.3ds"
mkrom "$T/us.3ds" CTR-P-BZLE ncsd || setup_failed "us.3ds"
mkrom "$T/us.cxi" CTR-P-BZLE cxi || setup_failed "us.cxi"
mkrom "$T/rebuilt.3ds" "" ncsd || setup_failed "rebuilt.3ds"   # no product code: the game plays it as the European one
# F4: a relative path that starts with '-' (run.sh cd's into its own folder, so they sit there)
mkrom "$W/-us.3ds" CTR-P-BZLE ncsd || setup_failed "-us.3ds"
mkrom "$W/-eu.3ds" CTR-P-BZLP ncsd || setup_failed "-eu.3ds"

fail=0 ncases=0
# <name> <expected exit> <expected output (a fixed string)> <rom_path or -> <rom_path_usa or -> [env=val ...] -- [run.sh args]
case_() {
    local name=$1 want_rc=$2 want=$3 eu=$4 us=$5 out rc
    ncases=$((ncases + 1))
    shift 5
    local -a env=()
    while [[ $# -gt 0 && $1 != -- ]]; do env+=("$1"); shift; done
    shift
    rm -f "$T"/cfg/albw-port/rom_path "$T"/cfg/albw-port/rom_path_usa
    [[ $eu != - ]] && echo "$eu" > "$T"/cfg/albw-port/rom_path
    [[ $us != - ]] && echo "$us" > "$T"/cfg/albw-port/rom_path_usa
    out=$(env -i PATH="$PATH" HOME="$T/home" XDG_CONFIG_HOME="$T/cfg" XDG_DATA_HOME="$T/data" "${env[@]}" \
          bash "$W/run.sh" "$@" 2>&1)
    rc=$?
    if [[ -e $T/data/albw-port/states-usa ]]; then   # the game makes it at its first save, run.sh never does
        echo "run.sh $name: made $T/data/albw-port/states-usa" >&2
        fail=1
        rm -rf "$T/data/albw-port/states-usa"
    fi
    local -a how=(-qF)
    [[ $want == BIN=* || $want == QT* ]] && how=(-qxF)   # the whole line the stub printed
    if [[ $rc != "$want_rc" ]] || ! grep "${how[@]}" -- "$want" <<<"$out"; then
        echo "run.sh $name: exit $rc (expected $want_rc), output:" >&2
        echo "$out" | sed 's/^/    /' >&2
        echo "  expected to contain: $want" >&2
        fail=1
    fi
}
case_ "default European"        0 "BIN=albw ROM=$T/eu.3ds STATES="               "$T/eu.3ds" -            --
case_ "--eu"                    0 "BIN=albw ROM=$T/eu.3ds STATES="               "$T/eu.3ds" "$T/us.3ds"  --  --eu
case_ "recorded American"       0 "BIN=albw ROM=$T/us.3ds STATES="               "$T/eu.3ds" "$T/us.3ds"  --
case_ "--usa"                   0 "BIN=albw ROM=$T/us.3ds STATES="               "$T/eu.3ds" "$T/us.3ds"  --  --usa
case_ "--usa .cxi"              0 "BIN=albw ROM=$T/us.cxi STATES="               - "$T/us.cxi"            --  --usa
# F2: a rebuilt image without a product code is played as the European one: never with states-usa
case_ "--usa no product code"   1 "is not the American ROM"                      - "$T/rebuilt.3ds"       --  --usa
case_ "recorded no product code" 1 "is not the American ROM"                     "$T/eu.3ds" "$T/rebuilt.3ds" --
case_ "--eu no product code"    0 "BIN=albw ROM=$T/rebuilt.3ds STATES="          "$T/rebuilt.3ds" "$T/us.3ds" --  --eu
case_ "default no product code" 0 "BIN=albw ROM=$T/rebuilt.3ds STATES="          "$T/rebuilt.3ds" -       --
# F4: a ROM name starting with '-' is read as a file, not an option
case_ "--usa -us.3ds"           0 "BIN=albw ROM=-us.3ds STATES="                 - -  ALBW_ROM=-us.3ds --  --usa
case_ "--usa -eu.3ds"           1 "is the European ROM"                          - -  ALBW_ROM=-eu.3ds --  --usa
# F5: --qt checks the switch first too
case_ "--eu --qt"               0 "QT ROM=$T/eu.3ds STATES="                     "$T/eu.3ds" "$T/us.3ds"  --  --eu --qt
case_ "--eu --qt American file" 1 "is the American ROM"                          "$T/us.3ds" -            --  --eu --qt
case_ "--usa --qt"              0 "QT ROM=$T/us.3ds STATES="                     "$T/eu.3ds" "$T/us.3ds"  --  --usa --qt
# N5: a caller's ALBW_ROM with --usa / --eu (no rom_path_usa recorded)
case_ "ALBW_ROM --usa"          0 "BIN=albw ROM=$T/us.3ds STATES="               "$T/eu.3ds" -  ALBW_ROM="$T/us.3ds" --  --usa
case_ "ALBW_ROM --eu"           0 "BIN=albw ROM=$T/eu.3ds STATES="               - "$T/us.3ds"  ALBW_ROM="$T/eu.3ds" --  --eu
# G3: a switch refuses the other region's file
case_ "--usa European file"     1 "is the European ROM"                          "$T/eu.3ds" "$T/eu.3ds"  --  --usa
case_ "--eu American file"      1 "is the American ROM"                          "$T/us.3ds" -            --  --eu
case_ "--eu American ALBW_ROM"  1 "is the American ROM"                          "$T/eu.3ds" -  ALBW_ROM="$T/us.cxi" --  --eu
case_ "ALBW_ROM European --usa" 1 "is the European ROM"                          - "$T/us.3ds"  ALBW_ROM="$T/eu.3ds" --  --usa
case_ "--usa nothing recorded"  1 "American ROM not found"                       "$T/eu.3ds" -            --  --usa
# G1: a caller's ALBW_STATE_DIR reaches the game unchanged, with --usa too
case_ "--usa ALBW_STATE_DIR"    0 "BIN=albw ROM=$T/us.3ds STATES=$T/mine"         "$T/eu.3ds" "$T/us.3ds"  ALBW_STATE_DIR="$T/mine" --  --usa
case_ "--eu ALBW_STATE_DIR"     0 "BIN=albw ROM=$T/eu.3ds STATES=$T/mine"         "$T/eu.3ds" "$T/us.3ds"  ALBW_STATE_DIR="$T/mine" --  --eu
# F2 (review of 4d01ecd2): a build/albw linked before the game picked states-usa itself, with --usa: relinked first
# (run.sh no longer sets ALBW_STATE_DIR, so the old game would put the American states in the European folder)
stub_game albw albw old || setup_failed "stub old build/albw"
case_ "--usa old build"         0 "BIN=relinked ROM=$T/us.3ds"                   "$T/eu.3ds" "$T/us.3ds"  --  --usa
stub_game albw albw old || setup_failed "stub old build/albw"
case_ "recorded American old build" 0 "BIN=relinked ROM=$T/us.3ds"               "$T/eu.3ds" "$T/us.3ds"  --
stub_game albw albw old || setup_failed "stub old build/albw"
case_ "--eu old build"          0 "BIN=albw ROM=$T/eu.3ds STATES="               "$T/eu.3ds" "$T/us.3ds"  --  --eu
stub_game albw albw || setup_failed "stub build/albw"
[[ $fail == 0 ]] || exit 1
echo "  run.sh ROM choice: $ncases cases ok"
