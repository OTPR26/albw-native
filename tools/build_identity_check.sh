#!/usr/bin/env bash
# Prove that the incremental-build caches change no output: the same build scenarios run with two
# versions of the build scripts (BASE: without the caches, NEW: with them), in the same directory one
# after the other (absolute paths end up in the binary: rpath, debug info), and every output compared
# byte for byte after every scenario. Prints a table of the wall times too.
#
#   tools/build_identity_check.sh [BASE_REF] [NEW_REF]        (default: origin/master and HEAD)
#
# The two refs must hold the same game sources (only build scripts may differ). Scenarios, in order,
# each on top of the previous one and applied identically to both trees:
#   clean      every build product removed (SDL3, the extracted ROM code and Windows downloads kept)
#   nochange   nothing changed
#   decomp     one decomp source changed (decomp/src: a function added to the first job's text)
#   native     one native source changed (a string in native/runtime/entry.c)
#   header     a widely included header changed (native/include/sead.h: 1200+ native includers)
#   jobs       decomp/jobs.json changed (the first job moved to the end: another link order)
#   compiler   build/compiler_id changed (build.sh then deletes every object and rebuilds)
# After each: ./build.sh, then windows/build_windows.sh (ALBW_IDENTITY_WINDOWS=0: Linux only).
# Compared: build/albw, .ssmap, .map, the generated stubs / boolret / thunks / x87 / data files, the
# decomp report, and the Windows package (build/win/albw*, build/windows-release/*; ALBW.exe with its PE
# link timestamps and checksum zeroed if those alone differ: MinGW stamps the link time into the COFF
# header and the export directory).
#
# Environment: ALBW_IDENTITY_DIR (the build directory both runs use, default ~/albw-id), ALBW_IDENTITY_TEMPLATE
# (a built tree to start from instead of a fresh clone, e.g. /root/albw-template), ALBW_IDENTITY_WINDEPS
# (a build/win-deps to copy instead of downloading), ALBW_IDENTITY_SCENARIOS (a subset, in order),
# ALBW_IDENTITY_OUT (results, default ~/albw-id-results), ALBW_JOBS, ALBW_ROM (else build.sh's saved path),
# ALBW_IDENTITY_COMPARE_ONLY=1 (compare the outputs an earlier run saved in ALBW_IDENTITY_OUT again),
# ALBW_IDENTITY_RESUME=1 (go on with the scenarios given, on the trees an earlier run left).
set -uo pipefail
SRC=$(cd "$(dirname "$0")/.." && pwd)
BASE=${1:-origin/master}
NEW=${2:-HEAD}
P=${ALBW_IDENTITY_DIR:-$HOME/albw-id}
OUTD=${ALBW_IDENTITY_OUT:-$HOME/albw-id-results}
SCENARIOS=${ALBW_IDENTITY_SCENARIOS:-clean nochange decomp native header jobs compiler}
WIN=${ALBW_IDENTITY_WINDOWS:-1}
export ALBW_JOBS=${ALBW_JOBS:-6}
COMPARE_ONLY=${ALBW_IDENTITY_COMPARE_ONLY:-0}
mkdir -p "$OUTD"
say() { printf '%s %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "$OUTD/summary.txt"; }
if [[ $COMPARE_ONLY != 1 ]]; then
    BASE_SHA=$(git -C "$SRC" rev-parse "$BASE") || exit 1
    NEW_SHA=$(git -C "$SRC" rev-parse "$NEW") || exit 1
    NOT_GAME=(':!tools' ':!build.sh' ':!windows/build_windows.sh' ':!AGENTS.md' ':!CLAUDE.md' ':!docs')
    if [[ -n $(git -C "$SRC" diff --name-only "$BASE_SHA" "$NEW_SHA" -- . "${NOT_GAME[@]}") ]]; then
        echo "BASE and NEW differ outside the build scripts:"; git -C "$SRC" diff --stat "$BASE_SHA" "$NEW_SHA" -- . "${NOT_GAME[@]}"
        exit 2
    fi
    if [[ ${ALBW_IDENTITY_RESUME:-0} == 1 ]]; then
        [[ -d $P.base && -d $P.new && ! -e $P ]] || { echo "resume: $P.base and $P.new must exist, $P must not"; exit 2; }
    else
        for d in "$P" "$P.base" "$P.new"; do [[ -e $d ]] && { echo "$d exists (remove it first)"; exit 2; }; done
        : > "$OUTD/times.tsv"
    fi
fi

# ---------------------------------------------------------------- the two trees, both built at $P
make_tree() {   # make_tree VARIANT SHA: $P.VARIANT at SHA (from the template's build, or a clone)
    local v=$1 sha=$2
    if [[ -n ${ALBW_IDENTITY_TEMPLATE:-} ]]; then
        cp -a "$ALBW_IDENTITY_TEMPLATE" "$P"
        # the build records its own absolute path (SDL's pkg-config files, object lists)
        grep -rIl --exclude-dir=.git "$ALBW_IDENTITY_TEMPLATE" "$P/build" 2>/dev/null | xargs -r sed -i "s#$ALBW_IDENTITY_TEMPLATE#$P#g"
    else
        git clone -q "$SRC" "$P"
    fi
    git -C "$P" fetch -q "$SRC" "$sha" && git -C "$P" checkout -q --detach "$sha" || exit 1
    if [[ -n ${ALBW_IDENTITY_WINDEPS:-} && ! -d $P/build/win-deps ]]; then
        mkdir -p "$P/build" && cp -a "$ALBW_IDENTITY_WINDEPS" "$P/build/win-deps"
    fi
    mv "$P" "$P.$v"
}
use() { mv "$P.$1" "$P"; }
park() { mv "$P" "$P.$1"; }

# ---------------------------------------------------------------- scenarios (run inside $P)
apply() {
    case $1 in
        clean)
            # everything the build makes, but SDL3 (build/deps), the ROM's code, the Windows downloads
            # (a fresh clone has no build/ yet)
            mkdir -p build
            find build -mindepth 1 -maxdepth 1 ! -name deps ! -name rom ! -name win-deps ! -name llvm_bin \
                ! -name compiler_id -exec rm -rf {} + ;;
        nochange) : ;;
        decomp)
            local f
            f=decomp/src/$(python3 -c "import json;print(json.load(open('decomp/jobs.json'))[0][0])")
            printf '\n/* tools/build_identity_check.sh */\nint albw_identity_check_decomp(int a) { return a * 1234 + 5; }\n' >> "$f" ;;
        native)
            sed -i 's/"The Legend of Zelda: A Link Between Worlds"/"The Legend of Zelda: A Link Between Worlds (identity check)"/' \
                native/runtime/entry.c
            grep -q "identity check" native/runtime/entry.c || { echo "native scenario: no edit"; exit 1; } ;;
        header)
            printf '\n/* tools/build_identity_check.sh */\n__attribute__((used)) static int albw_identity_check_header = 77;\n' \
                >> native/include/sead.h ;;
        jobs)
            python3 - <<'PY'
