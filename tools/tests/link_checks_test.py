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

    def test_arm64_fall_through_is_fatal_by_default(self):
        """the ARM64 link always has the pinned llvm-objdump and no known hit: a new one fails the link"""
        self.assertIn("os.environ.get('ALBW_STRICT_FALLTHROUGH', '1') == '1'", read(LINK_PY))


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

    def test_forbidden_prefix_any_suffix(self):
        """a forbidden prefix fails whatever follows it, as the old link.sh / link.py prefix checks did:
        a ThinLTO promotion suffix, a dot, a dollar"""
        bad = ["albw_helper.llvm.42", "ALBW_macro.1", "rtl_foo$special"]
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


# llvm-objdump -d --no-show-raw-insn listings, cut from real links (llvm-objdump 23). The address is
# right-aligned to 8 columns: a 32-bit address of 0x10000000 or more (and every ARM64 load address
# here) starts in column 0, a smaller one after spaces (x86 Linux: 0x0849e000). ARM literal pools keep
# their raw bytes even under --no-show-raw-insn.
FT_ARM64 = """
build/arm64/libmain.so:\tfile format elf64-littleaarch64

Disassembly of section .text:

0000000060f60100 <ft_returns>:
60f60100:      \tstp\tx29, x30, [sp, #-0x10]!
60f60104:      \tbl\t0x60f60300 <ft_helper>
60f60108:      \tldp\tx29, x30, [sp], #0x10
60f6010c:      \tret

0000000060f60110 <ft_runs_on>:
60f60110:      \tstp\tx29, x30, [sp, #-0x10]!
60f60114:      \tbl\t0x60f60300 <ft_helper>

0000000060f60118 <ft_runs_on_reg>:
60f60118:      \tstp\tx29, x30, [sp, #-0x10]!
60f6011c:      \tblr\tx8

0000000060f609dc <plat_reset_press>:
60f609dc:      \tstp\tx29, x30, [sp, #-0x20]!
60f60a40:      \tbl\t0x617b5da0 <fwrite@plt>
60f60a44:      \tbl\t0x60f61560 <plat_restart>

0000000060f60a48 <sound_starter>:
60f60a48:      \tstp\tx29, x30, [sp, #-0x10]!
60f60a4c:      \tbl\t0x60f61900 <sound_thread_main>

0000000061010770 <albw_ctx_run_on>:
61010770:      \tand\tx9, x0, #0xfffffffffffffff0
61010774:      \tmov\tsp, x9
61010778:      \tmov\tx0, x2
6101077c:      \tblr\tx1
61010780:      \tbrk\t#0
"""

FT_ARMV7 = """
build/android/libmain.so:\tfile format elf32-littlearm

Disassembly of section .text:

606f6100 <ft_returns>:
606f6100:      \tpush\t{r4, lr}
606f6104:      \tbl\t0x606f6300 <ft_helper> @ imm = #0x1f8
606f6108:      \tpop\t{r4, pc}

606f610c <ft_runs_on>:
606f610c:      \tpush\t{r4, lr}
606f6110:      \tldr\tr0, [pc, #0x4]          @ 0x606f611c <ft_runs_on+0x10>
606f6114:      \tadd\tr0, pc, r0
606f6118:      \tbl\t0x606f6300 <ft_helper> @ imm = #0x1e4
606f611c: 6a b5 8d 00  \t.word\t0x008db56a

606f6120 <ft_runs_on_reg>:
606f6120:      \tpush\t{r4, lr}
606f6124:      \tblx\tr3

606f627c <plat_reset_press>:
606f62f0:      \tbl\t0x60f947a0 <fwrite@plt> @ imm = #0x89e4a8
606f62f4:      \tbl\t0x60716d78 <plat_restart> @ imm = #0x20a7c
606f62f8: ed ff ff ff  \t.word\t0xffffffed
606f62fc: 48 b5 8d 00  \t.word\t0x008db548
"""

