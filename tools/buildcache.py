#!/usr/bin/env python3
"""Content-keyed caches for incremental builds (tools/build_decomp.py, tools/link.sh).

Every cache here is keyed by the CONTENTS of its inputs (sha256), never by timestamps alone:
  FileDigests   sha256 of a file, remembered across runs by its stat signature (size, mtime,
                ctime, inode). A signature that could hide a same-tick rewrite ("racy": the file
                changed within RACY_NS of the save) is never trusted; anything else that differs
                is hashed again. Copies (cp -a, a fresh clone) change inode and ctime: rehashed.
  include_closure
                the local headers a C/C++ source can reach (#include lines, both quoted and
                angled, resolved in the compiler's search order; every #include line counts,
                inside #if or not: an over-approximation, never an omission). A line it cannot
                resolve statically (a macro include) makes the source depend on every header.
  steps (CLI)   tools/link.sh: a step's outputs (and its console output) stored under the key of
                all of its inputs (files, strings, tool versions), restored when the key repeats.
                Keys of several variants (Linux, the Windows link's build/nobj-win, ...) coexist.

  tree lock     one build at a time per tree (TreeLock): tools/build_decomp.py and tools/link.sh wait
                for another build of the same tree while the caches are on.

    buildcache.py key [--record R] [--file F | --files-from LIST | --tree DIR | --glob PAT | --map-loads MAP
                       | --str S | --env NAME | --tool T]...     print the key of those inputs
                                             (R: the inputs as they are now, for store --record)
    buildcache.py restore STEP KEY           exit 0: outputs restored, console output replayed
    buildcache.py store [--record R] STEP KEY LOG OUT...
                                             remember the outputs (and LOG, the console output);
                                             not when an input in R changed since R was taken
    buildcache.py need LIST                  tools/link.sh: the native objects to (re)compile
    buildcache.py ccenv                      the compiler environment (CC_ENV) for command records
    buildcache.py lock [--pid N] [--who W]   tools/link.sh: hold this tree's build lock until stdin ends
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RACY_NS = 2_000_000_000   # a file changed this close to the save is hashed again next time
CACHE_DIR = os.path.join(ROOT, "build", ".cache")
KEEP_ENTRIES = 4          # per step: Linux, Windows, sanitizer, ... variants


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_text(*parts):
    h = hashlib.sha256()
    for p in parts:
        b = p.encode("utf-8", "surrogateescape") if isinstance(p, str) else p
        h.update(b"%d:" % len(b))
        h.update(b)
    return h.hexdigest()


_REL = {}
_ROOT_PREFIX = ROOT.rstrip(os.sep) + os.sep


def rel(path):
    """path relative to the repository when inside it (stable across clones), else absolute.
    (Remembered per path: the tools using it never change directory.)"""
    r = _REL.get(path)
    if r is None:
        a = os.path.abspath(path)
        r = a[len(_ROOT_PREFIX):] if a.startswith(_ROOT_PREFIX) else a
        _REL[path] = r
    return r


def _atomic_write_json(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".tmp-")
    try:
        with os.fdopen(fd, "w") as fh:
            json.dump(data, fh, separators=(",", ":"))
        os.replace(tmp, path)
    except BaseException:
        if os.path.exists(tmp):
            os.remove(tmp)
        raise


class FileDigests:
    """sha256 of file contents; a file whose stat signature is unchanged since a trusted earlier
    hash is not read again. Thread-safe for concurrent digest() calls."""
    VERSION = 1

    def __init__(self, store=None):
        self.store = store
        self.files = {}
        self.dirty = False
        self.lock = threading.Lock()
        if store and os.path.exists(store):
            try:
                with open(store) as fh:
                    data = json.load(fh)
            except (OSError, ValueError):
                data = {}
            if data.get("v") == self.VERSION:
                saved = data.get("saved_ns", 0)
                for k, sig in data.get("files", {}).items():
                    # racy: changed (mtime or ctime) within RACY_NS before the save, so a later
                    # rewrite in the same clock tick would keep the signature: hash it again
                    if len(sig) == 5 and sig[1] < saved - RACY_NS and sig[2] < saved - RACY_NS:
                        self.files[k] = tuple(sig)

    def digest(self, path):
        """sha256 hex of the file, or None when it does not exist."""
        k = rel(path)
        try:
            st = os.stat(path)
        except FileNotFoundError:
            return None
        sig = (st.st_size, st.st_mtime_ns, st.st_ctime_ns, st.st_ino)
        old = self.files.get(k)
        if old is not None and old[:4] == sig:
            return old[4]
        now = time.time_ns()
        h = sha256_file(path)
        # remembered only when the file is unchanged while it was read and was last changed more than
        # RACY_NS before: a rewrite in the same clock tick as this read would keep the signature
        st2 = os.stat(path)
        if (st2.st_size, st2.st_mtime_ns, st2.st_ctime_ns, st2.st_ino) == sig and \
                st.st_mtime_ns < now - RACY_NS and st.st_ctime_ns < now - RACY_NS:
            with self.lock:
                self.files[k] = sig + (h,)
                self.dirty = True
        return h

    def forget(self, path):
        with self.lock:
            if self.files.pop(rel(path), None) is not None:
                self.dirty = True

    def save(self):
        if not self.store or not self.dirty:
            return
        with self.lock:
            files = {k: list(v) for k, v in self.files.items()}
        _atomic_write_json(self.store, {"v": self.VERSION, "saved_ns": time.time_ns(), "files": files})


# ------------------------------------------------------------------ include closure
RE_HASH_LINE = re.compile(r"^.*(?:#|%:).*$", re.M)       # the lines that can hold a directive
RE_LEAD = re.compile(r"(?:[ \t\f\v]+|/\*.*?\*/)*")         # blanks and comments closed before a directive
RE_INCLUDE = re.compile(r"^[ \t\f\v]*(include|include_next|import|embed)\b(.*)$")
RE_INCLUDE_ARG = re.compile(r'^[ \t\f\v]*(["<])([^">]+)[">]')
RE_BLOCK_COMMENT = re.compile(r"/\*.*?\*/")
# __has_include / __has_embed: code selected by a file's presence (the file is never included)
RE_PROBE = re.compile(r'__has_(include_next|include|embed)\b[ \t\f\v]*\([ \t\f\v]*(?:(["<])([^">\n]+)[">])?')


def _directive(line):
    """the text after the # (or %:) of a directive line, else None. Comments are spaces by the time
    directives are read (translation phase 3): blanks and comments closed on the line may come before
    the #, and so may the end of a comment opened on an earlier line (over-approximation)."""
    for cand in (line, line.split("*/", 1)[1] if "*/" in line else None):
        if cand is not None:
            rest = cand[RE_LEAD.match(cand).end():]
            if rest.startswith("#"):
                return rest[1:]
            if rest.startswith("%:"):
                return rest[2:]
    return None


