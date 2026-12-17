#!/usr/bin/env python3
"""Native build of the decompiled game code (steps 1-2 of README).

  python3 tools/build_decomp.py [--decomp ../albw-decomp-ai] [--jobs N] [--only ADDR,...]

1. Copies the decomp's src/ and shared/include/ into build/decomp/ with native-portability
   rewrites (armcc inline-asm scheduling hacks dropped, register pinning dropped, TLS reads
   turned into albw_tls()). The decomp repository itself is never modified.
2. Compiles every source that holds a function (matched first, else Ghidra-derived) with clang
   for 32-bit x86, one object per source.
3. Normalises symbols in each object (llvm-objcopy):
   - every global the object defines becomes local, except its own function(s), which are
     exported under the canonical name func_<USA ADDR>;
   - references to other functions under any address-bearing name (FUN_0010abcd,
     func_0x0010abcd, f_0010ABCD, ...) are renamed to func_<ADDR>;
   - references to data under any address-bearing name become data_<ADDR>.
   Result: one definition per function, one name per function and per datum.
4. Writes build/decomp/report.json and prints the link picture (duplicates, unresolved).
"""
import argparse
import collections
import concurrent.futures as cf
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import platform
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # noqa: E402
from albw_jobs import albw_jobs  # noqa: E402
import buildcache  # noqa: E402
import pmf_call_fix  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "decomp")
TARGET = "i686-linux-gnu"
# the float model per target = the 3DS VFP (native/gameplay/AUDIT.md): IEEE single precision (on i686
# in SSE registers, no x87 excess precision, on ARM the VFP itself), no FMA contraction (vmla is
# unfused). armhf: ARMv8 in AArch32 (the AYN Thor runs it), char stays signed as on i686, the build the port is tested with.
FPFLAGS = ["-msse2", "-mfpmath=sse", "-ffp-contract=off"]
ARM_FLAGS = ["-march=armv8-a", "-mfpu=neon-fp-armv8", "-mfloat-abi=hard", "-fsigned-char", "-ffp-contract=off"]
# android: 32-bit ARM Android (armeabi-v7a), built HARD-float like armhf (the game's own ABI: Ghidra's
# prototypes rely on floats travelling in VFP registers, e.g. a float result left in s0 by a function
# declared void). clang refuses -mfloat-abi=hard for an Android triple, so the generic ARM Linux triple
# with the NDK's headers; calls into Android's soft-float libraries go through thunks (tools/hf_thunks.py)
# or pcs("aapcs") declarations (SDL, OpenGL). ARMv8 in AArch32: every Android device that runs 32-bit apps.
NDK = os.environ.get("ANDROID_NDK_HOME") or os.path.join(os.path.expanduser("~"), "Android", "Sdk", "ndk", "30.0.14904198")
ANDROID_API = "24"
_NDK_HOST = "darwin-x86_64" if platform.system() == "Darwin" else "linux-x86_64"
_NDK_SYSROOT = os.path.join(NDK, "toolchains", "llvm", "prebuilt", _NDK_HOST, "sysroot")
ANDROID_TARGET = "armv7a-linux-gnueabihf"
ANDROID_FLAGS = ["-march=armv8-a", "-mfpu=neon-fp-armv8", "-mfloat-abi=hard", "-fsigned-char", "-ffp-contract=off",
                 "-fPIC", "-femulated-tls", "-D__ANDROID__", "-D__ANDROID_API__=" + ANDROID_API, "-D__ANDROID_MIN_SDK_VERSION__=" + ANDROID_API,
                 "--sysroot=" + _NDK_SYSROOT, "-isystem", os.path.join(_NDK_SYSROOT, "usr", "include", "arm-linux-androideabi")]
ARM64_BRIDGE = None   # --arch android-arm64: the layout bridge executable (tools/arm64/compile.py build_bridge)
# --arch android-arm64: what else makes an object besides the compile command and the source (JobCache
# key): the bridge's source, the in-place source rewrites, the bridge's build rules; and the backend
ARM64_KEY_FILES = tuple(os.path.join(os.path.dirname(os.path.abspath(__file__)), "arm64", f)
                        for f in ("layout_bridge.cpp", "source_fixes.py", "compile.py"))
ARM64_LLC = "llc"     # the llc next to the clang that builds the IR (main())
ARCH64 = False  # --arch x86_64 (build/decomp64): low-4GB mode, see native/64BIT.md
COMPAT = os.path.join(ROOT, "native", "albw_native.h")

# ------------------------------------------------------------------ rewrites
RE_TLS = re.compile(r"__asm\s*\{\s*mrc\s+p15\s*,\s*0\s*,\s*(\w+)\s*,\s*c13\s*,\s*c0\s*,\s*3\s*\}")
RE_ASM_BLOCK = re.compile(r"__asm\s*\{[^{}]*\}")
RE_REG_PIN = re.compile(r"__asm\s*\(\s*\"r\d+\"\s*\)")
# the size parameter of an operator new / new[] declaration or definition typed with the 3DS's 32-bit
# size type (`unsigned [int]`, `int unsigned`, `u32`, `uint32_t`, `const` before or after): requires
# the `void *` return type (optional `Class::` qualifier) so call expressions like
# `::operator new(u32, p)` or `operator new(u32(n))` never match, and never `unsigned long` /
# `short` / `char`. Matched against a masked text (op_new_size: comments and literals blank).
RE_OP_NEW = re.compile(
    r"\bvoid\s*\*\s*(?:[A-Za-z_]\w*\s*::\s*)*operator\s+new\s*(?:\[\s*\]\s*)?\(\s*"
    r"(?P<type>(?:const\s+)?(?:unsigned(?:\s+const)?(?:\s+int)?|int(?:\s+const)?\s+unsigned|u32|uint32_t)\b(?:\s+const\b)?)"
    r"(?=\s*[,)]|\s*(?!(?:const|int|long|short|char|signed|unsigned)\b)[A-Za-z_]\w*\s*(?:[,)=]|\[))"
)
RE_SIZE_TOK = re.compile(r"\b(?:unsigned|int|u32|uint32_t)\b")


def _replace_op_new_type(seg, mseg):
    """Replace the 1-2 size-type tokens inside seg (located via masked mseg) with __SIZE_TYPE__,
    keeping const, comments, and embedded newlines (including CRLF) intact."""
    toks = list(RE_SIZE_TOK.finditer(mseg))
    out = seg
    if len(toks) == 2:
        s, e = toks[1].span()
        ls = s
        while ls > 0 and out[ls - 1] in " \t":
            ls -= 1
        if ls < s and (ls == 0 or out[ls - 1] != "\n"):
            s = ls
        out = out[:s] + out[e:]
    s, e = toks[0].span()
    return out[:s] + "__SIZE_TYPE__" + out[e:]


def op_new_size(text):
    """(text with every RE_OP_NEW size type made __SIZE_TYPE__ (const, comments and newlines kept),
    number of rewrites); comments and string / character literals are never touched."""
    if "operator" not in text:
        return text, 0
    masked = pmf_call_fix.mask_source(text)
    spans = [m.span("type") for m in RE_OP_NEW.finditer(masked)]
    for a, b in reversed(spans):
        text = text[:a] + _replace_op_new_type(text[a:b], masked[a:b]) + text[b:]
    return text, len(spans)
RE_HEX_E = re.compile(r"(0[xX][0-9a-fA-F]*[eE])([+-])")


RE_GARBLED_RETURN = re.compile(r"#define (\w+) \(\*\(return \*\)\(albw_frame \+ 0x[0-9a-f]+\)\)")
# the same for an array local: `return local_8[0];` -> `#define local_8 ((return *)(albw_frame + K))`
# (4 functions, all `[0]` in the Ghidra dump: 0048A16C file GetSize returned garbage, so the
# attract demo's Demo10 table was allocated with a bogus size, boot stop 97)
RE_GARBLED_RETURN_ARRAY = re.compile(r"#define (\w+) \(\(return \*\)\(albw_frame \+ 0x[0-9a-f]+\)\)")


# Callee names in the Ghidra dump that come from wrong "sure": false entries of eu_usa_map.json:
# the project names each EU function func_<USA> by the map, so a wrong entry makes every
# Ghidra-derived call of that EU function call another USA function (boot stop 105: EU 0036161C,
# a getter `return this->m10->m610`, is USA 00361640 by the code (EU = USA - 0x24 through the
# block, checked against the matched/templater sources), but the map says USA 0036167C, whose
# matched source returns 1). Only Ghidra-derived text: matched and native sources use real names.
GHIDRA_NAME_FIXES = {
    "func_0036167C": "func_00361640",  # EU 0036161C getter m10->m610
    "func_0036166C": "func_00361634",  # EU 00361610 setter m10->m6C5 = v
}
# EU/USA map fix integration (PLAN "EU/USA map fix: integration", BOOT_LOG 119): the map audit
# (albw-decomp-ai 7b09bf84) moved 240 entries after the Ghidra project was named from the old map.
# tools/ghidra_name_fixes.json (80 entries, includes the two above) renames the old-map names in
# RAW Ghidra text, in one simultaneous pass, BEFORE FUN_<EU> -> func_<USA> (which yields correct
# names); matched / native sources use real names and are not touched. Files carrying the
# `// MAPFIX` line (build/ghidra_mapfix: fresh dumps of the corrected EU starts) have them applied.
_NF_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ghidra_name_fixes.json")
GHIDRA_NAME_FIXES.update(json.load(open(_NF_PATH)) if os.path.exists(_NF_PATH) else {})
RE_GHIDRA_NAME_FIX = re.compile(r"\b(%s)\b" % "|".join(sorted(GHIDRA_NAME_FIXES)))
MAPFIX_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "ghidra_mapfix")
MAPFIX_MARK = "// MAPFIX-INTEGRATED v1"   # first line of converted sources made after the integration


def asm_semantic(path):
    """True when a matched source has an armcc `__asm { }` block that computes something: rewrite()
    strips the blocks (RE_ASM_BLOCK), which is right for no-ops (nop, `moveq x, x` scheduling pins,
    mcr p15 barriers) but leaves the result of a real instruction unset (00564908's
    `add entry, base, k, lsl #2`: the emitter-set name search read an uninitialised pointer, so
    no particle effect was ever created, BOOT_LOG 120). Such sources fall back to Ghidra."""
    try:
        text = open(path, encoding="utf-8", errors="replace").read()
    except OSError:
        return False
    for blk in RE_ASM_BLOCK.findall(text):
        for ins in re.split(r"[;\n]", blk[blk.index("{") + 1:-1]):
            w = ins.replace(",", " ").split()
            if not w:
                continue
            op = w[0].lower()
            if op == "nop" or op in ("mcr", "mrc"):
                continue
            if op.startswith("mov") and len(w) == 3 and w[1] == w[2]:
                continue
            return True
    return False


def ghidra_name_fix(text):
    """Old-map names in raw Ghidra text -> right names (one pass; skips MAPFIX dumps)."""
    if "// MAPFIX:" in text[:400]:
        return text
    return RE_GHIDRA_NAME_FIX.sub(lambda m: GHIDRA_NAME_FIXES[m.group(1)], text)


# Ghidra sometimes "writes back" a literal-pool constant it had loaded into a register
# (`uVar2 = DAT_003f06a8; ... DAT_003f06a8 = uVar2;`): the ARM never stores into its code, but the
# build places pool words in read-only data, so the store faulted (003F0080, the particle draw
# setup, BOOT_LOG 120). A bare assignment to a code-range DAT_ word keeps only its value.
RE_POOL_WRITE = re.compile(r"(?<![\w*&.>])(_?DAT_00(?:1[0-9a-f]|[2-5][0-9a-f]|6[0-8])[0-9a-f]{4})\s*=(?!=)")


# The stack-layout pass reads a continuation line `local_X * local_X;` (the end of a product
# wrapped by Ghidra) as the declaration `T *name;` and turns it into a frame macro whose type is the
# name itself, `#define local_X (*(local_X * *)(albw_frame + K))` (001EA96C, BOOT_LOG 120): restore it
RE_GARBLED_PRODUCT = re.compile(r"#define (\w+) \(\*\(\1 \* \*\)\(albw_frame \+ 0x[0-9a-f]+\)\)")


def rewrite(text):
    text = RE_POOL_WRITE.sub("(void)", text)
    text = RE_GARBLED_PRODUCT.sub(r"\1 * \1;", text)
    # the stack-layout pass of the converter turns `return local_c;` into a bogus macro
    # `#define local_c (*(return *)(albw_frame + K))` (21 functions): restore the return
    text = RE_GARBLED_RETURN.sub(r"return \1;", text)
    text = RE_GARBLED_RETURN_ARRAY.sub(r"return \1[0];", text)
    text = RE_TLS.sub(r"\1 = albw_tls();", text)
    text = RE_ASM_BLOCK.sub("", text)
    text = RE_REG_PIN.sub("", text)
    text = RE_HEX_E.sub(r"\1 \2 ", text)
    # armcc's size_t is unsigned int; operator new must take the host size_t (same type on i386)
    text = op_new_size(text)[0]
    return text


# A call statement on its own line: direct (func_<ADDR>(...)) or through a function pointer
# ((**(code **)(...))(...)). [^;] spans Ghidra's wrapped argument lines.
_CALL_STMT = r"((?:func_([0-9A-F]{8})|\(\*+\(code \*+\)[^;]*?\))\((?:[^;])*?\));"
RE_CALL_THEN_RETURN = re.compile(r"(\n[ \t]+)" + _CALL_STMT + r"\s*\n[ \t]+return;")
RE_CALL_AT_END = re.compile(r"(\n[ \t]+)" + _CALL_STMT + r"(\s*\n\}\s*)$")


