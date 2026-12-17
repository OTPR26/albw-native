#!/usr/bin/env python3
"""The experimental Android ARM64 build's own tools (tools/arm64): when the layout bridge executable is
rebuilt, and when tools/arm64/link.py's retry mode may reuse a native object (no NDK, no LLVM
development headers: llvm-config and clang++ are stand-ins in a temporary directory); and the bridge's
golden IR and AArch64 assembly (Golden: needs the pinned LLVM, tools/llvm_version, with its development
headers, else skipped with a message).

    python3 tools/tests/arm64_tools_test.py
    python3 tools/tests/arm64_tools_test.py --regen   # rewrite the golden inputs and expected outputs
"""
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools", "arm64"))
sys.dont_write_bytecode = True

import compile as a64  # noqa: E402

PIN = open(os.path.join(ROOT, "tools", "llvm_version")).read().strip()


def write(path, text, mtime_ns=None):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    if mtime_ns is not None:
        os.utime(path, ns=(mtime_ns, mtime_ns))


@unittest.skipIf(os.name == "nt", "stand-in tools are shell scripts")
class BridgeRebuild(unittest.TestCase):
    """build_bridge rebuilds the bridge when what it is built from changes (its source text, the LLVM
    it is built against), whatever the timestamps say, and never otherwise."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name)
        self.saved = a64.HERE
        a64.HERE = t / "arm64"
        self.src = a64.HERE / "layout_bridge.cpp"
        self.old = time.time_ns() - 3600 * 10**9
        write(self.src, "// bridge v1\n", self.old)
        self.bin = t / "llvm" / "bin"
        self.version = t / "llvm-version"
        self.log = t / "clang++.log"
        write(self.version, PIN + ".1.0\n")
        write(self.bin / "llvm-config",
              '#!/bin/sh\nif [ "$1" = --version ]; then cat "%s"; exit 0; fi\necho\n' % self.version)
        write(self.bin / "clang++",
              '#!/bin/sh\necho build >> "%s"\nwhile [ $# -gt 0 ]; do\n'
              '  if [ "$1" = -o ]; then echo bridge > "$2"; fi; shift\ndone\n' % self.log)
        self.tool_version = t / "tool-version"   # what the stand-in clang and llc report
        write(self.tool_version, PIN + ".1.0\n")
        write(self.bin / "clang", '#!/bin/sh\necho "Ubuntu clang version $(cat "%s")"\n' % self.tool_version)
        write(self.bin / "llc", '#!/bin/sh\necho "LLVM (http://llvm.org/):"\n'
                                'echo "  LLVM version $(cat "%s")"\n' % self.tool_version)
        for f in ("llvm-config", "clang++", "clang", "llc"):
            os.chmod(self.bin / f, 0o755)
        self.out = t / "arm64-tools"

    def tearDown(self):
        a64.HERE = self.saved
        self.tmp.cleanup()

    def builds(self):
        return len(self.log.read_text().splitlines()) if self.log.exists() else 0

    def test_built_once(self):
        exe = a64.build_bridge(self.bin, self.out)
        self.assertTrue(exe.exists())
        a64.build_bridge(self.bin, self.out)
        self.assertEqual(self.builds(), 1)

    def test_source_text_changed_older_timestamp(self):
        """an edit that keeps an old timestamp (a checkout, cp -p) still rebuilds"""
        a64.build_bridge(self.bin, self.out)
        write(self.src, "// bridge v2\n", self.old)
        a64.build_bridge(self.bin, self.out)
        self.assertEqual(self.builds(), 2)

    def test_llvm_release_changed(self):
        """another LLVM (llvm-config --version), same source: the bridge links against other libraries"""
        a64.build_bridge(self.bin, self.out)
        write(self.version, PIN + ".1.1\n")
        a64.build_bridge(self.bin, self.out)
        self.assertEqual(self.builds(), 2)

    def test_newer_timestamp_same_text_no_rebuild(self):
        a64.build_bridge(self.bin, self.out)
        os.utime(self.src)
        a64.build_bridge(self.bin, self.out)
        self.assertEqual(self.builds(), 1)

    def test_pin_enforced_for_the_bridge(self):
        """tools/llvm_version is the one LLVM major: a bridge built against another is refused"""
        major = str(int(PIN) + 1)
        write(self.version, major + ".1.0\n")
        with self.assertRaisesRegex(RuntimeError, "tools/llvm_version"):
            a64.build_bridge(self.bin, self.out)
        self.assertEqual(self.builds(), 0)

    def test_pin_enforced_for_clang_and_llc(self):
        """the frontend (clang) and backend (llc) next to llvm-config must be the pinned major too"""
        write(self.tool_version, str(int(PIN) - 1) + ".1.0\n")
        with self.assertRaisesRegex(RuntimeError, "tools/llvm_version"):
            a64.build_bridge(self.bin, self.out)

    def test_pin_matches(self):
        self.assertEqual(a64.check_llvm_pin(self.bin), int(PIN))

    def test_tampered_executable_rebuilt(self):
        exe = a64.build_bridge(self.bin, self.out)
        exe.write_text("something else\n")
        a64.build_bridge(self.bin, self.out)
        self.assertEqual(self.builds(), 2)


class RetryRecord(unittest.TestCase):
    """tools/arm64/link.py ALBW_ARM64_RETRY=1 reuses a native object only when the record written with
    it still matches: the same commands, the same tools, every file the compiler read unchanged."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name)
        self.src = t / "src.c"
        self.hdr = t / "inc" / "a.h"
        write(self.src, '#include "inc/a.h"\nint f(void) { return A; }\n')
        write(self.hdr, "#define A 1\n")
        self.obj = t / "obj" / "src.o"
        write(self.obj, "object\n")
        self.dep = t / "obj" / "src.d"
        write(self.dep, "%s: %s \\\n  %s\n" % (self.obj.with_suffix(".native.ll"), self.src, self.hdr))
        self.cmds = [["clang", "-O2", str(self.src)], ["bridge", "in", "out"], ["llc", "x"]]
        self.tools = "bridge sha + llc --version"
        a64.write_input_record(self.obj, self.cmds, self.dep, self.tools)

    def tearDown(self):
        self.tmp.cleanup()

    def reusable(self, cmds=None, tools=None):
        return a64.input_record_matches(self.obj, cmds or self.cmds, tools or self.tools)

    def test_unchanged_reused(self):
        self.assertTrue(self.reusable())

    def test_header_changed(self):
        write(self.hdr, "#define A 2\n")
        self.assertFalse(self.reusable())

    def test_source_changed(self):
        write(self.src, "int f(void) { return 3; }\n")
        self.assertFalse(self.reusable())

    def test_command_changed(self):
        self.assertFalse(self.reusable(cmds=[["clang", "-O1", str(self.src)], *self.cmds[1:]]))

    def test_tools_changed(self):
        self.assertFalse(self.reusable(tools="another bridge"))

    def test_object_changed(self):
        write(self.obj, "another object\n")
        self.assertFalse(self.reusable())

    def test_no_record(self):
        os.remove(str(self.obj) + a64.INPUT_RECORD_SUFFIX)
        self.assertFalse(self.reusable())

    def test_dependency_edited_during_compile(self):
        """a file the compiler read changed after the compile started: the object may hold the old
        text, so no record vouches for it"""
        started = time.time_ns()
        time.sleep(0.01)
        write(self.hdr, "#define A 3\n")
        a64.write_input_record(self.obj, self.cmds, self.dep, self.tools, started)
        self.assertFalse(self.reusable())

    def test_missing_dependency_not_reused(self):
        """a file the compiler read that is gone (when the record is written, and still): a fresh compile
        would fail, so the object is not reused"""
        os.remove(self.hdr)
        a64.write_input_record(self.obj, self.cmds, self.dep, self.tools, time.time_ns() - 10**9)
        self.assertFalse(self.reusable())

    def tool_dir(self, name, clang_version):
        d = Path(self.tmp.name) / name
        for tool, text in (("llc", "LLVM version 23.1.0"), ("clang", clang_version)):
            write(d / tool, "#!/bin/sh\necho '%s'\n" % text)
            os.chmod(d / tool, 0o755)
        return d

    def test_retry_tools_compiler_environment(self):
        """CPATH and the other variables clang reads change an object without changing a command (F4)"""
        bridge = Path(self.tmp.name) / "bridge"
        write(bridge, "bridge\n")
        d = self.tool_dir("llvm", "clang version 23.1.0")
        saved = os.environ.pop("CPATH", None)
        try:
            plain = a64.retry_tools(bridge, d)
            os.environ["CPATH"] = "/somewhere"
            self.assertNotEqual(plain, a64.retry_tools(bridge, d))
        finally:
            os.environ.pop("CPATH", None)
            if saved is not None:
                os.environ["CPATH"] = saved

    def test_retry_tools_clang_identity(self):
        """another clang in place of the old one, next to the same llc (F4)"""
        bridge = Path(self.tmp.name) / "bridge"
        write(bridge, "bridge\n")
        before = a64.retry_tools(bridge, self.tool_dir("llvm", "clang version 23.1.0"))
        import buildcache   # (on sys.path once retry_tools ran)
        buildcache._TOOL_IDS.clear()   # a later build: `--version` asked again
        self.assertNotEqual(before, a64.retry_tools(bridge, self.tool_dir("llvm", "clang version 23.1.1")))

    def test_dep_paths_with_spaces(self):
        spaced = Path(self.tmp.name) / "a b" / "c.h"
        write(spaced, "x\n")
        write(self.dep, "%s: %s %s\n" % (self.obj, self.src, str(spaced).replace(" ", "\\ ")))
        a64.write_input_record(self.obj, self.cmds, self.dep, self.tools)
        self.assertTrue(self.reusable())
        write(spaced, "y\n")
        self.assertFalse(self.reusable())


