#!/usr/bin/env python3
"""Functions of the linked binary whose machine code ends in a `call` to a function that returns:
they run on into whatever follows them (BOOT_LOG 136/137: clang drops the rest of a path that reads
an uninitialised Ghidra register stand-in - extraout_r1, in_r3 - so the function has no return).

  tools/fallthrough_bin.py build/albw        (tools/link.sh runs it and prints the hits)

Known no-return callees and dead code (overridden weak copies keep their bytes after the label of
the function before them; uncalled Ghidra fragments) are listed below so only new cases show.
"""
import os
import re
import shutil
import subprocess
import sys

NORETURN = re.compile(r'__stack_chk_fail|abort|exit|runtime_fatal|longjmp|__assert|_Unwind|albw_ctx_jump|'
                      r'pthread_exit|__cxa_|fatal|tripwire|panic|terminate|stub_|unreachable|quit_now|'
                      r'albw_ctx_run_on|func_0010A98C|'
                      # port functions that never return; clang infers it (no epilogue after the call)
                      # but they are not declared so. Matched as the whole <operand> name: a bare
                      # thread_main would also take sound_thread_main.
                      #   plat_restart (native/platform/platform.c): every path ends in execv or _exit
                      #   rom_reject (native/sdk/fs.c): declared __attribute__((noreturn))
                      #   thread_main (native/sdk/os.c): ends in pthread_exit; thread_main_pinned calls it
                      #   vessel_main (native/sdk/os.c): ends in albw_ctx_run_on; vessel_main_pinned calls it
                      r'<(?:plat_restart|rom_reject|thread_main|vessel_main)>')
# functions that end in a call by design
KNOWN_NORETURN_FN = {
    'albw_ctx_run_on',   # asm trampoline (native/runtime): calls the entry on a new stack, then ud2 / brk
}
CALLS = ('call', 'calll', 'callq', 'bl', 'blx', 'blr')
# one disassembled line: the address (right-aligned to 8 columns, so an address of 0x10000000 or more,
# every ARM64 one, starts in column 0), the raw bytes llvm-objdump keeps for ARM literal pools even
# under --no-show-raw-insn ("606be368: 6a b5 8d 00  .word 0x008db56a"), the mnemonic, the operands
INSN = re.compile(r'^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2} )*\s*(\S+)\s*(.*)$')
# functions with no instructions at all (clang dropped the whole body: uninitialised reads in a
# permuter source, BOOT_LOG 144/145) run straight into the next function when called
KNOWN_EMPTY = {
    'func_0022F32C',   # Ghidra fragment: loop head inside 0022F198 (EU 22F370 bne), no callers
    'func_003F0010',   # Ghidra fragment: branch target inside 003EF924 (EU 3EFF3C beq), no callers
    'func_004100E4',   # Ghidra fragment: switch case 0x2D of 0040FAC4 (jump table EU 40FB78), no callers
    'FUN_0013066c',    # replaced by native/game/func_0013066C.c
    'FUN_003d2c58',    # replaced by native/compilefix/func_003D2C58.c
    'func_0048C028__impl',  # replaced by native/compilefix/func_0048C028.c
    'f_003248BC',      # replaced by native/compilefix/func_003248BC.c
}
KNOWN_DEAD = {
    'func_0016C058',   # followed by the overridden Ghidra copy of 0016C0FC (native/compilefix wins)
    'func_0023E464',   # Ghidra fragment ("missing from the decomp table"), no callers
}


def find_objdump():
    env_od = os.environ.get('LLVM_OBJDUMP')
    if env_od:
        return env_od
    return shutil.which('llvm-objdump') or shutil.which('objdump') or 'objdump'


def main():
    binary = sys.argv[1] if len(sys.argv) > 1 else 'build/albw'
    objdump = find_objdump()
    res = subprocess.run([objdump, '-d', '--no-show-raw-insn', binary], capture_output=True, text=True)
    if res.returncode != 0:
        err = (res.stderr or '').strip()
        sys.stderr.write('fallthrough_bin: %s failed (exit %d) on %s%s\n' % (
            objdump, res.returncode, binary, ': ' + err if err else ''))
        return 2   # the check did not run (1: it found functions without a return)
    dis = res.stdout
    fn = last = None
    hits = []
    empty = []
    seen = False
    nfuncs = ninsns = 0

    def close():
        if fn and last and last[0] in CALLS and not NORETURN.search(last[1]) \
                and fn not in KNOWN_DEAD and fn not in KNOWN_NORETURN_FN:
            hits.append((fn, last[1]))
        if fn and seen and last is None and fn not in KNOWN_EMPTY and re.match(r'(func|FUN|f)_', fn):
            empty.append(fn)

    for line in dis.splitlines():
        m = re.match(r'^([0-9a-f]+) <(.+)>:$', line)
        if m:
            close()
            fn, last, seen = m.group(2), None, False
            nfuncs += 1
            continue
        m = INSN.match(line)
        if not m or m.group(1).startswith('.'):   # .word / .short / .byte: literal pool data
            continue
        seen = True
        ninsns += 1
        if not m.group(1).startswith('nop') and m.group(1) not in ('xchg', 'xchgl', 'xchgq', 'int3', 'ud2'):
            last = (m.group(1), m.group(2))
    close()
    if nfuncs == 0:
        sys.stderr.write('fallthrough_bin: no functions disassembled from %s (using %s)\n' % (binary, objdump))
        return 1
    if ninsns == 0:   # labels, but no line read as an instruction: a listing format this scan does not know
        sys.stderr.write('fallthrough_bin: %d functions but no instruction decoded from %s (using %s): '
                         'the check did not run\n' % (nfuncs, binary, objdump))
        return 2
    for f, c in hits:
        print('fall-through: %s ends in `call %s` (no return: check uninitialised extraout_* / in_r* reads)' % (f, c))
    for f in empty:
        print('empty: %s has no instructions (runs into the next function: uninitialised reads in its source?)' % f)
    return 1 if hits or empty else 0


if __name__ == '__main__':
    sys.exit(main())
