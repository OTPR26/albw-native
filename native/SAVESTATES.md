# Save states

Keys: F6 save, F7 load, F8 / Shift+F8 next / previous slot (10 slots). Esc menu: File > State slot,
Save state, Load state. The outcome shows as an on-screen OSD toast (and in the window title for ~3 s)
and on stderr.
Headless test: `ALBW_SS_AT=<frame>:save|load:<slot>[,...]`.

States are files: ~/.local/share/albw-port/states/slot<N>.state with the European ROM, states-usa/ with
the American one (runtime/state_dir.h: named at the first request, after portable mode; made at the first
save; ALBW_STATE_DIR overrides both), zlib
compressed (~17 MB), loadable by any later run of the same binary. A state of another build is
converted on load on a best-effort basis (section "Other builds" below): it may be refused, and
across updates the game's own save file is the reliable way to keep progress. The slot list shows
"(older build)" for those.

Each save also writes slot<N>.state.png beside the state (platform/qol_plat.c, `albw_ss_committed`,
called by do_save after its rename). It holds both screens at 120 rows each, area-averaged in
linear light: an RGB PNG of about 75 KB, written in about 75 ms. Its tEXt `albw-thumb` names the state by the FNV-1a 64 of the
state file's bytes. While Esc > File > State slot / Save state / Load state is selected, the
menu's preview card shows that picture instead of the live game. It is shown only if the digest
matches the state now in the slot; otherwise the card reads "No picture". No picture is written
for a save made after a load before the loaded game has drawn both screens (the screens would
still hold a fill colour: sdk/gfx.c `albw_gfx_screens_shown`, at most 120 frames), and the old
picture is removed. Nor when another instance replaced the state meanwhile (its picture stays).
Debug: `ALBW_QOL_SCRIPT` drives the menu (grammar above `plat_qol_script`).

