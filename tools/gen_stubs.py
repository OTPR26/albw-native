#!/usr/bin/env python3
"""Tripwire stubs for every symbol still unresolved after linking the game.

  python3 tools/gen_stubs.py build/albw_game.o native-object.o ... > build/stubs.c

Each unresolved function gets a definition that aborts with its name and caller, so running the
game reports exactly which missing piece is needed next. Unresolved data gets a zeroed 4 KiB
block (also listed in the output). Generated into build/: the list changes as work lands.
"""
import os
import platform
import re
import shutil
import subprocess
import sys

_NM = shutil.which("llvm-nm") or "nm"


def syms(obj, *flags):
    out = subprocess.run([_NM, *flags, "--format=just-symbols", obj], capture_output=True, text=True)
    return set(out.stdout.split())


def strong_undefs(obj):
    """Return strong ('U') undefined symbols, ignoring weak ('w') optional references."""
    out = subprocess.run([_NM, "-u", obj], capture_output=True, text=True)
    if out.returncode != 0:
        sys.exit(f"{_NM} -u failed on {obj}: {out.stderr.strip()}")
    res = set()
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] == "U":
            res.add(parts[-1])
    return res


def _nm_lines(objs, *flags):
    """{object: its nm output lines} for many objects in few nm runs (each line printed as
    `<object>: <line>` with -A, in argument order); exits when nm fails on any of them."""
    res = {o: [] for o in objs}
    step = 400   # objects per run (command-line length)
    for k in range(0, len(objs), step):
        chunk = objs[k:k + step]
        out = subprocess.run([_NM, "-A", *flags, *chunk], capture_output=True, text=True)
        if out.returncode != 0:
            sys.exit(f"{_NM} {' '.join(flags)} failed on {' '.join(chunk)}: {out.stderr.strip()}")
        i = 0
        for line in out.stdout.splitlines():
            # the objects' blocks come in argument order: advance to the one this line names
            # (`<object>: <line>` from llvm-nm, `<object>:<line>` from GNU nm)
            while i < len(chunk) and not line.startswith(chunk[i] + ":"):
                i += 1
            if i == len(chunk):
                sys.exit(f"{_NM}: unexpected output line {line!r}")
            rest = line[len(chunk[i]) + 1:]
            res[chunk[i]].append(rest[1:] if rest.startswith(" ") else rest)
    return res


def defined_and_strong_undefs(objs):
    """(union of syms(o, "--defined-only", "--extern-only"), union of strong_undefs(o)) over objs,
    from batched nm runs instead of two runs per object (tools/tests/build_cache_test.py checks
    that both give the same sets)."""
    defined, undefined = set(), set()
    for lines in _nm_lines(objs, "--defined-only", "--extern-only", "--format=just-symbols").values():
        for line in lines:
            defined.update(line.split())
    for lines in _nm_lines(objs, "-u").values():
        for line in lines:
            parts = line.split()
            if len(parts) >= 2 and parts[0] == "U":
                undefined.add(parts[-1])
    return defined, undefined


# ALBW_ARCH=x86_64 (tools/link64.sh, build_decomp.py --arch x86_64): the 64-bit libraries. ALBW_ARCH=armhf: 32-bit ARM
# Library folders differ by distribution: Arch /usr/lib32, Debian/Ubuntu /usr/lib/i386-linux-gnu (and
# /lib/...), Fedora/openSUSE /usr/lib; build.sh's own SDL3 in build/deps. A library not found here had
# its functions stubbed, and the stubs shadowed the real ones (Ubuntu: "stub SDL_Init called").
_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if os.environ.get("ALBW_ARCH") == "x86_64":
    _DIRS = ["/usr/lib", "/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib64", "/lib64"]
elif os.environ.get("ALBW_ARCH") == "armhf":   # built on a 32-bit ARM system (tools/link.sh ALBW_ARCH=armhf)
    _DIRS = ["/usr/lib", "/usr/lib/arm-linux-gnueabihf", "/lib/arm-linux-gnueabihf"]
elif os.environ.get("ALBW_ARCH") in ("android", "android-arm64"):   # NDK sysroot (API 24) + build/deps/sdl3-android-armeabi-v7a
    _NDK = os.environ.get("ANDROID_NDK_HOME") or os.path.join(os.path.expanduser("~"), "Android", "Sdk", "ndk", "30.0.14904198")
    _NDK_HOST = "darwin-x86_64" if platform.system() == "Darwin" else "linux-x86_64"
    _ARM64 = os.environ.get("ALBW_ARCH") == "android-arm64"
    _TRIPLE = "aarch64-linux-android" if _ARM64 else "arm-linux-androideabi"
    _ABI = "arm64-v8a" if _ARM64 else "armeabi-v7a"
    _DIRS = [os.path.join(_NDK, "toolchains", "llvm", "prebuilt", _NDK_HOST, "sysroot", "usr", "lib", _TRIPLE, "24"),
             os.path.join(_ROOT, "build", "deps", "sdl3-android-" + _ABI, "lib")]
else:
    _DIRS = [os.path.join(_ROOT, "build", "deps", "sdl3-i686", "lib"), "/usr/lib32",
             "/usr/lib/i386-linux-gnu", "/lib/i386-linux-gnu"]
    if os.path.isdir("/usr/lib64") and not os.path.isdir("/usr/lib32"):
        _DIRS += ["/usr/lib", "/lib"]   # Fedora / openSUSE: 32-bit in /usr/lib (64-bit on Arch)


def _find(name):
    for d in _DIRS:
        p = os.path.join(d, name)
        if os.path.exists(p):
            return p
    sys.exit("gen_stubs: %s not found in %s (32-bit library missing?)" % (name, ", ".join(_DIRS)))


