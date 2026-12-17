#!/usr/bin/env python3
"""The experimental Android ARM64 build's own tools (tools/arm64): when the layout bridge executable is
rebuilt, and when tools/arm64/link.py's retry mode may reuse a native object. No NDK, no LLVM
development headers: llvm-config and clang++ are stand-ins in a temporary directory.

    python3 tools/tests/arm64_tools_test.py
"""
import os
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
        for f in ("llvm-config", "clang++"):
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

    def test_dep_paths_with_spaces(self):
        spaced = Path(self.tmp.name) / "a b" / "c.h"
        write(spaced, "x\n")
        write(self.dep, "%s: %s %s\n" % (self.obj, self.src, str(spaced).replace(" ", "\\ ")))
        a64.write_input_record(self.obj, self.cmds, self.dep, self.tools)
        self.assertTrue(self.reusable())
        write(spaced, "y\n")
        self.assertFalse(self.reusable())


if __name__ == "__main__":
    unittest.main(verbosity=2)