RE_VCALL_NOARGS = re.compile(r"\(\*\*\(code \*\*\)\(\*([^;{}]*?) \+ (0x[0-9a-f]+|\d+)\)\)\(\)")
RE_VCALL_STACK_NOARGS = re.compile(r"\(\*\*\(code \*\*\)\(((?:local|uStack|puStack)_[0-9a-f]+) \+ (0x[0-9a-f]+|\d+)\)\)\(\)")
RE_VCALL0_NOARGS = re.compile(r"\(\*\*\(code \*\*\)\*([A-Za-z_]\w*)\)\(\)")


def virtual_this(text):
    """Virtual calls Ghidra printed with no arguments: `(**(code **)(*OBJ + K))()`. On ARM the
    object whose vtable is read is passed as `this` in r0 (it was already in r0, e.g. the
    previous call's result, so Ghidra did not list it). Pass OBJ explicitly; for stack-allocated
    objects whose first field was split into `local_X`, pass `&local_X`. Any further
    register arguments stay lost (those calls need a hand rewrite)."""
    def fix(m):
        obj = m.group(1)
        if obj.count("(") != obj.count(")"):
            return m.group(0)
        return "(**(code **)(*%s + %s))(%s)" % (obj, m.group(2), obj)
    text = RE_VCALL_NOARGS.sub(fix, text)
    text = RE_VCALL_STACK_NOARGS.sub(r"(**(code **)(\1 + \2))(&\1)", text)
    return RE_VCALL0_NOARGS.sub(lambda m: "(**(code **)*%s)(%s)" % (m.group(1), m.group(1)), text)


RE_ARGCOUNT = re.compile(r"too (?:many|few) arguments to function call")
RE_CF_ERR = re.compile(r"operand of type '(?:float|double)' cannot be cast to a pointer type|pointer cannot be cast to type 'float'|"
                       r"statement requires expression of integer type \('[^']*\*'")
RE_DIAG = re.compile(r"^(.+?):(\d+):(\d+):((?:\{\d+:\d+-\d+:\d+\})*):?\s*(error|warning): (.*)$", re.M)


def _cf_operand(text, i):
    """(start, end) of the unary expression at text[i] (import_ghidra._operand)."""
    import importlib
    ig = importlib.import_module("import_ghidra")
    return ig._operand(text, i)


def cf_error_rewrite(text, stderr):
    lines = text.split("\n")
    starts = [0]
    for ln in lines:
        starts.append(starts[-1] + len(ln) + 1)
    edits = []
    for m in RE_DIAG.finditer(stderr):
        if m.group(5) != "error":
            continue
        i = starts[int(m.group(2)) - 1] + int(m.group(3)) - 1
        msg = m.group(6)
        if msg.startswith("operand of type 'float' cannot be cast"):
            r = _cf_operand(text, i)
            if r:
                edits.append((r[0], r[1], "ALBW_PTR_BITS(", ")"))
        elif msg.startswith("operand of type 'double' cannot be cast"):
            # a single-precision VFP value Ghidra computed through a double helper (SQRT ->
            # __builtin_sqrt; vsqrt.f32 on the ARM): back to float, then the 32-bit copy
            r = _cf_operand(text, i)
            if r:
                edits.append((r[0], r[1], "ALBW_PTR_BITS((float)", ")"))
        elif msg.startswith("pointer cannot be cast to type 'float'"):
            j = i - len("(float)") if text[:i].endswith("(float)") else i
            if text.startswith("(float)", j):
                r = _cf_operand(text, j + len("(float)"))
                if r:
                    edits.append((j, r[1], "ALBW_AS_F32(", ")", r[0]))
        elif msg.startswith("statement requires expression of integer type"):
            k = text.find("(", i)
            e = _cf_operand(text, k)
            if e:
                # the operand is the switch's own parenthesised expression: keep a pair around
                # the cast (BOOT_LOG stop 104: `switch(int)(uintptr_t)(p) {` does not parse)
                edits.append((e[0], e[1], "((int)(uintptr_t)", ")"))
    edits.sort(key=lambda e: e[0], reverse=True)
    last = None
    for e in edits:
        if last is not None and e[1] > last:
            continue
        a, b, pre, suf = e[:4]
        body = text[e[4]:b] if len(e) == 5 else text[a:b]
        text = text[:a] + pre + body + suf + text[b:]
        last = a
    return text


def fconv_rewrite(text, stderr, src):
    """Wrap the converted expression of each -Wfloat-conversion / -Wimplicit-int-float-conversion
    warning in a bit copy (warnings inside the ALBW_AS_* macro bodies are skipped)."""
    lines = text.split("\n")
    starts = [0]
    for ln in lines:
        starts.append(starts[-1] + len(ln) + 1)
    out = stderr.splitlines()
    edits = []
    for n, l in enumerate(out):
        m = RE_DIAG.match(l)
        if not m or m.group(5) != "warning" or not os.path.samefile(m.group(1), src):
            continue
        rng = re.findall(r"\{(\d+):(\d+)-(\d+):(\d+)\}", m.group(4))
        if not rng:
            continue
        nxt = out[n + 1] if n + 1 < len(out) else ""
        col = int(m.group(3)) - 1
        if re.search(r"expanded from macro '(ALBW_AS|albw)", nxt) and not lines[int(m.group(2)) - 1][col:].startswith("ALBW_AS_"):
            continue
        msg = m.group(6)
        w = "ALBW_AS_U32(" if "floating-point number into integer: 'float'" in msg else \
            "ALBW_AS_F32(" if "to 'float' may lose precision" in msg else None
        if w:
            l1, c1, l2, c2 = map(int, rng[0])
            a, b = starts[l1 - 1] + c1 - 1, starts[l2 - 1] + c2 - 1
            loc = starts[int(m.group(2)) - 1] + col
            if a < loc < b and re.match(r"[A-Z_][A-Z0-9_]*\s*\(", text[a:b]):
                # the converted operand is an argument of a macro call (CONCAT44(f + pool, ..)):
                # clang reports the whole call as the range, and wrapping the call neither
                # fixes the conversion nor silences the warning, so every rebuild wrapped it
                # again (6 nested pairs in 004784B8: "translation unit too large"). Wrap the
                # identifier at the warning location instead, or leave the site alone.
                t = re.match(r"[A-Za-z_]\w*", text[loc:])
                if not t or text[loc + t.end():].lstrip().startswith("("):
                    continue
                a, b = loc, loc + t.end()
            if text.startswith(w, a):
                continue   # already this bit copy (idempotent across rebuilds)
            edits.append((a, b, w))
    edits.sort(reverse=True)
    last = None
    for a, b, w in edits:
        if last is not None and b > last:
            continue
        text = text[:a] + w + text[a:b] + ")" + text[b:]
        last = a
    return text
RE_DECLARED_HERE = re.compile(r"note: '(\w+)' declared here")
SIG_OVERRIDES = {
    "func_0010E74C": "void *func_0010E74C(uint *param_1,uint *param_2,uint param_3)",
    "func_0065E398": "void func_0065E398(undefined4 *param_1,undefined1 param_2)",
    # __aeabi_uidivmod / __aeabi_idivmod: quotient in r0, remainder in r1 (`x >> 0x20`); typed
    # int, the remainder was lost on i386 (message-queue ring indices 0 / -1)
    "func_00110710": "ulonglong func_00110710(uint param_1,uint param_2)",
    "func_001104E4": "longlong func_001104E4(int param_1,int param_2)",
}
# Ghidra writes `fX = func_0010E74C(...)` where s0 merely survived memmove: drop the assignment
RE_MEMMOVE_FLOAT = re.compile(r"\b\w+ = (func_0010E74C\()")

_EU_CODE = None
RE_CODE_STR_ARG = re.compile(r"(?<=[(,])(\s*)(0x[0-9a-f]{5,6})(?=\s*[,)])")
RE_CODE_STR_STORE = re.compile(r"\b((?:[a-z]*Stack_[0-9a-f]+)(?:\[1\])?) = (0x[0-9a-f]{5,6});")


def code_strings(text):
    """Ghidra prints `add rN, pc, #imm` references to strings stored among the code (task and
    heap names such as "TaskRender", the mount name "rom:") as plain integers, the EU address.
    A call argument that is such an address of a printable NUL-terminated string becomes the C
    string literal (only the contents matter to the callers: names, formats, magic tags)."""
    global _EU_CODE
    if _EU_CODE is None:
        p = os.path.join(ROOT, "..", "albw-decomp-ai", "rom", "eu_code.bin")
        _EU_CODE = open(p, "rb").read() if os.path.exists(p) else b""
    code = _EU_CODE

    def fix(m):
        a = int(m.group(2), 16)
        o = a - 0x100000
        if not (0x100000 <= a < 0x693000) or a % 4 or not code:
            return m.group(0)
        e = code.find(b"\0", o, o + 256)
        if e < 0 or e - o < 2 or not all(0x20 <= b < 0x7F for b in code[o:e]):
            return m.group(0)
        lit = code[o:e].decode("ascii").replace("\\", "\\\\").replace('"', '\\"')
        return '%s(int)"%s" /* EU %08X */' % (m.group(1), lit, a)

    def fix_store(m):
        # the C-string word of a temporary sead::SafeString on the stack ({vtable, const char *}:
        # `iStack_1c = 0x4ebcdc;`, `objStack_50[1] = 0x202364;`): same address test, and one-
        # character strings count ("_" separators). 10 sites in 7 functions (enemy names BombR /
        # Biri / Amos / Popo..., 004EBC10 crashed in Link's house: BOOT_LOG 94)
        a = int(m.group(2), 16)
        o = a - 0x100000
        if not (0x100000 <= a < 0x693000) or a % 4 or not code:
            return m.group(0)
        e = code.find(b"\0", o, o + 256)
        if e < 0 or e - o < 1 or not all(0x20 <= b < 0x7F for b in code[o:e]):
            return m.group(0)
        lit = code[o:e].decode("ascii").replace("\\", "\\\\").replace('"', '\\"')
        return '%s = (int)"%s"; /* EU %08X */' % (m.group(1), lit, a)
    text = RE_CODE_STR_ARG.sub(fix, text)
    return RE_CODE_STR_STORE.sub(fix_store, text)


def void_tail_returns(text, addr, sigs):
    """Ghidra types many forwarding functions `void` although r0 still holds the callee's result
    when they return (the call is the last instruction before the epilogue, e.g. EU 0010FC68
    `bl 0x110740; pop {r3, r4, r5, pc}`), and callers use that result. On ARM a function whose
    last action is a call returns that call's r0 whatever its C type, so this is exact machine
    semantics: such a `void` function returns the value of every call that directly precedes a
    return. Calls returning float/double (VFP s0, not r0) are left alone."""
    own = "func_" + addr
    m = re.search(r"\n\n(void)\s+%s\s*\(" % own, text)
    if not m:
        return text
    if addr in RETURNS_THIS:
        # proven from the machine code (tools/returns_this.py): r0 at every return is the
        # incoming r0, i.e. the function returns its first argument (constructors return this)
        pm = re.match(r"\s*\(\s*([^,)]*?)\bparam_1\s*[,)]", text[m.end() - 1:])
        body_at = text.index("{", m.end())
        body = text[body_at:]
        if pm and not re.search(r"\b(float|double)\b", pm.group(1)) and \
                not re.search(r"(?<!\*)\bparam_1\s*(?:[-+*/|&^]?=(?!=)|\+\+|--)|(?:\+\+|--)\s*param_1\b", body):
            body = re.sub(r"\breturn;", "return (undefined4)param_1;", body)
            if not re.search(r"return \(undefined4\)param_1;\s*\}\s*$", body):
                body = re.sub(r"\n\}\s*$", "\n  return (undefined4)param_1;\n}\n", body)
            return text[:m.start(1)] + "undefined4" + text[m.end(1):body_at] + body
        return text

    def ok(callee):
        sig = (sigs or {}).get("func_" + callee) if callee else None
        if sig and v4_enabled() and sig.split()[0] == "void" and "*" not in sig.split("(")[0]:
            return False  # V4: a void callee (retfix / overrides) has no r0 result to forward
        return not (sig and sig.split()[0] in ("float", "double"))

    def sub_ret(mm):
        return "%sreturn %s;" % (mm.group(1), mm.group(2)) if ok(mm.group(3)) else mm.group(0)

    def sub_end(mm):
        return "%sreturn %s;%s" % (mm.group(1), mm.group(2), mm.group(4)) if ok(mm.group(3)) else mm.group(0)

    body_at = m.end()
    body = RE_CALL_THEN_RETURN.sub(sub_ret, text[body_at:])
    body = RE_CALL_AT_END.sub(sub_end, body)
    if body == text[body_at:]:
        return text
    # the other exits of the now non-void function (r0 is whatever it held there; 0 natively;
    # a bare `return;` in a non-void function does not compile)
    body = re.sub(r"\breturn;", "return 0;", body)
    return text[:m.start(1)] + "undefined4" + text[m.end(1):body_at] + body


# ------------------------------------------------------------------ 64-bit (low-4GB mode)
# Ghidra C keeps addresses in 32-bit ints, which is layout-correct on x86-64 as long as every
# game address is below 2 GiB (native/64BIT.md). What breaks is a pointer *type* used for a
# word in game memory: `*(undefined4 **)(p + 0x7c)` loads 8 bytes on x86-64. In the 64-bit build
# every pointer-to-pointer type gets 32-bit inner pointers (clang's __ptr32 __uptr, spelled
# ALBW_GP; empty on 32-bit): `undefined4 **` -> `undefined4 * ALBW_GP *`. A 32-bit pointer
# converts implicitly (zero-extended) to a normal one. Calls through a __ptr32 function pointer
# crash LLVM's x86 backend, so the callee is converted to a normal pointer first.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptr32 import rewrite_ghidra as ptr32_rewrite, RE_BAD_CONST, launder_symbol  # noqa: E402  (tools/ptr32.py)