def _system_libs():
    if os.environ.get("ALBW_ARCH") in ("android", "android-arm64"):
        names = ("libc.so", "libm.so", "libdl.so", "libSDL3.so", "libz.so", "liblog.so", "libandroid.so", "libEGL.so")
    else:
        names = ("libc.so.6", "libm.so.6", "libSDL3.so.0", "libz.so.1")  # libz: save states
    return [_find(n) for n in names]


def system_symbols():
    """Names the system libraries provide: never stub those (a stub would shadow libc)."""
    out = set()
    if os.environ.get("ALBW_ARCH") == "android-arm64":
        # ELF section boundaries are supplied by lld at the final shared-library link.
        out.update({"__start_albw_layout_fixups", "__stop_albw_layout_fixups",
                    "__start_albw_data_fixups", "__stop_albw_data_fixups"})
    for lib in _system_libs():
        r = subprocess.run([_NM, "-D", "--defined-only", "--format=just-symbols", lib], capture_output=True, text=True)
        out |= {x.split("@")[0] for x in r.stdout.split()}
    # Android: what every NDK library links statically (atexit in crtbegin_so.o, __emutls_get_address
    # for thread-locals below API 29, the ARM EABI helpers, the unwinder)
    if os.environ.get("ALBW_ARCH") in ("android", "android-arm64"):
        import glob
        tc = os.path.join(_NDK, "toolchains", "llvm", "prebuilt", _NDK_HOST)
        for a in (glob.glob(os.path.join(tc, "lib", "clang", "*", "lib", "linux", "libclang_rt.builtins-" + ("aarch64" if _ARM64 else "arm") + "-android.a"))
                  + glob.glob(os.path.join(tc, "lib", "clang", "*", "lib", "linux", "aarch64" if _ARM64 else "arm", "libunwind.a"))
                  + [os.path.join(_DIRS[0], "crtbegin_so.o")]):
            r = subprocess.run([_NM, "--defined-only", "--format=just-symbols", a], capture_output=True, text=True)
            out |= set(r.stdout.split())
    # and the static part of the C library every program links (ARM glibc has atexit only there)
    for d in _DIRS:
        nonshared = os.path.join(d, "libc_nonshared.a")
        if os.path.exists(nonshared):
            r = subprocess.run([_NM, "--defined-only", "--format=just-symbols", nonshared], capture_output=True, text=True)
            out |= set(r.stdout.split())
            break
    return out


def main():
    # --defs=LIB: only contributes definitions (a prebuilt library linked as well, e.g. the Qt
    # frontend; its own undefined references are resolved by its libraries, never stubbed)
    objs = [x for x in sys.argv[1:] if not x.startswith("--defs=")]
    system = system_symbols()
    defined, undefined = set(), set()
    for x in sys.argv[1:]:
        if x.startswith("--defs="):
            defined |= syms(x[len("--defs="):], "--defined-only", "--extern-only")
    # exported definitions only; strong undefined references (all objects in a few nm runs)
    d, u = defined_and_strong_undefs(objs)
    defined |= d
    undefined |= u
    # versioned references (name@GLIBC_x, native/runtime/glibc_compat.c) are bound by the libraries
    missing = sorted(x for x in undefined - defined if "@" not in x)
    libc_like = re.compile(r"^(mem|str|__aeabi_|__cxa_|_Unwind|__gxx|__stack_chk|__asan_|__ubsan_|__sanitizer_|__lsan_|_GLOBAL_OFFSET_TABLE_$|__dso_handle$)")
    out = ['/* generated by tools/gen_stubs.py: tripwires for unresolved symbols */',
           '#include "../native/runtime/runtime.h"', ""]
    nfun = ndat = 0
    for i, s in enumerate(missing):
        if libc_like.match(s) or s in system:
            continue  # provided by the C library / compiler runtime at final link
        m = re.match(r"^DAT_0000([0-9a-f]{4})$", s)
        if m:
            # Ghidra's name for a small CONSTANT below the image (`&DAT_00000040` = 0x40, compared
            # with a byte in the text provider 00167E44): every use takes the address, so the
            # symbol is the number itself (absolute), not a data block. As a 4 KiB stub the
            # comparison never matched and the dialogue box got a 16-character buffer (BOOT_LOG 107 [3d])
            out.append('__asm__(".globl %s\\n.set %s, 0x%s");' % (s, s, m.group(1)))
            ndat += 1
            continue
        if s.startswith(("data_", "DAT_", "_ZTV", "_ZTI", "_ZTS")) or re.match(r"^[a-z]*Ram[0-9a-f]{8}$", s):
            out.append('__attribute__((aligned(16), visibility("hidden"))) unsigned char stub_data_%d[4096] __asm__("%s");' % (i, s))
            ndat += 1
            continue
        # hidden: the binary is linked with -rdynamic, and an exported stub named like a C++
        # runtime symbol (_ZdlPv, _ZTVN10__cxxabiv1...) would interpose libstdc++ for host
        # libraries (GL/EGL drivers) loaded at run time
        out.append('void stub_%d(void) __asm__("%s") __attribute__((visibility("hidden")));' % (i, s))
        out.append('void stub_%d(void) { runtime_fatal("stub %s called from %%p", __builtin_return_address(0)); }'
                   % (i, s.replace('"', '')))
        nfun += 1
    print("\n".join(out))
    print("tripwire stubs: %d functions, %d data blocks" % (nfun, ndat), file=sys.stderr)


if __name__ == "__main__":
    main()