def scan_includes(text):
    """[(delim, name)] of every #include and #embed line and every __has_include / __has_embed probe;
    None when one is not a plain literal (#include MACRO, #include_next, #import, a probe of a macro):
    the caller then assumes every header. The lines are read as the preprocessor reads them: a
    byte-order mark ignored, backslash-newline splices joined (translation phase 2), `%:` for `#`, a
    comment before the # or inside the directive one space."""
    out = []
    text = text.lstrip("\ufeff\u00ef\u00bb\u00bf")
    text = re.sub(r"\\\r?\n", "", text)
    for line in RE_HASH_LINE.finditer(text):
        d = _directive(line.group(0))
        if d is None:
            continue
        m = RE_INCLUDE.match(RE_BLOCK_COMMENT.sub(" ", d))
        if not m:
            continue
        a = RE_INCLUDE_ARG.match(m.group(2))
        if m.group(1) not in ("include", "embed") or not a:
            return None
        out.append((a.group(1), a.group(2).strip()))
    for p in RE_PROBE.finditer(text):
        if p.group(1) == "include_next" or not p.group(2):
            return None
        out.append((p.group(2), p.group(3).strip()))
    return out


class IncludeScanner:
    """Local headers a source reaches, in clang's search order: a quoted include looks in the
    including file's directory, then the -I directories; an angled one only in the -I
    directories. Unresolved names are system headers (the compiler's own: its identity is part
    of every compile key) and are left out, as -MMD does. Direct includes are cached per file
    content (digests)."""

    def __init__(self, digests, includes_cache=None):
        self.digests = digests
        self.cache = includes_cache if includes_cache is not None else {}   # rel -> [digest, list|None]
        self.isfile = {}
        self.headers = {}
        self.dirty = False
        self.lock = threading.Lock()

    def _is_file(self, p):
        r = self.isfile.get(p)
        if r is None:
            r = os.path.isfile(p)
            self.isfile[p] = r
        return r

    def direct(self, path):
        d = self.digests.digest(path)
        k = rel(path)
        hit = self.cache.get(k)
        if hit is not None and hit[0] == d:
            return hit[1]
        with open(path, encoding="latin-1", newline="") as fh:
            inc = scan_includes(fh.read())
        with self.lock:
            self.cache[k] = [d, inc]
            self.dirty = True
        return inc

    def _resolve(self, cur, inc, inc_dirs):
        """the files cur's includes name (search order as the compiler's)"""
        out, cur_dir = [], os.path.dirname(cur)
        for delim, name in inc:
            for d in ([cur_dir] + inc_dirs) if delim == '"' else inc_dirs:
                h = os.path.normpath(os.path.join(d, name))
                if self._is_file(h):
                    out.append(h)
                    break
        return out

    def _header_closure(self, h, inc_dirs):
        """(headers reachable from header h, h itself included; complete), remembered per run: the
        build never rewrites a header while it runs (sources, which it can rewrite, are not cached here)"""
        k = (h, tuple(inc_dirs))
        r = self.headers.get(k)
        if r is None:
            seen, todo, complete = {h}, [h], True
            while todo:
                cur = todo.pop()
                inc = self.direct(cur)
                if inc is None:
                    complete = False
                    continue
                for n in self._resolve(cur, inc, inc_dirs):
                    if n not in seen:
                        seen.add(n)
                        todo.append(n)
            r = (frozenset(seen), complete)
            self.headers[k] = r
        return r

    def closure(self, sources, inc_dirs):
        """(sorted header paths reached from sources, complete): complete is False when a source
        or header has an include the scanner cannot resolve statically."""
        srcs = [os.path.normpath(s) for s in sources]
        out, complete = set(), True
        for s in srcs:
            inc = self.direct(s)
            if inc is None:
                complete = False
                continue
            for h in self._resolve(s, inc, inc_dirs):
                hs, ok = self._header_closure(h, inc_dirs)
                out |= hs
                complete = complete and ok
        return sorted(out - set(srcs)), complete