import json
j = json.load(open("decomp/jobs.json"))
j = j[1:] + j[:1]
open("decomp/jobs.json", "w").write(json.dumps(j))
PY
            ;;
        compiler) echo "tools/build_identity_check.sh: another compiler" > build/compiler_id ;;
        *) echo "unknown scenario $1"; exit 2 ;;
    esac
}

OUTS="albw albw.ssmap albw.map stubs.c boolret.s objs_bool.txt objs.txt thunks.s x87pop.s data/gamedata.s
      decomp/report.json native_syms.txt native_defs.txt native_overrides.txt addr_taken_pool.txt aliases.txt
      defined_syms.txt"
WOUTS="win/albw win/albw.ssmap win/albw.map stubs.c boolret.s objs_bool.txt thunks.s x87pop.s data/gamedata.s"
save() {        # save VARIANT SCENARIO KIND(linux|windows): this run's outputs only (an earlier run's copies
                # removed), an expected output the build did not make listed in MISSING (compared too)
    local d=$OUTD/$1/$2/$3 f
    rm -rf "$d"
    mkdir -p "$d"
    for f in $([[ $3 == linux ]] && echo "$OUTS" || echo "$WOUTS"); do
        if [[ -f build/$f ]]; then
            mkdir -p "$d/$(dirname "$f")"; cp "build/$f" "$d/$f"
        else
            echo "$f" >> "$d/MISSING"; say "  $1 $2 $3: build/$f missing"
        fi
    done
    if [[ $3 == windows && -d build/windows-release ]]; then rm -rf "$d/windows-release"; cp -a build/windows-release "$d/windows-release"; fi
}
run() {         # run VARIANT SCENARIO: build, time, save
    local v=$1 s=$2 t0 t1 rc load
    load=$(awk '{print $1}' /proc/loadavg)
    t0=$EPOCHREALTIME
    ./build.sh --no-deps > "$OUTD/$v.$s.build.log" 2>&1; rc=$?
    t1=$EPOCHREALTIME
    printf '%s\t%s\tlinux\t%s\t%.1f\t%s\n' "$s" "$v" "$rc" "$(echo "$t1 - $t0" | bc)" "$load" >> "$OUTD/times.tsv"
    [[ $rc == 0 ]] || { say "$v $s: build.sh FAILED (rc $rc, $OUTD/$v.$s.build.log)"; return 1; }
    save "$v" "$s" linux
    if [[ $WIN == 1 ]]; then
        load=$(awk '{print $1}' /proc/loadavg)
        t0=$EPOCHREALTIME
        bash windows/build_windows.sh > "$OUTD/$v.$s.windows.log" 2>&1; rc=$?
        t1=$EPOCHREALTIME
        printf '%s\t%s\twindows\t%s\t%.1f\t%s\n' "$s" "$v" "$rc" "$(echo "$t1 - $t0" | bc)" "$load" >> "$OUTD/times.tsv"
        [[ $rc == 0 ]] || { say "$v $s: build_windows.sh FAILED (rc $rc)"; return 1; }
        save "$v" "$s" windows
    fi
}
pe_norm() {     # pe_norm FILE OUT: OUT = the PE FILE with its build timestamps and checksum zeroed
    python3 - "$1" "$2" <<'PY'
import struct, sys
d = bytearray(open(sys.argv[1], "rb").read())
pe = struct.unpack_from("<I", d, 0x3C)[0]
nsec, optsz = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
opt = pe + 24
d[pe + 8:pe + 12] = bytes(4)                 # COFF TimeDateStamp
d[opt + 64:opt + 68] = bytes(4)              # CheckSum
dirs = opt + (96 if struct.unpack_from("<H", d, opt)[0] == 0x10B else 112)
secs = [struct.unpack_from("<IIII", d, opt + optsz + 40 * i + 8) for i in range(nsec)]
def off(rva):
    for vsz, va, rsz, raw in secs:
        if va <= rva < va + max(vsz, rsz):
            return raw + rva - va
    return None
for k, stride in ((0, 0), (2, 0), (6, 28)):  # export / resource directory, debug directory entries
    rva, size = struct.unpack_from("<II", d, dirs + 8 * k)
    o = off(rva) if rva else None
    if o is None:
        continue
    for e in range(0, size if stride else 1, stride or 1):
        d[o + e + 4:o + e + 8] = bytes(4)    # TimeDateStamp of the directory (entry)
open(sys.argv[2], "wb").write(d)
PY
}
compare() {     # compare SCENARIO: every saved file of base against new
    local s=$1 a=$OUTD/base/$1 b=$OUTD/new/$1 n=0 bad=0 f rel note=""
    while IFS= read -r -d '' f; do
        rel=${f#$a/}
        n=$((n + 1))
        if [[ ! -f $b/$rel ]]; then say "  $s: $rel only in base"; bad=$((bad + 1)); continue; fi
        if ! cmp -s "$f" "$b/$rel"; then
            if [[ $rel == */ALBW.exe ]]; then
                pe_norm "$f" "$OUTD/.pe-a" && pe_norm "$b/$rel" "$OUTD/.pe-b"
                if cmp -s "$OUTD/.pe-a" "$OUTD/.pe-b"; then
                    note=" (ALBW.exe, built from windows/loader.c on each run: equal but for its link timestamps and checksum)"
                    continue
                fi
            fi
            say "  $s: DIFFERS $rel"; bad=$((bad + 1))
        fi
    done < <(find "$a" -type f -print0 | sort -z)
    if [[ -d $b ]]; then
        while IFS= read -r -d '' f; do
            [[ -f $a/${f#$b/} ]] || { say "  $s: ${f#$b/} only in new"; bad=$((bad + 1)); }
        done < <(find "$b" -type f -print0 | sort -z)
    fi
    if (( bad == 0 && n > 0 )); then say "$s: IDENTICAL ($n files)$note"; else say "$s: $bad DIFFERENCES ($n files)"; fi
    return $(( bad != 0 || n == 0 ))   # no files compared: nothing proven
}

if [[ $COMPARE_ONLY == 1 ]]; then   # the outputs of an earlier run, compared again
    FAIL=0
    for s in $SCENARIOS; do compare $s || FAIL=1; done
    exit $FAIL
fi
say "build identity check: base $BASE_SHA, new $NEW_SHA, at $P, scenarios: $SCENARIOS"
if [[ ${ALBW_IDENTITY_RESUME:-0} != 1 ]]; then
    make_tree base "$BASE_SHA"
    make_tree new "$NEW_SHA"
fi
FAIL=0
for s in $SCENARIOS; do
    for v in base new; do
        use $v
        BUILD_OK=1
        ( cd "$P" && apply $s && run $v $s ) || BUILD_OK=0
        park $v
        (( BUILD_OK )) || { FAIL=1; break 2; }   # a failed build ends the run (later scenarios build on it)
    done
    compare $s || FAIL=1                       # a difference is reported, the next scenario still runs
done
say "times (s): scenario, variant, target, exit, wall, load average at start"
column -t "$OUTD/times.tsv" | tee -a "$OUTD/summary.txt"
say "trees kept: $P.base $P.new (remove when done)"
exit $FAIL