RE_IR_PTR_MEM = re.compile(r"(?:= load ptr, ptr|store ptr [^,]+, ptr)")
RE_IR_VCALL = re.compile(r"%vtable\d* = load ptr|%vfn")
RE_IR_PTRSTRUCT = re.compile(r"^%(?:struct|class|union)\.\S+ = type \{[^}]*\bptr\b", re.M)


RE_IR_GEP_OFF = re.compile(r"getelementptr (?:inbounds )?(?:nuw )?(?:nusw )?i8, ptr(?: addrspace\(\d+\))? %[\w.]+, i(?:32|64) (-?\d+)")
RE_IR_MEMLEN = re.compile(r"@llvm\.mem(?:cpy|set|move)\.[^(]*\([^)]*?, i(?:32|64) (\d+), i1")


def ir_offsets(ir):
    return sorted(RE_IR_GEP_OFF.findall(ir)) + ["len" + x for x in sorted(RE_IR_MEMLEN.findall(ir))]


def layout_check(cmd, src, out_ll):
    """Matched sources in the 64-bit build: compile to LLVM IR and look for pointer-sized
    memory words (pointer loads/stores, C++ virtual calls through the compiler's 8-byte vtable
    slots, structs with pointer members). Such a function reads or writes game memory with
    8-byte pointers and is layout-critical. Returns the list of reasons (empty = layout-safe)."""
    r = subprocess.run([c for c in cmd if c not in ("-c",)] + ["-S", "-emit-llvm", "-o", out_ll, src],
                       capture_output=True, text=True)
    if r.returncode:
        return ["ir-failed"]
    ir = open(out_ll).read()
    os.remove(out_ll)
    # the same source for i686: struct layouts that differ (a pointer member before the field
    # that is accessed) show as different constant byte offsets / copy sizes
    cmd32 = [c if not c.startswith("--target=") else "--target=i686-linux-gnu" for c in cmd]
    r32 = subprocess.run([c for c in cmd32 if c not in ("-c",)] + ["-S", "-emit-llvm", "-o", out_ll, src],
                         capture_output=True, text=True)
    why = []
    if r32.returncode == 0:
        ir32 = open(out_ll).read()
        os.remove(out_ll)
        if ir_offsets(ir) != ir_offsets(ir32):
            why.append("offsets")
    if RE_IR_VCALL.search(ir):
        why.append("vcall")
    if RE_IR_PTR_MEM.search(ir):
        why.append("ptr-mem")
    if RE_IR_PTRSTRUCT.search(ir):
        why.append("ptr-struct")
    return why


CONCAT44_OLD = "#define CONCAT44(a, b) ((uint64_t)(((uint64_t)(uint32_t)(a) << 32) | (uint32_t)(b)))"
CONCAT44_NEW = """/* (port) CONCAT44 pieces are 32-bit register words: a float piece (Ghidra's CONCAT44(fVarA, fVarB),
 * a VFP register pair) contributes its bits, never its value converted to an integer */
#ifndef __cplusplus
#define ALBW_PIECE32(x) _Generic((x), float: albw_piece32_f((float)_Generic((x), float: (x), default: 0.0f)), \\
    double: albw_piece32_f((float)_Generic((x), double: (x), default: 0.0)), \\
    default: (uint32_t)(x))
static inline uint32_t albw_piece32_f(float f) { uint32_t u; __builtin_memcpy(&u, &f, 4); return u; }
#define CONCAT44(a, b) ((uint64_t)(((uint64_t)ALBW_PIECE32(a) << 32) | ALBW_PIECE32(b)))
#else
#define CONCAT44(a, b) ((uint64_t)(((uint64_t)(uint32_t)(a) << 32) | (uint32_t)(b)))
#endif"""


# (port) the narrow piece macros take a float / double piece's BITS too (Ghidra's SUB43(fVar, 0),
# CONCAT31(SUB43(fVar, 1), ..), ZEXT48(fVar), SUB84(dVar, 0)): with a plain (uint32_t) cast they
# converted the value - Link's head (003790A0: CONCAT44(SQRT(..), SQRT(..)), BOOT_LOG 126).
PIECES_TAIL = """
/* (port) bit-exact pieces for float / double arguments (see CONCAT44 above; BOOT_LOG 126) */
#ifndef __cplusplus
static inline uint64_t albw_piece64_d(double d) { uint64_t u; __builtin_memcpy(&u, &d, 8); return u; }
#define ALBW_PIECE64(x) _Generic((x), double: albw_piece64_d((double)_Generic((x), double: (x), default: 0.0)), \\
    float: (uint64_t)albw_piece32_f((float)_Generic((x), float: (x), default: 0.0f)), default: (uint64_t)(x))
#undef SUB41
#undef SUB42
#undef SUB43
#undef SUB81
#undef SUB82
#undef SUB84
#undef ZEXT48
#undef SEXT48
#undef CONCAT31
#undef CONCAT22
#undef CONCAT13
#define SUB41(x, n) ((uint8_t)(ALBW_PIECE32(x) >> ((n) * 8)))
#define SUB42(x, n) ((uint16_t)(ALBW_PIECE32(x) >> ((n) * 8)))
#define SUB43(x, n) (ALBW_PIECE32(x) >> ((n) * 8) & 0xFFFFFFu)
#define SUB81(x, n) ((uint8_t)(ALBW_PIECE64(x) >> ((n) * 8)))
#define SUB82(x, n) ((uint16_t)(ALBW_PIECE64(x) >> ((n) * 8)))
#define SUB84(x, n) ((uint32_t)(ALBW_PIECE64(x) >> ((n) * 8)))
#define ZEXT48(x) ((uint64_t)ALBW_PIECE32(x))
#define SEXT48(x) ((int64_t)(int32_t)ALBW_PIECE32(x))
#define CONCAT31(a, b) ((uint32_t)((ALBW_PIECE32(a) << 8) | (uint8_t)ALBW_PIECE32(b)))
#define CONCAT22(a, b) ((uint32_t)(((uint32_t)(uint16_t)ALBW_PIECE32(a) << 16) | (uint16_t)ALBW_PIECE32(b)))
#define CONCAT13(a, b) ((uint32_t)(((uint32_t)(uint8_t)ALBW_PIECE32(a) << 24) | (ALBW_PIECE32(b) & 0xFFFFFF)))
#endif
"""


def header_rewrite(name, text):
    """Port-side fixes of the mirrored ghidra_types.h (the decomp repository is never modified)."""
    if name == "ghidra_types.h" and CONCAT44_OLD in text:
        text = text.replace(CONCAT44_OLD, CONCAT44_NEW)
    if name == "ghidra_types.h" and "BOOT_LOG 126" not in text:
        i = text.rstrip().rfind("#endif")   # inside the include guard
        text = text[:i] + PIECES_TAIL + text[i:]
    return text


def mirror(decomp):
    """Copy sources + headers with rewrites (only files that changed)."""
    n = 0
    for sub in ("src", os.path.join("shared", "include")):
        for dp, _, files in os.walk(os.path.join(decomp, sub)):
            for f in files:
                if not f.endswith((".c", ".cpp", ".cc", ".cxx", ".h", ".hpp", ".inc")):
                    continue
                s = os.path.join(dp, f)
                d = os.path.join(OUT, os.path.relpath(s, decomp))
                if os.path.exists(d) and os.path.getmtime(d) >= os.path.getmtime(s):
                    continue
                os.makedirs(os.path.dirname(d), exist_ok=True)
                with open(s, encoding="utf-8", errors="replace") as fh:
                    text = fh.read()
                if "nonmatching" in dp:   # Ghidra-derived: old-map names (matched sources use real ones)
                    text = ghidra_name_fix(text)
                text = header_rewrite(f, rewrite(text))
                if ARCH64 and "nonmatching" in dp and f.endswith(".c"):
                    text = ptr32_rewrite(text)
                with open(d, "w", encoding="utf-8") as fh:
                    fh.write(text)
                n += 1
    return n


# ------------------------------------------------------------------ names
ADDR_IN_NAME = re.compile(r"(?:^|[^0-9A-Fa-f])(?:0x)?([0-9A-Fa-f]{8})(?![0-9A-Fa-f])")
FUNC_NAME = re.compile(r"^(?:func_|FUN_|f_|sub_|fn_|func_0x|FUN_0x)(?:0x)?([0-9A-Fa-f]{8})$")
DATA_NAME = re.compile(r"^(?:data_|ro_|bss_|DAT_|G_|g_|PTR_|ptr_|gData_|rodata_|str_|s_|tbl_|vt_|vtbl_)(?:0x)?([0-9A-Fa-f]{8})$")
TEXT_LO, TEXT_HI = 0x00100000, 0x00693000
DATA_LO, DATA_HI = 0x00693000, 0x006FF000 + 0x289F0 + 0x87A44
ANY_ADDR_NAME = re.compile(r"^[A-Za-z][A-Za-z0-9]*_(?:0x)?([0-9A-Fa-f]{8})$")
_rt = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "native", "returns_this.json")
RETURNS_THIS = set(json.load(open(_rt))) if os.path.exists(_rt) else set()  # tools/returns_this.py
CTORS = set()  # USA addresses of the game's static constructors (filled in main)


# ------------------------------------------------------------------ round 3 (ALBW_CONVERT_V4=1)
# Off by default: without the variable the build is what it was (native/ROUND3.md). With it:
#   - import_ghidra.py V4 (64-bit returns kept, ARM return classes from ALBW_RETFIX, in_stack_
#     frame aliasing, vldm pair loads, compile fixes) on a separate fallback directory;
#   - FUN_<EU> callees renamed before the conversion, so they get declarations;
#   - error-driven compile-fix retries; ALBW_FCONV bit copies (on unless ALBW_FCONV=0);
#   - returns-this list native/returns_this3.json (float returners removed);
#   - the switch-case fragments Ghidra listed as functions are not built (V4_NOT_FUNCTIONS).
def v4_enabled():
    return os.environ.get("ALBW_CONVERT_V4") == "1"


def v4_stage():
    """ALBW_V4_STAGE: 1 = return classes, stack objects, returns-this, FUN_ declarations;
    2 (default) = everything (+ FCONV, compile-fix retries, switch-case fragments dropped)."""
    return int(os.environ.get("ALBW_V4_STAGE", "2")) if v4_enabled() else 0


def pmf_this_enabled():
    v = os.environ.get("ALBW_PMF_THIS")
    return v == "1" or (v is None and v4_stage() >= 2)


# Inlined pointer-to-member calls (sead StateMgr::exec and the like). armcc computes
# r0 = obj + (adj >> 1) before testing the virtual bit and passes it as `this`; Ghidra prints the
# call with no arguments: `if ((uV & 1) != 0) { pcV = *(code **)(pcV + *(int *)(OBJ + ((int)uV >> 1))); }
# (*pcV)();` (BOOT_LOG stops 74-80: title task, title object, layout parts; 242 sites in 230 files)
# (x86-64: ptr32 spells the vtable slot `*(code * ALBW_GP *)`)
RE_PMF_NOTHIS = re.compile(r"(if \(\((\w+) & 1\) != 0\) \{\s*(\w+) = \*\(code (?:\*\*|\* ALBW_GP \*)\)\(\3 \+ \*\(int \*\)\((.+?) \+ "
                           r"\(\(int\)\2 >> 1\)\)\);\s*\}\s*\(\*\3\)\()\)")


def pmf_this_rewrite(text):
    return RE_PMF_NOTHIS.sub(lambda m: "%s(int)(%s) + ((int)%s >> 1))" % (m.group(1), m.group(4), m.group(2)), text)


# Callees with stack parameters whose Ghidra prototype is short: Ghidra's caller prints the
# word stored at [sp] as a register argument and drops r2/r3. name -> (real parameter count,
# {Ghidra argument index: real argument index}); the other real arguments become 0 (the callee
# ignores them). Checked against the ARM of each callee:
#   004BE114 (EU 004BE0EC, matched f_004BE114): r0 = actor, r1 = state count, r2 / r3 unused,
#     [sp] = the actor's state table -> 004BDCEC stores it at +0x790. Ghidra calls it
#     (actor, n, table), so the table landed in r2 and +0x790 stayed 0 (boot stop 82, ~50 actor
#     ctors; the hand-written native/robust/func_0017AC58.c already passed it as the 5th).
STACK_ARG_CALLS = {
    "func_004BE114": (5, {2: 4}),
}


def _split_args(text, i):
    """Arguments of the call whose '(' is at text[i]: (list of argument strings, index after ')')."""
    depth, start, args = 0, i + 1, []
    for j in range(i, len(text)):
        c = text[j]
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                args.append(text[start:j])
                return args, j + 1
        elif c == "," and depth == 1:
            args.append(text[start:j])
            start = j + 1
    return None, i