# ------------------------------------------------------------------ tool identities
# the environment variables clang reads besides its arguments that change what it compiles: include
# directories (searched after -I: a header found there is invisible to IncludeScanner and -MMD alike)
# and options injected into every command
CC_ENV = ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "OBJCPLUS_INCLUDE_PATH",
          "CCC_OVERRIDE_OPTIONS")


def compiler_env():
    """The CC_ENV variables that are set, as text (an empty one counts: an empty CPATH entry is the
    current directory); '' when none is, so builds that set none keep their keys and records."""
    return "".join(" %s=%s" % (v, os.environ[v]) for v in CC_ENV if v in os.environ)


_TOOL_IDS = {}


def tool_id(tool):
    """`tool --version` (the full text: release and build), resolved on PATH; '' if absent."""
    if tool not in _TOOL_IDS:
        exe = shutil.which(tool)
        if not exe:
            _TOOL_IDS[tool] = "%s: absent" % tool
        else:
            try:
                r = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=60)
                _TOOL_IDS[tool] = "%s: %s\n%s%s" % (tool, os.path.realpath(exe), r.stdout, r.stderr)
            except (OSError, subprocess.SubprocessError) as e:
                _TOOL_IDS[tool] = "%s: error %s" % (tool, e)
    return _TOOL_IDS[tool]


# ------------------------------------------------------------------ step cache (tools/link.sh)
def _digests():
    return FileDigests(os.path.join(CACHE_DIR, "digests.json"))


def _abs(path):
    """A path as written in a step's command (relative to the repository root, where tools/link.sh
    runs) or as stored (rel())."""
    return path if os.path.isabs(path) else os.path.join(ROOT, path)


TREE_SKIP = ("obj", ".cache")   # at the top of a --tree: the objects (keyed by --files-from) and caches


def tree_files(top):
    """Every file under top (sorted, symbolic links followed as files), but TREE_SKIP directories
    directly under it; None when top is not a directory."""
    if not os.path.isdir(top):
        return None
    out, seen = [], set()
    for dp, dns, fns in os.walk(top, followlinks=True):
        real = os.path.realpath(dp)
        if real in seen:   # a symbolic link loop or a second link to one directory
            dns[:] = []
            continue
        seen.add(real)
        if os.path.normpath(dp) == os.path.normpath(top):
            dns[:] = [d for d in dns if d not in TREE_SKIP]
        dns.sort()
        out += [os.path.join(dp, f) for f in sorted(fns)]
    return out


