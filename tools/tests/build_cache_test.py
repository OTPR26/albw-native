#!/usr/bin/env python3
"""Invalidation rules of the incremental-build caches (tools/buildcache.py, tools/build_decomp.py
JobCache, tools/link.sh's cached steps). No ROM and no game build: clang and the LLVM tools build
tiny objects in a temporary directory.

    python3 tools/tests/build_cache_test.py

Each rule has a test that fails when the rule is missing. Several of them describe stale objects the
timestamp-only checks that came before kept (ALBW_BUILD_CACHE=0 still behaves that way, and those tests
fail under it): a decomp object built from an older header, native/albw_native.h, other flags, other
addresses, another build_decomp.py or another compiler; a native object compiled with other flags."""
import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.dont_write_bytecode = True

import buildcache  # noqa: E402
import build_decomp as bd  # noqa: E402
import extract_code  # noqa: E402
import gen_stubs  # noqa: E402

HAVE_TOOLS = all(shutil.which(t) for t in ("clang", "llvm-nm", "llvm-objcopy", "llvm-readelf", "llvm-objdump"))


def write(path, text, mtime=None):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)
    if mtime is not None:
        os.utime(path, ns=(mtime, mtime))


def read_bytes(path):
    with open(path, "rb") as fh:
        return fh.read()


def mtime(path):
    return os.stat(path).st_mtime_ns


class Digests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.store = os.path.join(self.tmp.name, "digests.json")
        self.f = os.path.join(self.tmp.name, "a.txt")
        self.racy = buildcache.RACY_NS
        buildcache.RACY_NS = 50 * 10**6   # 50 ms instead of 2 s: the tests wait it out

    def tearDown(self):
        buildcache.RACY_NS = self.racy
        self.tmp.cleanup()

    def settled(self, text, mtime=None):
        """write the file, wait past the racy window, hash it and save the cache"""
        write(self.f, text, mtime)
        time.sleep(0.1)
        dg = buildcache.FileDigests(self.store)
        d = dg.digest(self.f)
        dg.save()
        return d

    def test_old_entry_trusted(self):
        d = self.settled("AAAA")
        dg = buildcache.FileDigests(self.store)
        self.assertIn(buildcache.rel(self.f), dg.files)
        self.assertEqual(dg.digest(self.f), d)

    def test_same_size_same_mtime_rewrite_is_seen(self):
        """a rewrite that keeps the size and puts the old mtime back still changes the digest (its
        ctime moves: a cache keyed by size and mtime alone keeps the old content's verdict)"""
        old = time.time_ns() - 10 * 10**9
        d1 = self.settled("AAAA", old)
        write(self.f, "BBBB", old)
        self.assertNotEqual(buildcache.FileDigests(self.store).digest(self.f), d1)

    def test_racy_entry_not_trusted(self):
        """a file hashed within RACY_NS of its last change is hashed again next time: a rewrite in the
        same clock tick could keep size, mtime and ctime"""
        buildcache.RACY_NS = 30 * 10**9
        write(self.f, "AAAA")
        dg = buildcache.FileDigests(self.store)
        dg.digest(self.f)
        dg.save()
        self.assertNotIn(buildcache.rel(self.f), buildcache.FileDigests(self.store).files)

    def test_racy_hash_saved_late(self):
        """racy is measured from the hash, not the save: build_decomp saves its digests minutes after
        hashing, and a same-tick rewrite right after the hash must not be trusted then"""
        write(self.f, "AAAA")
        dg = buildcache.FileDigests(self.store)
        dg.digest(self.f)          # right after the write: racy
        time.sleep(0.1)            # the save comes later than RACY_NS (50 ms) after the change
        dg.dirty = True
        dg.save()
        self.assertNotIn(buildcache.rel(self.f), buildcache.FileDigests(self.store).files)


