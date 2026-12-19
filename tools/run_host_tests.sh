#!/usr/bin/env bash
# Unified host-runnable test & compile-hygiene runner (no ROM or decomp build required).
#
#   bash tools/run_host_tests.sh
#   ALBW_HOST_TESTS_NO_32BIT=1 bash tools/run_host_tests.sh   # 64-bit only (hosts without multilib)
set -uo pipefail
cd "$(dirname "$0")/.."

# The LLVM toolchain: ALBW_LLVM=<N> (CI sets it from tools/llvm_version), else the one build.sh recorded
# (build/llvm_bin: the compiler that built the game), else tools/llvm_version's pin when it is installed.
# CI tests with the pinned major: a warning only a newer clang raises (-Werror) or a float result that
# differs between majors must fail the same way everywhere, so the runner names its clang and warns off-pin.
LLVM_PIN=$(tr -dc 0-9 < tools/llvm_version 2>/dev/null)
if [[ -n ${ALBW_LLVM:-} ]]; then
    [[ -x /usr/lib/llvm-$ALBW_LLVM/bin/clang ]] || { echo "ALBW_LLVM=$ALBW_LLVM: no /usr/lib/llvm-$ALBW_LLVM/bin/clang" >&2; exit 1; }
    export PATH="/usr/lib/llvm-$ALBW_LLVM/bin:$PATH"
elif [[ -f build/llvm_bin && -x $(cat build/llvm_bin)/clang ]]; then
    export PATH="$(cat build/llvm_bin):$PATH"
elif [[ -n $LLVM_PIN && -x /usr/lib/llvm-$LLVM_PIN/bin/clang ]]; then
    export PATH="/usr/lib/llvm-$LLVM_PIN/bin:$PATH"
fi
CLANG_MAJOR=$(clang --version 2>/dev/null | sed -nE 's/.*clang version ([0-9]+).*/\1/p' | head -1)
echo "host tests: clang ${CLANG_MAJOR:-?} ($(command -v clang || echo 'not found'))"
if [[ -n $LLVM_PIN && ${CLANG_MAJOR:-} != "$LLVM_PIN" ]]; then
    echo "host tests: WARNING: CI tests with clang $LLVM_PIN (tools/llvm_version); results may differ" >&2
fi
export PYTHONDONTWRITEBYTECODE=1