RE_MAP_LOAD = re.compile(r"^LOAD (\S+)$", re.M)


def map_loads(mapfile):
    """Every file a GNU ld map says the link loaded (LOAD lines: objects, crt files, archives such as
    libgcc.a, shared libraries such as build/deps' libSDL3 or libc); None without a map, UNCACHEABLE
    for a map without LOAD lines (another linker's format: what it loaded is unknown)."""
    try:
        with open(mapfile, errors="surrogateescape") as fh:
            text = fh.read()
    except OSError:
        return None
    out = []
    for p in RE_MAP_LOAD.findall(text):
        a = os.path.normpath(_abs(p))
        if a not in out:
            out.append(a)
    return out or UNCACHEABLE


UNCACHEABLE = "uncacheable"   # the key of inputs that cannot be keyed: restore never matches, store skips


KEY_OPTS = ("--file", "--files-from", "--tree", "--glob", "--map-loads", "--str", "--env", "--tool")


def _group_names(opt, val):
    """the files a --files-from / --tree / --glob / --map-loads argument names (None: the list, directory
    or map is missing; UNCACHEABLE: a map without LOAD lines)"""
    import glob as _glob
    if opt == "--files-from":
        try:
            with open(val) as fh:
                return [l.rstrip("\n") for l in fh if l.strip()]
        except FileNotFoundError:
            return None
    if opt == "--tree":
        return tree_files(val)
    if opt == "--glob":
        return sorted(_glob.glob(val))
    return map_loads(val)


def key_inputs(argv, dg):
    """The inputs the key arguments name, in order: a list of entries
      ["file", rel, digest]                 a file ("<missing>" when it is not there)
      ["group", opt, val, [[rel, digest]...]]   the files of a list, a directory, a pattern, a map
      ["group", opt, val, None]             the list / directory / map is missing
      ["str", s]  ["env", name, value]  ["tool", name, identity]
    or UNCACHEABLE (a map without LOAD lines)."""
    out, i = [], 0
    while i < len(argv):
        opt = argv[i]
        if opt in KEY_OPTS and i + 1 < len(argv):
            val = argv[i + 1]
            i += 2
        else:
            sys.exit("buildcache key: bad argument %r" % opt)
        if opt == "--file":
            out.append(["file", rel(val), dg.digest(val) or "<missing>"])
        elif opt in ("--files-from", "--tree", "--glob", "--map-loads"):
            names = _group_names(opt, val)
            if names == UNCACHEABLE:
                return UNCACHEABLE
            out.append(["group", opt, val, None if names is None else
                        [[rel(n), dg.digest(n) or "<missing>"] for n in names]])
        elif opt == "--str":
            out.append(["str", val])
        elif opt == "--env":
            out.append(["env", val, os.environ[val] if val in os.environ else "<unset>"])
        else:
            out.append(["tool", val, tool_id(val)])
    return out


def inputs_key(entries):
    """the KEY of key_inputs()' entries"""
    parts = []
    for e in entries:
        if e[0] == "file":
            parts += e
        elif e[0] == "group":
            _, opt, val, files = e
            if files is None:
                parts += [opt, val, "<missing>"]
                continue
            parts += [opt, val if opt != "--files-from" else "", str(len(files))]
            for n, d in files:
                parts += [n, d]
        elif e[0] == "tool":
            parts += ["tool", e[2]]
        else:
            parts += e
    return sha256_text(*parts)


def cmd_key(argv):
    """KEY of the inputs named on the command line (printed). Each file counts by path and content
    (a missing one as missing):
      --file F          one file
      --files-from L    the files listed in L, one per line (the list itself: its order)
      --tree D          every file under directory D (TREE_SKIP excepted), names and contents
      --glob P          the files matching the pattern P (sorted)
      --map-loads M     the files the GNU ld map M loaded (LOAD lines; none at all: UNCACHEABLE)
      --str S           a literal (flags, a command line, a compiler's link plan)
      --env V           an environment variable's value (unset is distinct from empty)
      --tool T          T's `--version` text and location on PATH
    --record R (not part of the key) writes the inputs as they are now to R, for `store --record R`:
    a step that ran on other inputs than its key says is not stored."""
    record = None
    if "--record" in argv:
        i = argv.index("--record")
        if i + 1 >= len(argv):
            sys.exit("buildcache key: --record needs a file")
        record = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    dg = _digests()
    t0 = time.time_ns()   # (before any input is read: a file changed since may be in the key or not)
    entries = key_inputs(argv, dg)
    if record:
        try:
            os.remove(record)   # an earlier run's record never passes for this one's
        except FileNotFoundError:
            pass
    if entries == UNCACHEABLE:
        print(UNCACHEABLE)
        return 0
    dg.save()
    key = inputs_key(entries)
    if record:
        _atomic_write_json(record, {"args": argv, "inputs": entries, "key": key, "t0": t0})
    print(key)
    return 0