def stack_arg_rewrite(text):
    for name, (n, moves) in STACK_ARG_CALLS.items():
        if name not in text:
            continue
        nghidra = max(moves) + 1
        # the extern prototype: Ghidra's parameter types, padded to the real count
        def proto(m):
            ps = [x.strip() for x in m.group(2).split(",")]
            if len(ps) != nghidra:
                return m.group(0)
            real = ["int param_%d" % (k + 1) for k in range(n)]
            for k, t in enumerate(ps):
                ty = re.match(r"^(.*?)\s*\w+$", t).group(1)  # type with its '*'s
                real[moves.get(k, k)] = "%s param_%d" % (ty, moves.get(k, k) + 1)
            return "%s(%s);" % (m.group(1), ",".join(real))
        text = re.sub(r"(extern \w[\w *]*?\b%s)\(([^()]*)\);" % name, proto, text)
        out, pos = [], 0
        for m in re.finditer(r"\b%s\(" % name, text):
            if m.start() < pos or text[:m.start()].rstrip().endswith(("extern int", "extern void")):
                continue
            line_start = text.rfind("\n", 0, m.start()) + 1
            if text[line_start:m.start()].lstrip().startswith("extern"):
                continue
            args, end = _split_args(text, m.end() - 1)
            if args is None or len(args) != nghidra:
                continue
            real = ["0"] * n
            for k, a in enumerate(args):
                real[moves.get(k, k)] = a.strip()
            out.append(text[pos:m.start()] + "%s(%s)" % (name, ",".join(real)))
            pos = end
        text = "".join(out) + text[pos:]
    return text


# Callees that return a float in s0 but that Ghidra typed void; their callers read s0 through
# the variable the other branch assigns. name -> True. 005670A0 (animation curve value at a
# frame, matched f_5670A0 returns f32; ARM callers `vstr s0` right after the call): its callers
# lost the evaluated values and on i386 left the float on the x87 stack (boot stop 95c).
FLOAT_RET_CALLS = {"func_005670A0"}
RE_FR_ELSE = r"(\n[ \t]+)(%s\((?:[^;])*?\));(\s*\}\s*else\s*\{\s*(\w+) = )"


def float_ret_rewrite(text):
    for name in FLOAT_RET_CALLS:
        if name not in text:
            continue
        text = re.sub(r"extern void %s\(" % name, "extern float %s(" % name, text)
        text = re.sub(RE_FR_ELSE % name, lambda m: "%s%s = %s;%s" % (m.group(1), m.group(4), m.group(2), m.group(3)), text)
    return text


# sead singleton disposers: `if (this == holder[1]) { holder[1] = 0; inst->vtbl[0](); holder[0] = 0; }`
# -> Ghidra prints the virtual destructor call without its `this` = *holder (EU 004B2B88..:
# `ldr r0, [r5]; ldr r1, [r0]; ldr r1, [r1]; blx r1`); the destructor then ran on a garbage
# object when the title's heap was destroyed (boot stop 102; 8 functions)
RE_SINGLETON_DTOR = re.compile(r"\(\*\(code \*\)\*\*\(undefined4 \*\*\)\*(\w+)\)\(\);")


def singleton_dtor_rewrite(text):
    return RE_SINGLETON_DTOR.sub(r"(*(code *)**(undefined4 **)*\1)((undefined4 *)*\1);", text)


def fconv_enabled():
    v = os.environ.get("ALBW_FCONV")
    return v == "1" or (v is None and v4_stage() >= 2)


# mid-function blocks of a switch (`switchD_xxx::caseD_..`) that the function table lists as
# functions (and upstream's not_starts.txt): never built (tools/not_functions.py, which
# tools/gen_data.py shares: never relocated as function pointers either)
from not_functions import V4_NOT_FUNCTIONS  # noqa: E402


MANGLED = re.compile(r"^_Z(\d+)")


def base_name(name):
    """Plain function name inside an Itanium-mangled free-function name (_Z<len><name>...)."""
    m = MANGLED.match(name)
    if not m:
        return name
    n = int(m.group(1))
    return name[m.end():m.end() + n]


def canon_ref(name):
    """Canonical name for a referenced symbol, or None to keep it."""
    name = base_name(name)
    m = FUNC_NAME.match(name) or re.match(r"^(?:g_|post_|pre_|call_|fn|f)_?(?:0x)?([0-9A-Fa-f]{8})$", name)
    if m and DATA_LO <= int(m.group(1), 16) < DATA_HI:  # the address decides, not the prefix
        return "data_%08X" % int(m.group(1), 16)
    if m:
        a = int(m.group(1), 16)
        return "func_%08X" % a
    m = DATA_NAME.match(name) or ANY_ADDR_NAME.match(name)
    if m:
        a = int(m.group(1), 16)
        # only data names are canonicalised here: a DAT_/PTR_ name inside the code section is a
        # literal-pool word (defined by gen_data under its own name), never a function
        if DATA_LO <= a < DATA_HI:
            return "data_%08X" % a
    return None


class ToolError(RuntimeError):
    """An LLVM tool that failed on an object: its listing is missing or partial, so the job fails
    (build_one) instead of deriving a result from it that JobCache would keep."""


def tool_out(args):
    """stdout of an inspection tool (llvm-nm, llvm-readelf, llvm-objdump); ToolError when it fails"""
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        err = (r.stderr or "").strip()
        raise ToolError("%s failed (exit %d) on %s%s" % (os.path.basename(args[0]), r.returncode, args[-1],
                                                         ": " + err[:200] if err else ""))
    return r.stdout


def nm(obj):
    """(defined global names, undefined names, {defined name: nm type letter}) of obj, from one
    `llvm-nm -g` listing (BSD format, sorted by name): a line with a value is a defined symbol
    ("<value> <type> <name>"), one without (undefined, weak undefined) an undefined one. The same
    lists, in the same order, as the three separate --defined-only / -u / --defined-only -g
    listings did (tools/tests/build_cache_test.py compares them)."""
    out, und, kinds = [], [], {}
    for l in tool_out(["llvm-nm", "-g", obj]).splitlines():
        p = l.split()
        if len(p) >= 3:
            out.append(p[2])
            kinds[p[2]] = p[1]
        elif len(p) == 2:
            und.append(p[1])
    return out, und, kinds


def call_roots(obj, funcs):
    """Functions in obj that no other function in obj references (-ffunction-sections)."""
    out = tool_out(["llvm-readelf", "-r", "--wide", obj])
    called, cur = set(), None
    for l in out.splitlines():
        m = re.match(r"Relocation section '\.rela?\.text\.(\S+)'", l)
        if m:
            cur = m.group(1)
            continue
        if l.startswith("Relocation section"):
            cur = None
            continue
        p = l.split()
        if cur and len(p) >= 5 and p[4] != cur:
            called.add(p[4])
    return [f for f in funcs if f not in called]


def pick_primary(addr, defs, kinds, obj=None):
    funcs = [d for d in defs if kinds.get(d, "").upper() in ("T", "W")]
    hexa = addr.upper()
    want = "func_" + hexa
    exact = [d for d in funcs if d == want]
    if exact:
        return exact[0]
    named = [d for d in funcs if hexa in d.upper()]
    if len(named) == 1:
        return named[0]
    if len(named) > 1:
        # several symbols carry the address: prefer the free function whose plain name is the
        # address's (f_00513400(Owner_00513400*) over the shorter Owner_00513400::count(), the
        # missing Boulder Maiamai). This comes before call_roots: at -O1 clang inlines the method
        # into the function, so neither calls the other and the call graph cannot separate them.
        direct = [d for d in named if canon_ref(d) == want]
        if len(direct) == 1:
            return direct[0]
        if direct:
            named = direct
        if obj:
            roots = call_roots(obj, named)
            if len(roots) == 1:
                return roots[0]
            if roots:
                named = roots
        return min(named, key=len)
    if len(funcs) == 1:
        return funcs[0]
    if obj and funcs:
        roots = call_roots(obj, funcs)
        if len(roots) == 1:
            return roots[0]
    return None


def static_init(obj):
    """(section, value) of the compiler's static initialiser (_GLOBAL__sub_I_*) in obj, if any."""
    out = tool_out(["llvm-readelf", "-s", "-S", "--wide", obj])
    secs = {}
    for l in out.splitlines():
        m = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)", l)
        if m:
            secs[m.group(1)] = m.group(2)
    for l in out.splitlines():
        p = l.split()
        if len(p) >= 8 and p[-1].startswith("_GLOBAL__sub_I_") and p[3] == "FUNC":
            return secs.get(p[6]), int(p[1], 16)
    return None


def run_compile(cmd):
    """Keep the ARM32 frontend layout, then emit native AArch64 instructions."""
    if ARM64_BRIDGE is None:
        return subprocess.run(cmd, capture_output=True, text=True)
    output = cmd[cmd.index("-o") + 1]
    front, lowered = output + ".arm32.ll", output + ".arm64.ll"
    front_cmd = [x for x in cmd if x != "-c"]
    front_cmd[front_cmd.index("-o") + 1] = front
    front_cmd += ["-S", "-emit-llvm"]
    try:
        for command in (front_cmd, [ARM64_BRIDGE, front, lowered],
                        [ARM64_LLC, "-relocation-model=pic", "-filetype=obj", "--function-sections", "--data-sections", "--emulated-tls", lowered, "-o", output]):
            r = subprocess.run(command, capture_output=True, text=True)
            if r.returncode:
                return r
        return r
    finally:
        for path in (front, lowered):
            if path == front and os.environ.get("ALBW_ARM64_KEEP_IR") == "1":
                continue
            if os.path.exists(path):
                os.remove(path)


class JobCache:
    """What each job's last build or check found (<OUT>/.cache/jobs.json), so that a rebuild with
    nothing changed runs no tool at all, and a job whose inputs changed is rebuilt even when the
    timestamps say otherwise. Per job: the digest (sha256) of the source the object was built from,
    of the object, the build key and the result dict. The build key covers every input of the object
    besides the source text: the compile command (flags, target, include directories), the local
    headers the source and native/albw_native.h reach (tools/buildcache.py IncludeScanner), the job's
    addresses and their static-constructor / returns-this classes, the switches that steer the
    in-place rewrites (ALBW_V4_STAGE, ALBW_PMF_THIS, ALBW_FCONV, ALBW_CONVERT_CF), this script,
    tools/pmf_call_fix.py and tools/ptr32.py, and the --version of clang and of the LLVM tools that
    shape or read the object. An object without an entry (built before the cache existed, by an
    ALBW_BUILD_CACHE=0 build, or the entries lost) is rebuilt once and gets one: the timestamp test that
    built it never looked at headers, so it may hold an older header's code. An object that differs from
    its entry (rebuilt by another run, an ALBW_BUILD_CACHE=0 build) is rebuilt too: what it was built
    from is unknown. The result kept is the one a run that does not rebuild the job derives from its object
    (as such a run did before the cache), not the build's own. ALBW_BUILD_CACHE=0: no cache (the
    timestamp test only)."""
    VERSION = 1
    STALE = object()
    TOOLS = ("clang", "llvm-nm", "llvm-objcopy", "llvm-readelf", "llvm-objdump")
    SCRIPTS = ("build_decomp.py", "pmf_call_fix.py", "ptr32.py")

    def __init__(self, out_dir):
        self.dir = os.path.join(out_dir, ".cache")
        self.path = os.path.join(self.dir, "jobs.json")
        self.digests = buildcache.FileDigests(os.path.join(self.dir, "digests.json"))
        data = {}
        if os.path.exists(self.path):
            try:
                with open(self.path) as fh:
                    data = json.load(fh)
            except (OSError, ValueError):
                data = {}
        if data.get("v") != self.VERSION:
            data = {}
        self.jobs = data.get("jobs", {})
        self.pmf = set(data.get("pmf_clean", ()))
        # the includes found per file hold for this include scanner (tools/buildcache.py) only
        self.scanner_id = self.digests.digest(os.path.abspath(buildcache.__file__))
        self.scanner = buildcache.IncludeScanner(
            self.digests, data.get("includes", {}) if data.get("scanner") == self.scanner_id else {})
        here = os.path.dirname(os.path.abspath(__file__))
        parts = ["v%d" % self.VERSION]
        for s in self.SCRIPTS:
            parts += [s, self.digests.digest(os.path.join(here, s)) or "<missing>"]
        parts += [buildcache.tool_id(t) for t in self.TOOLS]
        if ARM64_BRIDGE:
            # (android-arm64 only: the other targets' keys stay as they were)
            parts.append("arm64")
            for f in ARM64_KEY_FILES:
                parts += [os.path.basename(f), self.digests.digest(f) or "<missing>"]
            parts += ["layout_bridge", self.digests.digest(ARM64_BRIDGE) or "<missing>",
                      buildcache.tool_id(ARM64_LLC)]
            # the NDK's sysroot headers are outside the include scan: its revision stands for them
            from arm64.compile import ndk_revision
            parts += ["ndk", ndk_revision(NDK) or "<unknown>"]
        if buildcache.compiler_env():   # CPATH and the like (none set: the key is as before)
            parts.append(buildcache.compiler_env())
        self.tools = buildcache.sha256_text(*parts)
        # pmf_call_fix verdicts hold for this pmf_call_fix.py only
        self.pmf_tool = self.digests.digest(os.path.join(here, "pmf_call_fix.py"))
        if data.get("pmf_tool") != self.pmf_tool:
            self.pmf = set()
        self.incomplete = set()
        self.hdr_digests = {}
        self.dirty = not data

    def save(self):
        if not (self.dirty or self.scanner.dirty):
            self.digests.save()
            return
        os.makedirs(self.dir, exist_ok=True)
        buildcache._atomic_write_json(self.path, {"v": self.VERSION, "jobs": self.jobs, "pmf_tool": self.pmf_tool,
                                                  "pmf_clean": sorted(self.pmf), "scanner": self.scanner_id,
                                                  "includes": self.scanner.cache})
        self.digests.save()

    def pmf_clean(self, src):
        return self.digests.digest(src) in self.pmf

    def mark_pmf_clean(self, src):
        d = self.digests.digest(src)
        if d and d not in self.pmf:
            self.pmf.add(d)
            self.dirty = True

    def build_key(self, src, cmd, addrs):
        """The key of every input of the job's object but its source text; None when its
        includes cannot be followed statically (then it is always rebuilt)."""
        inc_dirs = [os.path.join(OUT, "shared", "include"), os.path.dirname(src)]
        hdrs, complete = self.scanner.closure([COMPAT, src], inc_dirs)
        if not complete:
            self.incomplete.add(src)
            return None
        # (the addresses in job order: the order of the exports and of objcopy's arguments)
        parts = [self.tools, json.dumps([buildcache.rel(c) if c.startswith(ROOT) else c for c in cmd]),
                 json.dumps(list(addrs)), json.dumps([a for a in addrs if a in CTORS]),
                 json.dumps([a for a in addrs if a.upper() in RETURNS_THIS]),
                 json.dumps([v4_stage(), pmf_this_enabled(), fconv_enabled(), os.environ.get("ALBW_CONVERT_CF") == "1"]),
                 "compat", self.header_digest(COMPAT)]
        for h in hdrs:
            parts += [buildcache.rel(h), self.header_digest(h)]
        return buildcache.sha256_text(*parts)

    def header_digest(self, h):
        """a header's digest, once per run (the build rewrites sources in place, never headers): the one
        the run started from, so a header edited while jobs build leaves keys that the next run misses"""
        d = self.hdr_digests.get(h)
        if d is None:
            d = self.hdr_digests[h] = self.digests.digest(h) or "<missing>"
        return d

    def lookup(self, path, addrs, src, fin, key, lay):
        """The cached result (a new dict) when the job's object is the one its entry describes and
        every input is unchanged; STALE when an input changed, the object is not the one the entry
        describes, it has no entry (what it was built from is unknown), or the source's includes cannot
        be followed; None when there is no object (it is built)."""
        fd = self.digests.digest(fin)
        if fd is None:
            return None
        ent = self.jobs.get(path)
        if key is None or ent is None:
            return self.STALE
        if fd != ent["fin"] or ent["key"] != key or ent["src"] != self.digests.digest(src) or \
                (self.digests.digest(lay) if lay else None) != ent["lay"]:
            return self.STALE
        r = ent["res"]
        return {"path": path, "addrs": addrs, "ok": True, "primary": dict(r["primary"]),
                "layout64": list(r["layout64"]), "missing_primary": list(r["missing_primary"]),
                "defs": list(r["defs"]), "und": list(r["und"])}

    def store(self, path, src_digest, fin, key, lay, res):
        """src_digest: the source text the object was built from (build_one reads it before each compile:
        an edit saved after the compiler read the text must not pass for the object's source)"""
        self.dirty = True
        if key is None:
            self.jobs.pop(path, None)
            return
        # the object's digest (read again: this run wrote it)
        self.digests.forget(fin)
        self.jobs[path] = {"src": src_digest, "fin": self.digests.digest(fin), "key": key,
                           "lay": self.digests.digest(lay) if lay else None,
                           "res": {"primary": res["primary"], "layout64": res["layout64"],
                                   "missing_primary": res["missing_primary"], "defs": res["defs"], "und": res["und"]}}