TMP=$(mktemp -d "${TMPDIR:-/tmp}/albw_host_tests.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

NO_32BIT=${ALBW_HOST_TESTS_NO_32BIT:-0}
if [[ "$NO_32BIT" == 1 ]]; then
    ARCHES=(64)
else
    ARCHES=(32 64)
fi

PASS=0
FAIL=0

run_suite() {
    local name=$1
    shift
    echo "=== $name ==="
    if "$@"; then
        echo "[PASS] $name"
        PASS=$((PASS + 1))
    else
        echo "[FAIL] $name" >&2
        FAIL=$((FAIL + 1))
    fi
}

# --- 1. Raw ARM pointer tripwire (T1-1) + positive/negative unit tests ---
suite_arm_ptrs() {
    python3 tools/check_arm_ptrs.py || return 1
    cat > "$TMP/synth_arm_ptr_pos.c" <<'EOF'
/* synthetic positive test (non-init file) */
#include <stdint.h>
#if 0
#error don't let an apostrophe in a directive mask code below
#endif
extern uint32_t data_00737FF8, data_00738000;
void synth_pos(void) {
    data_00737FF8 = 0x0036EA90u /* 5.043261962717302e-39 f */;
    data_00738000 =
        0x0036E53Cu;
}
EOF
    local out
    out=$(python3 tools/check_arm_ptrs.py "$TMP/synth_arm_ptr_pos.c" 2>&1)
    if [[ $? -eq 0 ]]; then
        echo "check_arm_ptrs failed to detect synthetic raw ARM pointers" >&2
        return 1
    fi
    if ! grep -q "0x0036EA90" <<<"$out" || ! grep -q "0x0036E53C" <<<"$out"; then
        echo "check_arm_ptrs missed expected synthetic hits:" >&2
        echo "$out" >&2
        return 1
    fi
    cat > "$TMP/synth_arm_ptr_neg.c" <<'EOF'
/* synthetic negative test: comparisons & compound ops must NOT trigger */
#include <stdint.h>
extern uint32_t data_00737FF8;
int synth_neg(uint8_t *p, uint32_t x) {
    if (*(uint32_t *)(p + 4) != 0x00400000u) return 1;
    if (*(uint32_t *)(p + 8) >= 0x00100000u) return 2;
    if (data_00737FF8 == 0x0036EA90u) return 3;
    if (x <= 0x00200000u) x |= 0x00100000u;
    return (int)x;
}
EOF
    python3 tools/check_arm_ptrs.py -q "$TMP/synth_arm_ptr_neg.c" || {
        echo "check_arm_ptrs falsely flagged comparisons/compound ops" >&2
        return 1
    }
    return 0
}

# --- 2. Script syntax, gen_ssmap cap test (T6-1), AndroidManifest template + rewrite check (T6-5) ---
suite_scripts_and_metadata() {
    local sh
    for sh in tools/link.sh tools/run_host_tests.sh packaging/android/build_apk.sh packaging/appimage/AppRun \
              packaging/appimage/albw-update.sh tools/tests/appimage_update_test.sh; do
        bash -n "$sh" || return 1
    done
    # gen_ssmap.py on an lld (ARM64) map: padded rows and absolute object paths keep the save ranges
    python3 tools/arm64/map_test.py || return 1
    # platform.c (and the files it #includes) builds without the renderer (native/assets/build.sh's viewer): every
    # render/interp.c entry point it calls needs a weak default body there (AGENTS.md section 1), not a bare declaration
    local fn missing=0
    for fn in $(grep -ohE '\binterp_[a-z_]+\(' native/platform/platform.c native/platform/menu.c native/platform/qol_plat.c \
                | sort -u | tr -d '('); do
        grep -qE "^__attribute__\(\(weak\)\) [a-zA-Z_ ]+\*? ?${fn}\([^;]*\{" native/platform/platform.c \
            || { echo "platform.c calls ${fn} without a weak default body" >&2; missing=1; }
    done
    [[ $missing == 0 ]] || return 1
    # Executable bit: tools/release.sh runs some scripts directly (not through bash), so they must stay
    # mode 100755 in git; an edit made from Windows can silently drop the bit. Reads the git index;
    # skipped when there is none (an unpacked tarball).
    if [ -n "$(git ls-files tools/release.sh 2>/dev/null)" ]; then
        local x mode n=0
        for x in tools/release.sh $(sed -nE 's#^[[:space:]]*(tools/[A-Za-z0-9_]+\.sh).*#\1#p' tools/release.sh | sort -u); do
            mode=$(git ls-files -s -- "$x" | cut -d' ' -f1)
            [ "$mode" = 100755 ] || { echo "exec bit: $x is mode ${mode:-untracked} in git but tools/release.sh runs it directly (git update-index --chmod=+x $x)" >&2; return 1; }
            n=$((n + 1))
        done
        [ "$n" -ge 3 ] || { echo "exec bit: found only $n direct exec(s) in tools/release.sh (parse broke?)" >&2; return 1; }
    fi
    # LF tripwire (F11): no tracked text file may contain a CR byte (.gitattributes: eol=lf). Reads the
    # git index; a tree git cannot read or lists nothing for (an unpacked tarball, a Windows-made
    # worktree opened from WSL) falls back to walking the tree on disk (root build/ gen/ screenshots/,
    # .git and __pycache__ excluded, symlinks skipped). Checking zero files is a failure, not a pass.
    python3 - "$TMP" <<'PY' || return 1
import os, subprocess, sys

TEXT_EXT = {".c", ".h", ".cpp", ".hpp", ".sh", ".py", ".yml", ".yaml", ".txt", ".md", ".html",
            ".json", ".xml", ".cfg", ".desktop", ".s", ".patch", ".java", ".svg"}
TEXT_NAMES = {"VERSION", "AppRun", ".gitattributes", ".gitignore", "LICENSE", "LICENSE.MIT"}
SHOW = 50

def is_text(path):
    base = os.path.basename(path)
    return (base in TEXT_NAMES or base.startswith("COPYING-")
            or os.path.splitext(base)[1].lower() in TEXT_EXT)

def has_cr(path):
    with open(path, "rb") as f:
        return b"\r" in f.read()

# self-test: the detector must flag a CRLF file and pass an LF one, and the probe itself and the
# metadata files must be classed as text
probe = os.path.join(sys.argv[1], "lf_probe.sh")
for name in (probe, ".gitattributes", ".gitignore", "LICENSE", "COPYING-wayland", "x/Foo.S",
             "a.patch", "A.java", "icon.SVG"):
    if not is_text(name):
        sys.exit(f"LF tripwire self-test: {name} not classed as text")
for name in ("a.png", "game.state", "rom.cia", "AppRun.png"):
    if is_text(name):
        sys.exit(f"LF tripwire self-test: {name} wrongly classed as text")
with open(probe, "wb") as f:
    f.write(b"echo ok\r\n")
if not has_cr(probe):
    sys.exit("LF tripwire self-test: CRLF probe not detected")
with open(probe, "wb") as f:
    f.write(b"echo ok\n")
if has_cr(probe):
    sys.exit("LF tripwire self-test: LF probe falsely flagged")

files, why = None, None
try:
    r = subprocess.run(["git", "ls-files", "-z"], capture_output=True)
    if r.returncode == 0:
        files = [p for p in r.stdout.decode("utf-8", "surrogateescape").split("\0") if p]
        source = "tracked"
        if not files:
            files, why = None, "it listed no files"
    else:
        why = r.stderr.decode(errors="replace").strip().splitlines()
        why = why[0] if why else f"exit {r.returncode}"
except OSError as e:
    why = str(e)

walk_errors = []
if files is None:
    print(f"LF tripwire: git ls-files unusable ({why}); walking the tree instead")
    files = []
    for root, dirs, names in os.walk(".", onerror=walk_errors.append):
        dirs[:] = sorted(d for d in dirs
                         if d not in (".git", "__pycache__")
                         and not (root == "." and d in ("build", "gen", "screenshots"))
                         and not os.path.islink(os.path.join(root, d)))
        files += [os.path.relpath(os.path.join(root, n)) for n in sorted(names)]
    source = "on-disk"

checked, bad, unreadable = 0, [], [f"{e.filename}: {e.strerror}" for e in walk_errors]
for p in files:
    # symlinks and tracked files deleted in the worktree are skipped
    if not is_text(p) or os.path.islink(p) or not os.path.isfile(p):
        continue
    try:
        cr = has_cr(p)
    except OSError as e:
        unreadable.append(f"{p}: {e.strerror or e}")
        continue
    checked += 1
    if cr:
        bad.append(p)

def report(paths, head):
    sys.stderr.write(head)
    for p in paths[:SHOW]:
        sys.stderr.write(f"  {p}\n")
    if len(paths) > SHOW:
        sys.stderr.write(f"  ... and {len(paths) - SHOW} more\n")

if unreadable:
    report(unreadable, f"LF tripwire: {len(unreadable)} {source} path(s) could not be read:\n")
if bad:
    report(bad, f"LF tripwire: {len(bad)} {source} text file(s) contain CR bytes "
                f"(convert to LF; .gitattributes sets eol=lf):\n")
if unreadable or bad:
    sys.exit(1)
if checked == 0:
    sys.exit(f"LF tripwire: 0 {source} text files checked (wrong directory or empty checkout?)")
print(f"LF tripwire ok ({checked} {source} text files, 0 with CR)")
PY
    python3 - "$TMP" tools/check_arm_ptrs.py tools/gen_ssmap.py tools/fallthrough_bin.py tools/prof_report.py \
        tools/build_decomp.py tools/pmf_call_fix.py tools/export_snapshot.py tools/tests/snapshot_hygiene.py \
        tools/tests/stack_arg_hazard.py tools/tests/pmf_snapshot_test.py tools/tests/ghidra_alt_test.py \
        tools/tests/test_ctor_sweep.py tools/indirect_args_scan.py tools/tests/test_indirect_args_scan.py <<'PY' || return 1
import os, py_compile, sys
tmp = sys.argv[1]
for i, src in enumerate(sys.argv[2:]):
    py_compile.compile(src, cfile=os.path.join(tmp, f"chk_{i}.pyc"), doraise=True)
PY
    # pick_primary: which symbol of an object becomes func_<ADDR>. The free function named after
    # the address must beat a shorter class method on an address-named struct (the missing
    # Boulder Maiamai: Owner_00513400::count() bound func_00513400 instead of f_00513400).
    python3 - <<'PY' || return 1
import sys
sys.path.insert(0, "tools")
sys.dont_write_bytecode = True
from build_decomp import pick_primary
import build_decomp

def pp(addr, defs, kind="T"):
    return pick_primary(addr, defs, {d: kind for d in defs})

cases = [
    (pp("00513400", ["_ZNK14Owner_005134005countEv", "_Z10f_00513400P14Owner_00513400"]),
     "_Z10f_00513400P14Owner_00513400"),
    (pp("00513400", ["_ZNK14Owner_005134005countEv", "_Z10f_00513400f"]), "_Z10f_00513400f"),
    (pp("00288224", ["_Z13func_00288224Pcjt", "_Z13impl_00288224Pc15impl_00288224B1t"]), "_Z13func_00288224Pcjt"),
    (pp("00288224", ["_Z13impl_00288224v", "_Z13func_00288224Pcjt"]), "_Z13func_00288224Pcjt"),
    (pp("00270B6C", ["_ZN18Container_00270B6C6createEv"]), "_ZN18Container_00270B6C6createEv"),
    (pp("00513400", ["_ZNK14Owner_005134005countEv", "_Z10f_00513400f", "func_00513400"]), "func_00513400"),
]
bad = [(got, want) for got, want in cases if got != want]
ctor = pp("00377354", ["_ZN13func_00377354C1Ej", "_ZN13func_00377354C2Ej"], "W")
if ctor not in ("_ZN13func_00377354C1Ej", "_ZN13func_00377354C2Ej"):
    bad.append((ctor, "a func_00377354 constructor"))
orig_call_roots = build_decomp.call_roots
try:
    build_decomp.call_roots = lambda obj, syms: ["_Z10f_00513400P14Owner_00513400"]
    over = pick_primary("00513400",
                        ["_Z10f_00513400i", "_Z10f_00513400P14Owner_00513400"],
                        {"_Z10f_00513400i": "T", "_Z10f_00513400P14Owner_00513400": "T"},
                        obj="dummy.o")
    if over != "_Z10f_00513400P14Owner_00513400":
        bad.append((over, "_Z10f_00513400P14Owner_00513400"))
finally:
    build_decomp.call_roots = orig_call_roots
if bad:
    sys.exit("pick_primary: %r" % bad)
print("pick_primary ok (%d cases)" % (len(cases) + 2))
PY
    python3 - "$TMP" <<'PY' || return 1
import os, re, subprocess, sys, xml.etree.ElementTree as ET

tmp = sys.argv[1]

# Verify gen_ssmap.py MAX_STATIC_RANGES == 248 (matching ss_convert.h SS_MAX_STATIC_RANGES = 256 - 8)
hdr = open("native/runtime/ss_convert.h", encoding="utf-8").read()
if not re.search(r"#define\s+SS_MAX_RANGES\s+256\b", hdr) or \
   not re.search(r"#define\s+SS_MAX_STATIC_RANGES\s+\(SS_MAX_RANGES\s*-\s*8\)", hdr):
    sys.stderr.write("ss_convert.h missing expected SS_MAX_RANGES / SS_MAX_STATIC_RANGES definitions\n")
    sys.exit(1)

def make_map(path, nranges):
    lines = [
        ".albw_rw 0x30100000 0x100",
        "                0x30100000                albw_data",
        ".data 0x09000000 0x100000",
    ]
    for i in range(nranges):
        # Leave gaps so ranges do not merge.
        addr = 0x09000000 + i * 0x100
        lines.append(f" .data 0x{addr:08x} 0x10 build/nobj/native/sdk/mod{i}.o")
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")

map_ok = os.path.join(tmp, "ok.map")
make_map(map_ok, 248)
r_ok = subprocess.run(["python3", "tools/gen_ssmap.py", map_ok, "dummy"], capture_output=True, text=True)
if r_ok.returncode != 0:
    sys.stderr.write(f"gen_ssmap unexpectedly failed at 248 static ranges: {r_ok.stderr}\n")
    sys.exit(1)

map_bad = os.path.join(tmp, "bad.map")
make_map(map_bad, 249)
r_bad = subprocess.run(["python3", "tools/gen_ssmap.py", map_bad, "dummy"], capture_output=True, text=True)
if r_bad.returncode == 0:
    sys.stderr.write("gen_ssmap unexpectedly succeeded at 249 static ranges (should fail > 248)\n")
    sys.exit(1)

# The Arabic text hooks (native/arabic/hooks.cpp) are a host-side cache in thread_local variables. With
# -femulated-tls (Windows, Android) those become __emutls_v index slots in .data, filled lazily from a
# per-process counter: restoring them in a fresh process makes two variables share one index (heap
# overflow). They stay out of save states, as on Linux where they live in .tbss. So does the allocator's own
# counter (runtime/emutls.o): restored, it would hand a variable first used after the load an index the
# loading process already gave to another one. The keys and contact held on the single-screen popup
# (sdk/menu_gesture.o) are the player's hands, not game state: a load keeps them (#173 review round 2, N3).
map_tls = os.path.join(tmp, "tls.map")
with open(map_tls, "w") as f:
    f.write("\n".join([
        ".albw_rw 0x30100000 0x100",
        "                0x30100000                albw_data",
        ".data 0x09000000 0x1000",
        " .data 0x09000000 0x10 build/nobj/native/sdk/menu_control.o",
        " .data 0x09000100 0x50 build/nobj/native/arabic.o",
        " .data 0x09000200 0x50 build/nobj-win/native/arabic.o",
        " .bss 0x09000300 0x10 build/nobj-android/native/arabic_archive.o",
        " .bss 0x09000400 0x24 build/nobj-win/native/runtime/emutls.o",
        " .bss 0x09000500 0x8 build/nobj/native/sdk/menu_gesture.o",
    ]) + "\n")
r_tls = subprocess.run(["python3", "tools/gen_ssmap.py", map_tls, "dummy"], capture_output=True, text=True)
if r_tls.returncode != 0 or "menu_control.o" not in r_tls.stdout or "arabic" in r_tls.stdout or "emutls" in r_tls.stdout \
        or "menu_gesture" in r_tls.stdout:
    sys.stderr.write(f"gen_ssmap must save sdk objects but not native/arabic objects, runtime/emutls.o or sdk/menu_gesture.o:\n{r_tls.stdout}{r_tls.stderr}\n")
    sys.exit(1)

# Verify checked-in AndroidManifest.xml template is valid XML with placeholders
ns = "{http://schemas.android.com/apk/res/android}"
tree = ET.parse("packaging/android/AndroidManifest.xml")
root = tree.getroot()
vc = root.attrib.get(ns + "versionCode", "")
vn = root.attrib.get(ns + "versionName", "")
if vc != "1" or vn != "@VERSION@":
    sys.stderr.write(f"AndroidManifest.xml template expected versionCode='1', versionName='@VERSION@', got {vc!r}, {vn!r}\n")
    sys.exit(1)

# Verify build_apk.sh version derivation and manifest rewrite logic on temporary copies
repo_ver = open("VERSION", encoding="utf-8").read().strip()
repo_parts = (repo_ver.split("-")[0].split("+")[0].split(".") + ["0", "0", "0"])[:3]
repo_code = int(repo_parts[0]) * 10000 + int(repo_parts[1]) * 100 + int(repo_parts[2])
cases = [
    (repo_ver, repo_code),
    ("0.2.08", 208),
    ("1.2.3-rc1&a/b", 10203),
    ("0.0.0", 1),
]
build_apk = open("packaging/android/build_apk.sh", encoding="utf-8").read()
m_block = re.search(r"(# versionCode from VERSION[\s\S]*?^PY\s*$)", build_apk, re.M)
if not m_block:
    sys.stderr.write("build_apk.sh missing expected versionCode/manifest rewrite block\n")
    sys.exit(1)
snippet = m_block.group(1)
for ver, expect_code in cases:
    out_dir = os.path.join(tmp, f"apk_{expect_code}")
    os.makedirs(out_dir, exist_ok=True)
    script = f"set -euo pipefail\nVERSION={ver!r}\nOUT={out_dir!r}\n" + snippet + "\n"
    r = subprocess.run(["bash", "-c", script], capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(f"build_apk.sh rewrite failed for VERSION={ver!r}: {r.stderr}\n")
        sys.exit(1)
    rt = ET.parse(os.path.join(out_dir, "AndroidManifest.xml")).getroot()
    got_vc = rt.attrib.get(ns + "versionCode", "")
    got_vn = rt.attrib.get(ns + "versionName", "")
    if got_vc != str(expect_code) or got_vn != ver:
        sys.stderr.write(f"rewritten manifest mismatch for {ver!r}: got ({got_vc!r}, {got_vn!r}), expected ({expect_code}, {ver!r})\n")
        sys.exit(1)

print(f"gen_ssmap cap ok (248 pass, 249 fail); AndroidManifest template & rewrite ok (VERSION={repo_ver} -> {repo_code})")
PY
    # Verify fallthrough_bin.py works with llvm-objdump/objdump on a clean compiled object
    printf 'int ft_ok(int x) { return x + 1; }\n' > "$TMP/ft_ok.c"
    clang -m"${ARCHES[0]}" -O2 -c "$TMP/ft_ok.c" -o "$TMP/ft_ok.o" || return 1
    python3 tools/fallthrough_bin.py "$TMP/ft_ok.o" || return 1

    # Verify gen_stubs.py ignores weak undefined references (w) and collects only strong ones (U)
    cat > "$TMP/stub_weak_test.c" <<'EOF'
__attribute__((weak)) int albw_opt_weak_fn(void);
int func_deadbeef(void);
int stub_weak_probe(void) {
    return (albw_opt_weak_fn ? albw_opt_weak_fn() : 0) + func_deadbeef();
}
EOF
    clang -m"${ARCHES[0]}" -O1 -c "$TMP/stub_weak_test.c" -o "$TMP/stub_weak_test.o" || return 1
    python3 - "$TMP/stub_weak_test.o" <<'PY' || return 1
import sys
sys.path.insert(0, "tools")
import gen_stubs
u = gen_stubs.strong_undefs(sys.argv[1])
assert "func_deadbeef" in u, f"expected strong undef func_deadbeef, got {u}"
assert "albw_opt_weak_fn" not in u, f"weak undef must not be stubbed, got {u}"
print("gen_stubs strong_undefs ok (ignores weak undefs)")
PY
}

resolve_sdl_cflags() {
    local m=$1
    local pc=""
    [[ "$m" == 32 && -d /usr/lib32/pkgconfig ]] && pc=/usr/lib32/pkgconfig
    if command -v pkg-config >/dev/null 2>&1 && PKG_CONFIG_LIBDIR="$pc" pkg-config --exists sdl3 2>/dev/null; then
        SDL_CFLAGS=($(PKG_CONFIG_LIBDIR="$pc" pkg-config --cflags sdl3))
        return 0
    elif command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3 2>/dev/null; then
        SDL_CFLAGS=($(pkg-config --cflags sdl3))
        return 0
    elif [[ -f build/deps/sdl3-i686/include/SDL3/SDL.h ]]; then
        SDL_CFLAGS=(-Ibuild/deps/sdl3-i686/include)
        return 0
    elif [[ -f build/deps/SDL/include/SDL3/SDL.h ]]; then
        SDL_CFLAGS=(-Ibuild/deps/SDL/include)
        return 0
    fi
    if [[ ! -f "$TMP/sdl_stub/SDL3/SDL.h" ]]; then
        mkdir -p "$TMP/sdl_stub/SDL3"
        cat > "$TMP/sdl_stub/SDL3/SDL.h" <<'EOF'
#ifndef ALBW_CI_SDL_STUB_H
#define ALBW_CI_SDL_STUB_H
#include <stdbool.h>
#include <stdint.h>
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef uint32_t SDL_PropertiesID;
typedef uint32_t SDL_InitFlags;
typedef struct SDL_Gamepad SDL_Gamepad;
typedef void (*SDL_FunctionPointer)(void);
#define SDL_MESSAGEBOX_ERROR 0x10u
extern bool SDL_ShowSimpleMessageBox(unsigned, const char *, const char *, void *);
#define SDL_INIT_GAMEPAD 0x00002000u
#define SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN "SDL.gamepad.cap.rumble"
typedef enum {
    SDL_JOYSTICK_CONNECTION_INVALID = -1,
    SDL_JOYSTICK_CONNECTION_UNKNOWN,
    SDL_JOYSTICK_CONNECTION_WIRED,
    SDL_JOYSTICK_CONNECTION_WIRELESS
} SDL_JoystickConnectionState;
typedef enum {
    SDL_GAMEPAD_TYPE_UNKNOWN = 0,
    SDL_GAMEPAD_TYPE_STANDARD,
    SDL_GAMEPAD_TYPE_XBOX360,
    SDL_GAMEPAD_TYPE_XBOXONE,
    SDL_GAMEPAD_TYPE_PS3,
    SDL_GAMEPAD_TYPE_PS4,
    SDL_GAMEPAD_TYPE_PS5,
    SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO,
    SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT,
    SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT,
    SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR
} SDL_GamepadType;
void *SDL_GL_GetCurrentContext(void);
uint64_t SDL_GetTicksNS(void);
SDL_FunctionPointer SDL_GL_GetProcAddress(const char *proc);
bool SDL_RumbleGamepad(SDL_Gamepad *gamepad, Uint16 low_frequency_rumble, Uint16 high_frequency_rumble, Uint32 duration_ms);
SDL_PropertiesID SDL_GetGamepadProperties(SDL_Gamepad *gamepad);
bool SDL_GetBooleanProperty(SDL_PropertiesID props, const char *name, bool default_value);
SDL_JoystickConnectionState SDL_GetGamepadConnectionState(SDL_Gamepad *gamepad);
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *gamepad);
SDL_InitFlags SDL_WasInit(SDL_InitFlags flags);
#endif
EOF
    fi
    SDL_CFLAGS=(-I"$TMP/sdl_stub")
}

# interp_math.c is compiled into the game by tools/link.sh: every library function its object imports must
# exist in windows/loader.c's import table (build_windows.sh "imports, all provided"), under the glibc 2.34
# ceiling (make_release_appimage.sh; hypotf is GLIBC_2.35 on i386) and among tools/hf_thunks.py's Android
# thunks. acosf, atan2f, hypotf and roundf fail at least one of those: keep to this list.
interp_math_imports() {
    local m=$1; shift
    local allowed="sqrtf sinf cosf floorf memcpy memset memmove bcmp" f bad
    for f in $allowed; do
        grep -q "I(\"$f\"" windows/loader.c || { echo "interp_math imports: $f is not in windows/loader.c's import table"; return 1; }
    done
    for f in sqrtf sinf cosf floorf; do
        grep -qE "\b$f\b" tools/hf_thunks.py || { echo "interp_math imports: $f has no tools/hf_thunks.py thunk"; return 1; }
    done
    local -a tgt=(-m"$m" "$@")
    if [[ $(uname -s) == Darwin ]]; then
        # i386 object like the game's (an SSE2-only CPU, so floorf / roundf stay calls as on Linux -m32);
        # Darwin's clang keeps memcmp() == 0 as memcmp (Linux, the real gate, emits bcmp)
        tgt=(-arch i386 -march=pentium4 -msse2 -mfpmath=sse -ffp-contract=off) m=32
        allowed+=" memcmp"
    fi
    clang "${tgt[@]}" -std=gnu11 -O2 -Wall -Wextra -Werror -fno-strict-aliasing -fno-stack-protector \
        -c native/render/interp_math.c -o "$TMP/interp_math_imports$m.o" || return 1
    # fail closed: an nm that fails or is missing must not read as "no imports"
    local raw imports
    raw=$(nm -u "$TMP/interp_math_imports$m.o") || { echo "interp_math imports: nm -u failed"; return 1; }
    imports=$(awk '{print $NF}' <<<"$raw")
    # Mach-O prefixes C symbols with an underscore; ELF does not (an ELF "_sinf" is not sinf)
    [[ $(uname -s) == Darwin ]] && imports=$(sed 's/^_//' <<<"$imports")
    # linker-provided, not library imports: the PIC base (_GLOBAL_OFFSET_TABLE_) and i386 pc thunks
    imports=$(grep -vE '^_*(GLOBAL_OFFSET_TABLE_|x86\.get_pc_thunk\..*)$' <<<"$imports")
    bad=$(grep -vxF -f <(tr ' ' '\n' <<<"$allowed") <<<"$imports")
    [[ -z $bad ]] || { echo "interp_math.c ($m-bit) imports functions outside [$allowed]:"; echo "$bad" | sed 's/^/    /'; return 1; }
    # positive control: interp_skel_eval's variable-size copy is a memcpy call on every target
    grep -qx memcpy <<<"$imports" || { echo "interp_math imports: memcpy missing from the nm -u list (unreadable output?)"; return 1; }
    echo "  interp_math.c ($m-bit) imports: $(tr '\n' ' ' <<<"$imports")"
}

# --- 3. Standalone render tests (spec_key, prog_cache, fogcmd, interp, render_shadow, interp_sandbox, texpack_async) ---
suite_render_standalone() {
    # every glGetError of the renderer / platform layer goes through gl.h's gl_err_take / gl_err_drain (the
    # frame-interpolation capture window attributes errors whoever drains them): no other call may exist
    if grep -rnE '(^|[^_A-Za-z])glGetError[[:space:]]*\(' native/render native/platform --include='*.c' --include='*.h' \
        | grep -vE '^native/platform/gl\.h:|/test/'; then
        echo "raw glGetError() outside native/platform/gl.h (use gl_err_take / gl_err_drain)"; return 1
    fi
    local m
    local -a SDL_CFLAGS=()
    for m in "${ARCHES[@]}"; do
        if [[ "$m" == 64 ]]; then
            clang -m64 -std=gnu11 -O1 -Wall -Wextra -Werror native/render/test/arm64_memory_test.c \
                -o "$TMP/arm64_memory_test" || return 1
            "$TMP/arm64_memory_test" || return 1
            clang -m64 -std=gnu11 -O1 -Wall -Wextra -Werror native/runtime/test/field_scroll_test.c \
                -lm -o "$TMP/field_scroll_test" || return 1
            "$TMP/field_scroll_test" || return 1
            clang -m64 -std=gnu11 -O1 -Wall -Wextra -Werror native/runtime/test/pmem_slot_test.c \
                -o "$TMP/pmem_slot_test" || return 1
            "$TMP/pmem_slot_test" || return 1
        fi
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing \
            native/render/spec_key.c native/render/test/spec_key_test.c -lm -o "$TMP/spec_key_test$m" || return 1
        "$TMP/spec_key_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing \
            native/render/prog_cache.c native/render/test/prog_cache_test.c -lm -o "$TMP/prog_cache_test$m" || return 1
        "$TMP/prog_cache_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing \
            native/render/fogcmd.c native/render/test/fogcmd_test.c -o "$TMP/fogcmd_test$m" || return 1
        "$TMP/fogcmd_test$m" || return 1
        # frame interpolation Phase 1 math core (SPEC-frame-interpolation section 6.2): the game's float model
        # (single precision, no FMA contraction; SSE on x86 so 32-bit does not round through x87)
        local -a fpm=(-ffp-contract=off)
        case $(clang -m"$m" -dumpmachine) in x86_64*|i?86*) fpm+=(-msse2 -mfpmath=sse) ;; esac
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing "${fpm[@]}" \
            native/render/interp_math.c native/render/test/interp_test.c -lm -o "$TMP/interp_test$m" || return 1
        "$TMP/interp_test$m" || return 1
        interp_math_imports "$m" "${fpm[@]}" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing \
            native/render/test/fraglight_lut_test.c -lm -o "$TMP/fraglight_lut_test$m" || return 1
        "$TMP/fraglight_lut_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing \
            native/render/texpack.c native/render/cityhash.c native/render/test/texpack_async_test.c \
            -lm -lpthread -o "$TMP/texpack_async_test$m" || return 1
        "$TMP/texpack_async_test$m" || return 1
        resolve_sdl_cflags "$m"
        # GitHub #137: clang 20 enables -Wtentative-definition-incomplete-type by default; force it on here
        # (newer clang has it off) for both the desktop and the Android / GLES flavour of render.c
        clang -m"$m" -std=gnu11 -fsyntax-only -Wall -Wextra -Werror -Wno-unused-parameter -fms-extensions \
            -Wtentative-definition-incomplete-type -Inative/include "${SDL_CFLAGS[@]}" native/render/render.c || return 1
        clang -m"$m" -std=gnu11 -fsyntax-only -Wall -Wextra -Werror -Wno-unused-parameter -fms-extensions \
            -Wtentative-definition-incomplete-type -DALBW_ANDROID -DALBW_GLES -Inative/include "${SDL_CFLAGS[@]}" \
            native/render/render.c || return 1
        # -ffp-contract=off here and in interp_sandbox_test: interp_math.c is built as tools/link.sh builds the game
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter -fno-strict-aliasing -fms-extensions -ffp-contract=off \
            -Inative/include "${SDL_CFLAGS[@]}" \
            native/render/render.c native/render/interp.c native/render/interp_math.c native/render/spec_key.c native/render/prog_cache.c \
            native/render/fraglight.c native/render/prim.c native/render/effects.c native/render/font.c native/render/texdecode.c \
            native/render/test/render_shadow_test.c -lm -lpthread -no-pie -o "$TMP/render_shadow_test$m" || return 1
        "$TMP/render_shadow_test$m" || return 1
        ALBW_TEXHASH_BACKOFF=4 "$TMP/render_shadow_test$m" || return 1
        # frame interpolation sandbox-leak gate (A -> B -> C); position independent, no -msse2 / -no-pie.
        # It runs platform.c's production gl_get_program_binary (ALBW_PROGBIN_BLOCK: its GL error bracket).
        mkdir -p "$TMP/progbin" || return 1
        sed -n '/ALBW_PROGBIN_BLOCK_BEGIN/,/ALBW_PROGBIN_BLOCK_END/p' native/platform/platform.c > "$TMP/progbin/progbin_block.inc" || return 1
        grep -q 'int gl_get_program_binary' "$TMP/progbin/progbin_block.inc" || return 1
        # ALBW_TEST_HOOKS: the test-only hooks (interp_debug_set_*_hook, fraglight_debug_set_upload_hook,
        # render_debug_trylock) exist only in this build, never in the game's
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter -fno-strict-aliasing -fms-extensions -ffp-contract=off \
            -DALBW_TEST_HOOKS -Inative/include -I"$TMP/progbin" "${SDL_CFLAGS[@]}" \
            native/render/render.c native/render/interp.c native/render/interp_math.c native/render/spec_key.c native/render/prog_cache.c \
            native/render/fraglight.c native/render/prim.c native/render/effects.c native/render/font.c native/render/texdecode.c \
            native/render/h3d.c native/render/test/interp_sandbox_test.c -lm -lpthread -o "$TMP/interp_sandbox_test$m" || return 1
        "$TMP/interp_sandbox_test$m" || return 1
    done
}