CHANGED = "%s changed while it ran"


def inputs_changed(record, outs):
    """None when every input a key's record (`key --record`) holds is still as it was then, else why
    not (what changed). The step's own outputs are not inputs someone else changed: an output the key also reads
    (the game step appends to build/native_syms.txt) is skipped, and so is the file list of a map the
    step rewrites (the link: its files then are checked one by one, the new map may list others)."""
    try:
        with open(record) as fh:
            rec = json.load(fh)
        entries = rec["inputs"]
        t0 = int(rec["t0"])
    except (OSError, ValueError, KeyError, TypeError):
        return "no input record %s" % record
    outset = {rel(o) for o in outs}
    known = set(outset)   # the files the record holds a digest of (and the step's outputs)
    for e in entries:
        if e[0] == "file":
            known.add(e[1])
        elif e[0] == "group":
            known.update(n for n, _ in e[3] or ())
    dg = _digests()
    for e in entries:
        kind = e[0]
        if kind == "file":
            if e[1] not in outset and (dg.digest(_abs(e[1])) or "<missing>") != e[2]:
                return CHANGED % e[1]
        elif kind == "group":
            _, opt, val, files = e
            if opt == "--map-loads" and rel(val) in outset:
                for n, d in files or ():
                    if n not in outset and (dg.digest(_abs(n)) or "<missing>") != d:
                        return CHANGED % n
                # the files the map the step wrote lists and the record has no digest of (a clean link: no
                # map before it; a library this link loaded for the first time): the key taken after the
                # step holds their text then, so they must not have changed since the key before the step
                # (by their times; RACY_NS: a clock tick)
                now = map_loads(_abs(val))
                for n in () if now in (None, UNCACHEABLE) else now:
                    r = rel(n)
                    if r in known:
                        continue
                    try:
                        st = os.stat(n)
                    except FileNotFoundError:
                        return CHANGED % r
                    if max(st.st_mtime_ns, st.st_ctime_ns) >= t0 - RACY_NS:
                        return CHANGED % r
                continue
            names = _group_names(opt, val)
            now = None if names is None or names == UNCACHEABLE else [rel(n) for n in names]
            if now != (None if files is None else [n for n, _ in files]):
                return CHANGED % ("the files of %s %s" % (opt, val))
            for n, d in files or ():
                if n not in outset and (dg.digest(_abs(n)) or "<missing>") != d:
                    return CHANGED % n
        elif kind == "env":
            if (os.environ[e[1]] if e[1] in os.environ else "<unset>") != e[2]:
                return CHANGED % ("$" + e[1])
        elif kind == "tool":
            if tool_id(e[1]) != e[2]:
                return CHANGED % e[1]
    return None


def _step_dir(step):
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", step):
        sys.exit("buildcache: bad step name %r" % step)
    return os.path.join(CACHE_DIR, "steps", step)