JOB_CACHE = None
TREE_LOCK = None


def take_tree_lock():
    """Cache on: wait for any other build of this tree (tools/link.sh, another build_decomp.py; it says
    so) and hold the tree's lock until this process ends (tools/buildcache.py TreeLock). The cache's
    entries are only right when one build writes them at a time. ALBW_BUILD_CACHE=0: none, as before."""
    global TREE_LOCK
    if os.environ.get("ALBW_BUILD_CACHE", "1") == "0":
        return None
    TREE_LOCK = buildcache.TreeLock("tools/build_decomp.py").acquire()
    return TREE_LOCK


def open_job_cache():
    """The JobCache of OUT (None with ALBW_BUILD_CACHE=0)."""
    global JOB_CACHE
    JOB_CACHE = JobCache(OUT) if os.environ.get("ALBW_BUILD_CACHE", "1") != "0" else None
    return JOB_CACHE


def close_job_cache():
    if JOB_CACHE is not None:
        if JOB_CACHE.incomplete:
            print("build cache: %d sources with includes that cannot be followed statically (always rebuilt)"
                  % len(JOB_CACHE.incomplete))
        JOB_CACHE.save()


def build_one(job):
    """Build (or reuse) one job's object; a failed inspection tool fails the job (ToolError)."""
    try:
        return _build_one(job)
    except ToolError as e:
        return {"path": job[0], "addrs": job[1], "ok": False, "error": str(e)}


def _build_one(job):
    path, addrs, decomp_flags = job
    src = os.path.join(OUT, path)
    if ARM64_BRIDGE:
        from arm64.source_fixes import fix_source
        fix_source(src)  # integer-register player-state flag; see tools/armpatch.py
    obj = os.path.join(OUT, "obj", path + ".o")
    fin = os.path.join(OUT, "obj", path + ".final.o")
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    cpp = path.endswith((".cpp", ".cc", ".cxx"))
    cmd = ["clang", "--target=" + TARGET, "-c", "-O1", "-g0", "-w", "-ffunction-sections",
           "-fdata-sections", "-fno-common", "-fno-strict-aliasing", "-fwrapv", "-fno-exceptions",
           "-ferror-limit=3", "-include", COMPAT,
           *FPFLAGS,
           "-I", os.path.join(OUT, "shared", "include"), "-I", os.path.dirname(src)]
    if TARGET.startswith("i686"):
        cmd += ["-fstack-protector-strong"]
    if ARCH64:
        cmd += ["-fms-extensions", "-Wno-error=int-to-pointer-cast"]  # __ptr32 (ALBW_GP)
    if v4_enabled():
        cmd += ["-DALBW_V4"]  # ghidra_types.h round-3 helpers
        if v4_stage() >= 2:
            # uninitialised locals start at 0 (as the ARM stack/registers usually happen to be
            # read in Ghidra's perm_local branches): without it clang folds functions that branch
            # on an uninitialised local into nothing (BOOT_LOG stop 59)
            cmd += ["-ftrivial-auto-var-init=zero"]
    if cpp:
        cmd += ["-x", "c++", "-std=gnu++11", "-fno-threadsafe-statics"]
    else:
        cmd += ["-std=gnu11", "-Wno-error=implicit-function-declaration", "-Wno-error=int-conversion",
                "-Wno-error=incompatible-pointer-types", "-Wno-error=incompatible-function-pointer-types",
                "-Wno-error=return-type"]
    matched_src = not path.startswith("ghidra_fallback/") and "/nonmatching/" not in path
    lay_file = fin + ".layout64"
    layout = []
    jc = JOB_CACHE
    # JobCache: the digest of the source text the object is built from, read before the timestamp
    # test and again right before each compile (compile_src); an edit saved after the compiler read
    # the text is then not taken for the object's source
    src_sha = [jc.digests.digest(src) if jc else None]

    def compile_src():
        if jc:
            src_sha[0] = jc.digests.digest(src)
        return run_compile(cmd + ["-o", obj, src])
    stale = not (os.path.exists(fin) and os.path.getmtime(fin) >= os.path.getmtime(src))
    # ALBW_ARM64_FORCE_REBUILD=1: every object is rebuilt, the JobCache is not asked
    force = bool(ARM64_BRIDGE) and os.environ.get("ALBW_ARM64_FORCE_REBUILD") == "1"
    if force:
        stale = True
    if cpp and pmf_call_fix.applies(path):
        # pointer-to-member calls -> ALBW_PMF_CALL (the game's PMFs are ARM-ABI, tools/pmf_call_fix.py):
        # rewritten in place (only when the text holds one, so a clean tree rebuilds nothing); an
        # object built from a raw `->*` / `.*` text is rebuilt; one the rewrite cannot handle is never
        # compiled (error "pmf: ...": main() / snapshot_main() fail the build)
        # (a text this pmf_call_fix.py already left unchanged is not scanned again: JobCache)
        if not (jc and jc.pmf_clean(src)):
            try:
                if pmf_call_fix.fix_file(src):
                    stale = True
                elif jc:
                    jc.mark_pmf_clean(src)
            except pmf_call_fix.PmfError as e:
                return {"path": path, "addrs": addrs, "ok": False, "error": "pmf: %s" % e}
    if jc and not force:
        # the object of an unchanged job is reused with the result its last build or check found
        # (no llvm-nm / llvm-readelf); one built from another text, other headers, flags, tools or
        # addresses is rebuilt (the timestamp test above alone misses those)
        hit = jc.lookup(path, addrs, src, fin, jc.build_key(src, cmd, addrs), lay_file if ARCH64 and matched_src else None)
        if hit is JobCache.STALE:
            stale = True
        elif hit is not None:
            if stale:
                # a newer timestamp on the same text (a copy, a checkout, touch): the object is
                # what a rebuild would make; dated now, so the timestamp test agrees again
                os.utime(fin)
            return hit
    if stale:
        if not cpp and pmf_this_enabled() and "/ghidra_fallback/" in src:
            text = open(src).read()
            new_text = stack_arg_rewrite(pmf_this_rewrite(text))
            new_text = RE_GARBLED_RETURN_ARRAY.sub(r"return \1[0];", new_text)
            new_text = float_ret_rewrite(new_text)
            new_text = singleton_dtor_rewrite(new_text)
            if new_text != text:
                with open(src, "w") as fh:
                    fh.write(new_text)
        r = compile_src()
        for _ in range(8):  # 64-bit: symbol addresses stored into 4-byte pointers (tools/ptr32.py)
            bad = set(RE_BAD_CONST.findall(r.stderr)) if ARCH64 and r.returncode else set()
            if not bad:
                break
            text = open(src).read()
            for sym in bad:
                text = launder_symbol(text, sym)
            with open(src, "w") as fh:
                fh.write(text)
            r = compile_src()
        for _ in range(8):
            # a call whose argument count disagrees with the callee's (ARM-evidence) prototype:
            # the Ghidra text and the signature table differ. Keep the source compiling with an
            # unprototyped declaration of that callee (same return type; arguments as written)
            if not r.returncode or not RE_ARGCOUNT.search(r.stderr):
                break
            names = set(RE_DECLARED_HERE.findall(r.stderr))
            text = open(src).read()
            new_text = text
            for n in names:
                new_text = re.sub(r"(extern\s+[^;(]*?\b%s)\s*\([^;]*\);" % re.escape(n), r"\1();", new_text)
            if new_text == text:
                break
            with open(src, "w") as fh:
                fh.write(new_text)
            r = compile_src()
        # Until no progress (each pass sees the -ferror-limit=3 errors; capped): a fresh conversion of
        # a large function (001EA96C: 320 sites) needs ~110 passes - with a fixed 8 it only built
        # after many builds had rewritten the file in place (BOOT_LOG 120)
        for _ in range(200 if v4_stage() >= 2 or os.environ.get("ALBW_CONVERT_CF") == "1" else 0):
            # error-driven exact rewrites (native/compilefix/README.md): (T *)<float> -> bit copy
            # (97 failures + 12 more hidden behind other errors); (float)<pointer> -> bit copy;
            # switch on a pointer-typed variable (8)
            if not r.returncode or not RE_CF_ERR.search(r.stderr):
                break
            text = open(src).read()
            new_text = cf_error_rewrite(text, r.stderr)
            if new_text == text:
                break
            with open(src, "w") as fh:
                fh.write(new_text)
            r = compile_src()
        if not r.returncode and not cpp and fconv_enabled() and "/ghidra_fallback/" in src:
            # implicit float<->int conversions are Ghidra COPYs between a float and an int-typed
            # variable / pool word: make them bit copies (whole build: 1647 sites in 471 files)
            text = open(src).read()
            # (without the build's -w, which silences every warning flag after it as well)
            w = subprocess.run([c for c in cmd if c != "-w"] + ["-fsyntax-only", "-Wno-everything", "-Wfloat-conversion",
                                      "-Wimplicit-int-float-conversion", "-fdiagnostics-print-source-range-info",
                                      "-fno-caret-diagnostics", src], capture_output=True, text=True).stderr
            new_text = fconv_rewrite(text, w, src)
            if new_text != text:
                with open(src, "w") as fh:
                    fh.write(new_text)
                r = compile_src()
        if r.returncode:
            err = next((l for l in r.stderr.splitlines() if "error:" in l or "error in backend" in l), r.stderr[:200])
            return {"path": path, "addrs": addrs, "ok": False, "error": err.split("error:", 1)[-1].strip()}
        if ARCH64 and matched_src:
            layout = layout_check(cmd, src, obj + ".ll")
            with open(lay_file, "w") as fh:
                fh.write(" ".join(layout))
    else:
        obj = fin  # already normalised: re-derive the report from it
        if ARCH64 and matched_src and os.path.exists(lay_file):
            layout = open(lay_file).read().split()
    defs, und, kinds = nm(obj)
    prim, sinit = {}, {}
    for a in addrs:
        si = static_init(obj) if a in CTORS and obj != fin else None
        if si and si[0]:
            sinit[a] = si
            prim[a] = "func_" + a
            continue
        p = pick_primary(a, defs, kinds, obj)
        if p:
            prim[a] = p
    if obj != fin:
        args = ["llvm-objcopy"]
        exported = set(prim.values())
        for d in defs:
            if d in exported:
                continue
            c = canon_ref(d)
            if kinds.get(d, "").upper() in ("D", "B", "R", "V", "C") and c and c.startswith("data_"):
                if c != d:
                    args += ["--redefine-sym", "%s=%s" % (d, c)]
                # generated game data (step 3) is the strong definition; weaken under both names
                # (objcopy may apply this before or after the rename)
                args += ["--weaken-symbol=" + c, "--weaken-symbol=" + d]
            else:
                args += ["--localize-symbol=" + d]
        # exports are weak: a native SDK replacement defining the same func_<ADDR> wins at link time
        for a, (sec, val) in sinit.items():
            args += ["--add-symbol", "func_%s=%s:%d,weak,function" % (a.upper(), sec, val)]
        # matched sources of functions that return their first argument on ARM (returns_this.json)
        # but are void in C: export them as func_<ADDR>__impl; link.sh adds a thunk func_<ADDR>
        # that calls the impl and returns the first argument (exact ARM r0 semantics)
        secs = None
        def sec_of(sym):
            # the section a symbol lives in: not always ".text.<sym>" (a C1 constructor is an
            # alias inside the C2 constructor's section; that guess put func_00377354__impl at 0)
            nonlocal secs
            if secs is None:
                secs = {}
                out = tool_out(["llvm-objdump", "-t", obj])
                for line in out.splitlines():
                    f = line.split()
                    if len(f) >= 4 and f[-1] and f[-3].startswith(".text"):
                        secs[f[-1]] = f[-3]
            return secs.get(sym, ".text." + sym)
        for a, p in prim.items():
            want = "func_" + a.upper()
            if a in sinit:
                continue
            if matched_src and a.upper() in RETURNS_THIS:
                impl = want + "__impl"
                if p != want:
                    args += ["--add-symbol", "%s=%s:0,weak,function" % (impl, sec_of(p)), "--localize-symbol=" + p]
                else:
                    args += ["--redefine-sym", "%s=%s" % (want, impl), "--weaken-symbol=" + want,
                             "--weaken-symbol=" + impl]
                continue
            if p != want:
                sec = sec_of(p)
                args += ["--add-symbol", "%s=%s:0,weak,function" % (want, sec), "--localize-symbol=" + p]
            else:
                args += ["--weaken-symbol=" + want]
        for u in und:
            c = canon_ref(u)
            if c and c != u:
                args += ["--redefine-sym", "%s=%s" % (u, c)]
        r = subprocess.run(args + [obj, fin], capture_output=True, text=True)
        if r.returncode:
            return {"path": path, "addrs": addrs, "ok": False, "error": "objcopy: " + r.stderr.strip()[:200]}
        os.remove(obj)
        defs, und, kinds = nm(fin)
    res = {"path": path, "addrs": addrs, "ok": True, "primary": prim, "layout64": layout,
           "missing_primary": [a for a in addrs if a not in prim], "defs": defs, "und": und}
    if jc:
        keep = res
        if obj != fin:
            # what a later run that does not rebuild the job derives from this object (the branch
            # above with obj = fin: no static initialisers, the primaries picked among the exports
            # the object now has), which can differ from this build's own picks for a job with
            # several addresses: the cache gives later runs the result they had without it
            prim2 = {}
            for a in addrs:
                p = pick_primary(a, defs, kinds, fin)
                if p:
                    prim2[a] = p
            keep = dict(res, primary=prim2, missing_primary=[a for a in addrs if a not in prim2])
        # the key again: the build may have rewritten the text in place (its includes with it)
        jc.store(path, src_sha[0], fin, jc.build_key(src, cmd, addrs), lay_file if ARCH64 and matched_src else None, keep)
    return res