class NdkPin(unittest.TestCase):
    """the NDK revision the ARM64 port is tested with: one value, the default the other build scripts use"""

    def test_same_default_everywhere(self):
        for rel in ("tools/link.sh", "tools/build_decomp.py", "tools/gen_stubs.py"):
            with self.subTest(file=rel):
                self.assertIn(a64.TESTED_NDK, open(os.path.join(ROOT, rel)).read())
        self.assertIn(a64.TESTED_NDK, open(os.path.join(ROOT, "tools", "arm64", "README.md")).read())

    def test_revision_read(self):
        with tempfile.TemporaryDirectory() as t:
            write(Path(t) / "source.properties", "Pkg.Desc = Android NDK\nPkg.Revision = 30.0.14904198\n")
            self.assertEqual(a64.ndk_revision(t), "30.0.14904198")
            self.assertEqual(a64.ndk_revision(Path(t) / "missing"), None)

    def test_other_revision_warns_once(self):
        import contextlib
        import io
        with tempfile.TemporaryDirectory() as t:
            (Path(t) / "toolchains" / "llvm" / "prebuilt" / "linux-x86_64").mkdir(parents=True)
            (Path(t) / "toolchains" / "llvm" / "prebuilt" / "darwin-x86_64").mkdir(parents=True)
            saved = list(a64._NDK_WARNED)
            try:
                for rev, warns in (("30.0.14904198-beta1", False), ("29.0.1", True)):
                    del a64._NDK_WARNED[:]
                    write(Path(t) / "source.properties", "Pkg.Revision = %s\n" % rev)
                    err = io.StringIO()
                    with contextlib.redirect_stderr(err):
                        a64.ndk_toolchain(t)
                    self.assertEqual("tested with" in err.getvalue(), warns, (rev, err.getvalue()))
            finally:
                a64._NDK_WARNED[:] = saved