# --- 4. Standalone platform tests (pacing, update_ui, update_flow, update_install, qol, rumble, readback) ---
suite_platform_standalone() {
    local m
    local -a SDL_CFLAGS=()
    sed -n '/ALBW_RB_BLOCK_BEGIN/,/ALBW_RB_BLOCK_END/p' native/platform/platform.c > "$TMP/rb_block.inc" || return 1
    # screenshot folder: mkdir -p without a shell (ALBW_MKDIRS_BLOCK; mkdirs_test below)
    sed -n '/ALBW_MKDIRS_BLOCK_BEGIN/,/ALBW_MKDIRS_BLOCK_END/p' native/platform/platform.c > "$TMP/mkdirs_block.inc" || return 1
    grep -q 'static int plat_mkdirs' "$TMP/mkdirs_block.inc" || return 1
    # native/ lint, comments and string / char literals blanked first (neither hides a hit nor makes one):
    #  system: no system() / popen() in the port's code (a path with a quote broke it, and the Windows loader
    #    only fakes one exact command): also "(system)(cmd)", one after a comment, a line that starts
    #    "* p = popen(", a #define that calls it; not "obj->system(" or a mention in a comment
    #  weak: a weak attribute after a declarator covers that name only (savestate.c g_eft_tex_lo was strong):
    #    one name per declaration with a weak attribute after its first declarator, whatever the spelling
    #    (weak, __weak__, __weak, "__attribute__ ((used, weak))"), over lines and inside blocks
    cat > "$TMP/native_lint.py" <<'PY'
import os, re, sys
TOK = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
PRE = re.compile(r'(?m)^[ \t]*#(?:[^\n]*\\\n)*[^\n]*')   # a preprocessor line and its continuations
CALL = re.compile(r'\b(?:system|popen|_popen|_wsystem|_wpopen)\b(?=\s*\)?\s*\()')
ATTR = re.compile(r'\b__attribute__\s*\(')
WEAKW = re.compile(r'\b(?:weak|__weak__)\b')
LEAD = re.compile(r'^(?:\s|\b(?:extern|static|inline|__inline__|const|volatile|__extension__)\b)*$')

def blank(m):
    return re.sub(r'[^\n]', ' ', m.group(0))

def weak_at(st):
    """offset of the first weak attribute in the statement, or -1"""
    for m in ATTR.finditer(st):
        d, i = 0, m.end() - 1
        while i < len(st):
            d += st[i] == '('
            d -= st[i] == ')'
            if d == 0:
                break
            i += 1
        if WEAKW.search(st, m.end(), i):
            return m.start()
    m = re.search(r'\b__weak\b', st)
    return m.start() if m else -1

def scan(src):
    """(line, kind, text) for every hit in one file's text"""
    s = TOK.sub(blank, src)
    hits = []
    for m in CALL.finditer(s):
        if not re.search(r'(?:\.|->)\s*$', s[max(0, m.start() - 64):m.start()]):
            hits.append((s.count('\n', 0, m.start()) + 1, 'system', m.group(0)))
    s = PRE.sub(blank, s)
    at = 0
    for st in re.split(r'[;{}]', s):
        start, at = at, at + len(st) + 1
        w = weak_at(st)
        if w < 0 or LEAD.match(st[:w]):   # none, or before the first declarator: it covers every name
            continue
        d = 0
        for ch in st:
            d += ch in '(['
            d -= ch in ')]'
            if ch == ',' and d == 0:
                lead = len(st) - len(st.lstrip())
                hits.append((s.count('\n', 0, start + lead) + 1, 'weak', ' '.join(st.split())))
                break
    return hits

bad = 0
for root, dirs, files in os.walk(sys.argv[1]):
    dirs[:] = sorted(d for d in dirs if d != 'test')
    for f in sorted(files):
        if f.endswith(('.c', '.h', '.cpp', '.cc', '.hpp', '.inc')):
            p = os.path.join(root, f)
            with open(p, encoding='utf-8', errors='replace') as fh:
                for ln, kind, text in scan(fh.read()):
                    print(f"{p}:{ln}: {kind}: {text}")
                    bad = 1
sys.exit(bad)
PY
    # the fixture: every "HIT:<kind>" line must be reported, nothing else (the grep / regex gates this replaced
    # missed "/* fallback */ system(", "(system)(", a line starting "* pp = popen(" and the weak lines a to n,
    # and flagged "obj->system(", a "// system()" comment and a string)
    mkdir -p "$TMP/lintfx/native" || return 1
    cat > "$TMP/lintfx/native/fx.c" <<'EOF'
void f1(char *cmd) {
    FILE ** pp; * pp = popen(cmd, "r");                    /* HIT:system */
    * pp = popen(cmd,                                       /* HIT:system */
                 "r");
}
void f2(char *cmd) {
    /* fallback */ system(cmd);                             /* HIT:system */
}
void f3(char *cmd) {
    (system)(cmd);                                          /* HIT:system */
}
void f5(char *cmd) {
    *p = popen(cmd, "r");                                   /* HIT:system */
}
#define RUN(c) std::system(c)                               /* HIT:system */
void f4(struct s *obj) { obj->system(1); obj . popen(2); }
int x = 1; // see system() above
const char *s = "system(cmd); extern int a, b __attribute__((weak));", c = '(';
/* system(cmd); extern int a, b __attribute__((weak)); */
int my_system(int); int systemd(int);
extern int a(void), b(void) __attribute__((weak));          /* HIT:weak */
extern int c __attribute__((weak)), d;                      /* HIT:weak */
extern int e, f __attribute__((__weak__));                  /* HIT:weak */
extern int g, h __attribute__((used, weak));                /* HIT:weak */
extern int i, j __weak;                                     /* HIT:weak */
extern int (*k)(void), (*l)(void) __attribute__((weak));    /* HIT:weak */
unsigned m, n __attribute__((weak));                        /* HIT:weak */
extern int o, p __attribute__((weak));                      /* HIT:weak */
extern long q,                                              /* HIT:weak */
    r __attribute__ ((weak));
void g1(void) { extern long s, t __attribute__((weak)); }   /* HIT:weak */
extern int u __attribute__((weak));
extern int v(int a, int b) __attribute__((weak));
extern int (*vv)(int, int) __attribute__((weak));
__attribute__((weak)) extern int pa, pb;
extern __weak int pc, pd;
extern int w1 __attribute__((weakref("x"))), w2;
#define __weak __attribute__((weak))
__attribute__((weak)) void w(void) { int y, z; }
EOF
    python3 "$TMP/native_lint.py" "$TMP/lintfx/native" | sed -E 's/^[^:]+:([0-9]+): ([a-z]+): .*/\1 \2/' > "$TMP/lintfx/got"
    grep -n 'HIT:' "$TMP/lintfx/native/fx.c" | sed -E 's/^([0-9]+):.*HIT:([a-z]+).*/\1 \2/' > "$TMP/lintfx/want"
    if ! sort -n "$TMP/lintfx/got" | cmp -s - <(sort -n "$TMP/lintfx/want"); then
        echo "native lint fixture: reported (left) vs wanted (right):" >&2
        diff <(sort -n "$TMP/lintfx/got") <(sort -n "$TMP/lintfx/want") >&2
        return 1
    fi
    if ! python3 "$TMP/native_lint.py" native; then
        echo "native/: system: no system() / popen() in the port's code (use plat_mkdirs-style direct calls);" \
             "weak: an attribute after a declarator covers that name only, declare each name on its own" >&2
        return 1
    fi
    # single-screen SCREEN flip decision (ALBW_SSFLIP_BLOCK: a bottom screen shown by hand goes back in the field)
    sed -n '/ALBW_SSFLIP_BLOCK_BEGIN/,/ALBW_SSFLIP_BLOCK_END/p' native/platform/platform.c > "$TMP/ssflip_block.inc" || return 1
    grep -q 'static int ss_screen_flips' "$TMP/ssflip_block.inc" || return 1
    # Android: plat_poll hands the on-screen SCREEN button (vpad.c) to the SCREEN binding's path, after
    # input_update (which rewrites in.screen) and before the single-screen flip decision (vpad_test below)
    awk '/^int plat_poll\(void\)/,/^}/' native/platform/platform.c > "$TMP/plat_poll.c" || return 1
    local upd_ln tap_ln flip_ln
    upd_ln=$(grep -n 'input_update(&in' "$TMP/plat_poll.c" | head -1 | cut -d: -f1)
    tap_ln=$(grep -n 'if (vpad_screen_tap()) in\.screen = 1;' "$TMP/plat_poll.c" | head -1 | cut -d: -f1)
    flip_ln=$(grep -n 'ss_screen_flips(' "$TMP/plat_poll.c" | head -1 | cut -d: -f1)
    [[ -n $upd_ln && -n $tap_ln && -n $flip_ln && $upd_ln -lt $tap_ln && $tap_ln -lt $flip_ln ]] || {
        echo "plat_poll: 'if (vpad_screen_tap()) in.screen = 1;' must come after input_update and before ss_screen_flips" >&2
        return 1
    }
    # ALBW_RECORD's item strip / bottom menu warning (PR #133 A1, qol_test): checked right after their
    # handler, before the recorder takes the input
    local menu_ln warn_ln rec_ln
    menu_ln=$(grep -n 'g_menu_overlay = albw_menu_input(' "$TMP/plat_poll.c" | head -1 | cut -d: -f1)
    warn_ln=$(grep -n 'plat_qol_rec_menu(g_menu_overlay || albw_strip_active());' "$TMP/plat_poll.c" | head -1 | cut -d: -f1)
    rec_ln=$(grep -n 'plat_qol_input(&in);' "$TMP/plat_poll.c" | head -1 | cut -d: -f1)
    [[ -n $menu_ln && -n $warn_ln && -n $rec_ln && $warn_ln -eq $((menu_ln + 1)) && $warn_ln -lt $rec_ln ]] || {
        echo "plat_poll: plat_qol_rec_menu() must follow albw_menu_input() and come before plat_qol_input()" >&2
        return 1
    }
    # UI baseline (docs/testing/UI-BASELINE.md): key Esc-menu items on desktop and Android, default MENU / SCREEN /
    # Start / Select bindings on keyboard and controller
    python3 native/platform/test/ui_menu_check.py || return 1
    # perf metrics: hook placement around the swap, the core and the event pump; smoke summary wait (SPEC 4.3)
    python3 native/platform/test/perf_wiring_check.py || return 1
    # GitHub #102: a layout-editor drag bumps the render configuration generation on every move, not only at mouse-up
    awk '/case SDL_EVENT_MOUSE_MOTION:/ { m = 1 } m && /layout_edit_update\(/ { u = 1 } m && u && /interp_note_cfg_event\(INTERP_CFG_RESIZE\)/ { ok = 1 }
         m && /return 1;/ && u { exit } END { exit !ok }' native/platform/platform.c \
        || { echo "platform.c: the layout drag (MOUSE_MOTION) must bump INTERP_CFG_RESIZE" >&2; return 1; }
    # vsync auto: plat_apply_vsync asks pace_vsync_ask, whose auto term is pace_vsync_auto, for the build's own rule
    # (one refresh on Windows, PR #159; pacing_test test_vsync_ask), in code inside plat_apply_vsync
    awk '/^static void plat_apply_vsync\(void\) \{/ { f = 1 } f && /^}/ { exit }
         f && /^[ \t]+int want = pace_vsync_ask\(mode == LAYOUT_VSYNC_OFF, mode == LAYOUT_VSYNC_ON, sub, hz, PACE_VSYNC_AUTO_ONE_REFRESH,$/ { ok = 1 }
         END { exit !ok }' native/platform/platform.c \
        || { echo "platform.c: plat_apply_vsync must call pace_vsync_ask(..., sub, hz, PACE_VSYNC_AUTO_ONE_REFRESH, ...)" >&2; return 1; }
    # capped vsync auto starts the next frame at once after a late one (PR #159 F1 C, pacing_test
    # test_vsync_auto_late_now): plat_apply_vsync sets the flag from the build's own rule and the interval the driver
    # runs, only when auto's own rule set the interval (not frame_rate 120's schedule: && !sub), in code (not a
    # comment); pace_to hands pace_soft pace_late_now_on itself (not negated, not and-ed with anything), and pace_soft
    # runs pace_soft_late_now under its late_now parameter (PR #157: frame_rate 120's schedule passes 1)
    awk '/^static void plat_apply_vsync\(void\) \{/ { f = 1 } f && /^}/ { exit }
         f && /^[ \t]+g_vsync_auto_capped = pace_vsync_auto_capped\(mode == LAYOUT_VSYNC_AUTO && !sub, hz, PACE_VSYNC_AUTO_ONE_REFRESH, got\);/ { ok = 1 }
         END { exit !ok }' native/platform/platform.c \
        || { echo "platform.c: plat_apply_vsync must set g_vsync_auto_capped = pace_vsync_auto_capped(mode == LAYOUT_VSYNC_AUTO && !sub, hz, PACE_VSYNC_AUTO_ONE_REFRESH, got)" >&2; return 1; }
    awk '/^static __attribute__\(\(noinline\)\) void pace_to\(/ { f = 1 } f && /^}/ { exit }
         f && /^[ \t]+else pace_soft\(speed, pace_late_now_on\(g_pcfg\.late_now, g_pcfg\.late_now_set, g_vsync_auto_capped\)\);$/ { ok = 1 }
         END { exit !ok }' native/platform/platform.c \
        || { echo "platform.c: pace_to must call pace_soft(speed, pace_late_now_on(g_pcfg.late_now, g_pcfg.late_now_set, g_vsync_auto_capped))" >&2; return 1; }
    awk '/^static __attribute__\(\(noinline\)\) void pace_soft\(int speed, int late_now\)/ { f = 1 } f && /^}/ { exit }
         f && /^[ \t]+if \(late_now\) target = pace_soft_late_now\(&g_clk, &g_clk_frame, t, ev, target\);/ { ok = 1 }
         END { exit !ok }' native/platform/platform.c \
        || { echo "platform.c: pace_soft must run pace_soft_late_now under if (late_now)" >&2; return 1; }
    for m in "${ARCHES[@]}"; do
        bash native/sdk/test/menu_control_test.sh "$m" || return 1
        if [[ "$m" == 32 ]]; then
            bash native/sdk/test/menu_handlers_test.sh || return 1
            bash native/sdk/test/menu_frame_test.sh || return 1
            bash native/sdk/test/item_strip_test.sh || return 1
        fi
        # render-then-present wrapper of 0032259C (sdk/render_early.c; SPEC-frame-interpolation section 4)
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror \
            native/sdk/render_early.c native/sdk/test/render_early_test.c -o "$TMP/render_early_test$m" || return 1
        "$TMP/render_early_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror \
            native/platform/test/pacing_test.c -o "$TMP/pacing_test$m" || return 1
        "$TMP/pacing_test$m" || return 1
        # the Windows build's rules (-DALBW_WINDOWS, windows/build_windows.sh): vsync auto at most one refresh
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -DALBW_WINDOWS \
            native/platform/test/pacing_test.c -o "$TMP/pacing_test_win$m" || return 1
        "$TMP/pacing_test_win$m" || return 1
        # perf metrics: window statistics, attribution, state machine, output strings (SPEC-perf-metrics 6)
        clang -m"$m" -std=gnu11 -O1 -msse2 -mfpmath=sse -ffp-contract=off -Wall -Wextra -Werror \
            native/platform/test/perfstats_test.c -lm -o "$TMP/perfstats_test$m" || return 1
        "$TMP/perfstats_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror \
            native/platform/test/update_ui_test.c -o "$TMP/update_ui_test$m" || return 1
        "$TMP/update_ui_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror \
            native/platform/test/update_flow_test.c -o "$TMP/update_flow_test$m" || return 1
        "$TMP/update_flow_test$m" || return 1
        clang -m"$m" -std=gnu11 -O2 -Wall -Wextra -Werror \
            native/platform/test/update_install_test.c -lz -o "$TMP/update_install_test$m" || return 1
        "$TMP/update_install_test$m" || return 1
        # windows/loader.c pick_rom: a game file found next to ALBW.exe is used only when it is the European or
        # American release, or (last) an image without a product code (PR #168 review G6, F3)
        mkdir -p "$TMP/romcode" "$TMP/romcode_$m" || return 1
        sed -n '/ALBW_ROMCODE_BLOCK_BEGIN/,/ALBW_ROMCODE_BLOCK_END/p' windows/loader.c > "$TMP/romcode/rom_code_block.inc" || return 1
        grep -q 'static int rom_is_albw(const char \*path)' "$TMP/romcode/rom_code_block.inc" \
            || { echo "windows/loader.c: ALBW_ROMCODE block with rom_is_albw() not found" >&2; return 1; }
        grep -q 'int rank = rom_rank(code, ' windows/loader.c \
            || { echo "windows/loader.c: pick_rom's discovery must order files by rom_rank(rom_is_albw(...))" >&2; return 1; }
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -I"$TMP/romcode" \
            native/platform/test/rom_discovery_test.c -o "$TMP/rom_discovery_test$m" || return 1
        "$TMP/rom_discovery_test$m" "$TMP/romcode_$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror \
            native/platform/qol.c native/platform/test/qol_test.c -lm -lz -o "$TMP/qol_test$m" || return 1
        "$TMP/qol_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -I"$TMP" \
            native/platform/test/readback_test.c -o "$TMP/readback_test$m" || return 1
        "$TMP/readback_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -I"$TMP" \
            native/platform/test/ss_flip_test.c -o "$TMP/ss_flip_test$m" || return 1
        "$TMP/ss_flip_test$m" || return 1
        # single-screen Items / Gear / map (pause_view.c, #173): the still behind the menu, X help, save-state load
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror \
            native/platform/test/pause_view_test.c -o "$TMP/pause_view_test$m" || return 1
        "$TMP/pause_view_test$m" || return 1
        # Android on-screen controls: the SCREEN button of single-screen landscape (PR #133 A3), run through
        # the real vpad.c layout / hit / event code, layout.c and ss_screen_flips (no SDL needed)
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -Inative/platform -I"$TMP" \
            native/platform/layout.c native/platform/ui_layout.c native/platform/test/vpad_test.c -lm -o "$TMP/vpad_test$m" || return 1
        "$TMP/vpad_test$m" || return 1
        # UI reachability baseline (docs/testing/UI-BASELINE.md): every key on-screen control reachable by touch
        # on phones / tablets / foldables, both orientations, every screen mode; known gaps listed in the test
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -Inative/platform \
            native/platform/layout.c native/platform/ui_layout.c native/platform/test/ui_reach_test.c -lm -o "$TMP/ui_reach_test$m" || return 1
        "$TMP/ui_reach_test$m" > /dev/null || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -I"$TMP" \
            native/platform/test/mkdirs_test.c -o "$TMP/mkdirs_test$m" || return 1
        "$TMP/mkdirs_test$m" || return 1
        # the Windows build's separators ('\\', a drive root) and trailing-separator stripping, run on the host
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -DALBW_WINDOWS -I"$TMP" \
            native/platform/test/mkdirs_test.c -o "$TMP/mkdirs_test_win$m" || return 1
        "$TMP/mkdirs_test_win$m" || return 1
        # Android: the folders a player fills over USB / adb (save sets, texture pack, Portuguese and Chinese
        # translations) exist from the first start, group-writable (android.c ALBW_ANDROID_SHARED_DIRS block)
        sed -n '/ALBW_ANDROID_SHARED_DIRS_BEGIN/,/ALBW_ANDROID_SHARED_DIRS_END/p' native/platform/android.c \
            > "$TMP/android_dirs_block.inc" || return 1
        grep -q 'static const char \*const shared\[\]' "$TMP/android_dirs_block.inc" ||
            { echo "android.c: no ALBW_ANDROID_SHARED_DIRS block" >&2; return 1; }
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -I"$TMP" \
            native/platform/test/android_dirs_test.c -o "$TMP/android_dirs_test$m" || return 1
        rm -rf "$TMP/android_dirs_$m"; mkdir "$TMP/android_dirs_$m" || return 1
        "$TMP/android_dirs_test$m" "$TMP/android_dirs_$m" || return 1
        resolve_sdl_cflags "$m"
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror "${SDL_CFLAGS[@]}" \
            native/platform/test/rumble_test.c -lm -o "$TMP/rumble_test$m" || return 1
        "$TMP/rumble_test$m" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -DRUMBLE_TEST_NO_GAME "${SDL_CFLAGS[@]}" \
            native/platform/test/rumble_test.c -lm -o "$TMP/rumble_test_nogame$m" || return 1
        "$TMP/rumble_test_nogame$m" || return 1
        # PR #152 F8: the Esc menu's controller reset goes through input_pad_reset_* (one scope, fixed when armed;
        # input_test.c test_pad_reset), and an armed prompt disarms when its controller is removed
        grep -q 'input_pad_reset_arm(&g_bind_reset)' native/platform/menu.c &&
            grep -q 'input_pad_reset_apply(&g_bind_reset, &c)' native/platform/menu.c &&
            grep -q 'SDL_EVENT_GAMEPAD_REMOVED && g_confirm_mi >= 0 && e->gdevice.which == g_confirm_pad' native/platform/menu.c ||
            { echo "menu.c: MI_BIND_RESET must arm / apply input_pad_reset_* and disarm on its controller's removal" >&2; return 1; }
        # PR #152 F8 review (Astra): a stick / trigger of another controller that makes it the active one disarms
        # (the legend and Target device would describe it: F1); the search's Name Entry, where a removal does not
        # reach menu_event, disarms first (F3); an armed reset whose row clips its label shows it in the footer (F2).
        # Round 2: only an axis event that changed the active controller counts (input_active_pad_left, R2-F2), and the
        # footer fits the line to its width, the scope first (ui_fit_line, R2-F1): input_test and ui_layout_test cover the two helpers
        grep -q 'uint32_t active_before = input_active_pad(NULL, 0);' native/platform/menu.c &&
            grep -q 'input_active_pad_left(g_confirm_pad, active_before, input_active_pad(NULL, 0))' native/platform/menu.c &&
            awk '/^static MENU_NOINLINE void menu_search_pad\(void\) \{/,/plat_text_entry\(/' native/platform/menu.c |
                grep -q 'menu_disarm_confirm();' &&
            grep -q 'g_confirm_mi == MI_BIND_RESET && reset_clipped' native/platform/menu.c &&
            grep -q 'ui_fit_line(fit, 2, sub_px, 12.0f, lr.w, &fpx)' native/platform/menu.c &&
            grep -q '"Reset (keyboard)?"' native/platform/menu.c && grep -q '"Reset (this controller)?"' native/platform/menu.c &&
            grep -q '"Reset (all controllers)?"' native/platform/menu.c ||
            { echo "menu.c: an armed prompt must disarm on another controller's axis and before the search's Name Entry," \
                   "and a clipped reset prompt must show its scope in the footer" >&2; return 1; }
        if [[ "${SDL_CFLAGS[0]:-}" != -I"$TMP/sdl_stub" ]]; then
            clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter -Inative/include -Inative/platform "${SDL_CFLAGS[@]}" \
                native/platform/qol.c native/platform/test/input_test.c -lm -lpthread -o "$TMP/input_test$m" || return 1
            "$TMP/input_test$m" || return 1
            # the Android flavour (menu face buttons and legends follow the A/B/X/Y layout, PR #152 D1)
            clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter -DALBW_ANDROID -Inative/include -Inative/platform "${SDL_CFLAGS[@]}" \
                native/platform/qol.c native/platform/test/input_test.c -lm -lpthread -o "$TMP/input_test_android$m" || return 1
            "$TMP/input_test_android$m" > /dev/null || return 1
        fi
    done
}

# --- 4a. Linux launch regressions: GitHub #82 (exported GL pointers interposing libGL for Steam's
# overlay) and #81 (plat_init's video driver retry against SDL's own environment copy) ---
# A real libSDL3 of width $1: ALBW_HOST_TESTS_SDL3_PREFIX_32 / _64 (a prefix with include/ and lib/),
# else build/deps/sdl3-i686 (32) / build/deps/sdl3-x86_64 (64), else pkg-config of that width. A candidate
# whose libSDL3.so is not an ELF of width $1 is passed over (a 64-bit SDL3 in the caller's PKG_CONFIG_PATH
# would otherwise end the 32-bit test with "skipping incompatible ... cannot find -lSDL3").
resolve_sdl3_runtime() {
    local m=$1 var="ALBW_HOST_TESTS_SDL3_PREFIX_$1" pre pc pcpath
    SDL_RT_CFLAGS=() SDL_RT_LIBDIR=""
    pre=${!var:-}
    [[ -z $pre ]] && { [[ $m == 32 ]] && pre=build/deps/sdl3-i686 || pre=build/deps/sdl3-x86_64; }
    if [[ -f $pre/include/SDL3/SDL.h && -e $pre/lib/libSDL3.so ]] && elf_class_is "$pre/lib/libSDL3.so" "$m"; then
        SDL_RT_CFLAGS=(-I"$pre/include") SDL_RT_LIBDIR=$(cd "$pre/lib" && pwd)
        return 0
    fi
    command -v pkg-config >/dev/null 2>&1 || return 1
    if [[ $m == 32 ]]; then pc=/usr/lib32/pkgconfig:/usr/lib/i386-linux-gnu/pkgconfig
    else pc=$(pkg-config --variable pc_path pkg-config 2>/dev/null); fi
    # the caller's PKG_CONFIG_PATH first (it comes before PKG_CONFIG_LIBDIR), then the width's own directories
    for pcpath in "${PKG_CONFIG_PATH-}" ""; do
        PKG_CONFIG_PATH=$pcpath PKG_CONFIG_LIBDIR=$pc pkg-config --exists sdl3 2>/dev/null || continue
        SDL_RT_LIBDIR=$(PKG_CONFIG_PATH=$pcpath PKG_CONFIG_LIBDIR=$pc pkg-config --variable=libdir sdl3)
        if elf_class_is "$SDL_RT_LIBDIR/libSDL3.so" "$m"; then
            SDL_RT_CFLAGS=($(PKG_CONFIG_PATH=$pcpath PKG_CONFIG_LIBDIR=$pc pkg-config --cflags sdl3))
            return 0
        fi
        SDL_RT_LIBDIR=""
        [[ -n $pcpath ]] || break
    done
    return 1
}

# is $1 an ELF file of width $2 (32 / 64)? e_ident[EI_CLASS]: 1 = ELFCLASS32, 2 = ELFCLASS64
elf_class_is() {
    local c
    c=$(od -An -tu1 -j4 -N1 "$1" 2>/dev/null | tr -d ' ')
    [[ -n $c && $c == $(($2 / 32)) ]]
}

suite_linux_launch() {
    local m n rc re out
    local -a SDL_RT_CFLAGS=()
    local SDL_RT_LIBDIR=""
    re=$(command -v llvm-readelf || command -v readelf) || { echo "no readelf" >&2; return 1; }
    # platform.c's own GL_DEFINE line, so the test executable defines the pointers exactly as the game does
    sed -n '/^#define GL_DEFINE/,/^#undef GL_DEFINE/p' native/platform/platform.c > "$TMP/gl_define.inc" || return 1
    grep -q '^GL_FUNCS(GL_DEFINE)' "$TMP/gl_define.inc" || { echo "GL_DEFINE block not found in platform.c" >&2; return 1; }
    gl_exports() { "$re" -W --dyn-syms "$1" | awk '$7 != "UND" && $8 ~ /^gl[A-Z]/' | wc -l; }
    # AppRun's video driver / overlay choice (GitHub #8, #33, #81, #82): its own block, run with a stubbed
    # lib32_has (LIBS32 = the 32-bit libraries "installed"), FAKE_NV for /proc/driver/nvidia/version, FAKE_PRELOAD
    # for LD_PRELOAD (Steam's overlay: kept in desktop mode, dropped in Game Mode)
    sed -n '/^# native Wayland only when/,/^# fallback libraries/p' packaging/appimage/AppRun | sed '$d' \
        | sed 's#/proc/driver/nvidia/version#$FAKE_NV#g; s#LD_PRELOAD#FAKE_PRELOAD#g' > "$TMP/apprun_driver.sh"
    grep -q 'SDL_VIDEO_DRIVER=wayland' "$TMP/apprun_driver.sh" || { echo "AppRun driver block not found" >&2; return 1; }
    apprun_case() {   # <expected "driver|LD_PRELOAD"> <env assignments...>
        local want=$1 got
        shift
        got=$(env -i PATH="$PATH" FAKE_NV=/nonexistent-nvidia FAKE_PRELOAD=overlay.so "$@" bash -c '
            lib32_has() { local l; for l in $LIBS32; do [[ $l == $1 ]] && return 0; done; return 1; }
            source "$0"; printf "%s|%s" "${SDL_VIDEO_DRIVER-unset}" "${FAKE_PRELOAD-unset}"' "$TMP/apprun_driver.sh")
        [[ $got == "$want" ]] || { echo "AppRun with $*: got '$got', expected '$want'" >&2; return 1; }
    }
    local wl="libxkbcommon.so.0 libEGL.so.1"
    apprun_case "wayland,x11|overlay.so" WAYLAND_DISPLAY=wayland-1 DISPLAY=:0 LIBS32="$wl" || return 1   # #81's desktop
    apprun_case "wayland|overlay.so" WAYLAND_DISPLAY=wayland-0 LIBS32="$wl" || return 1                 # Wayland only
    apprun_case "unset|overlay.so" WAYLAND_DISPLAY=wayland-0 DISPLAY=:0 LIBS32="libxkbcommon.so.0" || return 1   # #33
    apprun_case "unset|overlay.so" WAYLAND_DISPLAY=wayland-0 DISPLAY=:0 LIBS32="$wl" FAKE_NV=/ || return 1        # NVIDIA
    apprun_case "wayland,x11|overlay.so" WAYLAND_DISPLAY=wayland-0 DISPLAY=:0 FAKE_NV=/ \
        LIBS32="$wl libnvidia-egl-wayland.so.1" || return 1
    apprun_case "x11|unset" GAMESCOPE_WAYLAND_DISPLAY=gamescope-0 DISPLAY=:1 LIBS32="$wl" || return 1      # Game Mode
    apprun_case "x11|unset" SteamDeck=1 SteamGamepadUI=1 DISPLAY=:0 WAYLAND_DISPLAY=w LIBS32="$wl" || return 1
    apprun_case "unset|overlay.so" DISPLAY=:0 LIBS32="$wl" || return 1             # Steam Deck desktop mode (#82)
    apprun_case "x11|overlay.so" SDL_VIDEO_DRIVER=x11 WAYLAND_DISPLAY=w DISPLAY=:0 LIBS32="$wl" || return 1  # user's
    apprun_case "unset|overlay.so" SDL_VIDEODRIVER=wayland WAYLAND_DISPLAY=w DISPLAY=:0 LIBS32="$wl" || return 1
    echo "  AppRun driver choice: 10 cases ok"
    # AppImage update check and one-click update (SPEC-update-flow 5.4): stubbed requests, local "downloads"
    bash tools/tests/appimage_update_test.sh || return 1
    # run.sh's ROM choice: --usa / --eu, rom_path_usa, ALBW_ROM; the other region's file refused (PR #168 review)
    bash tools/tests/run_sh_region_test.sh || return 1
    for m in "${ARCHES[@]}"; do
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fPIC -shared \
            native/platform/test/gl_interpose_probe.c -ldl -o "$TMP/gl_probe$m.so" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -no-pie -rdynamic -Inative/platform -I"$TMP" \
            native/platform/test/gl_export_test.c -o "$TMP/gl_export$m" || return 1
        # the control: v0.4.0's default-visibility pointers (GL_HIDDEN empty) must be caught
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -no-pie -rdynamic -Inative/platform -I"$TMP" -DGL_HIDDEN= \
            native/platform/test/gl_export_test.c -o "$TMP/gl_export_v040_$m" || return 1
        n=$(gl_exports "$TMP/gl_export$m")
        [[ $n == 0 ]] || { echo "gl_export$m: $n gl* symbols in .dynsym (expected 0)" >&2; return 1; }
        n=$(gl_exports "$TMP/gl_export_v040_$m")
        [[ $n -gt 0 ]] || { echo "control gl_export_v040_$m exports no gl* symbol: the check cannot fail" >&2; return 1; }
        echo "  $m-bit: .dynsym gl* exports: fixed 0, v0.4.0-style control $n"
        # the fixed build: clean only when glGetString resolved (to libGL) and the call returned; with no
        # libGL.so.1 of this width the probe says "unresolved" and this part is skipped (the .dynsym count stands)
        local probe_fixed
        out=$(LD_PRELOAD="$TMP/gl_probe$m.so" ALBW_PROBE_LOADGL=1 ALBW_PROBE_CALL=1 "$TMP/gl_export$m" 2>&1); rc=$?
        if grep -q 'verdict: clean' <<<"$out" && grep -q 'calling it: returned normally' <<<"$out" \
            && grep -q 'main reached' <<<"$out" && [[ $rc == 0 ]]; then
            probe_fixed="fixed build clean (glGetString -> libGL, call returned)"
        elif grep -q 'verdict: unresolved' <<<"$out" && grep -q 'main reached' <<<"$out" && [[ $rc == 0 ]]; then
            probe_fixed="fixed build [skip: no $m-bit libGL.so.1 with glGetString]"
        else
            echo "preloaded probe, fixed build (exit $rc):" >&2; echo "$out" >&2; return 1
        fi
        out=$(LD_PRELOAD="$TMP/gl_probe$m.so" ALBW_PROBE_CALL=1 ALBW_PROBE_EXIT=1 "$TMP/gl_export_v040_$m" 2>&1); rc=$?
        grep -q 'verdict: INTERPOSED' <<<"$out" && grep -q 'calling it: SIGSEGV' <<<"$out" && [[ $rc == 1 ]] \
            || { echo "preloaded probe, v0.4.0-style control not caught (exit $rc):" >&2; echo "$out" >&2; return 1; }
        echo "  $m-bit: LD_PRELOAD probe: $probe_fixed, control interposed + SIGSEGV (GitHub #82)"
        if resolve_sdl3_runtime "$m"; then
            clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror "${SDL_RT_CFLAGS[@]}" native/platform/test/video_driver_test.c \
                -L"$SDL_RT_LIBDIR" -Wl,-rpath,"$SDL_RT_LIBDIR" -lSDL3 -o "$TMP/video_driver_test$m" || return 1
            "$TMP/video_driver_test$m" || return 1
        else
            echo "  [skip] video_driver_test$m: no $m-bit libSDL3 (ALBW_HOST_TESTS_SDL3_PREFIX_$m=<prefix>)"
        fi
    done
}

# --- 4b. Screen layout / layout.cfg (native/platform/layout.c & ui_layout.c) ---
suite_layout() {
    python3 native/arabic/check_recipes.py || return 1
    if [[ "$NO_32BIT" != 1 ]]; then
        clang -m32 -std=c++17 -O2 -fno-strict-aliasing -fno-exceptions -fno-rtti -Wall -Werror \
            native/arabic/test.cpp -o "$TMP/arabic_test" || return 1
        "$TMP/arabic_test" || return 1
    fi
    local m
    for m in "${ARCHES[@]}"; do
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing \
            native/platform/layout.c native/platform/test/layout_test.c -o "$TMP/layout_test$m" || return 1
        "$TMP/layout_test$m" || return 1
        # the Esc menu cycles languages through layout_language_next with the ROM's region (PR #168 review G7)
        grep -q 'layout_language_next(menu_language(), dir, albw_rom_usa())' native/platform/menu.c \
            || { echo "menu.c: MI_LANG must cycle with layout_language_next(..., albw_rom_usa())" >&2; return 1; }
        # the game (services.c ALBW_CFGLANG_BLOCK) and the Esc menu (layout.c) agree on `language arabic`
        sed -n '/ALBW_CFGLANG_BLOCK_BEGIN/,/ALBW_CFGLANG_BLOCK_END/p' native/sdk/services.c > "$TMP/cfgsvc_block.inc" || return 1
        grep -q 'int cfg_language(void)' "$TMP/cfgsvc_block.inc" || return 1
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing -Inative/platform -I"$TMP" \
            native/platform/layout.c native/sdk/test/cfg_language_test.c -o "$TMP/cfg_language_test$m" || return 1
        local lc out
        for lc in "ar 1" "AR 1" "arabic 1" "Arabic 1" '"ar" 0' "en 0" "french 0" "system 0" "pt 2" "pt-BR 2" "Portuguese 2" "zh 3" "zh-CN 3" "Chinese 3"; do
            # shellcheck disable=SC2086
            out=$(env -u ALBW_LANGUAGE ALBW_LAYOUT_CFG="$TMP/cfg_language.cfg" LANG=de_DE.UTF-8 \
                "$TMP/cfg_language_test$m" $lc 2>&1) || { echo "$out"; return 1; }
        done
        out=$(ALBW_LANGUAGE=arabic ALBW_LAYOUT_CFG="$TMP/cfg_language.cfg" LANG=de_DE.UTF-8 \
            "$TMP/cfg_language_test$m" ar 1 2>&1) || { echo "$out"; return 1; }
        out=$(ALBW_LANGUAGE=pt ALBW_LAYOUT_CFG="$TMP/cfg_language.cfg" LANG=de_DE.UTF-8 \
            "$TMP/cfg_language_test$m" pt 2 2>&1) || { echo "$out"; return 1; }
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing -Inative/platform \
            native/platform/layout.c native/platform/ui_layout.c native/platform/test/ui_layout_test.c \
            -lm -o "$TMP/ui_layout_test$m" || return 1
        "$TMP/ui_layout_test$m" || return 1
        # PR #152 review round 2 F2: the Android Portuguese / Chinese help line shows its folder in the Esc menu's
        # detail card on phone screens (the real font advances and wrap: ui_text_wrap)
        clang -m"$m" -std=gnu11 -O1 -Wall -Wextra -Werror -fno-strict-aliasing -Inative/platform \
            native/platform/ui_layout.c native/platform/test/menu_help_fit_test.c \
            -lm -o "$TMP/menu_help_fit_test$m" || return 1
        local -a fit_args=()
        mapfile -t fit_args < <(python3 native/platform/test/ui_menu_check.py --android-lang-help)
        [[ ${#fit_args[@]} -eq 4 ]] || { echo "ui_menu_check.py --android-lang-help: ${#fit_args[@]} lines, want 4" >&2; return 1; }
        "$TMP/menu_help_fit_test$m" "${fit_args[@]}" || return 1
    done
}

# --- 4c. Qt frontend C modules (compile check) + input.c without rumble.c ---
suite_qt_c_compile() {
    local cf=(-std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Inative/include -Inative/render -Inative/frontend/qt)
    local -a SDL_CFLAGS=()
    clang "${cf[@]}" -c native/frontend/qt/fe_gl.c -o "$TMP/fe_gl.o" || return 1
    clang "${cf[@]}" -c native/frontend/qt/fe_plat.c -o "$TMP/fe_plat.o" || return 1
    clang "${cf[@]}" -Inative/platform -c native/platform/layout.c -o "$TMP/qt_layout.o" || return 1
    resolve_sdl_cflags 64
    cat > "$TMP/rumble_weak_link.c" <<'EOF'
#include "rumble.h"
int main(void) {
    if (rumble_set_gamepad) rumble_set_gamepad(0);
    if (rumble_hard_stop) rumble_hard_stop(true);
    return (rumble_set_gamepad != 0 || rumble_hard_stop != 0) ? 1 : 0;
}
EOF
    clang -std=gnu11 -O2 -Wall -Wextra -Werror -Inative/platform "${SDL_CFLAGS[@]}" \
        "$TMP/rumble_weak_link.c" -o "$TMP/rumble_weak_link" || return 1
    "$TMP/rumble_weak_link" || return 1
    if [[ "${SDL_CFLAGS[0]:-}" != -I"$TMP/sdl_stub" ]]; then
        clang -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Inative/include -Inative/platform "${SDL_CFLAGS[@]}" \
            -c native/platform/input.c -o "$TMP/input_no_rumble.o" || return 1
        if nm -u "$TMP/input_no_rumble.o" | grep -E '^[[:space:]]*U[[:space:]]+rumble_' >/dev/null; then
            echo "input.c has strong (non-weak) undefined reference to rumble_*:" >&2
            nm -u "$TMP/input_no_rumble.o" | grep 'rumble_' >&2
            return 1
        fi
    fi
}

# --- 5. Runtime savestate / ss_convert compile checks ---
suite_runtime_ss_compile() {
    local -a SDL_CFLAGS=()
    local m
    for m in "${ARCHES[@]}"; do
        local cf=(-m"$m" -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing
                  -msse2 -mfpmath=sse -ffp-contract=off -Inative/include)
        clang "${cf[@]}" -Werror -c native/runtime/ss_convert.c -o "$TMP/ss_convert_$m.o" || return 1
        clang "${cf[@]}" -c native/runtime/savestate.c -o "$TMP/savestate_$m.o" || return 1
        # the effect texture section bounds stay weak references (no eft.c in a harness: &g_eft_tex_lo is
        # tested before every use; a strong one made that test always true)
        local eft und
        und=$(nm -u "$TMP/savestate_$m.o") || return 1   # not piped into grep -q: pipefail and an early exit
        for eft in g_eft_tex_lo g_eft_tex_hi; do
            grep -qE "^[[:space:]]*w[[:space:]]+$eft\$" <<<"$und" || {
                echo "savestate.c: $eft must be a weak undefined reference (nm -u: $(grep -w "$eft" <<<"$und"))" >&2
                return 1; }
        done
        # state byte streams: a huge section length cannot wrap the bounds checks (GitHub #119)
        mkdir -p "$TMP/ssbuf" || return 1
        sed -n '/ALBW_SSBUF_BLOCK_BEGIN/,/ALBW_SSBUF_BLOCK_END/p' native/runtime/pmem.c > "$TMP/ssbuf/ssbuf_block.inc" || return 1
        grep -q 'const void \*ss_get_section' "$TMP/ssbuf/ssbuf_block.inc" || return 1
        clang "${cf[@]}" -Werror -I"$TMP/ssbuf" native/runtime/test/ssbuf_test.c -o "$TMP/ssbuf_test_$m" || return 1
        "$TMP/ssbuf_test_$m" || return 1
        # load: memory / VRAM sizes refused before anything changes, grow first, a failed grow taken back,
        # shrink last (savestate.c ALBW_SSRESIZE_BLOCK)
        sed -n '/ALBW_SSRESIZE_BLOCK_BEGIN/,/ALBW_SSRESIZE_BLOCK_END/p' native/runtime/savestate.c > "$TMP/ssbuf/ss_resize_block.inc" || return 1
        grep -q 'static int ss_resize_regions' "$TMP/ssbuf/ss_resize_block.inc" || return 1
        grep -q 'ss_sizes_check(memn, vn, vsz)' native/runtime/savestate.c \
            && grep -q 'ss_resize_regions(memn, was, albw_mem_ss_resize)' native/runtime/savestate.c \
            || { echo "savestate.c: do_load must check and resize through ss_sizes_check / ss_resize_regions" >&2; return 1; }
        clang "${cf[@]}" -Werror -I"$TMP/ssbuf" native/runtime/test/ss_resize_test.c -o "$TMP/ss_resize_test_$m" || return 1
        "$TMP/ss_resize_test_$m" || return 1
        # the LSID section check (sdk/light.c), run before the game state is replaced (GitHub #119)
        { echo '#include <stdlib.h>'
          sed -n '/ALBW_LIGHT_SIDE_BEGIN/,/ALBW_LIGHT_SIDE_END/p' native/sdk/light.c
          sed -n '/ALBW_LIGHT_SSCHECK_BEGIN/,/ALBW_LIGHT_SSCHECK_END/p' native/sdk/light.c; } > "$TMP/ssbuf/light_ss_block.inc" || return 1
        grep -q 'int light_ss_check' "$TMP/ssbuf/light_ss_block.inc" || return 1
        clang "${cf[@]}" -Werror -I"$TMP/ssbuf" native/sdk/test/light_ss_check_test.c -o "$TMP/light_ss_check_test_$m" || return 1
        "$TMP/light_ss_check_test_$m" || return 1
        # savestate.c refuses a damaged renderer section before the write-back (GitHub #119)
        awk '/render_pool_check\(pool, pn\)/ { c = NR } /2\. write back/ { w = NR } END { exit !(c && w && c < w) }' \
            native/runtime/savestate.c || { echo "savestate.c: renderer section checks must run before the write-back" >&2; return 1; }
        # VRAM in save states (PR #152 D3): session-only unless VRAM is at its fixed address, the saved base
        # checked on load; Android's boot.c reserves the same fixed address gfx.c maps
        sed -n '/ALBW_SS_VRAM_BEGIN/,/ALBW_SS_VRAM_END/p' native/runtime/savestate.c > "$TMP/ssbuf/ss_vram_block.inc" || return 1
        grep -q 'ss_vram_base_check' "$TMP/ssbuf/ss_vram_block.inc" || { echo "savestate.c: no ALBW_SS_VRAM block" >&2; return 1; }
        clang "${cf[@]}" -Werror -I"$TMP/ssbuf" native/runtime/test/ss_vram_test.c -o "$TMP/ss_vram_test_$m" || return 1
        "$TMP/ss_vram_test_$m" || return 1
        grep -qE '^#define VRAM_BASE_ARM64 ALBW_A64_VRAM_BASE$' packaging/android/boot.c || { echo "boot.c: ARM64 VRAM reservation is not runtime/arm64_layout.h's ALBW_A64_VRAM_BASE" >&2; return 1; }
        # the ARM64 fixed layout (runtime/arm64_layout.h): clear of ART's regions in an app process, reserved by
        # boot.c at load and taken over by pmem.c (Pixel 8 Pro playtest, PR #152 D3). The layout uses the heap
        # spaces' growth-limit clamp, so the app must not ask for largeHeap.
        if [[ "$m" == 64 ]]; then
            sed -n '/ALBW_BOOT_RESERVE_BEGIN/,/ALBW_BOOT_RESERVE_END/p' packaging/android/boot.c > "$TMP/ssbuf/boot_reserve_block.inc" || return 1
            grep -q 'boot_reserve_arm64' "$TMP/ssbuf/boot_reserve_block.inc" || { echo "boot.c: no ALBW_BOOT_RESERVE block" >&2; return 1; }
            ! grep -q 'largeHeap' packaging/android/AndroidManifest.xml || { echo "AndroidManifest.xml: largeHeap puts ART on runtime/arm64_layout.h's ranges" >&2; return 1; }
            clang -m64 -std=gnu11 -O1 -Wall -Wextra -Werror -I"$TMP/ssbuf" native/runtime/test/arm64_layout_test.c \
                -o "$TMP/arm64_layout_test" || return 1
            "$TMP/arm64_layout_test" || return 1
        fi
        # a game thread with no fixed stack slot (os.c): low-memory stack on x86-64 (PR #152 review F2)
        sed -n '/ALBW_OS_FALLBACK_BEGIN/,/ALBW_OS_FALLBACK_END/p' native/sdk/os.c > "$TMP/ssbuf/os_fallback_block.inc" || return 1
        grep -q 'os_fallback_thread_create' "$TMP/ssbuf/os_fallback_block.inc" || { echo "os.c: no ALBW_OS_FALLBACK block" >&2; return 1; }
        clang "${cf[@]}" -Werror -I"$TMP/ssbuf" native/sdk/test/os_fallback_test.c native/runtime/lowmem.c -lpthread \
            -o "$TMP/os_fallback_test_$m" || return 1
        "$TMP/os_fallback_test_$m" || return 1
        clang "${cf[@]}" -Werror native/runtime/test/ss_romfs_test.c -o "$TMP/ss_romfs_test_$m" || return 1
        "$TMP/ss_romfs_test_$m" || return 1
        resolve_sdl_cflags "$m"
        clang "${cf[@]}" "${SDL_CFLAGS[@]}" -fms-extensions -ffunction-sections -fdata-sections -Wl,--gc-sections \
            native/arabic/state_test.c native/sdk/fs.c native/runtime/pmem.c -o "$TMP/arabic_state_$m" || return 1
        "$TMP/arabic_state_$m" || return 1
        # translation files made for the other release (sdk/region_sarc.c)
        clang "${cf[@]}" native/sdk/test/region_sarc_test.c native/sdk/region_sarc.c native/arabic/archive.c native/assets/yaz0.c \
            -lz -o "$TMP/region_sarc_$m" || return 1
        "$TMP/region_sarc_$m" || return 1
        # the American ROM: detection, US_ folders, states kept apart from the European ROM's (sdk/rom_region.c)
        clang "${cf[@]}" "${SDL_CFLAGS[@]}" -fms-extensions -ffunction-sections -fdata-sections -Wl,--gc-sections \
            native/sdk/test/rom_usa_test.c native/sdk/fs.c native/runtime/pmem.c -o "$TMP/rom_usa_$m" || return 1
        rm -rf "$TMP/rom_usa_dir_$m"; mkdir "$TMP/rom_usa_dir_$m" || return 1
        "$TMP/rom_usa_$m" "$TMP/rom_usa_dir_$m" || return 1
        # which of the player's translation files are used, and from which folder (files_lang_root, vrom_walk_locked)
        clang "${cf[@]}" "${SDL_CFLAGS[@]}" -Wno-unused-function -fms-extensions -ffunction-sections -fdata-sections -Wl,--gc-sections \
            native/sdk/test/files_lang_test.c native/runtime/pmem.c -o "$TMP/files_lang_$m" || return 1
        rm -rf "$TMP/files_lang_dir_$m"; mkdir "$TMP/files_lang_dir_$m" || return 1
        "$TMP/files_lang_$m" "$TMP/files_lang_dir_$m" || return 1
        # the save-state folder: states (European ROM) / states-usa (American ROM), ALBW_STATE_DIR first, portable
        # mode (entry.c albw_portable_dirs, cut out between its markers) moves both, made at the first save (PR #168 G1)
        rm -rf "$TMP/state_dir_$m"; mkdir -p "$TMP/state_dir_$m/inc" "$TMP/state_dir_$m/run" || return 1
        sed -n '/ALBW_PORTABLE_DIRS_BEGIN/,/ALBW_PORTABLE_DIRS_END/p' native/runtime/entry.c > "$TMP/state_dir_$m/inc/portable_dirs_block.inc" || return 1
        grep -q 'static void albw_portable_dirs(void)' "$TMP/state_dir_$m/inc/portable_dirs_block.inc" ||
            { echo "entry.c: albw_portable_dirs not found between ALBW_PORTABLE_DIRS_BEGIN / _END" >&2; return 1; }
        clang "${cf[@]}" -Werror -I"$TMP/state_dir_$m/inc" native/runtime/test/state_dir_test.c -o "$TMP/state_dir_test_$m" || return 1
        "$TMP/state_dir_test_$m" "$TMP/state_dir_$m/run" 2>/dev/null || return 1
        # its mkdirs as the Windows build compiles it: '\' separators, drives, UNC shares, a file in the way (F3)
        clang "${cf[@]}" -Werror -Wno-unused-function native/runtime/test/state_dir_win_test.c \
            -o "$TMP/state_dir_win_test_$m" || return 1
        "$TMP/state_dir_win_test_$m" || return 1
        # the same through the game's lookup (savestate.c albw_ss_slot_path on fs.c's albw_rom_usa, made-up ROM
        # headers), one fresh process per case: first and later lookup, nothing made before a save (PR #168 F5).
        # (run.sh leaving the folder to the game: tools/tests/run_sh_region_test.sh, STATES= in every case)
        clang "${cf[@]}" "${SDL_CFLAGS[@]}" -Wno-unused-function -Wno-pointer-bool-conversion -fms-extensions \
            -ffunction-sections -fdata-sections -Wl,--gc-sections native/runtime/test/ss_slot_path_test.c \
            native/sdk/fs.c native/runtime/pmem.c -lz -lpthread -o "$TMP/ss_slot_path_test_$m" || return 1
        rm -rf "$TMP/ss_slot_path_$m"; mkdir "$TMP/ss_slot_path_$m" || return 1
        "$TMP/ss_slot_path_test_$m" "$TMP/ss_slot_path_$m" 2>/dev/null || return 1
        # save files: backups, repair, no reset over existing saves (GitHub #139, sdk/save_guard.h)
        clang "${cf[@]}" "${SDL_CFLAGS[@]}" -DSG_READ_TRIES=2 -Wno-unused-function -fms-extensions -ffunction-sections -fdata-sections -Wl,--gc-sections \
            native/sdk/test/save_guard_test.c native/sdk/fs.c native/runtime/pmem.c -o "$TMP/save_guard_$m" || return 1
        rm -rf "$TMP/saves_$m"; mkdir "$TMP/saves_$m" || return 1
        "$TMP/save_guard_$m" "$TMP/saves_$m" || return 1
        # --defsym aliases take their function's size, not the padding span (GitHub #79); a
        # misaligned typed access traps (the SYMS trailer is unaligned)
        clang "${cf[@]}" -Werror -fsanitize=alignment -fsanitize-trap=alignment \
            native/runtime/test/ss_convert_test.c -o "$TMP/ss_convert_test_$m" || return 1
        "$TMP/ss_convert_test_$m" || return 1
        # symbol tables are read entry by entry with memcpy (sym_in): no byte pointer cast to
        # Elf32_Sym * (the state's SYMS trailer is unaligned)
        if clang "${cf[@]}" -Wcast-align -c native/runtime/ss_convert.c -o "$TMP/ss_convert_ca_$m.o" 2>&1 \
                | grep -F "to 'const Elf32_Sym *' increases required alignment"; then
            echo "ss_convert.c: a byte pointer cast to Elf32_Sym * (read the entries with sym_in)" >&2
            return 1
        fi
    done
}

# --- 5b. Decomp snapshot tools (no ROM, no build, no compiler) ---
# pointer-to-member calls (tools/pmf_call_fix.py and its wiring into build_decomp / export_snapshot),
# the `lv[0]` + float-dummy-argument stack-argument scanner, and the gate on decomp/ itself: no raw
# `->*` / `.*` in a compiled matched C++ source (headers: rewritable at build time), no
# V4_NOT_FUNCTIONS address in decomp/jobs.json, no live stack-argument hazard
suite_snapshot_hygiene() {
    python3 tools/tests/pmf_snapshot_test.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]] || return 1
    python3 tools/tests/snapshot_hygiene.py || return 1
    python3 tools/tests/stack_arg_hazard.py || return 1
    # save-stated sdk objects hold no cached environment switch (#126 review, finding 5)
    local m
    local -a SDL_CFLAGS=()
    for m in "${ARCHES[@]}"; do
        resolve_sdl_cflags "$m"
        bash tools/tests/sdk_env_statics_test.sh -m"$m" "${SDL_CFLAGS[@]}" || return 1
    done
}

# --- 5c. GitHub #64: export_snapshot --ghidra-alt, build_decomp --snapshot fallback selection ---
suite_ghidra_alt() {
    python3 tools/tests/ghidra_alt_test.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]]
}

# --- 5c2. snapshot build safety nets: x86-64 operator new size rewrite (declarations only, line endings
# kept, includers of rewritten headers rebuilt), no function pointer to a switch-case fragment
# (tools/gen_data.py), sret calls into Ghidra / native callees (tools/matched_abi.py) ---
suite_decomp_tools() {
    python3 tools/tests/decomp_tools_test.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]]
}