def load_decomp_tool(decomp, name):
    import importlib.util
    spec = importlib.util.spec_from_file_location(name, os.path.join(decomp, "tools", name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


PICK_PRIMARY_STAMP = ".pick_primary_v2"


def _invalidate_stale_pick_primary(jobs):
    """One-time: drop cached C++ objects whose func_<ADDR> may have been bound by the old
    pick_primary (shortest name won, so a class method named after the address could beat the
    function). Only sources declaring a struct/class named after one of their addresses can be
    affected; the stamp (written after a clean build) keeps this to the first build after the fix."""
    stamp = os.path.join(OUT, PICK_PRIMARY_STAMP)
    if os.path.exists(stamp):
        return 0
    n = 0
    for path, addrs, _ in jobs:
        if not path.endswith((".cpp", ".cc", ".cxx")):
            continue
        fin = os.path.join(OUT, "obj", path + ".final.o")
        src = os.path.join(OUT, path)
        if not (os.path.exists(fin) and os.path.exists(src)):
            continue
        with open(src, encoding="utf-8", errors="replace") as fh:
            txt = fh.read()
        if any(re.search(r"\b(?:struct|class)\s+\w*" + re.escape(a), txt, re.I) for a in addrs):
            os.remove(fin)
            if os.path.exists(fin + ".layout64"):
                os.remove(fin + ".layout64")
            n += 1
    print("pick_primary v2: invalidated %d cached objects" % n)
    return n


def _stamp_pick_primary():
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, PICK_PRIMARY_STAMP), "w", encoding="utf-8") as fh:
        fh.write("v2\n")


GHIDRA_ALT = "ghidra_alt"   # <snapshot>/ghidra_alt/<ADDR>.c: tools/export_snapshot.py --ghidra-alt (GitHub #64)


def _stage(src, rel):
    """copy src to OUT/rel unless OUT/rel already holds the same bytes (a staged file of another
    snapshot can be newer than this one's: mtimes are not compared); rel"""
    dst = os.path.join(OUT, rel)
    with open(src, "rb") as fh:
        data = fh.read()
    try:
        with open(dst, "rb") as fh:
            same = fh.read() == data
    except OSError:
        same = False
    if not same:
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as fh:
            fh.write(data)
        os.utime(dst)   # newer than any object built from another text
    return rel


def snapshot_ghidra_sources(snap, addr):
    """The Ghidra sources (paths relative to OUT) a snapshot build can use for a matched address
    whose matched object cannot be used (64-bit layout-critical), in the order to try them:
    <snap>/ghidra_alt/<ADDR>.c (bundled by tools/export_snapshot.py --ghidra-alt, converted for the
    target) staged as OUT/ghidra_fallback/ghidra_alt/<aaa>/func_<ADDR>.c, then the snapshot's own
    Ghidra source of the address (src/ghidra_fallback/<dump>/<aaa>/func_<ADDR>.c), staged again by
    content: snapshot_main's copy keeps an OUT file that is newer than the snapshot's, which can be
    another snapshot's text. Empty: the matched object stays."""
    out = []
    alt = os.path.join(snap, GHIDRA_ALT, addr + ".c")
    if os.path.isfile(alt):
        out.append(_stage(alt, os.path.join("ghidra_fallback", GHIDRA_ALT, addr[:3], "func_%s.c" % addr)))
    for p in sorted(glob.glob(os.path.join(snap, "src", "ghidra_fallback", "*", addr[:3], "func_%s.c" % addr))):
        out.append(_stage(p, os.path.relpath(p, os.path.join(snap, "src"))))
    return out


def final_obj(r):
    """the object a result links: r["obj"] (a sidecar, snapshot_layout_fallback) or its .final.o"""
    return r.get("obj") or os.path.join(OUT, "obj", r["path"] + ".final.o")