def cmd_restore(step, key):
    """Exit 0 when STEP has an entry for KEY: every output it recorded is put back (copied only where
    the file differs, file mode included) and the run's console output is written again (stdout).
    Exit 1 otherwise, with no output changed: the stored copies are all checked and copied (to
    temporary files of this process) before any output is replaced, then renamed over the outputs in
    one go (only a failed rename, which a full disk or a damaged entry cannot cause, leaves some
    replaced). Once the outputs are in place, the bookkeeping (digests, the replay, the entry's use)
    cannot fail the restore: it warns."""
    if not re.fullmatch(r"[0-9a-f]{64}", key):
        return 1
    d = os.path.join(_step_dir(step), key)
    meta_p = os.path.join(d, "meta.json")
    try:
        with open(meta_p) as fh:
            meta = json.load(fh)
        outs, shas, modes = meta["outs"], meta["sha"], meta["mode"]
    except (OSError, ValueError, KeyError):
        return 1
    dg = _digests()
    todo = []
    try:
        for i, (o, sha, mode) in enumerate(zip(outs, shas, modes)):
            dst = _abs(o)
            if dg.digest(dst) == sha:
                if (os.stat(dst).st_mode & 0o7777) != mode:
                    todo.append((None, dst, mode))
                continue
            src = os.path.join(d, "out%d" % i)
            if not os.path.exists(src) or sha256_file(src) != sha:
                return 1   # a damaged entry: nothing restored, the step runs
            todo.append((src, dst, mode))
    except OSError:
        return 1   # (an entry another run pruned meanwhile): nothing restored
    tmps = []
    try:
        for src, dst, mode in todo:
            if src is None:
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            tmp = "%s.bc-tmp%d" % (dst, os.getpid())   # per process: two restores of one tree at once
            tmps.append((tmp, dst))
            shutil.copyfile(src, tmp)
            os.chmod(tmp, mode)
        for tmp, dst in tmps:
            os.replace(tmp, dst)
            dg.forget(dst)
        for src, dst, mode in todo:
            if src is None:
                os.chmod(dst, mode)
    except OSError as e:
        for tmp, _ in tmps:
            if os.path.exists(tmp):
                os.remove(tmp)
        sys.stderr.write("buildcache: %s not restored (%s)\n" % (step, e))
        return 1
    # the outputs are in place: what follows is bookkeeping, and its failure (a full disk, an entry
    # another run just pruned) is a warning, not a miss that would run the step on top of them
    try:
        dg.save()
    except OSError as e:
        sys.stderr.write("buildcache: digests not saved (%s)\n" % e)
    try:
        with open(os.path.join(d, "log"), "rb") as fh:
            data = fh.read()
    except FileNotFoundError:
        data = b""
    except OSError as e:
        data = b""
        sys.stderr.write("buildcache: %s console output not replayed (%s)\n" % (step, e))
    if data:
        out = getattr(sys.stdout, "buffer", None)
        sys.stdout.flush()
        if out is not None:
            out.write(data)
            out.flush()
        else:
            sys.stdout.write(data.decode("utf-8", "replace"))
    try:
        os.utime(meta_p)   # recently used
    except OSError as e:
        sys.stderr.write("buildcache: %s entry not marked used (%s)\n" % (step, e))
    return 0


def cmd_store(step, key, log, outs, record=None):
    """Record outs (contents and file modes, and the console output in log) as STEP's outputs for KEY;
    the least recently used entries beyond KEEP_ENTRIES are dropped. With record (`key --record`, taken
    before the step ran): nothing is stored when an input changed since (inputs_changed), as the outputs
    may have been made from either text. A failure to store (a full disk, a concurrent run storing the
    same key, a changed input) is a warning: the build itself has succeeded."""
    if key == UNCACHEABLE:
        return 0
    if not re.fullmatch(r"[0-9a-f]{64}", key):
        sys.exit("buildcache store: bad key %r" % key)
    if record is not None:
        try:
            why = inputs_changed(record, outs)
        except OSError as e:   # an input that cannot be read again (replaced by a directory, ...)
            why = "an input could not be read again: %s" % e
        if why:
            sys.stderr.write("buildcache: %s not cached (%s)\n" % (step, why))
            return 0
    sd = _step_dir(step)
    d = os.path.join(sd, key)
    tmp = d + ".tmp%d" % os.getpid()
    try:
        _store(sd, d, tmp, log, outs)
    except (OSError, ValueError) as e:
        shutil.rmtree(tmp, ignore_errors=True)
        sys.stderr.write("buildcache: %s not cached (%s)\n" % (step, e))
    return 0


def _store(sd, d, tmp, log, outs):
    if os.path.exists(tmp):
        shutil.rmtree(tmp)
    os.makedirs(tmp)
    dg = _digests()
    shas, modes = [], []
    for i, o in enumerate(outs):
        shutil.copyfile(o, os.path.join(tmp, "out%d" % i))
        shas.append(sha256_file(os.path.join(tmp, "out%d" % i)))
        modes.append(os.stat(o).st_mode & 0o7777)
    if log and os.path.exists(log):
        shutil.copyfile(log, os.path.join(tmp, "log"))
    with open(os.path.join(tmp, "meta.json"), "w") as fh:
        json.dump({"outs": [rel(o) for o in outs], "sha": shas, "mode": modes}, fh)
    # an output changed while it was copied is not what the entry holds: no entry
    for o, sha in zip(outs, shas):
        dg.forget(o)
        if dg.digest(o) != sha:
            raise ValueError("%s changed while it was stored" % o)
    if os.path.exists(d):
        shutil.rmtree(d)
    os.replace(tmp, d)
    dg.save()

    def used(e):
        try:
            return os.path.getmtime(os.path.join(e, "meta.json"))
        except OSError:
            return 0
    ents = [os.path.join(sd, e) for e in os.listdir(sd) if re.fullmatch(r"[0-9a-f]{64}", e)]
    for e in sorted(ents, key=used, reverse=True)[KEEP_ENTRIES:]:
        shutil.rmtree(e, ignore_errors=True)
    # temporary directories other runs left behind (killed while storing), after an hour
    for e in os.listdir(sd):
        p = os.path.join(sd, e)
        if ".tmp" in e and os.path.isdir(p) and p != tmp and time.time() - os.path.getmtime(p) > 3600:
            shutil.rmtree(p, ignore_errors=True)