GOLDEN = Path(ROOT) / "tools" / "arm64" / "tests" / "golden"
# the ARM32 frontend flags of tools/arm64/compile.py game_commands, minus the NDK sysroot (the golden
# sources include only clang's own headers)
FRONT = ["--target=armv7a-linux-gnueabihf", "-S", "-emit-llvm", "-O1", "-g0", "-w", "-fPIC",
         "-ffunction-sections", "-fdata-sections", "-fno-common", "-fno-strict-aliasing", "-fwrapv",
         "-ftrivial-auto-var-init=zero", "-ffp-contract=off", "-fsigned-char", "-march=armv8-a",
         "-mfpu=neon-fp-armv8", "-mfloat-abi=hard"]
LLC = ["-relocation-model=pic", "-filetype=asm", "--function-sections", "--data-sections", "--emulated-tls"]
REJECTED = {"va_start": "va_start", "va_copy": "va_copy", "va_arg": "va_arg"}


def pinned_llvm():
    """(bin dir, None) of the pinned LLVM with development headers, or (None, why not)."""
    cand = os.environ.get("ALBW_LLVM_BIN") or "/usr/lib/llvm-%s/bin" % PIN
    b = Path(cand)
    cfg = b / "llvm-config"
    if not cfg.exists():
        return None, "no %s (LLVM %s, tools/llvm_version)" % (cfg, PIN)
    try:
        ver = subprocess.check_output([str(cfg), "--version"], text=True).strip()
        inc = Path(subprocess.check_output([str(cfg), "--includedir"], text=True).strip())
    except (OSError, subprocess.CalledProcessError) as e:
        return None, "%s failed: %s" % (cfg, e)
    if ver.split(".")[0] != PIN:
        return None, "%s is LLVM %s, the pin is %s" % (cfg, ver, PIN)
    if not (inc / "llvm" / "IR" / "Module.h").exists():
        return None, "LLVM %s development headers missing (%s)" % (PIN, inc)
    for t in ("clang", "clang++", "llc"):
        if not (b / t).exists():
            return None, "no %s in %s" % (t, b)
    return b, None