FT_I386 = """
build/albw:\tfile format elf32-i386

Disassembly of section .text:

084d5900 <ft_returns>:
 84d5900:      \tpushl\t%ebx
 84d5901:      \tcalll\t0x84d5a00 <ft_helper>
 84d5906:      \tpopl\t%ebx
 84d5907:      \tretl

084d5908 <ft_runs_on>:
 84d5908:      \tpushl\t%ebx
 84d5909:      \tcalll\t0x84d5a00 <ft_helper>
 84d590e:      \tnop

084d5910 <plat_reset_press>:
 84d59e9:      \tcalll\t0x849eca0 <fwrite@plt>
 84d59f1:      \tcalll\t0x849f360 <plat_restart>
 84d59f6:      \tnopw\t%cs:(%eax,%eax)

084d5a10 <albw_ctx_run_on>:
 84d5a10:      \tmovl\t0x4(%esp), %eax
 84d5a14:      \tmovl\t%eax, %esp
 84d5a16:      \tcalll\t*%ecx
 84d5a18:      \tud2
"""


class FallThroughScan(unittest.TestCase):
    """tools/fallthrough_bin.py on canned llvm-objdump listings (a fake LLVM_OBJDUMP prints them)"""

    def scan(self, listing):
        with tempfile.TemporaryDirectory() as t:
            lst = os.path.join(t, "listing.txt")
            with open(lst, "w") as fh:
                fh.write(listing)
            od = os.path.join(t, "objdump")
            with open(od, "w") as fh:
                fh.write('#!/bin/sh\ncat "%s"\n' % lst)
            os.chmod(od, 0o755)
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "fallthrough_bin.py"), "bin"],
                               capture_output=True, text=True, env=dict(os.environ, LLVM_OBJDUMP=od))
            hits = sorted(line.split()[1] for line in r.stdout.splitlines() if line.startswith("fall-through:"))
            return r.returncode, hits, r.stdout + r.stderr

    def test_arm64_column0_addresses(self):
        """ARM64 addresses start in column 0: every line is decoded; bl and blr endings are calls;
        plat_restart is no-return, sound_thread_main is not thread_main, albw_ctx_run_on is the asm
        trampoline"""
        rc, hits, out = self.scan(FT_ARM64)
        self.assertEqual(hits, ["ft_runs_on", "ft_runs_on_reg", "sound_starter"], out)
        self.assertEqual(rc, 1, out)

    def test_armv7_literal_pool_after_the_call(self):
        """armv7: the .word of a literal pool after the final bl is data, not the last instruction"""
        rc, hits, out = self.scan(FT_ARMV7)
        self.assertEqual(hits, ["ft_runs_on", "ft_runs_on_reg"], out)
        self.assertEqual(rc, 1, out)

    def test_i386_indented_addresses(self):
        rc, hits, out = self.scan(FT_I386)
        self.assertEqual(hits, ["ft_runs_on"], out)
        self.assertEqual(rc, 1, out)

    def test_clean_listing_passes(self):
        clean = "\n".join(l for l in FT_ARM64.split("\n\n") if "ft_runs_on" not in l and "sound_starter" not in l)
        rc, hits, out = self.scan(clean)
        self.assertEqual((rc, hits), (0, []), out)

    def test_labels_without_instructions_is_not_a_pass(self):
        """function labels but no decoded instruction: the check did not run (exit 2), never exit 0"""
        rc, hits, out = self.scan("0000000060f60100 <ft_returns>:\n60f60100 ... (unparsed)\n")
        self.assertEqual(rc, 2, out)

    def test_known_noreturn_callees(self):
        """the no-return callees of the real links (plat_restart, rom_reject, thread_main, vessel_main)"""
        import fallthrough_bin as ft
        for op in ("0x60f61560 <plat_restart>", "0x61017304 <rom_reject>", "0x610389a8 <thread_main>",
                   "0x6092ab54 <vessel_main> @ imm = #0x870"):
            self.assertTrue(ft.NORETURN.search(op), op)
        for op in ("0x60f61900 <sound_thread_main>", "0x60f61900 <plat_restart_hint>", "x8"):
            self.assertFalse(ft.NORETURN.search(op), op)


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