# --- 5c3. incremental-build caches: invalidation rules of tools/buildcache.py, build_decomp's JobCache
# (headers, native/albw_native.h, flags, addresses, scripts, compiler), link.sh's native objects (command
# records) and cached steps (their keys name every script they run), extract_code's ROM key ---
suite_build_cache() {
    python3 tools/tests/build_cache_test.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]]
}

# --- 5c4. the experimental Android ARM64 build's tools (tools/arm64): layout bridge rebuild rules (content,
# LLVM release), link.py retry records, the bridge's golden IR when the pinned LLVM is installed ---
suite_arm64_tools() {
    python3 tools/tests/arm64_tools_test.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]] || return 1
    # both link paths (tools/link.sh, tools/arm64/link.py) take the forbidden-stub list, the never_blocks
    # check and the fall-through scan from one source each
    python3 tools/tests/link_checks_test.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]]
}

# --- 5d. tools/ctor_sweep.py literal-pool parser (no capstone, no ROM) ---
suite_ctor_sweep() {
    python3 tools/tests/test_ctor_sweep.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]]
}

# --- 5e. tools/indirect_args_scan.py: reaching argument writes across blocks, per-offset pairing
# (BOOT_LOG 228; no ROM, no build, no disassembler) ---
suite_indirect_args() {
    python3 tools/tests/test_indirect_args_scan.py 2>&1 | tail -4
    [[ ${PIPESTATUS[0]} -eq 0 ]]
}