def _depfile_deps(d):
    """The prerequisites of a -MMD depfile (the target before the first ':' left out)."""
    with open(d, errors="surrogateescape") as fh:
        text = fh.read()
    deps, first = [], True
    for line in text.splitlines():
        if first:
            line = line.split(":", 1)[1] if ":" in line else ""
            first = False
        if line.endswith("\\"):
            line = line[:-1]
        deps += [w for w in line.split() if w != "\\"]
    return deps


def needs_compile(src, obj, cmd):
    """True when obj must be (re)compiled from src with the command text cmd: the object, its
    -MMD depfile or its command record (<obj>.cmd) is missing, the source or a depfile entry is
    newer than the object (or gone), or the object was compiled with another command."""
    base = obj[:-2] if obj.endswith(".o") else obj
    d, c = base + ".d", base + ".cmd"
    try:
        o_m = os.stat(obj).st_mtime_ns
        os.stat(d)
        with open(c, errors="surrogateescape") as fh:
            if fh.read() != cmd:
                return True
        if not o_m > os.stat(src).st_mtime_ns:
            return True
        for dep in _depfile_deps(d):
            if os.stat(dep).st_mtime_ns > o_m:
                return True
    except OSError:
        return True
    return False


def cmd_need(listfile):
    """tools/link.sh's native objects: listfile holds `<src>\\t<obj>\\t<command>` lines; prints the
    line numbers (0-based) of the objects to compile."""
    with open(listfile, errors="surrogateescape") as fh:
        rows = [l.rstrip("\n").split("\t", 2) for l in fh if l.strip()]
    out = [str(i) for i, (src, obj, cmd) in enumerate(rows) if needs_compile(src, obj, cmd)]
    print(" ".join(out))
    return 0


# ------------------------------------------------------------------ one build at a time per tree
# Two builds of one tree at once (two terminals, an editor's build task and a script) could store one
# build's outputs under the other's key. With the caches on, tools/build_decomp.py and tools/link.sh take
# this tree's lock (build/.cache/lock) and hold it until they end; a second build waits and says so. Other
# trees (clones, worktrees) have their own lock. The lock is a lock on an open file (flock; Windows: a
# byte-range lock), held by a process: it ends with that process, however it ends (exit, crash, kill),
# so a lock file left behind never blocks a build. A filesystem without locks: a warning, no lock.
LOCK_ENV = "ALBW_TREE_LOCK"   # set by the build that holds the lock: builds it starts do not wait for it
LOCK_POLL = 0.2               # seconds between tries while waiting
LOCK_REMIND = 60              # seconds between "still waiting" messages

try:
    import fcntl
except ImportError:   # Windows
    fcntl = None
try:
    import msvcrt
except ImportError:
    msvcrt = None