class Includes(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        self.inc = os.path.join(t, "inc")
        self.src_dir = os.path.join(t, "src", "d")
        write(os.path.join(self.inc, "ghidra_types.h"), '#include "nested.h"\n#include <stdint.h>\n')
        write(os.path.join(self.inc, "nested.h"), "/* nested */\n")
        write(os.path.join(self.src_dir, "local.h"), "#define K 1\n")
        write(os.path.join(self.src_dir, "shadow.h"), "/* the source dir's */\n")
        write(os.path.join(self.inc, "shadow.h"), "/* shared/include's */\n")
        self.sc = buildcache.IncludeScanner(buildcache.FileDigests())

    def tearDown(self):
        self.tmp.cleanup()

    def closure(self, text):
        src = os.path.join(self.src_dir, "f.c")
        write(src, text)
        hdrs, complete = self.sc.closure([src], [self.inc, self.src_dir])
        return [os.path.relpath(h, self.tmp.name).replace(os.sep, "/") for h in hdrs], complete

    def test_quoted_nested_and_system(self):
        hdrs, complete = self.closure('#include "ghidra_types.h"\n#include "local.h"\nint f;\n')
        self.assertTrue(complete)
        self.assertEqual(hdrs, ["inc/ghidra_types.h", "inc/nested.h", "src/d/local.h"])

    def test_search_order(self):
        """quoted: the includer's directory first; angled: the -I directories in order"""
        self.assertEqual(self.closure('#include "shadow.h"\n')[0], ["src/d/shadow.h"])
        self.assertEqual(self.closure('#include <shadow.h>\n')[0], ["inc/shadow.h"])

    def test_every_line_counts(self):
        """an #include inside #if 0 or a continued line still counts (over-approximation)"""
        hdrs, _ = self.closure('#if 0\n#include "local.h"\n#endif\n#\\\ninclude "ghidra_types.h"\n')
        self.assertIn("src/d/local.h", hdrs)
        self.assertIn("inc/ghidra_types.h", hdrs)

    def test_other_spellings(self):
        """a byte-order mark, the %: digraph, a comment between # and include, a form feed"""
        for text in ('\ufeff#include "local.h"\n', '%:include "local.h"\n', '# /* c */ include "local.h"\n',
                     '\f#include "local.h"\n'):
            self.assertEqual(self.closure(text), (["src/d/local.h"], True), repr(text))

    def test_macro_include_is_incomplete(self):
        self.assertFalse(self.closure('#define H "local.h"\n#include H\n')[1])
        self.assertFalse(self.closure('#include_next <shadow.h>\n')[1])

    def test_comment_before_directive(self):
        """a comment before the # is a space by the time directives are read (translation phase 3):
        still an #include (Codex F8)"""
        for text in ('/* dep */ #include "local.h"\n', '/* a\n   b */ #include "local.h"\n',
                     '/* c */ /* d */ %:include "local.h"\n', '/* c */\t# /* e */ include "local.h"\n'):
            self.assertEqual(self.closure(text), (["src/d/local.h"], True), repr(text))

    def test_has_include_probe(self):
        """__has_include selects code by a file's presence without including it: the file counts as
        reached, and one that appears later changes the closure (Codex F8)"""
        self.assertEqual(self.closure('#if __has_include("local.h")\nint k;\n#endif\n'), (["src/d/local.h"], True))
        self.assertEqual(self.closure('#if defined(X) || __has_include( <later.h> )\n#endif\n'), ([], True))
        write(os.path.join(self.inc, "later.h"), "")
        self.sc = buildcache.IncludeScanner(buildcache.FileDigests())   # the next run
        self.assertEqual(self.closure('#if defined(X) || __has_include( <later.h> )\n#endif\n'), (["inc/later.h"], True))
        self.assertFalse(self.closure('#if __has_include_next(<shadow.h>)\n#endif\n')[1])
        self.assertFalse(self.closure('#define P "local.h"\n#if __has_include(P)\n#endif\n')[1])

    def test_embed(self):
        """#embed (C23; clang 19 and later) puts a file's bytes into the object: it counts as reached"""
        write(os.path.join(self.src_dir, "blob.bin"), "\x01\x02")
        self.assertEqual(self.closure('const char b[] = {\n#embed "blob.bin"\n};\n'), (["src/d/blob.bin"], True))
        self.assertEqual(self.closure('#if __has_embed("blob.bin")\n#endif\n'), (["src/d/blob.bin"], True))


@unittest.skipUnless(HAVE_TOOLS, "clang / LLVM tools not on PATH")
class DecompJobs(unittest.TestCase):
    """build_one with the JobCache on a one-function decomp tree (i686 objects, no system headers)."""
    ADDR = "00200000"
    PATH = "src/w/func_00200000.c"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        self.saved = (bd.OUT, bd.COMPAT, bd.CTORS, bd.RETURNS_THIS, bd.JOB_CACHE, dict(os.environ))
        bd.OUT = os.path.join(t, "decomp")
        bd.COMPAT = os.path.join(t, "native", "albw_native.h")
        bd.CTORS, bd.RETURNS_THIS = set(), set()
        for k, v in (("ALBW_CONVERT_V4", "1"), ("ALBW_V4_STAGE", "2"), ("ALBW_PMF_THIS", "0"), ("ALBW_FCONV", "0")):
            os.environ[k] = v
        os.environ.pop("ALBW_CONVERT_CF", None)
        self.old = time.time_ns() - 3600 * 10**9   # sources an hour old: the objects are newer
        write(bd.COMPAT, '#include "include/gptr.h"\n', self.old)
        write(os.path.join(t, "native", "include", "gptr.h"), "#define GPTR 0\n", self.old)
        write(os.path.join(bd.OUT, "shared", "include", "ghidra_types.h"), "typedef int undefined4;\n", self.old)
        self.src = os.path.join(bd.OUT, self.PATH)
        write(os.path.join(os.path.dirname(self.src), "local.h"), "#define K 1\n", self.old)
        write(self.src, '#include "ghidra_types.h"\n#include "local.h"\n'
                        "undefined4 func_%s(undefined4 a) { return a + K + GPTR; }\n" % self.ADDR, self.old)
        self.fin = os.path.join(bd.OUT, "obj", self.PATH + ".final.o")
        self.calls = []
        self.real_run = bd.subprocess.run

    def tearDown(self):
        bd.subprocess.run = self.real_run
        bd.OUT, bd.COMPAT, bd.CTORS, bd.RETURNS_THIS, bd.JOB_CACHE, env = self.saved
        os.environ.clear()
        os.environ.update(env)
        self.tmp.cleanup()

    def build(self, addrs=None):
        """one build_one run as a build does it: the cache opened, the job, the cache saved; returns
        (result, the tools it ran). The cache is opened as build_decomp opens it (ALBW_BUILD_CACHE=0: none)."""
        jc = bd.open_job_cache()
        if os.environ.get("ALBW_BUILD_CACHE") == "0":
            self.assertIsNone(jc, "ALBW_BUILD_CACHE=0 opened the job cache")
        self.calls = []

        def run(cmd, *a, **k):
            self.calls.append(os.path.basename(cmd[0]))
            return self.real_run(cmd, *a, **k)
        bd.subprocess.run = run
        try:
            r = bd.build_one((self.PATH, list(addrs or [self.ADDR]), None))
        finally:
            bd.subprocess.run = self.real_run
        if bd.JOB_CACHE is not None:
            bd.close_job_cache()
        return r, self.calls

    def assertRebuilt(self, calls):
        self.assertIn("clang", calls, "the object was not rebuilt")

    def assertNotRebuilt(self, calls):
        self.assertNotIn("clang", calls, "the object was rebuilt")

    def edit(self, path, text):
        """new content, old timestamp (a checkout, cp -p, an editor keeping mtimes): the object stays
        newer than every file, so only content tells"""
        write(path, text, self.old)

    def test_unchanged_runs_no_tool(self):
        r1, calls = self.build()
        self.assertTrue(r1["ok"], r1)
        self.assertRebuilt(calls)
        r2, calls = self.build()
        self.assertEqual(calls, [], "a job with nothing changed ran %s" % calls)
        self.assertEqual(r2, r1)

    def test_cached_result_equals_a_fresh_check(self):
        """the stored result is the one the no-cache path derives from the same object"""
        r1, _ = self.build()
        os.environ["ALBW_BUILD_CACHE"] = "0"
        r0, _ = self.build()
        os.environ.pop("ALBW_BUILD_CACHE")
        r2, _ = self.build()
        self.assertEqual(r0, r1)
        self.assertEqual(r2, r1)

    def test_source_text_changed_old_timestamp(self):
        self.build()
        self.edit(self.src, read_bytes(self.src).decode().replace("a + K", "a - K"))
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_header_changed(self):
        """a header the source includes (the timestamp test compares the source only)"""
        self.build()
        self.edit(os.path.join(os.path.dirname(self.src), "local.h"), "#define K 2\n")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_shared_header_changed(self):
        self.build()
        self.edit(os.path.join(bd.OUT, "shared", "include", "ghidra_types.h"), "typedef unsigned undefined4;\n")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_forced_include_changed(self):
        """native/albw_native.h (-include) and the headers it includes"""
        self.build()
        self.edit(os.path.join(os.path.dirname(bd.COMPAT), "include", "gptr.h"), "#define GPTR 1\n")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_forced_include_itself_changed(self):
        self.build()
        self.edit(bd.COMPAT, '#include "include/gptr.h"\n#define ALBW_NATIVE_EXTRA 1\n')
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_compile_command_changed(self):
        """another compile command (a flag edited in build_one, another target) without any switch"""
        self.build()
        saved = bd.FPFLAGS
        try:
            bd.FPFLAGS = saved + ["-fno-builtin"]
            _, calls = self.build()
            self.assertRebuilt(calls)
        finally:
            bd.FPFLAGS = saved

    def test_header_after_comment_changed(self):
        """a header included after a comment on the same line (valid C: clang compiles it)"""
        self.edit(self.src, '#include "ghidra_types.h"\n/* dep */ #include "local.h"\n'
                            "undefined4 func_%s(undefined4 a) { return a + K + GPTR; }\n" % self.ADDR)
        r, calls = self.build()
        self.assertTrue(r["ok"], r)
        self.edit(os.path.join(os.path.dirname(self.src), "local.h"), "#define K 2\n")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_scanner_changed(self):
        """the includes found per file are kept by file digest: another include scanner
        (tools/buildcache.py) scans every file again, or a spelling it newly reads stays unseen"""
        self.edit(self.src, '#include "ghidra_types.h"\n/* dep */ #include "local.h"\n'
                            "undefined4 func_%s(undefined4 a) { return a + K + GPTR; }\n" % self.ADDR)
        real_scan = buildcache.scan_includes
        real_file = buildcache.__file__
        try:
            # an older scanner that missed the line, as the cache remembers it
            buildcache.scan_includes = lambda text: [(d, n) for d, n in real_scan(text) if n != "local.h"]
            self.build()
            buildcache.scan_includes = real_scan
            fake = os.path.join(self.tmp.name, "tools", "buildcache.py")
            os.makedirs(os.path.dirname(fake))
            shutil.copy(real_file, fake)
            with open(fake, "a") as fh:
                fh.write("\n# the fixed scanner\n")
            buildcache.__file__ = fake
            self.build()
            self.edit(os.path.join(os.path.dirname(self.src), "local.h"), "#define K 2\n")
            _, calls = self.build()
            self.assertRebuilt(calls)
        finally:
            buildcache.scan_includes = real_scan
            buildcache.__file__ = real_file

    def test_unrelated_header_changed(self):
        """a header the source does not reach changes nothing"""
        self.build()
        self.edit(os.path.join(bd.OUT, "shared", "include", "other.h"), "int other;\n")
        _, calls = self.build()
        self.assertNotRebuilt(calls)

    def test_flags_changed(self):
        self.build()
        os.environ["ALBW_V4_STAGE"] = "1"   # drops -ftrivial-auto-var-init=zero
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_rewrite_switches_changed(self):
        """ALBW_FCONV, ALBW_PMF_THIS and ALBW_CONVERT_CF steer a rebuild's in-place rewrites without
        changing the compile command: another value rebuilds (no test failed without them in the key)"""
        for var, before, after in (("ALBW_FCONV", "0", "1"), ("ALBW_PMF_THIS", "0", "1"), ("ALBW_CONVERT_CF", None, "1")):
            with self.subTest(var=var):
                if before is None:
                    os.environ.pop(var, None)
                else:
                    os.environ[var] = before
                self.build()
                os.environ[var] = after
                _, calls = self.build()
                self.assertRebuilt(calls)

    def test_static_constructor_class_changed(self):
        """an address that becomes a static constructor's exports its _GLOBAL__sub_I_ function instead"""
        self.build()
        bd.CTORS = {self.ADDR}
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_addresses_changed(self):
        """decomp/jobs.json gives the source another address list: other exports"""
        self.build()
        _, calls = self.build([self.ADDR, "00200010"])
        self.assertRebuilt(calls)

    def test_returns_this_class_changed(self):
        self.build()
        bd.RETURNS_THIS = {self.ADDR}
        r, calls = self.build()
        self.assertRebuilt(calls)

    def test_build_script_changed(self):
        """another build_decomp.py (or pmf_call_fix.py / ptr32.py) may make other objects"""
        self.build()
        scripts = bd.JobCache.SCRIPTS
        try:
            fake = os.path.join(self.tmp.name, "tools")
            os.makedirs(fake)
            for s in scripts:
                shutil.copy(os.path.join(ROOT, "tools", s), fake)
            real_file = bd.__file__
            bd.__file__ = os.path.join(fake, "build_decomp.py")
            self.build()   # the same scripts, copied: still cached
            with open(bd.__file__, "a") as fh:
                fh.write("\n# changed\n")
            _, calls = self.build()
            self.assertRebuilt(calls)
        finally:
            bd.__file__ = real_file

    def test_compiler_environment_changed(self):
        """CPATH (and the other variables clang reads: include directories, injected options) changes
        what a source compiles to without any flag changing (Codex F7)"""
        for d, k in (("a", 1), ("b", 2)):
            write(os.path.join(self.tmp.name, d, "envhdr.h"), "#define E %d\n" % k, self.old)
        self.edit(self.src, '#include "ghidra_types.h"\n#include "local.h"\n#include <envhdr.h>\n'
                            "undefined4 func_%s(undefined4 a) { return a + K + GPTR + E; }\n" % self.ADDR)
        os.environ["CPATH"] = os.path.join(self.tmp.name, "a")
        r, _ = self.build()
        self.assertTrue(r["ok"], r)
        os.environ["CPATH"] = os.path.join(self.tmp.name, "b")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_pmf_verdicts_per_pmf_call_fix(self):
        """a C++ text this pmf_call_fix.py left unchanged is not scanned again, but another
        pmf_call_fix.py scans every text again (it may rewrite one the old version passed)"""
        path = "src/w/func_00200000.cpp"
        self.src = os.path.join(bd.OUT, path)
        self.fin = os.path.join(bd.OUT, "obj", path + ".final.o")
        write(self.src, '#include "ghidra_types.h"\n#include "local.h"\n'
                        'extern "C" undefined4 func_%s(undefined4 a) { return a + K + GPTR; }\n' % self.ADDR, self.old)
        self.PATH = path
        real_fix, scanned = bd.pmf_call_fix.fix_file, []

        def fix(p, *a, **k):
            scanned.append(p)
            return real_fix(p, *a, **k)
        bd.pmf_call_fix.fix_file = fix
        real_file = bd.__file__
        try:
            self.build()
            self.build()
            self.assertEqual(len(scanned), 1, "a text found clean was scanned again")
            fake = os.path.join(self.tmp.name, "tools")
            os.makedirs(fake)
            for s in bd.JobCache.SCRIPTS:
                shutil.copy(os.path.join(ROOT, "tools", s), fake)
            with open(os.path.join(fake, "pmf_call_fix.py"), "a") as fh:
                fh.write("\n# another pmf_call_fix.py\n")
            bd.__file__ = os.path.join(fake, "build_decomp.py")
            self.build()
            self.assertEqual(len(scanned), 2, "another pmf_call_fix.py did not scan the text")
        finally:
            bd.pmf_call_fix.fix_file = real_fix
            bd.__file__ = real_file

    def test_layout_file_changed(self):
        """x86-64: the job's layout file (.layout64, its pointer-sized game-memory words) is part of what
        its entry describes; another one (written by another build) rebuilds"""
        saved = (bd.ARCH64, bd.TARGET)
        try:
            bd.ARCH64, bd.TARGET = True, "x86_64-linux-gnu"
            r, _ = self.build()
            self.assertTrue(r["ok"], r)
            lay = self.fin + ".layout64"
            self.assertTrue(os.path.exists(lay))
            write(lay, "another-build")
            _, calls = self.build()
            self.assertRebuilt(calls)
        finally:
            bd.ARCH64, bd.TARGET = saved

    def test_compiler_changed(self):
        self.build()
        real = buildcache.tool_id
        buildcache._TOOL_IDS.clear()
        try:
            buildcache.tool_id = lambda t: real(t) + (" (another build)" if t == "clang" else "")
            _, calls = self.build()
            self.assertRebuilt(calls)
        finally:
            buildcache.tool_id = real
            buildcache._TOOL_IDS.clear()

    def test_touched_same_text_reused(self):
        """a newer timestamp on the same text (copy, checkout) reuses the object and dates it now"""
        self.build()
        before = read_bytes(self.fin)
        os.utime(self.src)
        _, calls = self.build()
        self.assertNotRebuilt(calls)
        self.assertEqual(read_bytes(self.fin), before)
        self.assertGreaterEqual(mtime(self.fin), mtime(self.src))

    def test_object_changed_elsewhere(self):
        """an object another run rewrote (an ALBW_BUILD_CACHE=0 build after a header change, another
        branch's scripts) was built from inputs the cache cannot know: rebuilt, never adopted"""
        r1, _ = self.build()
        subprocess.run(["llvm-objcopy", "--add-symbol", "extra_sym=.text:0,global", self.fin], check=True)
        r2, calls = self.build()
        self.assertRebuilt(calls)
        self.assertEqual(r2, r1)

    def test_kept_result_is_the_incremental_one(self):
        """a job with two addresses, one without a symbol of its own: the build picks its primary among
        the compiled names (call roots), a later run that does not rebuild picks among the object's
        exports. The cache gives later runs what they found without it."""
        self.edit(self.src, '#include "ghidra_types.h"\n#include "local.h"\nstatic int h(int a) { return a * 3; }\n'
                            "int helper(int a) { return h(a) + 1; }\n"
                            "undefined4 func_%s(undefined4 a) { return helper(a) + K + GPTR; }\n" % self.ADDR)
        addrs = [self.ADDR, "00200010"]
        fresh, _ = self.build(addrs)
        os.environ["ALBW_BUILD_CACHE"] = "0"
        incremental, calls = self.build(addrs)
        self.assertNotRebuilt(calls)
        os.environ.pop("ALBW_BUILD_CACHE")
        self.build(addrs)
        cached, calls = self.build(addrs)
        self.assertEqual(calls, [])
        self.assertEqual(cached, incremental)
        self.assertNotEqual(fresh["primary"], incremental["primary"], "the case this test is about did not arise")

    def edited_during_build(self, path, text):
        """one build in which path gets text right after the compiler has run (an editor saving while
        the job builds): returns the next build's tool calls"""
        real = self.real_run
        done = []

        def edit_after_compile(cmd, *a, **k):
            r = real(cmd, *a, **k)
            if os.path.basename(cmd[0]) == "clang" and "-o" in cmd and not done:
                write(path, text)
                done.append(1)
            return r
        self.real_run = edit_after_compile
        try:
            r, _ = self.build()
        finally:
            self.real_run = real
        self.assertTrue(r["ok"], r)
        self.assertTrue(done, "the case this test is about did not arise")
        return self.build()[1]

    def test_source_edited_during_build(self):
        """the object holds the text the compiler read; an edit saved after that (and before the job's
        entry is written) is not what the object was built from (Codex F4)"""
        calls = self.edited_during_build(self.src, read_bytes(self.src).decode().replace("a + K", "a - K"))
        self.assertRebuilt(calls)

    def test_inputs_edited_during_build(self):
        """native/albw_native.h or a header edited while a job builds: the entry keeps the digests the
        run started from, so the next build compiles the edited text (Codex F4)"""
        for path, text in ((bd.COMPAT, '#include "include/gptr.h"\n#define ALBW_NATIVE_EXTRA 2\n'),
                           (os.path.join(os.path.dirname(self.src), "local.h"), "#define K 3\n")):
            with self.subTest(path=os.path.basename(path)):
                if os.path.exists(self.fin):
                    os.remove(self.fin)   # the job compiles in the edited build
                calls = self.edited_during_build(path, text)
                self.assertRebuilt(calls)

    def test_failed_symbol_listing_not_cached(self):
        """an LLVM tool that fails on the object (killed, out of memory) lists nothing: the job fails
        instead of keeping an empty result that later runs would reuse without running any tool
        (Codex F9: an object without its symbols, then data the report no longer lists)"""
        for tool in ("llvm-nm", "llvm-readelf", "llvm-objdump"):
            with self.subTest(tool=tool):
                for p in (self.fin, os.path.join(bd.OUT, ".cache", "jobs.json")):
                    if os.path.exists(p):
                        os.remove(p)
                real = self.real_run

                def failing(cmd, *a, **k):
                    if os.path.basename(cmd[0]) == tool:
                        return subprocess.CompletedProcess(cmd, -9, "", "")
                    return real(cmd, *a, **k)
                # two addresses: one a static constructor's (its static initialiser looked up), one
                # exported under another name (its section looked up)
                self.edit(self.src, '#include "ghidra_types.h"\n#include "local.h"\n'
                                    "int f_00200010(int a) { return a - 1; }\n"
                                    "undefined4 func_%s(undefined4 a) { return a + K + GPTR; }\n" % self.ADDR)
                bd.CTORS = {"00200010"}
                self.real_run = failing
                ran = []
                try:
                    r1, calls = self.build([self.ADDR, "00200010"])
                    ran = calls
                finally:
                    self.real_run = real
                self.assertIn(tool, ran, "the case this test is about did not arise")
                self.assertFalse(r1["ok"], "%s failed and the job still succeeded: %s" % (tool, r1))
                r2, calls = self.build([self.ADDR, "00200010"])
                self.assertTrue(r2["ok"], r2)
                self.assertRebuilt(calls)
                bd.CTORS = set()

    def test_object_deleted(self):
        """build.sh deletes the objects when the compiler changes"""
        self.build()
        os.remove(self.fin)
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_no_cache_keeps_stale_objects(self):
        """the timestamp test alone (ALBW_BUILD_CACHE=0, the build before the cache) keeps an object
        built from an older header: the stale case the cache exists for"""
        os.environ["ALBW_BUILD_CACHE"] = "0"
        self.build()
        self.edit(os.path.join(os.path.dirname(self.src), "local.h"), "#define K 2\n")
        _, calls = self.build()
        self.assertNotRebuilt(calls)

    def test_object_without_entry_rebuilt_once(self):
        """an object the cache has no entry for (every object of a tree built before the cache, on its first
        build with it) may have been built from older headers (the timestamp test kept such objects): it is
        rebuilt once, then its entry is recorded and the next build reuses it (review F1)"""
        os.environ["ALBW_BUILD_CACHE"] = "0"
        self.build()
        self.edit(os.path.join(os.path.dirname(self.src), "local.h"), "#define K 2\n")
        _, calls = self.build()
        self.assertNotRebuilt(calls)   # the stale object a tree without the cache holds
        os.environ.pop("ALBW_BUILD_CACHE")
        self.assertFalse(os.path.exists(os.path.join(bd.OUT, ".cache", "jobs.json")))
        _, calls = self.build()
        self.assertRebuilt(calls)
        _, calls = self.build()
        self.assertEqual(calls, [], "the entry was not recorded")
        # a lost or unreadable jobs.json: every object is rebuilt once again
        os.remove(os.path.join(bd.OUT, ".cache", "jobs.json"))
        _, calls = self.build()
        self.assertRebuilt(calls)



@unittest.skipUnless(HAVE_TOOLS and shutil.which("llc"), "clang / LLVM tools / llc not on PATH")
class Arm64DecompJobs(unittest.TestCase):
    """--arch android-arm64: build_one compiles through run_compile (clang -> layout_bridge -> llc).
    The bridge here is a stand-in that copies the IR (the i686 IR then goes through the real llc), so
    the JobCache rules for the bridge's inputs run without LLVM development headers. (DecompJobs' tree
    and helpers, not its tests.)"""
    ADDR, PATH = DecompJobs.ADDR, DecompJobs.PATH
    build, edit = DecompJobs.build, DecompJobs.edit

    def setUp(self):
        DecompJobs.setUp(self)
        t = self.tmp.name
        self.saved_arm64 = tuple(getattr(bd, n, None) for n in ("ARM64_BRIDGE", "ARM64_KEY_FILES", "ARM64_LLC"))
        self.bridge = os.path.join(t, "arm64-tools", "layout_bridge")
        write(self.bridge, '#!/bin/sh\ncp "$1" "$2"\n', self.old)
        os.chmod(self.bridge, 0o755)
        self.bridge_src = os.path.join(t, "arm64", "layout_bridge.cpp")
        self.fixes = os.path.join(t, "arm64", "source_fixes.py")
        write(self.bridge_src, "// bridge v1\n", self.old)
        write(self.fixes, "# fixes v1\n", self.old)
        bd.ARM64_BRIDGE = self.bridge
        bd.ARM64_KEY_FILES = (self.bridge_src, self.fixes)
        bd.ARM64_LLC = shutil.which("llc") or "llc"
        os.environ.pop("ALBW_ARM64_FORCE_REBUILD", None)

    def tearDown(self):
        bd.ARM64_BRIDGE, bd.ARM64_KEY_FILES, bd.ARM64_LLC = self.saved_arm64
        DecompJobs.tearDown(self)

    def assertRebuilt(self, calls):
        self.assertIn("clang", calls, "the object was not rebuilt")
        self.assertIn("layout_bridge", calls, "the object was not rebuilt through the bridge")

    def test_bridge_used(self):
        r, calls = self.build()
        self.assertTrue(r["ok"], r)
        self.assertEqual(calls[:3], ["clang", "layout_bridge", "llc"], calls)

    def test_bridge_source_changed(self):
        """a layout_bridge.cpp fix makes other code: every object it made is stale"""
        self.build()
        self.edit(self.bridge_src, "// bridge v2\n")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_bridge_binary_changed(self):
        """another bridge executable (rebuilt by another LLVM, by hand)"""
        self.build()
        self.edit(self.bridge, '#!/bin/sh\n# rebuilt\ncp "$1" "$2"\n')
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_source_fixes_changed(self):
        self.build()
        self.edit(self.fixes, "# fixes v2\n")
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_llc_changed(self):
        """another llc (its --version): the backend that made the object"""
        self.build()
        real = shutil.which("llc")
        other = os.path.join(self.tmp.name, "other-llvm", "llc")
        write(other, '#!/bin/sh\nif [ "$1" = --version ]; then echo "LLVM version 99.0.0"; exit 0; fi\n'
                     'exec %s "$@"\n' % real)
        os.chmod(other, 0o755)
        bd.ARM64_LLC = other
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_force_rebuild_skips_the_cache(self):
        """ALBW_ARM64_FORCE_REBUILD=1 rebuilds every object, also those the JobCache would reuse"""
        self.build()
        os.environ["ALBW_ARM64_FORCE_REBUILD"] = "1"
        _, calls = self.build()
        self.assertRebuilt(calls)

    def test_unchanged_reuses(self):
        self.build()
        _, calls = self.build()
        self.assertEqual(calls, [])

    def test_other_arches_keep_their_key(self):
        """the bridge's inputs are no input of an x86 / armv7 object: editing them keeps those keys"""
        bd.ARM64_BRIDGE = None
        k1 = bd.JobCache(bd.OUT).tools
        self.edit(self.bridge_src, "// bridge v3\n")
        self.edit(self.fixes, "# fixes v3\n")
        self.assertEqual(bd.JobCache(bd.OUT).tools, k1)


class NmListing(unittest.TestCase):
    """build_decomp.nm() and gen_stubs' batched listing give what the per-object runs gave."""

    @staticmethod
    def old_nm(obj):
        out = subprocess.run(["llvm-nm", "--defined-only", "-g", "--format=just-symbols", obj],
                             capture_output=True, text=True).stdout.split()
        und = subprocess.run(["llvm-nm", "-u", "--format=just-symbols", obj], capture_output=True, text=True).stdout.split()
        kinds = {}
        for line in subprocess.run(["llvm-nm", "--defined-only", "-g", obj], capture_output=True, text=True).stdout.splitlines():
            p = line.split()
            if len(p) >= 3:
                kinds[p[2]] = p[1]
        return out, und, kinds

    def setUp(self):
        if not HAVE_TOOLS:
            self.skipTest("clang / LLVM tools not on PATH")
        self.tmp = tempfile.TemporaryDirectory()
        self.objs = []
        texts = {
            "a.c": "extern int u1(void); extern int w1(void) __attribute__((weak));\n"
                   "int g1 = 1; static int s1; __attribute__((weak)) int wd(void) { return u1() + s1; }\n"
                   "int f1(void) { return w1 ? w1() : 0; }\n",
            "b.c": "extern int g1; int f2(void) { return g1; } const char *str_00700000 = \"x\";\n",
            "empty.c": "",
        }
        for name, text in texts.items():
            src = os.path.join(self.tmp.name, name)
            write(src, text)
            obj = src[:-2] + ".o"
            subprocess.run(["clang", "--target=i686-linux-gnu", "-c", "-O1", "-fno-common", src, "-o", obj], check=True)
            self.objs.append(obj)

    def tearDown(self):
        self.tmp.cleanup()

    def test_nm_single_run(self):
        for o in self.objs:
            self.assertEqual(bd.nm(o), self.old_nm(o), o)

    def test_gen_stubs_batched(self):
        objs = self.objs + [self.objs[0]]   # a repeated object too
        defined, undefined = set(), set()
        for o in objs:
            defined |= gen_stubs.syms(o, "--defined-only", "--extern-only")
            undefined |= gen_stubs.strong_undefs(o)
        self.assertEqual(gen_stubs.defined_and_strong_undefs(objs), (defined, undefined))
        self.assertIn("u1", undefined)
        self.assertNotIn("w1", undefined)   # weak undefined: never a tripwire stub (AGENTS.md 1)


@unittest.skipUnless(HAVE_TOOLS, "clang / LLVM tools not on PATH")
class BoolretTools(unittest.TestCase):
    """tools/boolret.py runs inside link.sh's cached `game` step: a symbol listing that failed must fail
    the step, not leave an adapter set without the objects it could not read (Codex F9)."""

    def test_failed_nm_fails(self):
        with tempfile.TemporaryDirectory() as t:
            src, obj = os.path.join(t, "func_00200000.c"), os.path.join(t, "func_00200000.final.o")
            write(src, "_Bool func_00200000(int a) { return a > 3; }\n")
            subprocess.run(["clang", "--target=i686-linux-gnu", "-c", "-O1", src, "-o", obj], check=True)
            write(os.path.join(t, "objs.txt"), obj + "\n")
            write(os.path.join(t, "native_defs.txt"), "")
            shim = os.path.join(t, "bin")
            write(os.path.join(shim, "llvm-nm"), "#!/bin/sh\nexit 1\n")
            os.chmod(os.path.join(shim, "llvm-nm"), 0o755)
            env = dict(os.environ, PATH=shim + os.pathsep + os.environ["PATH"])
            env.pop("ALBW_BOOLRET_LIST", None)
            args = [sys.executable, os.path.join(ROOT, "tools", "boolret.py"), obj, os.path.join(t, "objs.txt"),
                    os.path.join(t, "objs_bool.txt"), os.path.join(t, "boolret.s"), os.path.join(t, "native_defs.txt")]
            ok = subprocess.run(args, cwd=t, capture_output=True, text=True)   # the real llvm-nm
            self.assertEqual(ok.returncode, 0, ok.stderr)
            r = subprocess.run(args, cwd=t, env=env, capture_output=True, text=True)
            self.assertNotEqual(r.returncode, 0, "boolret.py went on without the owners of its adapters")


class NativeNeed(unittest.TestCase):
    """tools/link.sh's native objects (buildcache.needs_compile)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        old = time.time_ns() - 100 * 10**9
        self.src, self.hdr = os.path.join(t, "a.c"), os.path.join(t, "a.h")
        self.obj = os.path.join(t, "obj", "a.o")
        write(self.src, "x", old)
        write(self.hdr, "y", old)
        write(self.obj, "o", old + 10**9)
        write(self.obj[:-2] + ".d", "%s: %s \\\n  %s\n" % (self.obj, self.src, self.hdr), old + 10**9)
        self.cmd = "clang version 1 | -m32 -O2"
        write(self.obj[:-2] + ".cmd", self.cmd, old + 10**9)

    def tearDown(self):
        self.tmp.cleanup()

    def need(self, cmd=None):
        return buildcache.needs_compile(self.src, self.obj, self.cmd if cmd is None else cmd)

    def test_up_to_date(self):
        self.assertFalse(self.need())

    def test_other_flags(self):
        """the timestamp test alone kept an object compiled with other flags (ALBW_EXTRA_CFLAGS,
        ALBW_REAL_SND, a CFLAGS edit) unless tools/link.sh itself was newer, and never for files
        without extra flags"""
        self.assertTrue(self.need(self.cmd + " -DX"))

    def test_other_compiler(self):
        self.assertTrue(self.need("clang version 2 | -m32 -O2"))

    def test_header_newer(self):
        os.utime(self.hdr)
        self.assertTrue(self.need())

    def test_header_gone(self):
        os.remove(self.hdr)
        self.assertTrue(self.need())

    def test_source_newer(self):
        os.utime(self.src)
        self.assertTrue(self.need())

    def test_record_missing(self):
        for ext in (".d", ".cmd", ".o"):
            os.rename(self.obj[:-2] + ext, self.obj[:-2] + ext + ".x")
            self.assertTrue(self.need(), ext)
            os.rename(self.obj[:-2] + ext + ".x", self.obj[:-2] + ext)


class Steps(unittest.TestCase):
    """buildcache key / store / restore (tools/link.sh's cached steps)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.saved = buildcache.CACHE_DIR
        buildcache.CACHE_DIR = os.path.join(self.tmp.name, "cache")
        self.d = os.path.join(self.tmp.name, "w")
        os.makedirs(self.d)

    def tearDown(self):
        buildcache.CACHE_DIR = self.saved
        self.tmp.cleanup()

    def p(self, name):
        return os.path.join(self.d, name)

    def key(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            buildcache.cmd_key(list(args))
        return out.getvalue().strip()

    def test_file_content(self):
        write(self.p("in"), "1")
        k = self.key("--file", self.p("in"))
        self.assertEqual(self.key("--file", self.p("in")), k)
        write(self.p("in"), "2")
        self.assertNotEqual(self.key("--file", self.p("in")), k)
        os.remove(self.p("in"))
        self.assertNotEqual(self.key("--file", self.p("in")), k)

    def test_files_from_order_and_content(self):
        write(self.p("a"), "a")
        write(self.p("b"), "b")
        write(self.p("l1"), "%s\n%s\n" % (self.p("a"), self.p("b")))
        write(self.p("l2"), "%s\n%s\n" % (self.p("b"), self.p("a")))
        k = self.key("--files-from", self.p("l1"))
        self.assertNotEqual(self.key("--files-from", self.p("l2")), k)   # link order
        write(self.p("b"), "B")
        self.assertNotEqual(self.key("--files-from", self.p("l1")), k)

    def test_tree(self):
        tree = self.p("t")
        write(os.path.join(tree, "src", "x.c"), "1")
        k = self.key("--tree", tree)
        write(os.path.join(tree, "obj", "x.o"), "objects are keyed by their list")
        write(os.path.join(tree, ".cache", "j"), "caches never count")
        write(os.path.join(tree, "src", "obj", "y.c"), "only the top-level obj/ is skipped")
        k2 = self.key("--tree", tree)
        self.assertNotEqual(k2, k)
        os.remove(os.path.join(tree, "src", "obj", "y.c"))
        self.assertEqual(self.key("--tree", tree), k)
        write(os.path.join(tree, "src", "new.h"), "2")   # a file the step may grep or read
        self.assertNotEqual(self.key("--tree", tree), k)

    def test_env_str_tool(self):
        os.environ.pop("BC_TEST_VAR", None)
        k = self.key("--env", "BC_TEST_VAR", "--str", "a")
        os.environ["BC_TEST_VAR"] = ""
        try:
            self.assertNotEqual(self.key("--env", "BC_TEST_VAR", "--str", "a"), k)   # unset != empty
        finally:
            del os.environ["BC_TEST_VAR"]
        self.assertNotEqual(self.key("--env", "BC_TEST_VAR", "--str", "b"), k)

    def test_tool_identity(self):
        """--tool counts by the tool's identity: its location on PATH and its whole --version text
        (another build of the same release, same flags: another key) (Codex F12: no test gave --tool)"""
        shim = self.p("bin")
        tool = os.path.join(shim, "bc-test-tool")
        write(tool, "#!/bin/sh\necho 'bc-test-tool version 1 (build A)'\n")
        os.chmod(tool, 0o755)
        saved_path = os.environ["PATH"]
        os.environ["PATH"] = shim + os.pathsep + saved_path
        try:
            buildcache._TOOL_IDS.clear()
            k = self.key("--tool", "bc-test-tool")
            buildcache._TOOL_IDS.clear()
            self.assertEqual(self.key("--tool", "bc-test-tool"), k)
            write(tool, "#!/bin/sh\necho 'bc-test-tool version 1 (build B)'\n")
            buildcache._TOOL_IDS.clear()
            self.assertNotEqual(self.key("--tool", "bc-test-tool"), k)
            os.remove(tool)
            buildcache._TOOL_IDS.clear()
            self.assertNotEqual(self.key("--tool", "bc-test-tool"), k)   # absent
        finally:
            os.environ["PATH"] = saved_path
            buildcache._TOOL_IDS.clear()

    def test_map_loads(self):
        """a system library the last link loaded (crt files, libgcc, libc, SDL) changed"""
        lib = self.p("libfake.so")
        write(lib, "v1")
        write(self.p("out.map"), "LOAD %s\nLOAD build/nobj/x.o\n" % lib)
        k = self.key("--map-loads", self.p("out.map"))
        write(lib, "v2")
        self.assertNotEqual(self.key("--map-loads", self.p("out.map")), k)

    def test_map_loads_repository_files(self):
        """a library the link loaded from inside the repository (build/deps' libSDL3) counts too"""
        tmpd = tempfile.mkdtemp(dir=ROOT, prefix=".bc-test-")
        lib = os.path.join(tmpd, "libfake.so")
        try:
            write(lib, "v1")
            write(self.p("out.map"), "LOAD %s\n" % os.path.relpath(lib, ROOT))
            cwd = os.getcwd()
            os.chdir(ROOT)
            try:
                k = self.key("--map-loads", self.p("out.map"))
                write(lib, "v2")
                self.assertNotEqual(self.key("--map-loads", self.p("out.map")), k)
            finally:
                os.chdir(cwd)
        finally:
            shutil.rmtree(tmpd)

    def test_map_without_loads_is_uncacheable(self):
        """another linker's map (no LOAD lines): what the link read is unknown, so nothing is stored"""
        write(self.p("out.map"), "VMA LMA Size Align Out In Symbol\n")
        self.assertEqual(self.key("--map-loads", self.p("out.map")), buildcache.UNCACHEABLE)
        write(self.p("o1"), "one")
        write(self.p("log"), "")
        buildcache.cmd_store("s", buildcache.UNCACHEABLE, self.p("log"), [self.p("o1")])
        self.assertFalse(os.path.exists(os.path.join(buildcache.CACHE_DIR, "steps", "s")))
        self.assertEqual(buildcache.cmd_restore("s", buildcache.UNCACHEABLE), 1)

    def test_restore_keeps_modes(self):
        """build/albw stays executable when it is restored (or found equal with another mode)"""
        out1, log = self.p("prog"), self.p("log")
        write(out1, "binary v1")
        write(log, "")
        os.chmod(out1, 0o755)
        k = "d" * 64
        buildcache.cmd_store("s", k, log, [out1])
        write(out1, "binary v2")
        os.chmod(out1, 0o644)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(buildcache.cmd_restore("s", k), 0)
        self.assertEqual(read_bytes(out1), b"binary v1")
        self.assertEqual(os.stat(out1).st_mode & 0o777, 0o755)
        os.chmod(out1, 0o644)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(buildcache.cmd_restore("s", k), 0)
        self.assertEqual(os.stat(out1).st_mode & 0o777, 0o755)

    def test_restore_all_or_nothing(self):
        """a damaged stored copy fails the restore before any output is replaced (the step's reruns
        append to some of its outputs: a half-restored set would be read twice)"""
        out1, out2, log = self.p("o1"), self.p("o2"), self.p("log")
        write(out1, "one")
        write(out2, "two")
        write(log, "")
        k = "e" * 64
        buildcache.cmd_store("s", k, log, [out1, out2])
        with open(os.path.join(buildcache.CACHE_DIR, "steps", "s", k, "out1"), "w") as fh:
            fh.write("damaged")
        write(out1, "ONE (this run)")
        write(out2, "TWO (this run)")
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(buildcache.cmd_restore("s", k), 1)
        self.assertEqual(read_bytes(out1), b"ONE (this run)")

    def test_restore_bookkeeping_failure_is_a_warning(self):
        """once every output is in place, failing to record digests (a full disk) or the entry's use (an
        entry another run just pruned) is a warning: a failed restore makes link.sh run the step on top
        of the restored files (Codex F10)"""
        out1, log = self.p("o1"), self.p("log")
        write(log, "step message\n")
        k = "9" * 64

        def fail_save(_self):
            raise OSError(28, "No space left on device")
        real_utime = os.utime

        def fail_meta_utime(path, *a, **kw):
            if str(path).endswith("meta.json"):
                raise FileNotFoundError(2, "pruned by another run", path)
            return real_utime(path, *a, **kw)
        for name, target, attr, fake in (("digests", buildcache.FileDigests, "save", fail_save),
                                         ("meta", buildcache.os, "utime", fail_meta_utime)):
            with self.subTest(name):
                write(out1, "one")
                buildcache.cmd_store("s", k, log, [out1])
                write(out1, "other")
                real = getattr(target, attr)
                setattr(target, attr, fake)
                out, err = io.StringIO(), io.StringIO()
                try:
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                        rc = buildcache.cmd_restore("s", k)
                finally:
                    setattr(target, attr, real)
                self.assertEqual(rc, 0)
                self.assertEqual(read_bytes(out1), b"one")
                self.assertEqual(out.getvalue(), "step message\n")
                self.assertIn("buildcache:", err.getvalue())

    def test_restore_temporaries_per_process(self):
        """two restores of one tree at once must not share a temporary file (a torn copy renamed over
        an output): the temporary names carry the process id (Codex F10)"""
        out1, log = self.p("o1"), self.p("log")
        write(out1, "one")
        write(log, "")
        k = "8" * 64
        buildcache.cmd_store("s", k, log, [out1])
        write(out1, "other")
        real, seen = shutil.copyfile, []

        def record(src, dst, *a, **kw):
            seen.append(dst)
            return real(src, dst, *a, **kw)
        shutil.copyfile = record
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(buildcache.cmd_restore("s", k), 0)
        finally:
            shutil.copyfile = real
        self.assertTrue(seen)
        for dst in seen:
            self.assertIn(str(os.getpid()), os.path.basename(dst))
        self.assertEqual([f for f in os.listdir(self.d) if "bc-tmp" in f], [])

    def test_store_failure_is_a_warning(self):
        """a full disk or a concurrent store: the link has succeeded, the cache just has no entry"""
        out1, log = self.p("o1"), self.p("log")
        write(out1, "one")
        write(log, "")
        real = shutil.copyfile

        def failing(src, dst, *a, **k):
            if os.path.basename(dst) == "out0":
                raise OSError(28, "No space left on device")
            return real(src, dst, *a, **k)
        shutil.copyfile = failing
        err = io.StringIO()
        try:
            with contextlib.redirect_stderr(err):
                self.assertEqual(buildcache.cmd_store("s", "f" * 64, log, [out1]), 0)
        finally:
            shutil.copyfile = real
        self.assertIn("not cached", err.getvalue())
        self.assertEqual(os.listdir(os.path.join(buildcache.CACHE_DIR, "steps", "s")), [])

    def test_store_restore(self):
        out1, out2, log = self.p("o1"), self.p("sub/o2"), self.p("log")
        write(out1, "one")
        write(out2, "two")
        write(log, "step message\n")
        k = "a" * 64
        buildcache.cmd_store("s", k, log, [out1, out2])
        write(out1, "clobbered by another variant")
        os.remove(out2)
        out = io.BytesIO()
        with contextlib.redirect_stdout(io.TextIOWrapper(out)) as w:
            rc = buildcache.cmd_restore("s", k)
            w.flush()
        self.assertEqual(rc, 0)
        self.assertEqual(read_bytes(out1), b"one")
        self.assertEqual(read_bytes(out2), b"two")
        self.assertEqual(out.getvalue(), b"step message\n")
        self.assertEqual(buildcache.cmd_restore("s", "b" * 64), 1)   # another key: the step runs

    def test_restore_damaged_entry(self):
        out1, log = self.p("o1"), self.p("log")
        write(out1, "one")
        write(log, "")
        k = "c" * 64
        buildcache.cmd_store("s", k, log, [out1])
        with open(os.path.join(buildcache.CACHE_DIR, "steps", "s", k, "out0"), "w") as fh:
            fh.write("damaged")
        write(out1, "other")
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(buildcache.cmd_restore("s", k), 1)

    def test_keeps_recent_entries(self):
        out1, log = self.p("o1"), self.p("log")
        write(log, "")
        keys = ["%x" % i * 64 for i in range(1, buildcache.KEEP_ENTRIES + 2)]
        for i, k in enumerate(keys):
            write(out1, str(i))
            buildcache.cmd_store("s", k, log, [out1])
            os.utime(os.path.join(buildcache.CACHE_DIR, "steps", "s", k, "meta.json"), ns=(i * 10**9, i * 10**9))
        left = sorted(os.listdir(os.path.join(buildcache.CACHE_DIR, "steps", "s")))
        self.assertEqual(left, sorted(keys[1:]))

    # ---- the key a step is stored under is the one of the inputs it ran on (review F3 follow-up):
    # link.sh takes a step's key before the step runs; an input edited while it runs would otherwise
    # leave outputs made from the old text stored under the key of the old text, kept until that text
    # comes back, or (the link step, keyed again after it) under the key of the new text
    def stored(self, step, key):
        return os.path.isdir(os.path.join(buildcache.CACHE_DIR, "steps", step, key))

    def store_after(self, args, during, outs=("o1",)):
        """a step keyed (with an input record) on args, `during` run while it runs, then stored; returns
        (key, whether an entry was stored, stderr)"""
        rec = self.p("inputs.rec")
        k = self.key("--record", rec, *args)
        write(self.p("log"), "")
        for o in outs:
            write(self.p(o), "made from the inputs as they were at the start")
        during()
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(buildcache.cmd_store("s", k, self.p("log"), [self.p(o) for o in outs], record=rec), 0)
        return k, self.stored("s", k), err.getvalue()

    def test_record_does_not_change_the_key(self):
        write(self.p("in"), "1")
        self.assertEqual(self.key("--record", self.p("r"), "--file", self.p("in")), self.key("--file", self.p("in")))

    def test_store_unchanged_inputs(self):
        write(self.p("in"), "1")
        _, stored, err = self.store_after(["--file", self.p("in")], lambda: None)
        self.assertTrue(stored, err)

    def test_store_refused_input_edited_during_step(self):
        for opt, setup, edit in (
                ("--file", lambda: write(self.p("in"), "1"), lambda: write(self.p("in"), "2")),
                ("--tree", lambda: write(self.p("t/a.c"), "1"), lambda: write(self.p("t/b.c"), "new file")),
                ("--glob", lambda: write(self.p("g/a.c"), "1"), lambda: write(self.p("g/b.c"), "new file")),
                ("--files-from", lambda: (write(self.p("a"), "1"), write(self.p("l"), self.p("a") + "\n")),
                 lambda: write(self.p("a"), "2"))):
            with self.subTest(opt):
                setup()
                arg = {"--file": self.p("in"), "--tree": self.p("t"), "--glob": self.p("g/*.c"),
                       "--files-from": self.p("l")}[opt]
                k, stored, err = self.store_after([opt, arg], edit)
                self.assertFalse(stored, "%s: an input edited while the step ran, stored under the old key" % opt)
                self.assertIn("changed while", err)
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(buildcache.cmd_restore("s", k), 1)

    def test_store_inputs_the_step_writes(self):
        """an input the step itself rewrites (the game step appends to build/native_syms.txt) is one of its
        outputs: not a change made by someone else"""
        write(self.p("o1"), "1")
        _, stored, err = self.store_after(["--file", self.p("o1")], lambda: write(self.p("o1"), "appended"))
        self.assertTrue(stored, err)

    def test_store_map_rewritten_by_the_step(self):
        """the link step's key holds the files the previous link's map loaded; the link rewrites the map (an
        output): the files the old map listed are checked, the new map's list may differ"""
        write(self.p("lib.a"), "lib")
        write(self.p("x.o"), "x")
        write(self.p("out.map"), "LOAD %s\nLOAD %s\n" % (self.p("lib.a"), self.p("x.o")))

        def relink():
            write(self.p("out.map"), "LOAD %s\n" % self.p("lib.a"))
            write(self.p("x.o"), "an output of the step too (x87pop.o)")
        _, stored, err = self.store_after(["--map-loads", self.p("out.map")], relink, outs=("o1", "out.map", "x.o"))
        self.assertTrue(stored, err)
        _, stored, err = self.store_after(["--map-loads", self.p("out.map")], lambda: write(self.p("lib.a"), "new"),
                                          outs=("o1", "out.map"))
        self.assertFalse(stored, "a library edited while the link ran, stored")

    def test_store_without_its_record_refused(self):
        write(self.p("in"), "1")
        k = self.key("--file", self.p("in"))
        write(self.p("o1"), "o")
        write(self.p("log"), "")
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            buildcache.cmd_store("s", k, self.p("log"), [self.p("o1")], record=self.p("no such record"))
        self.assertFalse(self.stored("s", k))
        self.assertIn("not cached", err.getvalue())

    def test_store_library_new_to_the_map_changed_during_link(self):
        """(Codex review of the follow-up, #4) the link is keyed again after it runs, with the map it wrote: a
        library that map lists and the record of the key before it does not (a clean link: no map yet; or a
        library this link loaded for the first time) has no digest from before the link. Changed while the
        link ran: the program may hold its old text, the key has its new one, so nothing is stored."""
        from unittest import mock

        def setup(previous_map):
            # (a file's times are those of its last change; with no clock-tick allowance (RACY_NS) a short
            # pause tells "before the key" from "while the step ran")
            for f, text in (("old.a", "old lib"), ("new.a", "v1")):
                write(self.p(f), text)
            if previous_map:
                write(self.p("out.map"), "LOAD %s\n" % self.p("old.a"))
            elif os.path.exists(self.p("out.map")):
                os.remove(self.p("out.map"))
            time.sleep(0.05)

        def relink(edit):
            write(self.p("out.map"), "LOAD %s\nLOAD %s\n" % (self.p("old.a"), self.p("new.a")))
            if edit:
                write(self.p("new.a"), "v2")
        with mock.patch.object(buildcache, "RACY_NS", 0):
            for previous_map in (False, True):
                with self.subTest(previous_map=previous_map):
                    setup(previous_map)
                    _, stored, err = self.store_after(["--map-loads", self.p("out.map")], lambda: relink(True),
                                                      outs=("o1", "out.map"))
                    self.assertFalse(stored, "a library new to the map, edited while the link ran, stored")
                    self.assertIn("changed while", err)
                    # one that did not change while the link ran is no reason to refuse
                    setup(previous_map)
                    _, stored, err = self.store_after(["--map-loads", self.p("out.map")], lambda: relink(False),
                                                      outs=("o1", "out.map"))
                    self.assertTrue(stored, err)

    def test_store_input_unreadable_is_a_warning(self):
        """(Codex review of the follow-up, #8) an input that cannot be read again after the step (a file
        replaced by a directory) leaves no entry and is a warning, not a failed build"""
        write(self.p("in"), "1")

        def to_dir():
            os.remove(self.p("in"))
            os.makedirs(self.p("in"))
        _, stored, err = self.store_after(["--file", self.p("in")], to_dir)
        self.assertFalse(stored)
        self.assertIn("not cached", err)


LOCK_ENV = "ALBW_TREE_LOCK"


def link_sh_helpers():
    """tools/link.sh's cache helpers and build lock (from `BC=0` up to its first build command)"""
    with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
        text = fh.read()
    start = text.index("\nBC=0\n") + 1
    return text[start:text.index("\nmkdir -p $B/native\n", start) + 1]


def fake_tree(t):
    """a tree of its own for tools/buildcache.py (its cache and lock under <t>/build/.cache)"""
    os.makedirs(os.path.join(t, "tools"), exist_ok=True)
    shutil.copy(os.path.join(ROOT, "tools", "buildcache.py"), os.path.join(t, "tools", "buildcache.py"))
    write(os.path.join(t, "helpers.sh"), link_sh_helpers())
    return os.path.join(t, "build", ".cache", "lock")


class LinkStepStore(unittest.TestCase):
    """link.sh's bc_key / bc_store: an input edited while a step runs leaves no entry (review F3 follow-up)"""

    def run_step(self, edit_during):
        with tempfile.TemporaryDirectory() as t:
            fake_tree(t)
            write(os.path.join(t, "in.txt"), "1\n")
            prog = textwrap.dedent("""
                set -euo pipefail
                ARCH=x86 B=build
                source helpers.sh
                bc_key K --file in.txt
                bc_restore s "$K" && { echo HIT; exit 0; }
                bc_log_start s
                echo made | bc_tee s > out.txt
                %s
                bc_store s "$K" K out.txt
                echo 1 > in.txt
                bc_key K --file in.txt
                bc_restore s "$K" > /dev/null && echo RESTORED || echo MISS
            """ % ("echo 2 > in.txt" if edit_during else ":"))
            env = dict(os.environ)
            env.pop("ALBW_BUILD_CACHE", None)
            env.pop(LOCK_ENV, None)
            r = subprocess.run(["bash", "-c", prog], cwd=t, capture_output=True, text=True, env=env, timeout=60)
            self.assertEqual(r.returncode, 0, r.stderr)
            return r.stdout.split()[-1], r.stderr

    def test_unchanged_inputs_stored(self):
        self.assertEqual(self.run_step(False)[0], "RESTORED")

    def test_input_edited_during_step_not_stored(self):
        what, err = self.run_step(True)
        self.assertEqual(what, "MISS", "an input edited while the step ran; its outputs restored for the old text")
        self.assertIn("changed while", err)

    def test_every_store_checks_the_record_of_the_key_taken_before_the_step(self):
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            text = "".join(l for l in fh if not l.lstrip().startswith("#"))
        stores = re.findall(r"^\s*(?:if .*then )?bc_store (\w+) \"\$\{?(\w+)\}?\" ([\w.]+)(?:\s|$)", text, re.M)
        self.assertEqual(sorted(s for s, _, _ in stores), ["armptrs", "checks", "game", "link"], stores)
        for step, var, rec in stores:
            if step == "link":
                # keyed again after the link (with the map it wrote): the record of the key before it
                self.assertEqual(rec, "LINK_KEY.before")
                body = text[text.index("bc_log_start link"):text.index("bc_store link")]
                self.assertRegex(body, r'mv -f "\$BCIN/LINK_KEY" "\$BCIN/LINK_KEY.before".*\n\s*link_key\b')
            else:
                self.assertEqual(rec, var, step)
                self.assertLess(text.index("bc_key %s " % var), text.index("bc_log_start %s" % step))


class TreeLock(unittest.TestCase):
    """One build at a time per tree (review F3): two builds of one tree at once could store one build's
    outputs under the other's key. tools/link.sh and tools/build_decomp.py wait for each other (cache on)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.lock = fake_tree(self.tmp.name)
        self.env = dict(os.environ)
        self.env.pop(LOCK_ENV, None)
        self.env.pop("ALBW_BUILD_CACHE", None)
        self.procs = []
        self.saved_env = os.environ.get(LOCK_ENV)
        os.environ.pop(LOCK_ENV, None)

    def tearDown(self):
        for p in self.procs:
            if p.poll() is None:
                p.kill()
            p.wait()
            for s in (p.stdin, p.stdout, p.stderr):
                if s:
                    s.close()
        os.environ.pop(LOCK_ENV, None)
        if self.saved_env is not None:
            os.environ[LOCK_ENV] = self.saved_env
        self.tmp.cleanup()

    def holder(self, pid="4242", who="tools/link.sh"):
        """`buildcache.py lock` of the fake tree (as link.sh starts it); returns it once it holds the lock"""
        p = subprocess.Popen([sys.executable, os.path.join(self.tmp.name, "tools", "buildcache.py"), "lock",
                              "--pid", pid, "--who", who], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True, env=self.env)
        self.procs.append(p)
        line = p.stdout.readline().split()
        self.assertEqual(line[:1], ["locked"], line)
        return p

    def try_lock(self, timeout):
        """this process's TreeLock on the fake tree in a thread: (lock, stderr, whether it got it in time)"""
        import threading
        err = io.StringIO()
        lk = buildcache.TreeLock("second build", path=self.lock)
        th = threading.Thread(target=lk.acquire, kwargs={"err": err}, daemon=True)
        th.start()
        th.join(timeout)
        self.addCleanup(lambda: (th.join(15), lk.release()))
        return lk, err, th

    def test_single_build_is_inert(self):
        t0 = time.monotonic()
        lk, err, th = self.try_lock(5)
        self.assertFalse(th.is_alive())
        self.assertEqual(lk.state, "locked")
        self.assertEqual(err.getvalue(), "", "a build with no other build in its tree printed something")
        self.assertLess(time.monotonic() - t0, 2)
        lk.release()

    def test_second_build_waits_and_says_so(self):
        p = self.holder(pid="4242")
        lk, err, th = self.try_lock(1.0)
        self.assertTrue(th.is_alive(), "a second build of the tree went on while the first held the lock")
        self.assertIn("waiting for another build in this tree (pid 4242", err.getvalue())
        p.stdin.close()   # the first build ends
        th.join(10)
        self.assertFalse(th.is_alive(), "the lock was not released when the first build ended")
        self.assertEqual(lk.state, "locked")
        lk.release()

    def test_killed_build_releases(self):
        p = self.holder()
        p.kill()
        p.wait()
        lk, err, th = self.try_lock(5)
        self.assertFalse(th.is_alive(), "a killed build left the tree locked")
        self.assertEqual(err.getvalue(), "")
        lk.release()

    def test_other_tree_not_locked(self):
        self.holder()
        with tempfile.TemporaryDirectory() as t2:
            lk = buildcache.TreeLock("other tree", path=os.path.join(t2, "build", ".cache", "lock"))
            err = io.StringIO()
            lk.acquire(err=err)
            self.assertEqual((lk.state, err.getvalue()), ("locked", ""))
            lk.release()

    def test_nested_build_does_not_wait_for_its_parent(self):
        """a build started by a build that holds the lock (its environment says so) goes on"""
        self.holder()
        os.environ[LOCK_ENV] = os.path.realpath(self.lock)
        lk, err, th = self.try_lock(5)
        self.assertFalse(th.is_alive(), "a build waited for the build that started it")
        self.assertEqual(lk.state, "held")

    def link_sh(self, rest, cache="1", arch="x86"):
        """link.sh's helpers (its build lock) sourced in the fake tree, then `rest`"""
        env = dict(self.env, ALBW_BUILD_CACHE=cache)
        p = subprocess.Popen(["bash", "-c", "set -euo pipefail; ARCH=%s B=build; source helpers.sh; %s" % (arch, rest)],
                             cwd=self.tmp.name, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True, env=env)
        self.procs.append(p)
        return p

    def readline(self, p, timeout=15):
        import select
        r, _, _ = select.select([p.stdout], [], [], timeout)
        self.assertTrue(r, "no output in %d s" % timeout)
        return p.stdout.readline().strip()

    def test_link_sh_holds_the_lock_until_it_ends_however_it_ends(self):
        # (each ends with a builtin: bash -c execs a last external command itself, which would end the lock
        # there, as the end of the script does)
        for how in ("exit", "kill", "child left running"):
            with self.subTest(how):
                rest = {"exit": "echo ready; sleep 1.5; :",
                        "kill": "echo ready; sleep 30; :",
                        "child left running": "(sleep 30 &); echo ready; sleep 1.5; :"}[how]
                p = self.link_sh(rest)
                self.assertEqual(self.readline(p), "ready")
                lk, err, th = self.try_lock(0.8)
                self.assertTrue(th.is_alive(), "link.sh did not hold the tree's lock")
                if how == "kill":
                    p.kill()
                th.join(10)
                self.assertFalse(th.is_alive(), "the lock outlived link.sh (%s)" % how)
                lk.release()

    def test_link_sh_waits_and_says_so(self):
        h = self.holder(pid="4343", who="tools/build_decomp.py")
        p = self.link_sh("echo got-it")
        time.sleep(1.0)
        self.assertIsNone(p.poll(), "link.sh went on while another build held the tree")
        h.stdin.close()
        out, err = p.communicate(timeout=10)
        self.assertEqual(out.strip(), "got-it")
        self.assertIn("waiting for another build in this tree (pid 4343", err)

    def test_link_sh_locks_every_arch(self):
        """(Codex review, #3) the 32-bit ARM and Android links cache no step but write the same build/ files
        as the x86 link (build/objs_pre.txt, build/native_syms.txt, build/albw_game.o): with the caches on
        they take the tree's lock too, or one could rewrite an x86 step's outputs before it stores them"""
        for arch in ("android", "armhf"):
            with self.subTest(arch):
                p = self.link_sh("echo ready; sleep 1.5; :", arch=arch)
                self.assertEqual(self.readline(p), "ready")
                lk, err, th = self.try_lock(0.8)
                self.assertTrue(th.is_alive(), "an %s link did not hold the tree's lock" % arch)
                th.join(10)
                self.assertFalse(th.is_alive())
                lk.release()
                p.wait(10)
                p = self.link_sh("echo went-on", cache="0", arch=arch)
                self.assertEqual(p.communicate(timeout=10), ("went-on\n", ""))

    def test_link_sh_counted_wait_with_a_killed_worker(self):
        """(Codex review, #1) link.sh starts its native compiles in the background and `wait -n`s once per
        worker; bash drops a worker killed by a signal (the OOM killer) from its job table, so a later
        `wait -n` may find no worker left. It must not then wait for the lock holder (which ends only with
        link.sh): the build would hang instead of failing."""
        p = self.link_sh("RUNNING=0 FAIL=0; (sleep 0.3) & k=$!; RUNNING=$((RUNNING + 1)); (sleep 0.6) & "
                         "RUNNING=$((RUNNING + 1)); kill -9 $k; sleep 1.2; "
                         "while (( RUNNING > 0 )); do wait -n || FAIL=1; RUNNING=$((RUNNING - 1)); done; echo done")
        try:
            out, _ = p.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            self.fail("link.sh's compile loop waited for its own build-lock holder")
        self.assertEqual(out.strip(), "done")

    # kill only link.sh's lock helper, then wait until link.sh's own liveness probe sees it gone
    KILL_HELPER = 'h=$BC_LOCK_PID; kill -9 "$h"; while kill -0 "$h" 2>/dev/null; do sleep 0.05; done\n'

    def helper_gone_run(self, rest, expect):
        """`rest` (KILL_HELPER at %s) prints `expect`; the link goes on and warns once"""
        write(os.path.join(self.tmp.name, "in.txt"), "1\n")
        p = self.link_sh(textwrap.dedent(rest % self.KILL_HELPER))
        out, err = p.communicate(timeout=30)
        self.assertEqual(p.returncode, 0, err)
        self.assertEqual(out.split(), expect, err)
        self.assertEqual(err.count("lock helper"), 1, err)
        self.assertIn("no step is restored or stored", err)

    def test_link_sh_restores_nothing_once_its_lock_helper_is_gone(self):
        """(Codex review, #2; Sean: option b) only link.sh's lock helper killed: the tree is unlocked, so
        link.sh restores and stores no step for the rest of the run, says so, and the link goes on"""
        self.helper_gone_run("""
            bc_key K --file in.txt
            bc_log_start s; echo made | bc_tee s > out.txt
            bc_store s "$K" K out.txt
            bc_restore s "$K" > /dev/null && echo PRE-RESTORED || echo PRE-MISS
            %s
            bc_restore s "$K" > /dev/null && echo RESTORED || echo NOT-RESTORED
            echo 2 > in.txt; bc_key K2 --file in.txt
            bc_log_start s; echo made2 | bc_tee s > out.txt
            bc_store s "$K2" K2 out.txt
            python3 tools/buildcache.py restore s "$K2" > /dev/null && echo STORED || echo NOT-STORED
            echo done
        """, ["PRE-RESTORED", "NOT-RESTORED", "NOT-STORED", "done"])

    def test_link_sh_stores_nothing_once_its_lock_helper_is_gone(self):
        """(Codex review of #2 (b), #4) the helper killed while a step runs (its key taken, no restore since):
        bc_store itself checks, and stores nothing"""
        self.helper_gone_run("""
            bc_key K --file in.txt
            bc_log_start s
            %s
            echo made | bc_tee s > out.txt
            bc_store s "$K" K out.txt
            python3 tools/buildcache.py restore s "$K" > /dev/null && echo STORED || echo NOT-STORED
            echo done
        """, ["NOT-STORED", "done"])

    def test_link_sh_keys_nothing_once_its_lock_helper_is_gone(self):
        """(Codex review of #2 (b), #2) bc_key writes the step's input record (build/.cache/inputs/VAR), which
        another build that took the unlocked tree may be using: with the helper gone it writes none and
        leaves the key empty (no restore, no store)"""
        self.helper_gone_run("""
            %s
            bc_key K --file in.txt
            [[ -e build/.cache/inputs/K ]] && echo RECORDED || echo NOT-RECORDED
            echo "key=[$K]"
            bc_restore s "$K" > /dev/null && echo RESTORED || echo NOT-RESTORED
            echo done
        """, ["NOT-RECORDED", "key=[]", "NOT-RESTORED", "done"])

    def test_lock_handshake_is_lf_terminated(self):
        """(Codex review, #6) link.sh reads `<state> <path>` from the holder and exports the path: native
        Windows Python writes text with CRLF, and the CR would end up in ALBW_TREE_LOCK"""
        p = subprocess.Popen([sys.executable, os.path.join(self.tmp.name, "tools", "buildcache.py"), "lock"],
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=self.env)
        self.procs.append(p)
        line = p.stdout.readline()
        self.assertTrue(line.startswith(b"locked ") and line.endswith(b"\n"), line)
        self.assertNotIn(b"\r", line)

    def test_link_sh_cache_off_unchanged(self):
        """ALBW_BUILD_CACHE=0: no lock, as before"""
        self.holder()
        p = self.link_sh("echo went-on", cache="0")
        out, err = p.communicate(timeout=10)
        self.assertEqual((out.strip(), err), ("went-on", ""))

    def test_build_decomp_takes_the_lock(self):
        saved = buildcache.CACHE_DIR
        buildcache.CACHE_DIR = os.path.dirname(self.lock)
        try:
            os.environ["ALBW_BUILD_CACHE"] = "0"
            self.assertIsNone(bd.take_tree_lock(), "ALBW_BUILD_CACHE=0 took a lock")
            os.environ.pop("ALBW_BUILD_CACHE")
            lk = bd.take_tree_lock()
            self.assertEqual(lk.state, "locked")
            self.assertEqual(os.path.realpath(lk.path), os.path.realpath(self.lock))
            lk.release()
            os.environ.pop(LOCK_ENV, None)
        finally:
            buildcache.CACHE_DIR = saved
            os.environ.pop("ALBW_BUILD_CACHE", None)
        # main() takes it before it writes anything (both the converting and the snapshot build)
        import inspect
        src = inspect.getsource(bd.main)
        self.assertLess(src.index("take_tree_lock()"), src.index("snapshot_main(a)"))
        self.assertLess(src.index("parse_args()"), src.index("take_tree_lock()"))


class LinkKeyCoverage(unittest.TestCase):
    """Every script a cached tools/link.sh step runs, and every data file it reads, is in that step's
    key (a script edited later must not leave the step's cached outputs in place)."""

    def test_cached_steps(self):
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            # comment lines out (they name files that no command reads)
            text = "".join(l for l in fh if not l.lstrip().startswith("#"))
        steps = re.findall(r"^\s*bc_log_start (\w+)", text, re.M)
        self.assertEqual(sorted(steps), ["armptrs", "checks", "game", "link"])
        for step in steps:
            body = text[text.index("bc_log_start %s" % step):]
            body = body[:body.index("bc_store %s" % step)]
            m = re.search(r'bc_restore %s "?\$\{?(\w+)' % step, text)
            self.assertIsNotNone(m, step)
            var = m.group(1)
            ki = text.index("bc_key %s " % var)
            key_args = text[ki:text.index("\n", text.index("--tool", ki))]
            for tool in set(re.findall(r"python3 (tools/[\w/]+\.py)", body)):
                self.assertIn("--file %s" % tool, key_args, "%s step runs %s" % (step, tool))
            for data in set(re.findall(r"\b((?:native|decomp)/[\w/]+\.(?:txt|json|c))\b", body)):
                self.assertIn("--file %s" % data, key_args, "%s step reads %s" % (step, data))
            self.assertIn("--file tools/link.sh", key_args, step)
            # a listing of the native objects written inside the step (their symbol names, bindings)
            # is something the step's key must hold: native_overrides.txt's -g listing was not
            for out in re.findall(r'llvm-nm [^\n|]*"\$\{NATIVE\[@\]\}"[^\n]*>\s*(\$B/\S+)', body):
                self.assertIn("--file %s" % out, key_args, "%s step writes %s from the native objects" % (step, out))

    def test_one_native_compile_command(self):
        """the native compile and its command record come from one array (an edit to one copy of the
        command and not the other would leave objects compiled with the old one)"""
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            text = fh.read()
        self.assertEqual(re.findall(r'.*clang "\$\{CFLAGS\[@\]\}" -Inative/include.*', text),
                         ['    NCC=(clang "${CFLAGS[@]}" -Inative/include "${EXTRA[@]}" "${SDL_CFLAGS[@]}")'])
        self.assertEqual(len(re.findall(r'"\$\{NCC\[@\]\}" -MMD', text)), 2)

    @unittest.skipUnless(HAVE_TOOLS, "clang / LLVM tools not on PATH")
    def test_checks_not_cached_after_tool_failure(self):
        """the fall-through check exits 2 when its disassembler fails (1 is findings: a warning by
        default, replayed from the cache like the others); link.sh stores no `checks` entry after a 2,
        so the next build runs the check instead of replaying one that never ran (Codex F11)"""
        with tempfile.TemporaryDirectory() as t:
            src, obj = os.path.join(t, "ft.c"), os.path.join(t, "ft.o")
            write(src, "int ft_ok(int x) { return x + 1; }\n")
            subprocess.run(["clang", "--target=i686-linux-gnu", "-O2", "-c", src, "-o", obj], check=True)
            ft = [sys.executable, os.path.join(ROOT, "tools", "fallthrough_bin.py"), obj]
            self.assertEqual(subprocess.run(ft, capture_output=True).returncode, 0)
            env = dict(os.environ, LLVM_OBJDUMP=shutil.which("false") or "/bin/false")
            self.assertEqual(subprocess.run(ft, env=env, capture_output=True).returncode, 2)
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            text = fh.read()
        store = re.search(r"^.*bc_store checks .*$", text, re.M)
        self.assertIsNotNone(store)
        self.assertIn("FT_RC != 2", store.group(0))
        self.assertRegex(text, r'python3 tools/fallthrough_bin.py "\$OUT" \| bc_tee checks \|\| FT_RC=\$\?')
        # a disassembler named by LLVM_OBJDUMP counts by its own identity
        self.assertIn('${LLVM_OBJDUMP:+--tool "$LLVM_OBJDUMP"}', text)

    def test_awk_without_intervals(self):
        """mawk before 1.3.4-20200724 (Ubuntu 22.04 has 20200120) reads no {n} intervals: there the
        game step's weak-data list came out empty (two copies of a singleton, BOOT_LOG data_00708A50),
        and installing another awk changes the step's output without changing its key (Codex F5)"""
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            progs = re.findall(r"awk '([^']*)'", fh.read())
        for p in progs:
            self.assertNotRegex(p, r"\{[0-9]", "an interval expression in awk '%s'" % p)
        prog = next(p for p in progs if "data_" in p)
        sample = ("a.o: 00000000 V data_00708A50\na.o: 00000000 V data_0070\nb.o: 00000004 D data_00700000\n"
                  "c.o: 00000000 W data_00708A5X\nc.o: 00000000 w data_00700ABC0\n")
        for awk in ("awk", "mawk", "gawk", "original-awk", "busybox"):
            exe = shutil.which(awk)
            if exe:
                out = subprocess.run([exe] + (["awk"] if awk == "busybox" else []) + [prog], input=sample,
                                     capture_output=True, text=True, check=True).stdout
                self.assertEqual(out, "data_00708A50\n", awk)

    def test_native_record_has_compiler_environment(self):
        """a native object's command record holds the variables clang reads besides its arguments
        (CPATH ...: buildcache.compiler_env), so another CPATH recompiles it (Codex F7)"""
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            text = fh.read()
        m = re.search(r"^CLANG_ID=(.*)$", text, re.M)
        self.assertIsNotNone(m)
        self.assertIn("tools/buildcache.py ccenv", m.group(1))
        saved = {v: os.environ.pop(v) for v in buildcache.CC_ENV if v in os.environ}
        try:
            self.assertEqual(buildcache.compiler_env(), "")   # none set: records and keys as before
            os.environ["CPATH"] = ""
            self.assertNotEqual(buildcache.compiler_env(), "")   # empty is the current directory to clang
            os.environ["CPATH"] = "/a"
            one = buildcache.compiler_env()
            os.environ["CPATH"] = "/b"
            self.assertNotEqual(buildcache.compiler_env(), one)
        finally:
            os.environ.pop("CPATH", None)
            os.environ.update(saved)

    def test_restored_program_dated_now(self):
        """run.sh compares sources with build/albw's date: a restored link dates it now, as a link does"""
        with open(os.path.join(ROOT, "tools", "link.sh"), encoding="utf-8") as fh:
            text = fh.read()
        self.assertRegex(text, r'if bc_restore link "\$LINK_KEY"; then\n\s*touch "\$OUT"')


class IdentityCheck(unittest.TestCase):
    """tools/build_identity_check.sh: comparing nothing proves nothing, and a saved output set is the
    current run's alone (Codex F12)"""
    SCRIPT = os.path.join(ROOT, "tools", "build_identity_check.sh")

    def test_compare_nothing_fails(self):
        with tempfile.TemporaryDirectory() as t:
            env = dict(os.environ, ALBW_IDENTITY_COMPARE_ONLY="1", ALBW_IDENTITY_OUT=t, ALBW_IDENTITY_SCENARIOS="clean")
            r = subprocess.run(["bash", self.SCRIPT], env=env, capture_output=True, text=True)
            self.assertNotEqual(r.returncode, 0, "compared 0 files and passed:\n" + r.stdout)

    def test_clean_in_fresh_clone(self):
        """the clean scenario in a fresh clone (no build/ yet, no template tree) applies"""
        with open(self.SCRIPT, encoding="utf-8") as fh:
            text = fh.read()
        block = text[text.index("\napply() {") + 1:]
        block = block[:block.index("\n}\n") + 3]
        with tempfile.TemporaryDirectory() as t:
            write(os.path.join(t, "lib.sh"), block)
            tree = os.path.join(t, "tree")
            os.makedirs(tree)
            r = subprocess.run(["bash", "-c", "source %s; apply clean" % os.path.join(t, "lib.sh")], cwd=tree,
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_save_keeps_no_stale_copy(self):
        """an output this run did not make is not taken from an earlier run's saved copy, and is listed"""
        with open(self.SCRIPT, encoding="utf-8") as fh:
            text = fh.read()
        block = text[text.index("\nOUTS=") + 1:]
        block = block[:block.index("\n}\n") + 3]   # OUTS, WOUTS and save()
        with tempfile.TemporaryDirectory() as t:
            out, tree, lib = os.path.join(t, "out"), os.path.join(t, "tree"), os.path.join(t, "lib.sh")
            write(lib, block)
            for f in ("albw", "albw.ssmap"):
                write(os.path.join(tree, "build", f), f)
            prog = ('OUTD=%s; say() { echo "$*"; }; source %s; save base clean linux; rm build/albw.ssmap; '
                    'save base clean linux' % (out, lib))
            subprocess.run(["bash", "-c", prog], cwd=tree, check=True, capture_output=True)
            saved = os.path.join(out, "base", "clean", "linux")
            self.assertTrue(os.path.exists(os.path.join(saved, "albw")))
            self.assertFalse(os.path.exists(os.path.join(saved, "albw.ssmap")), "a copy from the earlier run")
            with open(os.path.join(saved, "MISSING")) as fh:
                self.assertIn("albw.ssmap", fh.read().split())


class ExtractCode(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.out = os.path.join(self.tmp.name, "eu_code.bin")

    def tearDown(self):
        self.tmp.cleanup()

    def test_key_rules(self):
        real = extract_code.EU_SHA1
        try:
            data = b"code bytes"
            extract_code.EU_SHA1 = __import__("hashlib").sha1(data).hexdigest()
            key = extract_code.source_key(b"raw", 1)
            with open(self.out, "wb") as fh:
                fh.write(data)
            self.assertFalse(extract_code.up_to_date(self.out, key))   # no key file
            with open(self.out + extract_code.KEY_SUFFIX, "w") as fh:
                fh.write(key + "\n")
            self.assertTrue(extract_code.up_to_date(self.out, key))
            self.assertFalse(extract_code.up_to_date(self.out, extract_code.source_key(b"other ROM", 1)))
            self.assertFalse(extract_code.up_to_date(self.out, extract_code.source_key(b"raw", 0)))
            with open(self.out, "wb") as fh:
                fh.write(b"damaged")
            self.assertFalse(extract_code.up_to_date(self.out, key))
        finally:
            extract_code.EU_SHA1 = real


class Arm64JobKey(unittest.TestCase):
    """--arch android-arm64: the JobCache key covers the NDK (its sysroot headers are outside the
    include scan), so an NDK replaced at the same path rebuilds (PR #152 review F4)"""

    def test_ndk_revision_in_key(self):
        saved = (bd.ARM64_BRIDGE, bd.NDK)
        with tempfile.TemporaryDirectory() as t:
            try:
                bd.ARM64_BRIDGE = os.path.join(t, "bridge")
                write(bd.ARM64_BRIDGE, "bridge\n")
                bd.NDK = os.path.join(t, "ndk")
                keys = []
                for rev in ("30.0.14904198", "30.0.14904199"):
                    write(os.path.join(bd.NDK, "source.properties"), "Pkg.Revision = %s\n" % rev)
                    keys.append(bd.JobCache(os.path.join(t, "out")).tools)
                self.assertNotEqual(keys[0], keys[1])
            finally:
                bd.ARM64_BRIDGE, bd.NDK = saved


class Arm64SourceFixStaging(unittest.TestCase):
    """--arch android-arm64: tools/arm64/source_fixes.py rewrites the staged copy of a snapshot text in
    place, so the copy is newer than the snapshot and the timestamp rule never stages it again. A
    changed (or removed) rewrite must still start from the snapshot's text, not from the old rewrite."""
    CALL = "(**(code **)(*unaff_r7 + 0xc))(unaff_r7);"

    def setUp(self):
        import arm64.source_fixes as sf
        self.sf_path = sf.__file__
        with open(self.sf_path, encoding="utf-8") as fh:
            self.sf_text = fh.read()
        self.tmp = tempfile.TemporaryDirectory()
        self.snap = os.path.join(self.tmp.name, "snap", "src")
        self.out = os.path.join(self.tmp.name, "out")
        old = time.time_ns() - 100 * 10**9
        self.name = os.path.join("ghidra_fallback", "x", "func_003F9538.c")
        write(os.path.join(self.snap, self.name), "\n".join([self.CALL] * 8) + "\n", old)
        write(os.path.join(self.snap, "other.c"), "int other;\n", old)

    def tearDown(self):
        self.tmp.cleanup()

    def fixer(self, text):
        """a source_fixes module built from text, and the stamp the build would key it by"""
        ns = {"__name__": "source_fixes_variant", "__file__": self.sf_path}
        exec(compile(text, self.sf_path, "exec"), ns)
        return ns["fix_source"], __import__("hashlib").sha256(text.encode()).hexdigest()

    def build(self, text):
        """stage the snapshot, then rewrite the staged copies as _build_one does; the staged text"""
        fix, stamp = self.fixer(text)
        bd.stage_snapshot_sources(self.snap, self.out, fixes_stamp=stamp)
        for name in (self.name, "other.c"):
            fix(os.path.join(self.out, name))
        with open(os.path.join(self.out, self.name), encoding="utf-8") as fh:
            return fh.read()

    def clean_build(self, text):
        shutil.rmtree(self.out, ignore_errors=True)
        return self.build(text)

    def test_changed_fix_restages(self):
        self.build(self.sf_text)
        changed = self.sf_text.replace("'*(int *)(param_1 + 0x18)'", "'*(int *)(param_1 + 0x1c)'")
        self.assertNotEqual(changed, self.sf_text, "the test's edit no longer applies to source_fixes.py")
        got = self.build(changed)
        self.assertIn("param_1 + 0x1c", got)
        self.assertEqual(got, self.clean_build(changed))

    def test_removed_fix_restages(self):
        self.build(self.sf_text)
        removed = self.sf_text.replace("if path.name == 'func_003F9538.c':", "if False:")
        self.assertNotEqual(removed, self.sf_text, "the test's edit no longer applies to source_fixes.py")
        got = self.build(removed)
        self.assertEqual(got, "\n".join([self.CALL] * 8) + "\n")
        self.assertEqual(got, self.clean_build(removed))

    def test_same_fix_keeps_the_staged_copy(self):
        """the same rewrite: nothing is staged again, the timestamps stay (no rebuild)"""
        self.build(self.sf_text)
        before = {n: mtime(os.path.join(self.out, n)) for n in (self.name, "other.c")}
        fix, stamp = self.fixer(self.sf_text)
        self.assertEqual(bd.stage_snapshot_sources(self.snap, self.out, fixes_stamp=stamp), 0)
        for n in (self.name, "other.c"):
            fix(os.path.join(self.out, n))
        self.assertEqual(before, {n: mtime(os.path.join(self.out, n)) for n in (self.name, "other.c")})

    def test_force_restages(self):
        """ALBW_ARM64_FORCE_REBUILD=1 starts from the snapshot's texts too"""
        self.build(self.sf_text)
        _, stamp = self.fixer(self.sf_text)
        self.assertEqual(bd.stage_snapshot_sources(self.snap, self.out, fixes_stamp=stamp, force=True), 1)
        with open(os.path.join(self.out, self.name), encoding="utf-8") as fh:
            self.assertEqual(fh.read(), "\n".join([self.CALL] * 8) + "\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