Why that works across runs (runtime/pmem.c): everything a state points into is at a fixed address
in every run - the non-PIE binary, VRAM at its 3DS address, and areas reserved first thing in main:
game heap 0x40000000, device memory 0x44000000, an arena 0x48000000 for the native objects the game
state refers to (kernel objects, scheduler records, command lists / buffers, display buffers, model
vertex layouts and blob ops, decoder tables), thread stack slots 0x58000000 (slot 0 the main thread;
each slot also holds the thread's SDK TLS block and wait record). Saved stacks end at each thread's
entry frame, so libc's thread-start frames (different per run) are never part of a state; game
threads end with pthread_exit, never returning into them. The renderer's op pool, lighting LUT /
material registries and the light side table are saved by value. Loading a slot with no live
thread starts one on that slot ("vessel") which restores itself. The stack-protector canary of the
saving run is carried over (restored frames hold it).

VRAM's fixed address is 0x1F000000. The experimental ARM64 Android port has its own table,
`native/runtime/arm64_layout.h`: ART already holds most of the low 2 GiB in an app process, so the heap
0x12000000, device memory 0x16000000, stacks 0x1A000000 and VRAM 0x1E000000 sit in the gap the heap's
growth limit leaves, the arena 0x32000000 in the large object space's gap, and the game 0x60000000
(64 MiB) below ART's boot image. `packaging/android/boot.c` reserves all of them when the app loads, and
pmem.c and sdk/gfx.c take them over (`ALBW_PMEM_RESERVED`, `ALBW_VRAM_RESERVED`);
`native/runtime/test/arm64_layout_test.c` checks the table against ART's regions on a Pixel 8 Pro
(Android 17). A run whose areas or VRAM could not
get their fixed addresses saves this-run-only states ("- this run only"). Every state records its
VRAM base (section VBAS) and a load into VRAM elsewhere is refused with both addresses, never
accepted silently (PR #152 D3; `native/runtime/test/ss_vram_test.c`).

What a state holds (native/runtime/savestate.c):
- game memory: heap + device memory (sdk/memory.c), VRAM, the game's data/bss and the static data
  of every native module that holds game state (`build/albw.ssmap`, from the link map by
  tools/gen_ssmap.py: host-side modules - platform, renderer, audio output, profiler - excluded);
- the kernel (sdk/os.c): objects by value, handle slots, scheduler lists, address wait queues, the
  game clock (tick offset), and per game thread its registers, live host stack and thread-locals;
- nngx command lists and display-buffer records (sdk/gfx.c), file handles (sdk/fs.c), the
  nn::snd / mixer voices (registered ranges);
- the main thread's registers and stack at the frame end.

How: requests run at the start of plat_end_frame on the main game thread (it holds the app core).
Every other game thread is parked at its next wait (os.c ss_park: scheduler turn, address wait,
handle wait), capturing its stack; the sound thread is held between frames (albw_ss_host_*). Load
writes everything back, each thread jumps back into its saved park (side stack, stack bytes copied
back, ss_ctx.c), the main thread returns from its saved frame end, the renderer re-reads textures.
Kernel objects / scheduler records are never freed so saved pointers stay valid. A load fails
cleanly (nothing changed) if a saved game thread has ended or the command lists changed.

## Debug switches and saved statics (2026-11-17)
Statics of every module that is not excluded in tools/gen_ssmap.py (game code, sdk/eft.c, sdk/h3d.c, ...) are
restored with a state, including `static int x = -1; if (x < 0) x = getenv(...)` debug caches: after a load such a
switch has the value it had when the state was SAVED (usually off). Read the environment on each call in those
modules (sdk/eft.c ALBW_EFT_SETLOG does), put the switch in an excluded module (render/*: ALBW_EFT_FRAG, ALBW_RENDER_DUMP
work after a load), or set the static from gdb after `render_ss_loaded`.
States of other builds are converted on load (below); only states saved before 2026-11-17 (no
trailer) and states whose saved stacks run code that changed still need a new route run
(tools/route_vane.sh makes one at the weather-vane save prompt in ~1 min).

## Other builds (runtime/ss_convert.c, 2026-11-17)

Best-effort since 2026-12-10 (AGENTS.md section 2): builds no longer keep the code a state can be
parked in compatible with older states, so a state of another build is often refused, and in rare
cases a converted state can misbehave. Same-build save / load is the supported path.

A relink moves code and native statics. Loading a state of another build rewrites it in memory first:
- The game's generated data (vtables, tables, strings, globals) is at fixed addresses (tools/gen_data.py
  sections .albw_ro / .albw_rw / .albw_zi, tools/link.sh --section-start 0x30000000 / 0x30100000 /
  0x30200000): pointers into it never change.
- Saving appends a trailer: the record layout, the saved ranges (address, size, name), the binary's
  section list and symbol table, its .rodata, and the code of every function with a return address on
  a saved stack (~2 MB compressed).
- Words pointing into the old binary are mapped to the same symbol + offset here (locals by source
  file + name). Heap-like parts (game heap, arena, renderer pools, statics) hold asset bytes that hit
  the binary's range by chance, so there only exact function starts, saved statics and .rodata
  objects / string starts count; stacks and register contexts also map return addresses, when the
  function is unchanged (same size; differences only in relocated operands). String literals are
  matched by their bytes.
- Static data moves symbol by symbol into this build's ranges; the fixed game data and the named
  ranges (sound voices) move whole.
- `frame_point_tail()` (`albw_ss_fp_tail`, logged as `ret-fp-tail`) runs before `same_code()` so
  `do_save` / `do_load` returns into `albw_ss_frame_point` survive cross-build register-allocation
  changes.
- `never_blocks[]` lists non-blocking native helpers whose stale return words on saved stacks are
  ignored rather than blocking a cross-build load (`tools/link.sh` verifies zero duplicates and
  zero multi-definition collisions in the linked ELF).
- **RomFS metadata protection & automatic repair (v0.4.0, PR #80):** `ss_convert.c` excludes the
  game's cached RomFS tables (`SS_ROMFS_NTABLES` at `albw_data + 0x5940`) from heap pointer
  relocation and automatically repairs states previously corrupted by older builds, preventing
  post-load area-transition crashes.
Refused (with the reason in the OSD toast / window title / stderr): states without a trailer, a changed function on a
saved stack ("<name> was running and changed in this build"), a changed record layout. (Known open
edge case: unsized `--defsym` aliases from `native/names.txt` can trigger false size-mismatch
refusals across padding shifts; see issue #79.) Debug:
`ALBW_SS_CONVERT_LOG=<file>` lists every rewritten word (part, offset, old -> new, kind, symbol).
Checked: a state at the vane save prompt from build A loaded in build B (new code in platform.c, new
statics in sdk/eft.c) and build C (both reverted): 6,579 pointers, 120 return addresses, 6,179 strings
remapped, 831 KB statics moved; Save -> "Saving complete." in both.
The fs archive roots are moved to this run's ALBW_SAVE_DIR on load (sdk/fs.c albw_fs_ss_load, with
savedata.format), so a Save after loading a state writes where this run's saves go.
