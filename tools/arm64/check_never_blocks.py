#!/usr/bin/env python3
"""The same save-state symbol invariant enforced by tools/link.sh."""
import collections, re, subprocess, sys

nm, out, src = sys.argv[1:4]
text = open(src, encoding="utf-8").read()
# comments out of the whole file first (string-aware: "//" or "/*" inside a literal stays), so a
# commented-out "};" or a commented-out second initializer cannot cut or duplicate the match
text = re.sub(r'"(?:[^"\\\n]|\\.)*"|/\*.*?\*/|//[^\n]*',
              lambda m: m.group(0) if m.group(0).startswith('"') else " ", text, flags=re.S)
blocks = re.findall(r"\bnever_blocks\s*\[\s*\]\s*=\s*\{(.*?)\};", text, re.S)
if len(blocks) != 1:
    sys.exit(f"link: ERROR: expected one never_blocks[] initializer in {src}, found {len(blocks)}")
items = [s.strip() for s in blocks[0].split(",")]
items = [s for s in items if s]
if not items or items[-1] != "NULL":
    sys.exit(f"link: ERROR: could not parse never_blocks[] in {src} (last entry is not NULL)")
# every entry one identifier literal: a missing comma makes C join two literals ("a" "b" -> "ab"),
# silently dropping both names from the list
names, malformed = [], []
for s in items[:-1]:
    m = re.fullmatch(r'"([A-Za-z_][A-Za-z0-9_]*)"', s)
    if m:
        names.append(m.group(1))
    else:
        malformed.append(s)
if malformed:
    for s in malformed:
        why = ("NULL before the end ends the list early" if s == "NULL"
               else "missing comma between two strings?")
        sys.stderr.write(f"link: ERROR: never_blocks[] entry {s!r} is not one \"identifier\" ({why})\n")
    sys.exit(1)
if not names:
    sys.exit(f"link: ERROR: never_blocks[] in {src} has no entries")

dups = sorted(n for n, c in collections.Counter(names).items() if c > 1)
r = subprocess.run([nm, "--defined-only", "--format=bsd", out], capture_output=True, text=True)
if r.returncode != 0:
    sys.exit(f"link: ERROR: {nm} failed on {out}: {r.stderr.strip()} "
             "(set ALBW_NO_NEVER_BLOCKS_CHECK=1 to bypass)")
# BSD lines "<addr> <type> <name>": only code symbols (T/t global/local, W/w weak) count, so a
# static variable that shares a function's name is no collision
defs = collections.Counter()
for line in r.stdout.splitlines():
    f = line.split()
    if len(f) == 3 and f[1] in ("T", "t", "W", "w"):
        defs[f[2]] += 1
if not defs:
    sys.exit(f"link: ERROR: {nm} listed no function symbols in {out} (stripped binary?) "
             "(set ALBW_NO_NEVER_BLOCKS_CHECK=1 to bypass)")
collisions = sorted(n for n in set(names) if defs[n] > 1)
if dups or collisions:
    for n in dups:
        sys.stderr.write(f"link: ERROR: never_blocks[] lists {n!r} more than once\n")
    for n in collisions:
        sys.stderr.write(f"link: ERROR: never_blocks[] entry {n!r} is defined {defs[n]} times in {out} "
                         "(ambiguous in save states: rename one of the definitions)\n")
    sys.exit(1)
defined = sum(1 for n in names if defs[n] == 1)
print(f"never_blocks: {len(names)} entries ({defined} defined, {len(names) - defined} inlined/platform, "
      "0 dups, 0 collisions)")
