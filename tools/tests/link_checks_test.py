#!/usr/bin/env python3
"""The two link paths (tools/link.sh: x86, armhf, armv7 Android; tools/arm64/link.py: experimental
Android ARM64) run the same checks of what they link, from one source each: the names that must never
become tripwire stubs (tools/link_checks.py), the never_blocks[] save-state check
(tools/check_never_blocks.py) and the fall-through scan (tools/fallthrough_bin.py). A path with its own
copy of a list or checker drifts (it did: link.py's stub list named rumble_/arabic_/rtl_, link.sh's did
not; link.py ran no fall-through scan). No build needed.

    python3 tools/tests/link_checks_test.py
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.dont_write_bytecode = True

LINK_SH = os.path.join(ROOT, "tools", "link.sh")
LINK_PY = os.path.join(ROOT, "tools", "arm64", "link.py")


def read(path):
    with open(path, encoding="utf-8") as fh:
        return fh.read()


class OneSource(unittest.TestCase):
    def test_no_private_stub_list(self):
        """neither link path spells its own forbidden-stub pattern (an `__asm__\\("(` regex)"""
        for path in (LINK_SH, LINK_PY):
            with self.subTest(path=os.path.relpath(path, ROOT)):
                self.assertNotIn('__asm__\\("(', read(path), "own forbidden-stub pattern")

    def test_both_use_the_shared_stub_check(self):
        self.assertIn("python3 tools/link_checks.py stubs $B/stubs.c", read(LINK_SH))
        self.assertIn("link_checks.forbidden_stubs(", read(LINK_PY))

    def test_both_use_the_shared_never_blocks_check(self):
        self.assertFalse(os.path.exists(os.path.join(ROOT, "tools", "arm64", "check_never_blocks.py")),
                         "tools/arm64/check_never_blocks.py: a second copy of the never_blocks checker")
        for path in (LINK_SH, LINK_PY):
            with self.subTest(path=os.path.relpath(path, ROOT)):
                text = read(path)
                self.assertIn("check_never_blocks.py", text)
                self.assertNotIn("never_blocks\\s*\\[", text, "own never_blocks[] parser")

    def test_both_run_the_fall_through_scan(self):
        for path in (LINK_SH, LINK_PY):
            with self.subTest(path=os.path.relpath(path, ROOT)):
                text = read(path)
                self.assertIn("fallthrough_bin.py", text)
                self.assertIn("ALBW_STRICT_FALLTHROUGH", text)


class StubNames(unittest.TestCase):
    """tools/link_checks.py stubs: the names a generated stubs.c must not stub"""

    def check(self, names):
        import link_checks
        text = "".join('__asm__("%s");\n' % n for n in names)
        return link_checks.forbidden_stubs(text)

    def test_forbidden(self):
        bad = ["ALBW_HOOK", "albw_ctx_run", "interp_begin", "rumble_set", "arabic_shape", "rtl_mirror",
               "__start_albw_hooks", "__stop_albw_hooks"]
        self.assertEqual(sorted(self.check(bad)), sorted(bad))

    def test_allowed(self):
        self.assertEqual(self.check(["func_00100000", "FUN_0013066c", "data_00700000", "albwx", "malbw_x"]), [])

    def test_cli(self):
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, "stubs.c")
            with open(p, "w") as fh:
                fh.write('__asm__("func_00100000");\n__asm__("rumble_set");\n')
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "link_checks.py"), "stubs", p],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("rumble_set", r.stdout + r.stderr)
            with open(p, "w") as fh:
                fh.write('__asm__("func_00100000");\n')
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "link_checks.py"), "stubs", p],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class NeverBlocksParser(unittest.TestCase):
    """tools/check_never_blocks.py parses native/runtime/ss_convert.c's list (no binary: --list)"""

    def test_real_list_parses(self):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "check_never_blocks.py"), "--list",
                            os.path.join(ROOT, "native", "runtime", "ss_convert.c")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertGreater(len(r.stdout.split()), 5)

    def test_missing_comma_refused(self):
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, "ss_convert.c")
            with open(p, "w") as fh:
                fh.write('static const char *never_blocks[] = { "a" "b", "c", NULL };\n')
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "check_never_blocks.py"), "--list", p],
                               capture_output=True, text=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("missing comma", r.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