def localize_impls(r, impls):
    """r with its returns-this impls (func_<A>__impl) renamed func_<A>__superseded_impl and made
    local, in a sidecar object next to the cached .final.o (left as it is: the next build reuses
    it); the sidecar is what links. Local is not enough: tools/link*.sh list every defined
    `__impl$` symbol, local ones too (llvm-nm --defined-only), and a thunk for a local impl would
    not link. The object's own calls keep reaching its body under the new name."""
    fin = final_obj(r)
    side = os.path.join(OUT, "obj", r["path"] + ".partial.o")
    args = []
    for s in impls:
        new = s[:-len("__impl")] + "__superseded_impl"
        args += ["--redefine-sym", "%s=%s" % (s, new), "--localize-symbol=" + s, "--localize-symbol=" + new]
    p = subprocess.run(["llvm-objcopy"] + args + [fin, side], capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError("llvm-objcopy %s: %s" % (fin, p.stderr.strip()[:200]))
    return dict(r, obj=side)


def snapshot_layout_fallback(snap, res, nproc, build=None, log=print, localize=None):
    """64-bit snapshot build: the addresses of matched objects with pointer-sized game-memory words
    (layout64) are built from a Ghidra version where the snapshot has one (snapshot_ghidra_sources:
    the next one is tried when one fails to compile), as the full build does from its Ghidra dump.
    Link order: tools/link*.sh `ld.lld -r` keeps the first weak func_<ADDR>, and an address can
    have several matched owners (00138DC0 has three), so every fallback object goes first, before
    every matched object. A layout-critical matched object leaves the link when every address of it
    has a fallback; one that stays (its other addresses) keeps its weak func_<A> behind the
    fallback's, but its returns-this impl func_<A>__impl would get a strong func_<A> thunk
    (tools/link64.sh) over the fallback: it is renamed and made local in a sidecar object
    (localize_impls).
    A fallback that does not compile is a warning, not a failure: the matched objects keep the
    address. Returns (results, layout-critical objects, fallback objects)."""
    build = build or build_one
    localize = localize or localize_impls
    pending = {}   # addr -> [candidates] (once per address, whatever its number of owners)
    layout_n = 0
    for r in res:
        if not (r["ok"] and r.get("layout64")):
            continue
        layout_n += 1
        for addr in r["addrs"]:
            if addr not in pending:
                cands = snapshot_ghidra_sources(snap, addr)
                if cands:
                    pending[addr] = cands
    fbs = []
    while pending:
        order = sorted(pending)
        with cf.ThreadPoolExecutor(nproc) as ex:
            out = list(ex.map(build, [(pending[a][0], [a], None) for a in order]))
        nxt = {}
        for addr, fr in zip(order, out):
            cands = pending[addr]
            if fr["ok"] and addr in fr["primary"]:
                fbs.append(fr)
                continue
            log("WARNING: 64-bit fallback %s for %s does not build (%s)%s"
                % (cands[0], addr, fr.get("error", "no func_%s" % addr),
                   ", trying %s" % cands[1] if len(cands) > 1 else ", the matched object keeps it"))
            if len(cands) > 1:
                nxt[addr] = cands[1:]
        pending = nxt
    if not fbs:
        return res, layout_n, 0
    replaced = {a for f in fbs for a in f["primary"]}
    kept = []
    for r in res:
        if r["ok"] and r.get("layout64") and set(r["addrs"]) <= replaced:
            continue   # every address has a fallback
        if r["ok"]:
            defs = set(r.get("defs") or ())
            impls = sorted("func_%s__impl" % a for a in set(r["addrs"]) & replaced
                           if "func_%s__impl" % a in defs)
            if impls:
                r = localize(r, impls)
        kept.append(r)
    return fbs + kept, layout_n, len(fbs)


SRC_EXT = (".c", ".cpp", ".cc", ".cxx")
HDR_EXT = (".h", ".hpp", ".inc", ".inl")
RE_INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(["<])([^">]+)[">]', re.M)


def snapshot_op_new_size(out):
    """64-bit snapshot build: the snapshot's C++ texts (sources and headers under out/src and
    out/shared/include) declare operator new / new[] with the 3DS's 32-bit size type (`u32`,
    `unsigned int`: size_t on i386, so the 32-bit build and the exported texts keep it), which clang
    rejects on x86-64 ("'operator new' takes type size_t ('unsigned long') as 1st parameter": 399
    sources of the 9b615ded snapshot never compiled for x86-64). Rewritten in the build tree only
    (op_new_size), keeping comments and line endings intact. A rewritten source is newer than its
    object; every source that reaches a rewritten header under build_one's exact `-I out/shared/include
    -I <source dir>` include search order (quoted or angled, cycle-safe) is touched, so its cached
    object is rebuilt too (build_one compares the source with the object only).
    Returns (texts rewritten, includers touched)."""
    src_root = os.path.join(out, "src")
    inc_root = os.path.join(out, "shared", "include")
    n, headers, rewritten, sources = 0, set(), set(), []
    for root, collect_src in ((src_root, True), (inc_root, False)):
        if not os.path.isdir(root):
            continue
        for base, _, files in os.walk(root):
            for f in files:
                if not f.endswith(SRC_EXT + HDR_EXT):
                    continue
                p = os.path.normpath(os.path.join(base, f))
                if collect_src and f.endswith(SRC_EXT):
                    sources.append(p)
                with open(p, encoding="latin-1", newline="") as fh:
                    text = fh.read()
                if "operator" not in text:
                    continue
                new, k = op_new_size(text)
                if k:
                    with open(p, "w", encoding="latin-1", newline="") as fh:
                        fh.write(new)
                    n += 1
                    rewritten.add(p)
                    if f.endswith(HDR_EXT):
                        headers.add(p)
    touched = 0
    if headers:
        inc_dirs = [inc_root] if os.path.isdir(inc_root) else []
        inc_cache = {}
        exists_cache = {}

        def get_includes(path):
            res = inc_cache.get(path)
            if res is None:
                try:
                    with open(path, encoding="latin-1", newline="") as fh:
                        res = RE_INCLUDE.findall(fh.read())
                except OSError:
                    res = []
                inc_cache[path] = res
            return res

        def is_file(path):
            ok = exists_cache.get(path)
            if ok is None:
                ok = os.path.isfile(path)
                exists_cache[path] = ok
            return ok

        for src in sources:
            if src in rewritten:
                continue
            src_dir = os.path.dirname(src)
            seen = {src}
            q = collections.deque([src])
            hit = False
            while q and not hit:
                cur = q.popleft()
                cur_dir = os.path.dirname(cur)
                for delim, name in get_includes(cur):
                    # Exact build_one search order (`-I out/shared/include -I <src_dir>`):
                    # quoted includes check cur_dir first; angled includes check shared/include then src_dir.
                    dirs = ([cur_dir] + inc_dirs + [src_dir]) if delim == '"' else (inc_dirs + [src_dir])
                    for d in dirs:
                        h = os.path.normpath(os.path.join(d, name))
                        if is_file(h):
                            if h in headers:
                                hit = True
                            elif h not in seen:
                                seen.add(h)
                                q.append(h)
                            break
                    if hit:
                        break
            if hit:
                os.utime(src)
                touched += 1
    return n, touched


ARM64_FIXES_STAMP = ".arm64_source_fixes"


def stage_snapshot_sources(snap_src, out, fixes_stamp=None, force=False):
    """Copy the snapshot's texts into out where the copy is missing or older; returns the count.

    fixes_stamp (--arch android-arm64): the digest of tools/arm64/source_fixes.py, which rewrites the
    staged copies in place (so they are newer than the snapshot and never staged again by time). When
    it differs from the one the copies were rewritten by, or with force, every copy whose bytes differ
    from the snapshot's is staged again, so a changed or removed rewrite starts from the snapshot's text.
    """
    stamp_path = os.path.join(out, ARM64_FIXES_STAMP)
    restage = force
    if fixes_stamp is not None and not restage:
        try:
            with open(stamp_path, encoding="utf-8") as fh:
                restage = fh.read().strip() != fixes_stamp
        except FileNotFoundError:
            restage = True

    def differs(src, dst):
        with open(src, "rb") as a, open(dst, "rb") as b:
            return a.read() != b.read()
    n = 0
    for base, _, files in os.walk(snap_src):
        rel = os.path.relpath(base, snap_src)
        for f in files:
            src, dst = os.path.join(base, f), os.path.join(out, rel, f)
            if (not os.path.exists(dst) or os.path.getmtime(dst) < os.path.getmtime(src)
                    or (restage and differs(src, dst))):
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(src, dst)
                os.utime(dst)   # newer than any object built from an older text
                n += 1
    if fixes_stamp is not None and restage:
        # written once the snapshot's texts are back: a build stopped after this point rewrites each
        # copy from the snapshot's text when its job runs
        with open(stamp_path, "w", encoding="utf-8") as fh:
            fh.write(fixes_stamp + "\n")
    return n


def snapshot_main(a):
    """Compile the source snapshot (decomp/src, decomp/jobs.json) exactly as the converted build did:
    same flags (round-3 V4 stage 2), no conversion step, the snapshot's texts are final."""
    global CTORS, RETURNS_THIS
    os.environ["ALBW_CONVERT_V4"] = "1"
    os.environ.setdefault("ALBW_V4_STAGE", "2")
    os.environ["ALBW_PMF_THIS"] = "0"   # already applied to the snapshot texts
    os.environ["ALBW_FCONV"] = "0"
    snap = os.path.abspath(a.snapshot)
    import gen_data, struct as _st
    code_bin = os.environ.get("ALBW_CODE_BIN") or os.path.join(ROOT, "build", "rom", "eu_code.bin")
    code = open(code_bin, "rb").read()
    emap = json.load(open(os.path.join(snap, "eu_usa_map.json")))
    fn_of = {int(v["eu"], 16): "func_" + k for k, v in emap.items()}
    ctors, _ = gen_data.init_tables(code, lambda x: _st.unpack_from("<I", code, x - 0x100000)[0], fn_of)
    CTORS = {c[5:] for c in ctors}
    rt3 = os.path.join(snap, "returns_this.json")   # what the snapshot's objects were built with
    if not os.path.exists(rt3):
        rt3 = os.path.join(ROOT, "native", "returns_this3.json")
    if os.path.exists(rt3):
        RETURNS_THIS = set(json.load(open(rt3)))
    # sources and headers into build/decomp (fresh copies only where the snapshot is newer)
    fixes_stamp = None
    if ARM64_BRIDGE:   # the in-place ARM64 rewrites (tools/arm64/source_fixes.py) start from these texts
        import hashlib
        with open(os.path.join(ROOT, "tools", "arm64", "source_fixes.py"), "rb") as fh:
            fixes_stamp = hashlib.sha256(fh.read()).hexdigest()
    n = stage_snapshot_sources(os.path.join(snap, "src"), OUT, fixes_stamp,
                               force=bool(ARM64_BRIDGE) and os.environ.get("ALBW_ARM64_FORCE_REBUILD") == "1")
    inc = os.path.join(OUT, "shared", "include")
    if os.path.isdir(inc):
        shutil.rmtree(inc)
    shutil.copytree(os.path.join(snap, "include"), inc)
    print("snapshot: %d sources updated, static constructors %d, returns-this %d" % (n, len(CTORS), len(RETURNS_THIS)))
    if ARCH64:
        print("snapshot: operator new size parameters made size_t in %d C++ texts, %d includers rebuilt (x86-64)"
              % snapshot_op_new_size(OUT))
    jobs = []
    for path, addrs in json.load(open(os.path.join(snap, "jobs.json"))):
        if not addrs:
            m = re.search(r"func_([0-9A-F]{8})", path)
            addrs = [m.group(1)] if m else []
        jobs.append((path, addrs, None))
    done = [0]

    def one(job):
        r = build_one(job)
        done[0] += 1
        if done[0] % 2000 == 0:
            print("  %d / %d" % (done[0], len(jobs)), flush=True)
        return r
    _invalidate_stale_pick_primary(jobs)
    open_job_cache()
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        res = list(ex.map(one, jobs))
    if ARCH64:
        res, layout_n, alt_n = snapshot_layout_fallback(snap, res, a.jobs)
        print("64-bit layout-critical matched sources: %d, Ghidra versions compiled instead: %d (%s)"
              % (layout_n, alt_n, "ghidra_alt/" if os.path.isdir(os.path.join(snap, GHIDRA_ALT)) else "no ghidra_alt/"))
    close_job_cache()
    ok = [r for r in res if r["ok"]]
    bad = [(r["path"], r["error"]) for r in res if not r["ok"]]
    for p, e in bad:
        if e.startswith("pmf:"):
            print("PMF ERROR (not compiled): %s" % e)
    defined = set()
    for r in ok:
        defined.update(r["defs"])
    und = collections.Counter(u for r in ok for u in r["und"] if u not in defined)
    rep = {"objects": [final_obj(r) for r in ok],
           "sources": len(jobs), "compiled": len(ok), "failed": bad, "unresolved": dict(und.most_common())}
    json.dump(rep, open(os.path.join(OUT, "report.json"), "w"), indent=1)
    print("compiled %d / %d sources%s" % (len(ok), len(jobs), "" if not bad else ", FAILED: %d (first: %s)" % (len(bad), bad[0])))
    if not bad:
        _stamp_pick_primary()
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--decomp", default=os.path.join(ROOT, "..", "albw-decomp-ai"))
    ap.add_argument("--jobs", type=int, default=albw_jobs())
    ap.add_argument("--only", default="")
    ap.add_argument("--snapshot", default="",
                    help="build from a source snapshot (tools/export_snapshot.py: decomp/), no Ghidra dump or decomp repo; "
                         "with --arch x86_64, <snapshot>/ghidra_alt/<ADDR>.c replaces a layout-critical matched source")
    ap.add_argument("--arch", choices=("x86", "x86_64", "armhf", "android", "android-arm64"), default="x86",
                    help="x86 = 32-bit intermediate build; x86_64 = the release target (tracks 64-bit health). "
                         "armhf = 32-bit ARM Linux (build/decomp-armhf); android = 32-bit ARM Android (build/decomp-android); "
                         "android-arm64 = experimental native AArch64 with ARM32 game layouts")
    a = ap.parse_args()
    global OUT, TARGET, CTORS, ARCH64, FPFLAGS, ARM64_BRIDGE, ARM64_LLC
    take_tree_lock()
    if a.arch == "armhf":
        OUT, TARGET, FPFLAGS = os.path.join(ROOT, "build", "decomp-armhf"), "armv7a-linux-gnueabihf", ARM_FLAGS
        os.environ["ALBW_ARCH"] = "armhf"
    if a.arch == "android":
        OUT, TARGET, FPFLAGS = os.path.join(ROOT, "build", "decomp-android"), ANDROID_TARGET, ANDROID_FLAGS
        os.environ["ALBW_ARCH"] = "android"
    if a.arch == "android-arm64":
        from pathlib import Path
        from arm64.compile import build_bridge
        llvm_bin = Path(shutil.which("clang")).parent
        ARM64_BRIDGE = str(build_bridge(llvm_bin, Path(ROOT) / "build" / "arm64-tools"))
        ARM64_LLC = str(llvm_bin / "llc")   # the frontend's own LLVM, as tools/arm64/link.py does
        OUT, TARGET, FPFLAGS = os.path.join(ROOT, "build", "decomp-android-arm64"), ANDROID_TARGET, ANDROID_FLAGS
        os.environ["ALBW_ARCH"] = "android-arm64"
    if a.arch == "x86_64":
        OUT, TARGET, ARCH64 = os.path.join(ROOT, "build", "decomp64"), "x86_64-linux-gnu", True
        os.environ["ALBW_ARCH"] = "x86_64"  # gen_stubs.system_symbols(): 64-bit libraries
    if a.snapshot:
        return snapshot_main(a)
    decomp = os.path.abspath(a.decomp)
    os.makedirs(OUT, exist_ok=True)
    # the game's static constructors (their source's _GLOBAL__sub_I_* is the function)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import gen_data, struct as _st
    code = open(os.path.join(decomp, "rom", "eu_code.bin"), "rb").read()
    emap = json.load(open(os.path.join(decomp, "shared", "eu_usa_map.json")))
    fn_of = {int(v["eu"], 16): "func_" + k for k, v in emap.items()}
    ctors, _ = gen_data.init_tables(code, lambda x: _st.unpack_from("<I", code, x - 0x100000)[0], fn_of)
    CTORS = {c[5:] for c in ctors}
    print("static constructors: %d" % len(CTORS))
    print("mirrored %d files" % mirror(decomp))

    matched = json.load(open(os.path.join(decomp, "functions.json")))
    ghidra = json.load(open(os.path.join(decomp, "nonmatching.json")))
    import_ghidra = load_decomp_tool(decomp, "import_ghidra")
    sys.modules["import_ghidra"] = import_ghidra  # cf_error_rewrite imports it by name
    global RETURNS_THIS
    if v4_enabled():
        os.environ.setdefault("ALBW_RETFIX", os.path.join(ROOT, "native", "robust", "systemic3", "retfix.json"))
        rt3 = os.path.join(ROOT, "native", "returns_this3.json")
        if os.path.exists(rt3):
            RETURNS_THIS = set(json.load(open(rt3)))
        print("V4 stage %d: retfix %s (%d), returns-this %d, FCONV %s" % (
            v4_stage(), os.environ["ALBW_RETFIX"], len(import_ghidra.v4_retfix()), len(RETURNS_THIS), fconv_enabled()))
    # Ghidra with full auto-analysis (real parameter counts) is preferred over the earlier
    # no-analysis dumps (decomp's src/nonmatching and build/ghidra_all)
    analyzed_dir = next((d for d in (os.path.join(ROOT, "build", "ghidra_analyzed2"), os.path.join(ROOT, "build", "ghidra_analyzed")) if os.path.isdir(d)), "")
    # tools/systemic_rebuild.sh: another dump (default off). Its converted sources go to
    # ghidra_fallback/<dump name>/..., so the default build's files are never overwritten.
    alt_dir = os.environ.get("ALBW_GHIDRA_DIR")
    fb_sub = os.environ.get("ALBW_FALLBACK_SUBDIR") or (os.path.basename(os.path.normpath(alt_dir)) if alt_dir else "")
    if v4_enabled() and not os.environ.get("ALBW_FALLBACK_SUBDIR"):
        fb_sub += "_v4"  # never reuse V2/V3 conversions of the same dump (mtime cache)
    if alt_dir:
        analyzed_dir = os.path.abspath(alt_dir)
        print("Ghidra dump: %s -> ghidra_fallback/%s (ALBW_CONVERT_V2=%s)"
              % (analyzed_dir, fb_sub, os.environ.get("ALBW_CONVERT_V2", "")))
    fallback_dir = analyzed_dir if os.path.isdir(analyzed_dir) else os.path.join(ROOT, "build", "ghidra_all")

    eu2usa = {v["eu"].lower(): k for k, v in json.load(open(os.path.join(decomp, "shared", "eu_usa_map.json"))).items()}
    extra_path = os.environ.get("ALBW_EXTRA_FUNCTIONS") or os.path.join(ROOT, "native", "extra_functions.json")
    extra = json.load(open(extra_path)) if os.path.exists(extra_path) else {}  # USA -> EU
    for usa, eu in extra.items():  # functions outside the map; a map start keeps the map's name
        eu2usa.setdefault(eu.lower(), usa)
    extra_dir = os.environ.get("ALBW_GHIDRA_EXTRA_DIR") or os.path.join(ROOT, "build", "ghidra_extra")

    def eu_fun_to_usa(text):
        """Ghidra's own FUN_<EU address> names -> func_<USA address> (unknown starts stay FUN_)."""
        def fix(m):
            a = m.group(1)
            if a in eu2usa:
                return "func_" + eu2usa[a]
            if int(a, 16) < 0x110000:  # Thumb C runtime at the start of the code: same address in USA
                return "func_%08X" % int(a, 16)
            return m.group(0)
        return re.sub(r"\b(?:thunk_)?FUN_([0-9a-f]{8})\b", fix, text)

    sigs = import_ghidra.signatures(fallback_dir) if fallback_dir else {}
    mapfix = set()
    if os.path.isdir(MAPFIX_DIR) and os.environ.get("ALBW_MAPFIX", "1") != "0":
        mapfix = {f[5:13] for f in os.listdir(MAPFIX_DIR) if f.startswith("func_") and f.endswith(".c")}
        sigs.update(import_ghidra.signatures(MAPFIX_DIR))   # their prototypes, not the old bodies'
        print("map fix: %d corrected Ghidra dumps (build/ghidra_mapfix), %d name fixes" % (len(mapfix), len(GHIDRA_NAME_FIXES)))
    if os.environ.get("ALBW_CONVERT_V3") == "1" and os.path.isdir(extra_dir):
        # V3: one signature table: functions outside the decomp table (ghidra_extra*) are
        # prototyped too (before: `extern int f();`, float arguments passed as doubles)
        for k, v in import_ghidra.signatures(extra_dir).items():
            sigs.setdefault(k, v)
    # return classes the native definitions have (on i386 a float/int return mismatch corrupts
    # the x87 stack, native/gameplay/AUDIT.md): memmove returns the destination pointer (Ghidra
    # typed it float because s0 survives the call); the state machine changeState returns nothing
    sigs.update(SIG_OVERRIDES)
    if v4_enabled():
        for k in SIG_OVERRIDES:  # the native definitions' classes win
            import_ghidra.v4_retfix().pop(k, None)
    print("callee prototypes from Ghidra: %d" % len(sigs))

    def lab_data_rewrite(text):
        """Code labels used as data (the corrected-map dumps, build/ghidra_mapfix: addresses the old
        map called function starts were never typed as data in that Ghidra project):
        `&LAB_<a>` of a NUL-terminated printable string stored among the code -> s_cf_<a> (gen_data
        LABEL_NAME, as the compilefix class of 00254EFC); `_LAB_<a>` (a word read at <a>: literal
        pool) -> _DAT_<a>. Plain `LAB_<a>` (goto targets and labels) is left alone."""
        def is_str(a):
            o = a - 0x100000
            if not (0 <= o < len(code)):
                return False
            e = code.find(b"\0", o, o + 256)
            return e - o >= 2 and all(0x20 <= c < 0x7F for c in code[o:e])
        text = re.sub(r"&LAB_([0-9a-f]{8})\b", lambda m: ("s_cf_%s" % m.group(1)) if is_str(int(m.group(1), 16)) else m.group(0), text)
        return re.sub(r"\b_LAB_([0-9a-f]{8})\b", r"_DAT_\1", text)

    def ghidra_source(addr):
        """Per-address Ghidra C (mirrored path relative to OUT), or None."""
        raw = os.path.join(MAPFIX_DIR, "func_%s.c" % addr) if addr in mapfix else ""
        if not raw:
            raw = os.path.join(fallback_dir, "func_%s.c" % addr)
        if not os.path.exists(raw):
            raw = os.path.join(extra_dir, "func_%s.c" % addr)  # functions missing from the table
        if not os.path.exists(raw) and addr in ghidra:
            return ghidra[addr]["path"]
        if not os.path.exists(raw):
            return None
        rel = os.path.join("ghidra_fallback", fb_sub, addr[:3], "func_%s.c" % addr)
        dst = os.path.join(OUT, rel)
        stale = not os.path.exists(dst) or os.path.getmtime(dst) < os.path.getmtime(raw)
        if not stale and (mapfix or GHIDRA_NAME_FIXES):
            # converted before the map-fix integration: redo it when the integration changes the
            # text (a corrected dump, or an old-map name in the raw text); others stay cached
            with open(dst, encoding="utf-8", errors="replace") as fh:
                marked = fh.readline().startswith(MAPFIX_MARK)
            if not marked:
                rt = open(raw, encoding="utf-8", errors="replace").read()
                stale = addr in mapfix or bool(RE_GHIDRA_NAME_FIX.search(rt))
        if stale:
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            text = lab_data_rewrite(ghidra_name_fix(open(raw, encoding="utf-8", errors="replace").read()))
            # FUN_<EU> -> func_<USA> *before* convert(): convert() declares the callees it sees,
            # so a callee still spelled FUN_ was called through an implicit `int f()` (float
            # arguments promoted to double). 1054 Ghidra sources call a FUN_ name; 6 failures.
            if v4_enabled():
                text = rewrite(import_ghidra.convert(RE_MEMMOVE_FLOAT.sub(r'\1', code_strings(virtual_this(void_tail_returns(eu_fun_to_usa(text), addr, sigs)))), addr, sigs))
            else:
                text = rewrite(eu_fun_to_usa(import_ghidra.convert(RE_MEMMOVE_FLOAT.sub(r'\1', code_strings(virtual_this(void_tail_returns(text, addr, sigs)))), addr, sigs)))
            if ARCH64:
                text = ptr32_rewrite(text)
            with open(dst, "w") as fh:
                fh.write(MAPFIX_MARK + "\n" + text)
        return rel

    # A matched source is used only when it belongs to exactly one address: files shared by many
    # addresses ("twins") match shape only, with different callees/data per address, so each of
    # those addresses gets its own Ghidra decompilation instead.
    users = collections.Counter(e["path"] for e in matched.values() if e["status"] in ("honest", "hack"))
    # round-2 systemic checks (default off, tools/matched_abi.py): matched sources that pass fewer
    # register arguments than the callee reads (ALBW_MATCHED_ARGCHECK=1), or whose prototypes map
    # ARM argument registers to other i386 slots than the Ghidra side / return structs by value
    # (ALBW_MATCHED_ABICHECK=1: long long in r2:r3, float/int order, sret) are built from their
    # Ghidra decompilation instead
    abi_flagged = {}
    chk_args = os.environ.get("ALBW_MATCHED_ARGCHECK") == "1"
    chk_abi = os.environ.get("ALBW_MATCHED_ABICHECK") == "1"
    if chk_args or chk_abi:
        import matched_abi
        cand = {ad: e["path"] for ad, e in matched.items() if e["status"] in ("honest", "hack") and users[e["path"]] == 1}
        abi_flagged, st = matched_abi.check(cand, OUT, os.path.join(OUT, "abi_ir"), sigs, args=chk_args, abi=chk_abi,
                                            jobs=a.jobs)
        abi_flagged = {ad: why for ad, why in abi_flagged.items() if ghidra_source(ad)}
        json.dump({"stats": st, "flagged": abi_flagged}, open(os.path.join(OUT, "matched_abi.json"), "w"), indent=1,
                  sort_keys=True)
        print("matched ABI check (args=%s abi=%s): %d matched functions built from Ghidra instead %s"
              % (chk_args, chk_abi, len(abi_flagged), dict(st)))
    by_path = collections.defaultdict(list)
    source_of = {}
    asm_flagged = {addr for addr, e in matched.items() if e["status"] in ("honest", "hack")
                   and users[e["path"]] == 1 and asm_semantic(os.path.join(decomp, e["path"]))}
    if asm_flagged:
        print("matched sources with computing __asm blocks, built from Ghidra: %s" % sorted(asm_flagged))
    for addr, e in matched.items():
        # ALBW_OWN_ONLY=1: no matched sources from the decomp repository: every function from our
        # own Ghidra dumps (branch own-decomp: the whole game code under the port's license)
        if os.environ.get("ALBW_OWN_ONLY") != "1" and \
                e["status"] in ("honest", "hack") and users[e["path"]] == 1 and addr not in abi_flagged \
                and addr not in asm_flagged:
            by_path[e["path"]].append(addr)
            source_of[addr] = "matched"
    for addr in set(matched) | set(ghidra) | set(extra):
        if addr in source_of:
            continue
        if v4_stage() >= 2 and addr in V4_NOT_FUNCTIONS:
            continue
        g = ghidra_source(addr)
        if g:
            by_path[g].append(addr)
            source_of[addr] = "ghidra"
    only = set(x.upper() for x in a.only.split(",") if x)
    jobs = [(p, sorted(ad), None) for p, ad in sorted(by_path.items()) if not only or only & set(ad)]
    _invalidate_stale_pick_primary(jobs)
    open_job_cache()
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        res = list(ex.map(build_one, jobs))

    # names nobody can resolve: not address-named, not aliased, not system library, not defined
    import gen_stubs
    system = gen_stubs.system_symbols()
    aliases = set()
    for f in ("symbol_aliases.txt", "symbol_aliases_manual.txt"):
        path = os.path.join(ROOT, "native", f)
        if os.path.exists(path):
            aliases |= {l.split()[0] for l in open(path) if l.strip() and not l.startswith("#")}
    defined_all = {d for r in res if r["ok"] for d in r["defs"]}

    # Ghidra intrinsics (pc reads, cdp / ldc, vsqrt) have no definition: a matched source that
    # references one cannot work (0040E74C's matched text called __current_pc, a link tripwire, at
    # boot once the map fix changed which source the ABI check picked), so it falls back to Ghidra
    GHIDRA_INTRINSICS = {"__current_pc", "coprocessor_function", "coprocessor_load", "coprocessor_store",
                         "coprocessor_moveto", "coprocessor_movefromRt", "__sqrtf"}

    def unresolvable(name):
        if name in GHIDRA_INTRINSICS:
            return True
        return not (name.startswith(("func_", "data_", "DAT_", "PTR_", "_DAT_", "__")) or "Ram" in name
                    or name == "_GLOBAL_OFFSET_TABLE_"  # provided by the linker (PIC code)
                    or name in aliases or name in system or name in defined_all
                    or re.match(r"^[su]_.*_[0-9a-f]{8}$", name))

    # second round: matched sources whose function could not be identified, that failed to
    # compile, or that reference names nothing can resolve (generic names like g/reg/dtor from
    # permuter-style matches) fall back to the address's Ghidra decompilation
    retry = []
    why = collections.Counter()
    layout_why, layout_n = collections.Counter(), 0
    matched_paths = {r["path"] for r in res if source_of.get(r["addrs"][0]) == "matched"}
    for r in res:
        if source_of.get(r["addrs"][0]) != "matched":
            continue
        miss = r["addrs"] if not r["ok"] else r["missing_primary"]
        if r["ok"] and any(unresolvable(u) for u in r["und"]):
            miss = r["addrs"]
            why.update(u for u in r["und"] if unresolvable(u))
        if r["ok"] and r.get("layout64"):
            # 64-bit: pointer-sized words in game memory -> the Ghidra version (4-byte words)
            miss = r["addrs"]
            layout_why.update(r["layout64"])
            layout_n += 1
        for addr in miss:
            g = ghidra_source(addr)
            if g:
                retry.append((g, [addr], None))
                source_of[addr] = "ghidra"
    if retry:
        with cf.ThreadPoolExecutor(a.jobs) as ex:
            fb = list(ex.map(build_one, retry))
        # a matched object whose address now has a working Ghidra fallback must leave the link:
        # both export the same weak func_<ADDR>, and ld would keep whichever comes first (the
        # matched one, with its unresolvable names turned into tripwire stubs)
        replaced = {ad for r in fb if r["ok"] for ad in r["primary"]}
        res = [r for r in res if not (r["path"] in matched_paths and set(r["addrs"]) <= replaced)]
        res += fb
        print("fallback to Ghidra for %d matched functions (unidentified or not compiling)" % len(retry))
        print("  most common unresolvable names: %s" % why.most_common(25))
    close_job_cache()
    if ARCH64:
        print("64-bit layout-critical matched sources (pointer-sized game-memory words): %d %s"
              % (layout_n, dict(layout_why)))
    print("sources: %d matched, %d Ghidra" % (sum(v == "matched" for v in source_of.values()),
                                              sum(v == "ghidra" for v in source_of.values())))

    # final outcome per address: a later (fallback) success supersedes an earlier failure
    done = {a for r in res if r["ok"] for a in r["primary"]}
    ok = [r for r in res if r["ok"]]
    failed = [r for r in res if not r["ok"] and not set(r["addrs"]) <= done]
    defined = set()
    for r in ok:
        defined.update(r["defs"])
    und = collections.Counter()
    for r in ok:
        for u in r["und"]:
            if u not in defined:
                und[u] += 1
    have_fn = {a for r in ok for a in r["primary"]}
    no_primary = [(r["path"], a) for r in ok for a in r["missing_primary"] if a not in done]
    kinds = collections.Counter()
    for u in und:
        kinds["function" if u.startswith("func_") else "data" if u.startswith("data_") else
              "ghidra-pool(EU)" if "Ram" in u or u.startswith("DAT_") else "other"] += 1
    fails = collections.Counter(re.sub(r"'[^']*'", "'X'", r["error"])[:90] for r in failed)
    objects = [os.path.join(OUT, "obj", r["path"] + ".final.o") for r in ok]
    rep = {"objects": objects, "sources": len(res), "compiled": len(ok), "failed": [(r["path"], r["error"]) for r in failed],
           "functions_exported": len(have_fn), "functions_total": len(source_of),
           "no_primary": no_primary, "unresolved": dict(und.most_common())}
    json.dump(rep, open(os.path.join(OUT, "report.json"), "w"), indent=1)
    if not failed and not a.only and os.environ.get("ALBW_OWN_ONLY") != "1" and not abi_flagged:
        _stamp_pick_primary()
    print("sources %d | compiled %d | failed %d" % (len(res), len(ok), len(failed)))
    print("functions exported under func_<ADDR>: %d of %d with source (no clear primary symbol: %d)"
          % (len(have_fn), len(source_of), len(no_primary)))
    print("unresolved symbols: %d  %s" % (len(und), dict(kinds)))
    print("top compile failures:")
    for e, n in fails.most_common(12):
        print("  %5d  %s" % (n, e))
    # a matched C++ source with a pointer-to-member call tools/pmf_call_fix.py cannot rewrite is never
    # compiled (its address may have built from Ghidra instead): the build fails until it is fixed
    pmf_bad = sorted({r["error"] for r in res if not r["ok"] and r["error"].startswith("pmf:")})
    if pmf_bad:
        for e in pmf_bad:
            print("PMF ERROR (not compiled): %s" % e)
        print("%d matched C++ source(s) with unrewritable pointer-to-member calls" % len(pmf_bad))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