# --- 6. native/core tests ---
suite_core() {
    if [[ "$NO_32BIT" != 1 ]]; then
        bash native/core/test/run_tests.sh
        return $?
    fi
    local C=native/core
    local FLAGS=(-m64 -fms-extensions -std=gnu11 -O2 -msse2 -mfpmath=sse -ffp-contract=off -fno-strict-aliasing
                 -Wall -Wextra -Wno-unused-parameter -Inative/include -Inative/gameplay -I"$C" -I"$C/test"
                 -Inative/gameplay/test -I../albw-decomp-ai/shared/include)
    local f t name srcs
    for f in "$C"/*.c; do
        clang "${FLAGS[@]}" -Werror -c "$f" -o "$TMP/core64.o" || return 1
    done
    for t in "$C"/test/*_test.c; do
        name=$(basename "$t" .c)
        srcs=$(sed -n 's,^// SOURCES:,,p' "$t" | head -1 | tr -d '\r')
        clang "${FLAGS[@]}" -no-pie -fno-pic "$t" $(for s in $srcs; do echo "$C/$s"; done) \
            -lm -o "$TMP/$name" || return 1
        "$TMP/$name" || return 1
    done
}

# --- 7. native/framework tests (with albw_dbg_player stub for func_002D55D0.c) ---
suite_framework() {
    printf 'void *albw_dbg_player = 0;\n' > "$TMP/framework_stub.c"
    local m
    for m in "${ARCHES[@]}"; do
        local X=()
        [[ "$m" == 64 ]] && X=(-fms-extensions)
        clang -m"$m" "${X[@]}" -no-pie -fno-pic -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
            -msse2 -mfpmath=sse -ffp-contract=off -fno-strict-aliasing -Inative/include -Inative/framework \
            -Inative/gameplay/test native/framework/test/framework_test.c native/framework/func_*.c \
            "$TMP/framework_stub.c" -o "$TMP/framework$m" || return 1
        "$TMP/framework$m" || return 1
    done
}

# --- 8. native/gameplay tests ---
suite_gameplay() {
    if [[ "$NO_32BIT" != 1 ]]; then
        bash native/gameplay/test/run_tests.sh
        return $?
    fi
    local G=native/gameplay
    local SRC=("$G/test/test_math.c") a
    for a in 00115C54 00115C70 00115C8C 00115D70 00115D88 00115DAC 00115E10 00115DC8 00115C14 00115B68 \
             00115CA8 00115074 00115CE4 00115D18 001157FC 00114E74 0011549C 0011593C 001119F4 00115154 \
             004904CC 004905E0 0068C690 004D80A4 003E183C 00491E80 00491624 00490628; do
        SRC+=("$G/func_$a.c")
    done
    clang -m64 -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off \
        -Inative/include -I../albw-decomp-ai/shared/include "${SRC[@]}" -lm -o "$TMP/test_math64" || return 1
    "$TMP/test_math64" || return 1
    run_gp64() {
        local name=$1; shift
        clang -m64 -fms-extensions -no-pie -fno-pic -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
            -msse2 -mfpmath=sse -ffp-contract=off -Inative/include -I"$G" -I"$G/test" \
            -I../albw-decomp-ai/shared/include "$@" -lm -o "$TMP/${name}64" || return 1
        "$TMP/${name}64" || return 1
    }
    run_gp64 player "$G/test/player_test.c" "$G/func_004CEAF0.c" "$G/func_0053EDD8.c" "$G/func_004C1388.c" "$G/func_002917AC.c" || return 1
    run_gp64 collision "$G/test/collision_test.c" "$G/func_0042DA98.c" "$G/func_0042D8F4.c" "$G/func_0042CF00.c" || return 1
    run_gp64 residual "$G/test/residual_test.c" "$G/func_0051D2F4.c" "$G/func_00581A18.c" "$G/func_00115960.c" "$G/func_0051E5F8.c" || return 1
    run_gp64 kcl_box "$G/test/kcl_box_test.c" "$G/func_0042EFB0.c" "$G/func_0043081C.c" "$G/func_004317D4.c" || return 1
    run_gp64 knockback "$G/test/knockback_test.c" "$G/func_002B0D7C.c" "$G/func_002AD8A0.c" "$G/func_002AEA54.c" \
        "$G/func_002AF4DC.c" "$G/func_002AF59C.c" "$G/func_002AE9F8.c" "$G/func_002ADF60.c" "$G/func_002ACBAC.c" \
        "$G/func_002B1710.c" "$G/func_002AEA9C.c" "$G/func_002AF624.c" "$G/func_002AE1BC.c" "$G/func_002AE214.c" || return 1
    run_gp64 sweep "$G/test/sweep_test.c" "$G/func_004A7620.c" "$G/func_004A9F98.c" "$G/func_00115C54.c" \
        "$G/func_00115C70.c" "$G/func_00115D70.c" || return 1
    run_gp64 wall "$G/test/wall_test.c" "$G/func_0038E13C.c" "$G/func_0038EA34.c" "$G/func_0038E8C8.c" \
        "$G/func_00115C54.c" "$G/func_00115C70.c" "$G/func_00115D70.c" "$G/func_00115DC8.c" || return 1
    run_gp64 action "$G/test/action_test.c" "$G/func_002908B8.c" || return 1
    run_gp64 notice "$G/test/notice_test.c" native/compilefix/func_00339B54.c || return 1
    run_gp64 tanf -Inative/robust "$G/test/tanf_test.c" native/compilefix/func_00591804.c native/robust/func_005919C4.c || return 1
    run_gp64 selector383 -Idecomp/include "$G/test/selector383_test.c" native/compilefix/func_00383DF8.c || return 1
    run_gp64 argorder -Idecomp/include "$G/test/argorder_test.c" native/compilefix/func_002A52D8.c \
        native/compilefix/func_00109D78.c || return 1
    run_gp64 selfret161 "$G/test/selfret161_test.c" native/compilefix/func_00161178.c || return 1
    # the decomp sources through tools/ptr32.py --native, as tools/link64.sh (run_tests.sh P32=1)
    local P=$TMP/p32 f SRC=()
    mkdir -p "$P"
    for f in native/compilefix/func_003103B4.c native/robust/func_00625804.c native/robust/func_0060BC9C.c \
             native/robust/func_0063A680.c; do
        python3 tools/ptr32.py --native "$f" "$P/$(basename "$f")" || return 1
        SRC+=(-I"$(dirname "$f")" "$P/$(basename "$f")")
    done
    run_gp64 indirect_args -Idecomp/include -include native/include/gptr.h "$G/test/indirect_args_test.c" "${SRC[@]}" || return 1
    python3 tools/ptr32.py --native native/game/func_002FF4C0.c "$P/func_002FF4C0.c" || return 1
    run_gp64 rtclear -Idecomp/include -include native/include/gptr.h -Inative/game "$G/test/rtclear_test.c" \
        "$P/func_002FF4C0.c" || return 1
}

# --- 9. native/hot tests ---
suite_hot() {
    if [[ "$NO_32BIT" != 1 ]]; then
        bash native/hot/test/run_tests.sh
        return $?
    fi
    local H=native/hot G=native/gameplay
    run_hot64() {
        local name=$1; shift
        clang -m64 -fms-extensions -no-pie -fno-pic -O2 -std=gnu11 -Wall -Wno-unused-function \
            -msse2 -mfpmath=sse -ffp-contract=off -fno-strict-aliasing -Inative/include \
            -I"$H" -I"$H/test" "$@" -lm -o "$TMP/hot_${name}64" || return 1
        "$TMP/hot_${name}64" || return 1
    }
    run_hot64 anim "$H/test/anim_test.c" "$H/func_002317C0.c" "$H/func_002313DC.c" "$H/func_00231524.c" \
        "$H/func_0016773C.c" "$H/func_0016A2FC.c" "$H/func_0016898C.c" "$H/func_00169A80.c" || return 1
    run_hot64 actor "$H/test/actor_test.c" "$H/func_004C03B8.c" "$H/func_004D838C.c" "$H/func_004F5588.c" \
        "$H/func_004CEA18.c" "$H/func_005826A4.c" "$H/func_00581D60.c" "$H/func_0012C790.c" "$H/func_004F70A8.c" \
        "$G/func_00115C54.c" "$G/func_00115C70.c" "$G/func_00115D70.c" "$G/func_00115DAC.c" || return 1
    run_hot64 misc2 "$H/test/misc2_test.c" "$H/func_00352210.c" "$H/func_004FABDC.c" "$H/func_004FC07C.c" \
        "$H/func_004C01E4.c" "$H/func_004356B4.c" "$H/func_0054DDF4.c" "$H/func_00521078.c" "$H/func_004C07D8.c" \
        "$H/func_0034C8F0.c" "$H/func_004C0350.c" \
        "$H/func_0056D40C.c" "$H/func_0058ACC8.c" "$H/func_0051CF68.c" "$H/func_00166150.c" "$H/func_0017222C.c" \
        "$H/func_002973C4.c" "$H/func_0048F288.c" || return 1
}

# --- native/audio: mixer guards (no SDL; mixer.c + fx.c) ---
suite_audio() {
    local A=native/audio arch
    for arch in "${ARCHES[@]}"; do
        clang -m"$arch" -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Werror \
            "$A/test/mixer_nonfinite_test.c" "$A/mixer.c" "$A/fx.c" -lm -lpthread \
            -o "$TMP/mixer_nonfinite$arch" || return 1
        "$TMP/mixer_nonfinite$arch" || return 1
    done
}

# --- 10. native/refs/lms tests ---
suite_lms() {
    if [[ "$NO_32BIT" != 1 ]]; then
        bash native/refs/lms/test/run_tests.sh
        return $?
    fi
    local L=native/refs/lms
    local FLAGS=(-m64 -fms-extensions -std=gnu11 -O2 -msse2 -mfpmath=sse -ffp-contract=off -fno-strict-aliasing
                 -Wall -Wextra -Wno-unused-parameter -Inative/include -Inative/core -Inative/gameplay
                 -Inative/gameplay/test -I"$L")
    local f
    for f in "$L"/func_*.c; do
        clang "${FLAGS[@]}" -Werror -c "$f" -o "$TMP/lms64.o" || return 1
    done
    clang "${FLAGS[@]}" -no-pie -fno-pic "$L/test/lms_test.c" "$L"/func_*.c -o "$TMP/lms64" || return 1
    "$TMP/lms64" || return 1
}

run_suite "check_arm_ptrs" suite_arm_ptrs
run_suite "scripts_and_metadata" suite_scripts_and_metadata
run_suite "render_standalone (spec_key, prog_cache, fogcmd, interp, fraglight_lut, render_shadow, interp_sandbox, texpack_async)" suite_render_standalone
run_suite "platform_standalone (render_early, pacing, perfstats, update_ui, update_flow, update_install, rumble, readback)" suite_platform_standalone
run_suite "linux_launch (GL symbol export / LD_PRELOAD interposition #82, video driver retry #81, AppImage update)" suite_linux_launch
run_suite "layout (layout.cfg, window geometry)" suite_layout
run_suite "qt_c_compile (fe_gl, fe_plat, input_no_rumble)" suite_qt_c_compile
run_suite "runtime_ss_compile (savestate, ss_convert, ss_romfs_test, ss_convert_test #79, state_dir_test, state_dir_win_test, ss_slot_path_test, Elf32_Sym cast check)" suite_runtime_ss_compile
run_suite "snapshot_hygiene (pmf_call_fix, raw PMF in matched C++, V4_NOT_FUNCTIONS, lv[0] stack args, sdk env statics)" suite_snapshot_hygiene
run_suite "ghidra_alt (--ghidra-alt export, snapshot fallback #64)" suite_ghidra_alt
run_suite "decomp_tools (operator new size, gen_data not-functions, matched_abi sret calls)" suite_decomp_tools
run_suite "build_cache (incremental-build cache invalidation: content keys, headers, flags, tools)" suite_build_cache
run_suite "arm64_tools (layout bridge rebuild rules, link.py retry records, golden IR, shared link checks)" suite_arm64_tools
run_suite "ctor_sweep (pc-relative literal-pool loads)" suite_ctor_sweep
run_suite "indirect_args (indirect_args_scan.py CFG reaching writes, BOOT_LOG 228)" suite_indirect_args
run_suite "native/core" suite_core
run_suite "native/framework" suite_framework
run_suite "native/gameplay" suite_gameplay
run_suite "native/hot" suite_hot
run_suite "native/refs/lms" suite_lms
run_suite "native/audio (mixer_nonfinite: NaN voice volume / gains, user crackle 2026-12-10)" suite_audio

# Optional differential tests requiring build/decomp/shared/include and git history at fed0c5f3.
if [[ "$NO_32BIT" != 1 && -d build/decomp/shared/include ]] && \
   git cat-file -e fed0c5f3:native/gameplay/func_002900EC.c 2>/dev/null; then
    run_suite "tools/tests/link_walk_test" bash tools/tests/link_walk_test.sh
    run_suite "tools/tests/view_projection_test" bash tools/tests/view_projection_test.sh
else
    echo "[SKIP] tools/tests/{link_walk,view_projection}_test.sh (requires -m32, build/decomp/shared/include, and fed0c5f3)"
fi

echo "----------------------------------------"
echo "host tests summary: $PASS passed, $FAIL failed (arches: ${ARCHES[*]})"
[[ $FAIL -eq 0 ]]