LLVM_BIN, NO_LLVM = pinned_llvm() if os.name != "nt" else (None, "Windows host")


def normalize(text):
    """bridge output without the lines that name the input path"""
    return "".join(l for l in text.splitlines(True)
                   if not l.startswith("; ModuleID") and not l.startswith("source_filename"))


def bridge_exe():
    return a64.build_bridge(LLVM_BIN, Path(ROOT) / "build" / "arm64-tools")


def golden_inputs():
    return sorted(p for p in GOLDEN.glob("*.ll") if not p.name.endswith(".expected.ll"))


@unittest.skipIf(LLVM_BIN is None, "golden IR skipped: %s" % NO_LLVM)
class Golden(unittest.TestCase):
    """The bridge's output for tiny modules, pinned: an LLVM bump or a bridge change that alters what it
    makes shows here as a diff (review it, then --regen). Game-layout variadic definitions are refused."""

    @classmethod
    def setUpClass(cls):
        cls.bridge = bridge_exe()
        cls.tmp = tempfile.TemporaryDirectory()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def lower(self, src):
        out = Path(self.tmp.name) / (src.stem + ".out.ll")
        r = subprocess.run([str(self.bridge), str(src), str(out)], capture_output=True, text=True)
        return r, out

    def test_inputs_present(self):
        names = {p.stem for p in golden_inputs()}
        self.assertIn("layout", names)
        self.assertTrue(set(REJECTED) <= names, names)

    def test_layout_ir(self):
        src = GOLDEN / "layout.ll"
        r, out = self.lower(src)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(normalize(out.read_text()), (GOLDEN / "layout.expected.ll").read_text())

    def test_layout_asm(self):
        r, out = self.lower(GOLDEN / "layout.ll")
        self.assertEqual(r.returncode, 0, r.stderr)
        asm = Path(self.tmp.name) / "layout.s"
        subprocess.run([str(LLVM_BIN / "llc"), *LLC, str(out), "-o", str(asm)], check=True)
        self.assertEqual(normalize_asm(asm.read_text()), (GOLDEN / "layout.expected.s").read_text())

    def test_variadics_refused(self):
        for name, what in REJECTED.items():
            with self.subTest(name=name):
                r, out = self.lower(GOLDEN / (name + ".ll"))
                self.assertNotEqual(r.returncode, 0, "%s.ll was lowered" % name)
                self.assertIn("unsupported variadic", r.stderr)
                self.assertIn(what, r.stderr)


def normalize_asm(text):
    """llc output without the file name it names"""
    return "".join(l for l in text.splitlines(True) if not l.lstrip().startswith(".file"))


def regen():
    if LLVM_BIN is None:
        sys.exit("cannot regenerate: %s" % NO_LLVM)
    for c in sorted(GOLDEN.glob("*.c")):
        subprocess.run([str(LLVM_BIN / "clang"), *FRONT, c.name, "-o", c.stem + ".ll"], check=True, cwd=GOLDEN)
    bridge = bridge_exe()
    with tempfile.TemporaryDirectory() as t:
        out = Path(t) / "layout.out.ll"
        subprocess.run([str(bridge), str(GOLDEN / "layout.ll"), str(out)], check=True)
        (GOLDEN / "layout.expected.ll").write_text(normalize(out.read_text()))
        asm = Path(t) / "layout.s"
        subprocess.run([str(LLVM_BIN / "llc"), *LLC, str(out), "-o", str(asm)], check=True)
        (GOLDEN / "layout.expected.s").write_text(normalize_asm(asm.read_text()))
    print("regenerated %s (review the diff)" % GOLDEN)


if __name__ == "__main__":
    if "--regen" in sys.argv:
        regen()
    else:
        unittest.main(verbosity=2)
