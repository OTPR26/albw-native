# What is missing - checklist

Last updated 2026-12-08 (release **v0.4.1**). Tick an item (`[x]`) when it is done and verified (say
how, and the BOOT_LOG / PR / issue ref). Current release & issue summary:
[STATUS.md](STATUS.md), [ISSUES_TRIAGE.md](ISSUES_TRIAGE.md); disproven causes:
[native/DIDNT_WORK.md](native/DIDNT_WORK.md).

## Correctness of the decompiled game
- [x] EU/USA map fix: no function runs another function's body (BOOT_LOG 119, `tools/stale_map_scan.py`: 0)
- [x] The six missing functions (tripwire stubs) resolved (BOOT_LOG 119)
- [x] Matched sources whose stripped `__asm` blocks computed values fall back to Ghidra (BOOT_LOG 120)
- [x] Caller-side lost-float audit + fall-through inlining (BOOT_LOG 123; `tools/proto_mismatch_scan.py`, `tools/fallthrough_scan.py`)
- [x] Functions compiled to no instructions: all 7 resolved, link-time check added (BOOT_LOG 145)
- [x] Primary-symbol binding when a matched C++ method shares an address suffix (PR #78, `func_00513400` boulder Maiamais, v0.4.0)
- [ ] Fall-through: long ones still to check (`00108F28`, `00151214`, `0016739C`, `00435610`, `004BC850`, `004FD268`, `00560A68`, `0058FC28`) and the ~500 Ghidra-first pairs in general
- [ ] Review remaining possible lost stack stores (`tools/stack0x_scan.py`; many individual gameplay ones fixed through v0.4.0)
- [ ] Check the 89 matched functions `lost_float_scan.py` could not parse (float arguments in `s0`/`s1`)
- [ ] Remaining bogus call targets in `build/stubs.c` (`func_1FF80000`, `func_FE6533C4`, `func_FE6D27C8`, `func_FEADFFF6`, `func_FEAE0002`): find the mis-converted calls
- [ ] Ghidra intrinsics still linked (`coprocessor_function` / `coprocessor_load`): find their callers
- [ ] 27 native decompiled files reading hidden register inputs (`in_r0`..`in_r3`) that rely on leftover stack values (BOOT_LOG 137 / `DIDNT_WORK.md`): give each its real parameters

## Graphics
- [x] Particles: emitter sets created, title fairy lights match Azahar, dream effects run without crashing (BOOT_LOG 120–121, 130)
- [x] Particles: Tornado Rod rings & Fire Rod cones drawn, particle tint colours kept (v0.2.14, v0.2.24, BOOT_LOG 202)
- [x] Fog: implemented & verified against Azahar in Swamp Palace (BOOT_LOG 122, 165), Lorule caves (BOOT_LOG 210), and Lorule Castle 5F per-element PICA fog (PR #73, BOOT_LOG 225, v0.4.0)
- [x] Raw GPU writers `00387E58`, `002C3870`, `00518694`, `00171510`, `001708A0` translated natively (`native/sdk/h3d.c`, `native/sdk/h3d_fog.c`, `native/game/func_00171510.c`, `native/compilefix/func_00518694.c`; BOOT_LOG 104, 160aw, 225)
- [x] Specialized fragment programs, binary program cache & startup prewarm (PR #17, #45, #49)
- [x] HD texture packs (Citra / Azahar new-hash format) with async off-thread PNG decoding (v0.2.13, v0.3.0)
- [ ] Fog follow-ups from PR #73: `003CBF44` init-time default `gr` block raw fog-off pair & multi-LUT save-state registry (issue #74)
- [ ] Dungeon map floor selector labels (`5F`, `4F`, `3F`, …) blank on bottom screen (issue #75)
- [ ] Fairy revive / death blackout circle closes too far and blanks out the whole screen (issue #68)
- [ ] Misc graphical bugs: underground Buzz Blobs, cut signs/scarecrow vanishing, intermittent Item/Gear rupee-digit glitch, corner merge split, Lorule fissure invert effect (issue #70)
- [ ] Fire Rod ball colour (still dark olive instead of orange; needs a Fire Rod save state)
- [ ] Particles: stripe / trail programs (PTCL programs 14, 17, 19: entry `0x79`) – GLSL to write (`native/render/effects.c`)
- [ ] Particles: dream – smoke colour at frame ~3300 (purple vs Azahar red) and missing red nebula behind Link / Triforce (frames ~3600–4300)
- [ ] Older visual polish items: shadow-marking draws on title flyover, fence flicker on title flyover, "SoliderPaint" colour variant, grass ~1–2 % darker than Azahar, water look, weather vane bird body grain, house candle flame, blurred top background when menu open (BOOT_LOG 138)

## Builds, runtime & tools
- [x] Other false pointer relocations in game data: 29 odd targets checked (BOOT_LOG 134)
- [x] Save states load across builds (`native/runtime/ss_convert.c`, BOOT_LOG 132, v0.2.31), including `albw_ss_fp_tail` return routing and RomFS metadata table protection & automatic repair (PR #80, v0.4.0)
- [x] Save-state dual-screen preview thumbnails with payload fingerprint verification (PR #77, v0.4.0)
- [x] Function names & globals catalog: `native/names.txt` expanded to 737 `func_` entries + `native/GLOBALS.md` (PR #42, PR #66)
- [x] Unified host test runner (`tools/run_host_tests.sh`, 13 suites + 2 optional differential tests) & `.gitattributes` LF tripwire
- [x] Windows cross-build & loader playable on real Windows 10/11 hardware (v0.2.15–v0.4.1; one endgame cutscene crash #69 remaining)
- [x] 32-bit ARM Linux (`armhf`, AYN Thor) and Android (`armeabi-v7a`) source builds (the #16 ARM-build commit, #18, v0.2.20–v0.2.28)
- [x] 64-bit build: `tools/link64.sh` has `wraps.txt` / `names.txt` / zlib / fixed game data and compiles all native override folders (BOOT_LOG 134+)
- [ ] Save states: unsized `--defsym` aliases from `native/names.txt` can block cross-build loads on padding shifts (issue #79)
- [ ] 64-bit boot / native x86-64 parity: finish 64-bit reconversion (`ALBW_V4_STAGE=1 tools/build_decomp64_v4.sh`) and advance past `BOOT_LOG64` stops
- [ ] `tools/link64.sh`: track `#included` header dependencies (e.g. `-MMD -MF` as in `tools/link.sh`) so `platform.c` rebuilds when included files change
- [ ] ARM64 / iOS native 64-bit support (issues #2, #64)

## Gameplay
- [x] Title, new game, name entry (incl. file-select Rename), opening dream, Link's house, Gulley's wake-up & dash, weather-vane save, saving & loading (BOOT_LOG 126–133, v0.2.28)
- [x] Overworld (Hyrule & Lorule), houses, area transitions (incl. zoom-out neighbouring terrain, BOOT_LOG 211), signs, pots, bushes, pushables
- [x] Sword (slash, charge, spin), shield (raise, block), combat against enemies, all 12 Y/X items, rods, bottles (5 contents), Pegasus Boots, Irene's bell (incl. with HD texture packs), hint glasses (BOOT_LOG 140–147, v0.2.24–v0.2.31)
- [x] Wall merging (`FlatLink` painting drawn, corner/seam walking, merged camera fixes; BOOT_LOG 160aw–160bg, v0.2.0–v0.2.30)
- [x] Dungeons & bosses through the endgame: Eastern Palace (Yuga), Tower of Hera, Swamp Palace (Arrghus), Thieves' Hideout, Dark Palace, Desert Palace, Ice Ruins, Turtle Rock (Ice Rod lava platforms, v0.3.0), Lorule Castle (5F fog, v0.4.0), Mother Maiamai upgrades (v0.2.32), boulder Maiamais (v0.4.0)
- [x] Sound effects & music in gameplay (`native/sdk/snd.c` + `native/audio/`, master volume & live device switcher in v0.4.0)
- [ ] Crashes in the two final post-boss cutscenes (issue #69; the credits and post-credits scene still play)
- [ ] Controller navigation gaps on bottom-screen maps: scrolling beyond adjacent dungeon floors (#67) and switching Hyrule/Lorule maps in single-screen mode (#72)
- [ ] Water entry / exit splash sound effects cut off short (issue #63)
- [ ] Paused: Tower of Hera 6F floating-block `+x` face merged camera yaw (see `STATUS.md`)
- [ ] Save states from older builds: text built after load using wrong glyphs (BOOT_LOG 136) and older visual/scene checks (dust leaving house, graveyard gravestone occlusion, rods on bushes, sage pink aura)

## Frontend & platform
- [x] Rebuilt MTSDF pause menu (6 sections, responsive layouts, live preview & zoom guide, settings search, modified/reset indicators, binding conflicts, OSD toasts, Show FPS pill, Startup Shader Prewarm card; PR #71, v0.4.0)
- [x] Save states in memory & on disk with atomic writes & dual-screen thumbnails (BOOT_LOG 124–125, PR #76–#77, v0.4.0)
- [x] Dual-motor controller rumble (20 cues, `Esc > Controls`), RGB controller LED cues, Left Shift walk, hold-to-toggle, colour-vision filters, background pause/mute/input, audio volume & device switcher, input record/replay, redacted local bug-report bundles (v0.3.0–v0.4.0)
- [x] Single-clock 60 Hz frame pacing with VSync `Auto | On | Off` for high-refresh/VRR displays (v0.2.30, v0.3.0)
- [x] Update notifications (Windows & AppImage) and opt-in Windows one-click updater (v0.3.0; issue #38)
- [x] Linux X11 + Wayland support with automatic fallback & Steam Deck / Steam Desktop Mode overlay compatibility (v0.2.10, v0.2.19, v0.4.1; issues #8, #81, #82)
- [ ] Ultrawide 21:9 / 32:9 support (issue #22; 16:9 widescreen works via `F10`)
- [ ] 120+ FPS / interpolation (issue #3)
- [ ] Stereoscopic 3D (issue #1)
- [ ] Saturation slider (issue #40; Brightness & Contrast shipped in v0.2.29)
- [ ] Option to hide hearts & energy HUD for OLED displays (issue #65)
- [ ] Auto-hide mouse cursor when a controller is used (issue #84)
- [ ] Compressed ROM support (issue #32), cheats menu (issue #28), standalone launcher window (issue #6; portable mode & RecompLauncher supported)
- [x] USA ROM: plays (the European game code reads the USA ROM's US folders; English, French and Spanish text). Building from source still needs the European ROM