def _try_lock(fh):
    """True: locked; False: another process holds it; None: no file locks here"""
    import errno
    try:
        if fcntl is not None:
            fcntl.flock(fh.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        elif msvcrt is not None:
            fh.seek(0)
            msvcrt.locking(fh.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            return None
        return True
    except BlockingIOError:
        return False
    except OSError as e:
        if msvcrt is not None and fcntl is None and e.errno in (errno.EACCES, errno.EDEADLK):
            return False
        return None


class TreeLock:
    """This tree's build lock, for one build (who: what it is, pid: whose process the message names).
    acquire() returns at once when no other build holds it (printing nothing); otherwise it says it waits
    for another build (that build's pid) and returns once that one ends. state: "locked", "held" (a build
    that started this one holds it: LOCK_ENV), "unlocked" (no file locks here: a warning) or "gave up"
    (stop() said the build waiting for it is gone)."""

    def __init__(self, who, pid=None, path=None):
        self.path = path or os.path.join(CACHE_DIR, "lock")
        self.who, self.pid = who, pid or os.getpid()
        self.fh = None
        self.state = None

    def _owner(self):
        try:
            with open(self.path + ".owner") as fh:
                return fh.read().strip()
        except OSError:
            return ""

    def acquire(self, err=None, stop=None):
        err = err or sys.stderr
        real = os.path.realpath(self.path)
        if os.environ.get(LOCK_ENV) == real:
            self.state = "held"
            return self
        try:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            fh = open(self.path, "a+b")
        except OSError as e:
            err.write("build: no build lock (%s): another build of this tree at the same time is not waited for\n" % e)
            self.state = "unlocked"
            return self
        got = _try_lock(fh)
        if got is False:
            owner = self._owner().split(None, 1)
            desc = "pid %s%s" % (owner[0], ", " + owner[1] if len(owner) > 1 else "") if owner else "pid unknown"
            err.write("build: waiting for another build in this tree (%s) to finish ...\n" % desc)
            err.flush()
            t0 = last = time.monotonic()
            while got is False:
                time.sleep(LOCK_POLL)
                if stop is not None and stop():
                    fh.close()
                    self.state = "gave up"
                    return self
                got = _try_lock(fh)
                if got is False and time.monotonic() - last >= LOCK_REMIND:
                    last = time.monotonic()
                    err.write("build: still waiting for another build in this tree (%s, %d s)\n"
                              % (desc, last - t0))
                    err.flush()
            if got:
                err.write("build: the other build ended; going on\n")
                err.flush()
        if got is None:
            fh.close()
            err.write("build: no file locks on this filesystem: another build of this tree at the same time "
                      "is not waited for\n")
            self.state = "unlocked"
            return self
        self.fh = fh
        try:
            with open(self.path + ".owner", "w") as oh:
                oh.write("%s %s\n" % (self.pid, self.who))
        except OSError:
            pass
        os.environ[LOCK_ENV] = real
        self.state = "locked"
        return self

    def release(self):
        if self.fh is not None:
            self.fh.close()   # (closing the file ends the lock)
            self.fh = None
            if os.environ.get(LOCK_ENV) == os.path.realpath(self.path):
                del os.environ[LOCK_ENV]


def cmd_lock(argv):
    """tools/link.sh's lock holder (bash cannot hold one): `lock [--pid N] [--who TEXT]`, started as a
    coprocess, takes the tree's lock (waiting for another build: the message names it), prints
    `<state> <lock path>` (TreeLock.state) and holds the lock until its input ends: link.sh holds the
    other end of that pipe (closed on exec: no program link.sh starts gets it), so the lock ends when
    link.sh does, however it ends."""
    import signal
    opts = dict(zip(argv[::2], argv[1::2]))
    pid = opts.get("--pid") or os.getppid()
    who = opts.get("--who", "a build")
    ppid = os.getppid()
    try:
        signal.signal(signal.SIGINT, signal.SIG_DFL)   # Ctrl-C ends the build: no traceback
        # (gone: the shell that waits for the lock was killed, the holder is not reparented on Windows)
        lk = TreeLock(who, pid).acquire(stop=lambda: os.name != "nt" and os.getppid() != ppid)
        if lk.state == "gave up":
            return 1
        # (bytes: Windows Python's text output ends lines with CR LF, and the CR would end up in the path
        # link.sh exports)
        sys.stdout.buffer.write(("%s %s\n" % (lk.state, os.path.realpath(lk.path))).encode("utf-8", "surrogateescape"))
        sys.stdout.flush()
        while sys.stdin.buffer.read(65536):
            pass
    except (BrokenPipeError, KeyboardInterrupt):
        pass
    return 0


def main(argv):
    if not argv:
        sys.exit(__doc__)
    if argv[0] == "key":
        return cmd_key(argv[1:])
    if argv[0] == "need" and len(argv) == 2:
        return cmd_need(argv[1])
    if argv[0] == "ccenv" and len(argv) == 1:
        sys.stdout.write(compiler_env())
        return 0
    if argv[0] == "restore" and len(argv) == 3:
        return cmd_restore(argv[1], argv[2])
    if argv[0] == "store" and len(argv) >= 6 and argv[1] == "--record":
        return cmd_store(argv[3], argv[4], argv[5], argv[6:], record=argv[2])
    if argv[0] == "store" and len(argv) >= 4:
        return cmd_store(argv[1], argv[2], argv[3], argv[4:])
    if argv[0] == "lock":
        return cmd_lock(argv[1:])
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
