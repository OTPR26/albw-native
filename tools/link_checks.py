#!/usr/bin/env python3
"""Checks both link paths run on what they generate, kept here once (tools/link.sh and
tools/arm64/link.py; tools/tests/link_checks_test.py fails when either grows its own copy).

    tools/link_checks.py stubs <stubs.c>    exit 1 (and the names) when a port helper became a stub

stubs: tools/gen_stubs.py turns every undefined game function into a fatal tripwire stub. A port helper
macro (ALBW_*), a native port hook (albw_*), a frame-interpolation entry (interp_*), the rumble, Arabic
text and right-to-left layers (rumble_*, arabic_*, rtl_*) and the bounds of the albw_* hook sections
(__start_albw_*, __stop_albw_*) are always defined by the port: one that is undefined is a link error
(a missing source, a misspelt name), never a stub that kills the game when reached.
"""
import re
import sys

# a prefix match: whatever follows the prefix (a ThinLTO ".llvm.N", a "$") is still a port name
FORBIDDEN_STUB = re.compile(r'__asm__\("((?:ALBW|albw|interp|rumble|arabic|rtl)_[^"]*'
                            r'|__(?:start|stop)_albw_[^"]*)"')


def forbidden_stubs(text):
    """the port helper names stubbed in a generated stubs.c (sorted, once each)"""
    return sorted(set(FORBIDDEN_STUB.findall(text)))


def main(argv):
    if len(argv) == 3 and argv[1] == "stubs":
        with open(argv[2], encoding="utf-8", errors="replace") as fh:
            bad = forbidden_stubs(fh.read())
        if bad:
            print("link: undefined port helper(s) stubbed:")
            for n in bad:
                print(n)
            return 1
        return 0
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
