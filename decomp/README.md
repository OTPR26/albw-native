# Decompiled game sources (snapshot)

These sources come from **[albw-decomp-ai](https://github.com/7akeem0/albw-decomp-ai)** by
[7akeem0](https://github.com/7akeem0) and contributors (matched C/C++ functions, the EU <-> USA
function address map, shared headers), plus Ghidra decompiler output for functions not matched
yet. They are stored here as this port converts and compiles them, so the repository builds on its
own (`tools/export_snapshot.py` writes this folder, `tools/build_decomp.py --snapshot decomp`
compiles it).

Upstream is MIT licensed (`Copyright (c) 2026 albw-decomp-ai contributors`, commit `74ea4a6a`), with
an Acknowledgements section (`cb02f2b5`) and credits for the matches contributed by the Zamanax and
mmaupas forks (`2fd61a92`). The port's own MIT license does not cover these files.

## What the snapshot holds

A gated mix of two upstream commits, not a plain copy of either: of the 26,219 objects in
`jobs.json`, 17,721 are Ghidra versions (`src/ghidra_fallback/`) and 8,498 are matched sources,
1,835 of them taken from upstream `10a229df` (2026-11-29) and 6,663 kept from the previous snapshot,
upstream `9b615ded`.

An upstream `10a229df` change was taken only when it passed the port's gates: a single-file
`honest` match (not an `asm_semantic` one) replaces the previous source of its function, or the
function's Ghidra version, when it compiles for 32-bit x86 with no unresolvable or unlinkable name,
binds its function, passes `tools/matched_abi.py` (argument and ABI checks against the Ghidra
callers), `tools/pmf_call_fix.py` and `tools/tests/stack_arg_hazard.py`, adds no tripwire stub,
keeps no game global in private native storage, defines no other global function that has an
object of its own, and is not shadowed by an earlier decomp object. `native/` strong definitions
continue to override weak matched symbols (`func_<ADDR>`) or `returns_this` (`func_<ADDR>__impl`)
thunks: of the 1,835 accepted `10a229df` matches, 1,750 are selected in the final 32-bit link and
85 (78 weak `func_<ADDR>` and 7 `returns_this` `__impl` definitions, including 28 in
`native/compilefix/` and 10 in `native/game/`) are overridden by `native/`, just as 166 of the
6,663 kept `9b615ded` matches are. 1,859 of 3,474 candidates passed (892 newer paths of a matched
function, 10 `hack` matches made `honest`, 957 functions that were Ghidra versions); every other
function keeps its previous source. 24 of the 957 were later returned to their Ghidra versions:
18 one-instruction forwarders and `00496FEC` whose definitions declared fewer register parameters
than their ARM code reads at entry (`void func_00521060() { func_00521064(); }` for a NOP that
falls through with r0 = `this`, the PR #90 crash), which the argument check missed because
`native/robust/tools/livein2.json` was stale against the audited address map. `matched_abi.py`
now also checks each definition against its own live-in registers and the Ghidra prototype's
register parameters (audited exceptions with ARM proof: `ALLOW_DEF_LIVEIN`), and
`native/compilefix/func_00383DF8.c` replaces the `10a229df` match that passed an uninitialised
`in_r1`. Binding each matched address to the symbol its built object actually defines (the
`func_<ADDR>` alias's location, `bound_symbols`) instead of skipping unbindable definitions
exposed five more, returned to their Ghidra versions: `00456284`, `0040EBA8` and `0040EE34`
(float parameters declared where the ARM s-registers sit, so i386 read them from the wrong stack
slots), `003167D4` (a one-word by-value struct, a different class on x86-64) and `0057EA74`
(two definitions carry the address; at -O1 the build's tie-break bound the one-store
`Node::set` instead of the recursive `Node::setAll` the ARM function is). Two kept `9b615ded`
matches whose calls put a float in the wrong slot are replaced from the EU ARM
(`native/compilefix/func_002A52D8.c`, `func_00109D78.c`), and three kept matches that were right
on i386 only are corrected in place for x86-64 as well: `0020CE20` and `00229FE0` pass the integer
their Ghidra callee types as `float param_3` as float bits (x86-64 passes an int and a float in
different registers), and `0036174C` reads its child as a 32-bit game-memory word. Restored Ghidra
versions keep the 64-bit pointer conversion their removed `ghidra_alt/` copies had (`ALBW_GP`, empty
on i386: `00100C90`, `00104940`, `003167D4`, `003E31E4`, `003E3F00`). `matched_abi.py --snapshot decomp
--fail` needs no ROM and no build: it compiles the snapshot's own texts (with `-DALBW_V4`, as the
snapshot build does), takes the native overrides
from the `native/` sources (the objects' set in `build/native_overrides.txt` agrees; the generated
bool-result and returns-this adapters wrap a matched body, they do not replace it), gives every
matched address one disposition (checked, native override, flagged, unbound, no IR) and fails on
the last three; an address several `jobs.json` rows list is checked in the row whose object the
link takes (the first that exports it), a call into a Ghidra-built callee is judged by the
prototype of the definition that row exports, and with a build present every IR binding and every
such owner row must agree with the objects'. Ghidra prototypes wrapped over two lines are read as one
(before, the call check skipped every callee whose definition Ghidra wrapped): that exposed two kept
`10a229df` matches declaring a float before integer parameters, corrected in place to the linked
Ghidra order (same ARM call): `00263D84` (Ice Hinox death reaction -> `004FBA18`; i386 read 0.4f as
the int duration, so a killed Ice Hinox froze ~3 s) and `002AE550` (-> `002AFEF0`, param_4 / param_5
swapped). These gates are compile-, link- and calling-convention checks:
they do not prove a match behaves like the game, and no snapshot function was run against the
original.

Also from `10a229df`:

- the 15 switch-case fragments upstream removed from its function table (`shared/not_starts.txt`)
  are never built and are never relocated as function pointers (`tools/not_functions.py`); 14 of
  them (plus the Ghidra versions of `0034F96C` and `004FA174`, overridden in `native/compilefix/`,
  which only referenced two of the fragments) are dropped from `jobs.json`, while `005158F4` was
  already absent;
- of the 12 matches upstream withdrew, `003AB344` and `00459F54` are dropped (native overrides in
  `native/compilefix/`); the other 10 keep their previous matched source until a Ghidra version of
  them can be converted;
- `eu_usa_map.json` is kept as it was: upstream no longer publishes the map.

Checked against upstream `c84a86aa` (2026-12-13). It withdrew 13 matches that never really matched:
armlink had replaced a `bl` with the callee's single instruction, and upstream's byte comparison
masks `bl` words. Three of them still ship here, and each behaves like the EU ARM on i386:
- `001064D0`: its `set()` (weak in the source; `tools/build_decomp.py` makes every non-primary
  symbol local to its object) is exactly the `str r1, [r0, #0x18]` that the ARM has in place of the
  call;
- `0054F3AC`: its getter (made local the same way) is the inlined `ldr r0, [r0, #0x51C]`, and its
  `s8` result is sign-extended by its `boolret.txt` adapter, as the ARM's `ldrsb` does;
- `0046420C`: its `func_getInfo51C` call is `native/game/func_getInfo51C.c`, the same inlined load.

The other 10 are built from their Ghidra versions (`00104418` is also overridden in `native/sdk`),
and no other row includes their sources.

Upstream also replaced the sources of 90 of our matched rows. Compared with the EU ARM, one of them
behaves differently. `00161178` falls off the end of a non-void function when the low byte of the u16
at +0x2E is 0. There armcc left r0 = `this`, but i386 returned the caller's `%esi`.
`native/compilefix/func_00161178.c` replaces it. None of the replacements is taken. 86 of them move
the RTTI casts to `sead` function-local statics, which on i386 would be private objects rather than
the game's `data_` typeinfo objects. Of the other four, `001683EC` and `004788FC` only change
spelling, `00261694` moves the game's guard and buffer into a function-local static, and
`002D455C` narrows a word argument to `s8`.

`boolret.txt` also lists two matched C++ `bool` functions whose adapters the i386 link does not
generate by itself: `0058A8F0` and its twin `0052F7F4` (the same code, reading `+0x48C` instead of
`+0x410`). On their `m10 < 0` path the i386 code returns `setae %al` with a game pointer in the
upper bits of `%eax`, and their last path ends `andl $0x1, %eax`, which the machine-code check does
not accept. The ARM returns 0 or 1. The Ghidra texts and `native/compilefix` rewrites that call
`0058A8F0` declare it `int`, and `0052F7F4`'s result is tested as a whole register by two Ghidra
texts (`00302CC0`, `003320F4`) and four matched sources (`00137394`, `003043B4`, `003323DC`,
`0030585C`). The list is read on i386 only (`tools/boolret.py`). On x86-64 both sources are compiled
as written, with no `ghidra_alt/` text (the gap described below), so they read their pointer fields
at widened offsets.

## 64-bit layout (`ghidra_alt/`, GitHub #64)

`ghidra_alt/<ADDR>.c` (`tools/export_snapshot.py --ghidra-alt`): Ghidra versions, already
converted for x86-64 (`tools/ptr32.py`), of matched functions that are layout-critical on 64-bit
(pointer-sized words in game memory). `tools/build_decomp.py --snapshot decomp --arch x86_64`
compiles them instead of the matched source; the 32-bit build never reads them.

Only functions whose Ghidra version the previous snapshot had are bundled: 555 of the 4,329
layout-critical distinct addresses / matched objects (4,338 job address entries; `00496FEC` left
both counts when it returned to its Ghidra version, which is the same text as its former
`ghidra_alt/00496FEC.c`, and likewise `0040EBA8`, `0040EE34`, `003167D4` and `0057EA74`). The other
3,774 distinct addresses (3,774 objects: 3,401 kept matched sources and 373 of the `10a229df`
matches; 3,783 job address entries) have no Ghidra version here, so the x86-64 build compiles their
32-bit-layout matched source; among them `0054E370`, `00270B6C` and `0020CE20`, whose widened
layouts have no Ghidra text in either upstream commit (`0036174C` left the set when it was
corrected to read a 32-bit word). The `src/ghidra_fallback/` texts themselves are compiled as
written on x86-64 too: the full `tools/ptr32.py` pass (`rewrite_ghidra`) would rewrite 11,322 of
the 17,721 (6,366 with pointer-to-pointer types, 8,331 with pointer-typed extern globals, the
two overlapping, and 47 through its other rewrites only: array alignment, pointer-width casts,
negative indices, calls through function-pointer words), and only the five restored ones above
carry its `ALBW_GP` conversion. A clean x86-64 build of the snapshot compiles and links as a
relocatable object (`ld.lld -r`), which says nothing about it running correctly: the 64-bit game is
not runtime-tested.

No game binaries or data are included: the game's data is read from your own ROM at build time.
