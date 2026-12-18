# Where the port stands

Last updated 2026-12-15 (release **v0.6.2**). Details of every fix:
[native/BOOT_LOG.md](native/BOOT_LOG.md).

## Releases

| Version | Date | Downloads | Notes |
|---|---|---|---|
| [v0.6.2](https://github.com/spacestate1/albw-native/releases/tag/v0.6.2) | 2026-12-15 | Linux AppImage, Windows zip, Android APK (32-bit) | **Save states from v0.6.1 may not load.** **Saves are protected** (issue #139, PR #160): automatic backups in `save/backup/`, and one damaged file no longer resets all saves; **Arabic** as a game language, **controller menus with the game's own cursor** and the **quick item strip** on ZL / ZR (PR #133, follow-ups PR #144); single-screen: **Start opens Items**, Select the Pause menu, `Esc > Screens > Open Items with` (PR #160); a save state with a different stack frame is refused instead of crashing (PR #160); renderer and save-state bounds fixes (PR #140); decomp return-value fixes (PR #149); frame interpolation groundwork, off by default (PRs #103, #104, #136, #147, #148, #153, #154); license GPL-2.0-or-later (PR #143), license texts in every package (233) |
| [v0.6.1](https://github.com/spacestate1/albw-native/releases/tag/v0.6.1) | 2026-12-12 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | **Friendlier update flow**: a dismissible 12 s notice, Remind me later / Skip this version, a background check on every launch, and one-click updates on Windows and the Linux AppImage (PR #115); **Android speed-up**: busy scenes hold 59–60 fps on a Pixel 6 instead of 30–48 (persistent-mapped vertex streaming, late frames shown at once; PR #126, with its review fixes in PR #130); **Yuga Ganon visible as a wall painting** in the final battle (PR #116); **banding on rupees, weather vanes and water fixed** (fragment-lighting LUT sign, PR #112); single-screen controller: dungeon map floor arrows (issue #67), Hyrule/Lorule map switch (issue #72) and two-floor dungeon maps (issue #92) (PR #127); texture-pack start-up log (issue #121); `perf:` frame-time summary in albw.log (PR #114); pinned LLVM 23 and release tooling (PRs #109, #111, #128) (232) |
| [v0.5.0](https://github.com/spacestate1/albw-native/releases/tag/v0.5.0) | 2026-12-11 | Linux AppImage, Windows zip (experimental) | **Breaks save-state compatibility with v0.4.x** (refreshed decomp snapshot & render-then-present; cross-build save states now best-effort, PR #96); **final post-boss cutscene crash fixed** (issue #69, PR #89); **room-transition crackle fixed** (NaN voice volume, PR #107); **Mother Maiamai stays visible during upgrades** & 51 NPC walk-enter handlers (PR #94); **cursor auto-hide on controller input** (issue #84) & **L3 opens/closes the pause menu** (PR #86); render-then-present at 60 Hz (`ALBW_RENDER_EARLY`, PR #96) and frame interpolation Phase 0 groundwork (PRs #95, #97); decomp refresh to albw-decomp-ai 10a229df with dungeon crash & Ice Hinox freeze fixes (PRs #90, #93, #105); save-state alias sizing (issue #79, PR #88) and `003AB344` fix (PR #87) (229) |
| [v0.4.1](https://github.com/spacestate1/albw-native/releases/tag/v0.4.1) | 2026-12-08 | Linux AppImage, Windows zip (experimental) | Linux launch hotfix (PR #83): **Wayland desktops start again**, with the AppImage's SDL3 carrying its Wayland backend and an automatic fallback to X11 that works (issue #81); **Steam Deck / Steam Desktop Mode crash at start** (Steam overlay vs exported GL pointers, issue #82) (227) |
| [v0.4.0](https://github.com/spacestate1/albw-native/releases/tag/v0.4.0) | 2026-12-08 | Linux AppImage, Windows zip (experimental) | **Rebuilt MTSDF pause workspace** (responsive desktop/handheld/compact layouts, live preview & zoom guide, Lorule-violet modified/reset indicators, crimson conflict highlights, OSD toasts, Show FPS pill, Startup Shader Prewarm card, floating two-tone ALBW title prompt; PR #71); **dual-screen save-state preview thumbnails** verified by payload fingerprint in Esc > File & search (PR #77); **10-feature QoL pack** (settings search, master volume & audio device switcher, background pause/mute/input, colour-vision filters, Left Shift walk & hold-to-toggle, RGB controller LED cues, input record/replay, redacted local bug-report bundles, durable atomic writes; PR #76); **Lorule Castle 5F** per-element PICA fog fix removing the flat-red abyss rectangle (PR #73, BOOT_LOG 225); **lifted boulder Maiamai** primary-symbol binding fix (`func_00513400`; PR #78); **cross-build save-state RomFS metadata protection & automatic repair** fixing area-transition crashes (PR #80); zero-binary-change readability pass 2 (PR #66) (BOOT_LOG 225–226) |
| [v0.3.0](https://github.com/spacestate1/albw-native/releases/tag/v0.3.0) | 2026-12-06 | Linux AppImage, Windows zip (experimental) | **Dual-motor controller rumble** (20 cues, gameplay & SFX observers, Esc > Controls settings); single-clock 60 Hz frame pacing, high-refresh/VRR wake & adaptive late start; update notifications (Windows, AppImage) and opt-in Windows one-click updater with SHA-256 verification & rollback; async HD texture-pack loading, PBO readbacks & renderer optimizations; Windows 1 kHz profiler; Ice Rod lava platform collider fix & legacy state repair; opaque-model fade black-frame fix (PR 49, 224) |
| [v0.2.32](https://github.com/spacestate1/albw-native/releases/tag/v0.2.32) | 2026-12-05 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Mother Maiamai weapon-upgrade crash (issue 56, PR 59); single-screen: Start and Select no longer open the bottom screen and the Pause over each other (PR 58); RomFS overrides: loose files replace the ROM's copies (PR 57); camera look-around crash, render speed-up (PR 60) (223) |
| [v0.2.31](https://github.com/spacestate1/albw-native/releases/tag/v0.2.31) | 2026-12-05 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Desert Palace boss crash when hit (issue 53) and boss death sounds (221); controller can reach Irene's bell with HD texture packs (issues 43 / 55, 220); Esc menu: a short description beside each setting, a scroll bar for long lists, Resolution moved up (220, 222); save states from older builds no longer refused after unrelated rebuilds (221) |
| [v0.2.30](https://github.com/spacestate1/albw-native/releases/tag/v0.2.30) | 2026-12-05 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Thieves' Hideout bomb enemy lights and can be thrown (217); merged-wall camera picks the right fixed camera (218); Ice Ruins boss attack crash (PR 46); Sand Rod buried-chest crash (PR 48); collision repair for older save states (PR 45); shader pre-loading and binary cache (PR 45); Esc > Video > VSync, 60 Hz pacing, GL state caching, Windows loader hardening (PR 47); fullscreen / single-screen window remembered (PR 48); Esc > Video > Shader loading (start-up / while playing) and Fullscreen back in view with `more` markers (issue 50, 219) |
| [v0.2.29](https://github.com/spacestate1/albw-native/releases/tag/v0.2.29) | 2026-12-04 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Esc > Video: Brightness and Contrast sliders; single-screen: the bell on dungeon maps is reachable with a controller (issue 43, 216); Linux: X11 when the 32-bit libEGL is missing (issue 33); models that turned invisible from a lost alpha argument (PR 41: 00273B3C, 004CF514); readable function names and globals catalog (PR 42, no code change) |
| [v0.2.28](https://github.com/spacestate1/albw-native/releases/tag/v0.2.28) | 2026-12-04 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Android: crash on devices where the 3DS VRAM address is taken (AYN Thor, issue 31): the game code no longer hard-codes it (215); crash leaving a sage's room after the rescue (issue 37, PR 41); Rename on the file select opens a name box (issue 39); Dark Palace wall-merge clip, ladder depth layering, single-screen item buttons during dialogue (PR 41) |
| [v0.2.27](https://github.com/spacestate1/albw-native/releases/tag/v0.2.27) | 2026-12-03 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | **Zoom out shows the neighbouring areas' landscape** past the area's edge (BOOT_LOG 211); crashes: Hyrule Castle sound (issue 34), Lorule item spawn (213), Arrghus hookshot / reflection and Rupee counter (PR 35), twin Rupee counter (PR 36); Thieves' Hideout wall-merge from the conveyor and chest item-get effect alignment (PR 36); Android: crash after the file select on devices where the VRAM range was taken (AYN Thor, issue 31) and the crash-handler loop (214); single-screen Skip button |
| [v0.2.26](https://github.com/spacestate1/albw-native/releases/tag/v0.2.26) | 2026-12-01 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Wrong game file explained in a popup, exit code 3, Android's bad copy deleted (issues 21, 24, 26, 27); Android: bottom screen on a second display (AYN Thor, issue 23), touch controls On / Auto / Off (issue 25); RecompLauncher manifest and `ALBW.exe --rom` (issue 20); Lorule cave fog (BOOT_LOG 210) |
| [v0.2.25](https://github.com/spacestate1/albw-native/releases/tag/v0.2.25) | 2026-11-30 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Tower of Hera springs throw Link the way they face; hammer shockwave on impact; Lost Woods ghosts in their ring of eight instead of on one spot; no slowdown (~6 fps) during the ghosts' dialogue (op-pool collector ran every frame); Link stays on the Master Sword pedestal during the cutscene (BOOT_LOG 205-209) |
| [v0.2.24](https://github.com/spacestate1/albw-native/releases/tag/v0.2.24) | 2026-11-30 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Hookshot crash in the Tower of Hera; Tornado Rod drawn as glowing rings; particle effects keep their tint colour; single-screen item icons: no empty slots, shown right after a state load (BOOT_LOG 201-204) |
| [v0.2.23](https://github.com/spacestate1/albw-native/releases/tag/v0.2.23) | 2026-11-30 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Crash when knocking down a hammer peg |
| [v0.2.22](https://github.com/spacestate1/albw-native/releases/tag/v0.2.22) | 2026-11-30 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Single-screen mode: equipped items (X, Y, B) shown on the top screen (Esc > Video > Items shown) |
| [v0.2.21](https://github.com/spacestate1/albw-native/releases/tag/v0.2.21) | 2026-11-29 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | Thrown rocks fly again instead of breaking next to Link |
| [v0.2.20](https://github.com/spacestate1/albw-native/releases/tag/v0.2.20) | 2026-11-29 | Linux AppImage, Windows zip (experimental), Android APK (experimental, 32-bit) | **First Android APK.** Sword-hit crash; wall Maiamai camera; merged Link at seams and corners; single-screen bottom-screen fixes; program cache on disk; crash reports only to crash.log |
| [v0.2.19](https://github.com/spacestate1/albw-native/releases/tag/v0.2.19) | 2026-11-26 | Linux AppImage, Windows zip (experimental) | **First Linux AppImage since v0.2.10.** **Single-screen mode:** the item selector takes each page's size as soon as the page appears; the Items page is recognised whatever it holds; the cursor stays on the bell button (BOOT_LOG 191) |
| [v0.2.18](https://github.com/spacestate1/albw-native/releases/tag/v0.2.18) | 2026-11-26 | Windows zip (experimental) | **Zoom out** the top screen, 100% to 200% (Esc > Video, PageDown / PageUp, Ctrl + wheel). **Windows: the occasional crash at start-up is fixed** (also in earlier versions; verified in the VM). Crashes fixed: a boss room (camera calls) and a heart pickup; two memory errors; float / integer mix-ups in the converted code; a save folder that cannot be used is reported (BOOT_LOG 182-190). Link's walking code and the projection matrix rewritten with named fields. Save states from earlier versions may not load |
| [v0.2.17](https://github.com/spacestate1/albw-native/releases/tag/v0.2.17) | 2026-11-26 | Windows zip (experimental) | **Windows: a save state loads after restarting the game** (it crashed); portable mode no longer fails with "cannot create the save directory" when started from a prompt at a drive root (both issue 6, verified in the VM). **Enemy and physics fixes**: lost vector and number returns (knockback, damage, velocities, four animation curves; Link could be left at an invalid position). Crashes and a black screen found by testing every room and enemy and by random play (BOOT_LOG 172-179). Esc > Debug: warp to a room, spawn an enemy. AYN Thor bottom panel (pull request #18, Linux ARM) |
| [v0.2.16](https://github.com/spacestate1/albw-native/releases/tag/v0.2.16) | 2026-11-25 | Windows zip (experimental) | **Windows: file reads from several game threads no longer mix up data** (verified in the VM; likely the start-up crash in issue 13). Crashes fixed: hookshot switch in the Swamp Palace, particle-effect sorting, a Swamp Palace enemy, painting strip in a from-scratch build; dropped sound names; pushable objects' height test. A wrong or cut-off ROM is reported and no longer remembered (issue 11). Faster graphics (pull request #17), 32-bit ARM source build (pull request #16, first part), matrix fixes (#15) |
| [v0.2.15](https://github.com/spacestate1/albw-native/releases/tag/v0.2.15) | 2026-11-25 | Windows zip (experimental) | **Fixes the Windows freeze after the file select** (issues 7, 10, 12, 13): the loader ignored thread-end destructors, so a finished game thread kept the scheduler's core for ever (verified in the VM with a self-test); the watchdog now lists who holds the core. Swamp Palace fog from room entry; 13 more literal-pool write crashes removed; **game language** (Esc > File > Language, layout.cfg, follows the computer's language; issue 14). See ISSUES_TRIAGE.md |
| [v0.2.14](https://github.com/spacestate1/albw-native/releases/tag/v0.2.14) | 2026-11-24 | Windows zip (experimental) | Fire / Tornado Rod cones and rings are drawn (they were skipped or came out as huge shards); no more green HUD / pause screen in the Swamp Palace (fog was applied to the layout panes); a crash (write to a read-only table in `func_0046019C`) is fixed. Not fixed: the Swamp Palace fog only appears after the first sword swing |
| [v0.2.13](https://github.com/spacestate1/albw-native/releases/tag/v0.2.13) | 2026-11-24 | Windows zip (experimental) | **Texture packs** (Citra / Azahar format, issues 1 and 4): the pack is found by the game's own texture hash; `ALBW.exe` finds the `texture-pack` folder next to it. Windows: `ALBW.exe` waits for the game it starts and passes its exit code on. Esc > File > Save set lists the sets on Windows. Single-screen mode: "Press A or Enter to start" on the title (the prompt is on the hidden bottom screen), and the file list shows once it is up |
| [v0.2.12](https://github.com/spacestate1/albw-native/releases/tag/v0.2.12) | 2026-11-24 | Windows zip (experimental) | **Windows only:** fixes `apphelp.dll` first-start memory clash via suspended-child reservation (`launch_reserved`, issue #10); `--software-gl` uses GPU-backed Mesa when a real adapter exists (softpipe only on no-GPU machines); NVIDIA / AMD hybrid-GPU exports; shorter watchdog logs and writable fallback for `albw.log` |
| [v0.2.11](https://github.com/spacestate1/albw-native/releases/tag/v0.2.11) | 2026-11-23 | Windows zip (experimental) | **Windows: the freeze after `audio: SDL3 'wasapi'` (issue 7) found and fixed in a Windows 10 VM.** The game unlocked a C++ static-init lock from a thread that did not hold it; on real Windows that corrupts the loader's SRW lock and every thread waits for ever (Wine tolerates it). Mutexes / condition variables rewritten; boot watchdog in `albw.log`; log next to `ALBW.exe`; a `.3ds` in `roms\` is found by itself. No Linux change (use the v0.2.10 AppImage). Not yet confirmed on a real GPU |
| [v0.2.10](https://github.com/spacestate1/albw-native/releases/tag/v0.2.10) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | **Steam Deck Game Mode now starts (issue 8, reported fixed).** The SDL3 inside the AppImage had been built without its X11 backend (the release container lacked the 32-bit X11 `-dev` packages), so it said `SDL_Init: x11 not available` everywhere except pure Wayland; `tools/make_release_appimage.sh` now installs them and fails if SDL has no X11. Windows zip unchanged |
| [v0.2.9](https://github.com/spacestate1/albw-native/releases/tag/v0.2.9) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | **Windows: v0.2.7 / v0.2.8 did not start** ("needs 5 functions this loader does not provide", issue 10): the loader now provides `setenv putenv freopen setvbuf strncat`; the memory-clash error names the blocker; portable mode keeps saves in `albw-data` too |
| [v0.2.8](https://github.com/spacestate1/albw-native/releases/tag/v0.2.8) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | Esc > File > Save set: switch between folders of save files (speed runs), with a backup |
| [v0.2.7](https://github.com/spacestate1/albw-native/releases/tag/v0.2.7) | 2026-11-22 | Linux AppImage, Windows zip (experimental) | Esc menu: Help (copy log, open log folder, report a problem), About (version, build time), Debug > Logging; version in the AppImage file name (issue 9); error dialogs copy the log |
| [v0.2.6](https://github.com/spacestate1/albw-native/releases/tag/v0.2.6) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | Steam Deck Game Mode launch fixes (issue 8, untested on a Deck); Windows: error and log boxes, software-renderer warning, `--software-gl` / `--console`, retry on memory clash (issue 7, untested on real Windows); NVIDIA hybrid GPU; portable mode |
| [v0.2.5](https://github.com/spacestate1/albw-native/releases/tag/v0.2.5) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | merged Link no longer stuck at corner edges; crash past corners fixed |
| [v0.2.4](https://github.com/spacestate1/albw-native/releases/tag/v0.2.4) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | merged camera at corners, corner wall search, float-bit tests (10 functions) |
| [v0.2.3](https://github.com/spacestate1/albw-native/releases/tag/v0.2.3) | 2026-11-21 | Linux AppImage, Windows zip (experimental) | merged-wall camera and crash at wall ends, dungeon map cursor, effect sort, stub review |
| [v0.2.2](https://github.com/spacestate1/albw-native/releases/tag/v0.2.2) | 2026-11-20 | Linux AppImage, Windows zip (experimental) | bell warp crash, bell selectable in single-screen mode, x87 stack guard |
| [v0.2.1](https://github.com/spacestate1/albw-native/releases/tag/v0.2.1) | 2026-11-20 | Linux AppImage, Windows zip (experimental) | Windows build added; same Linux game as v0.2.0 |
| [v0.2.0](https://github.com/spacestate1/albw-native/releases/tag/v0.2.0) | 2026-11-20 | Linux AppImage | Eastern Palace boss, wall merging, square glows fixed |
| [v0.1.0](https://github.com/spacestate1/albw-native/releases/tag/v0.1.0) | 2026-11-19 | – | first tagged build |

Needs the decrypted European ROM:
`0487 - Legend of Zelda, The - A Link Between Worlds (Europe) (En,Fr,De,Es,It) Decrypted.3ds`
(748,580,864 bytes, SHA-1 `4d2da91fa0edef9eef07e471527461396cc3faf2`). The USA
release (`CTR-P-BZLE`) also works to play: its assets match, so the EU-built game only has to load the
`US` / `US_<language>` folders (`native/sdk/rom_region.c`). Building needs the EU ROM. Japan: not supported.

## Platform summary

- **Linux (x86-64 AppImage & source build):** Fully playable through the game. Since v0.4.1 the
  AppImage ships SDL3 with both Wayland and X11 backends, falls back automatically from Wayland to
  X11 (issue #81), and keeps GL function pointers hidden from `.dynsym` so Steam's overlay works in
  Steam Deck Game Mode and Desktop Mode (issue #82).
- **Windows (`ALBW-windows-v<version>.zip`; `-experimental.zip` up to v0.6.1):** Fully playable on Windows
  10 / 11 hardware (NVIDIA and AMD GPUs verified); the final post-boss cutscene crash (issue #69)
  was fixed in v0.5.0. Earlier Windows boot/thread/save-state/pread/memory-reservation
  issues are all resolved; includes opt-in one-click updates (`Esc > Support`), dual-motor rumble,
  HD texture packs, RecompLauncher support, and a Mesa software fallback for systems without OpenGL
  3.3. Save states do not transfer between Linux and Windows builds; in-game saves do.
- **ARM Linux (32-bit `armhf`, AYN Thor):** Source build and bundle (`tools/make_armhf_bundle.sh`),
  including gamescope DRM-lease bottom-panel support on the Thor.
- **Android (32-bit `armeabi-v7a`):** Source build (`packaging/android/build_apk.sh`);
  prebuilt APK again since v0.6.1 (none in v0.3.0–v0.5.0).

## What works

- Boot, title (authentic two-tone floating ALBW prompt), file select (including Rename), in-game
  saving and loading, atomic writes, and save states (`F6` / `F7`; same-build guaranteed, cross-build best-effort since v0.5.0) with dual-screen
  preview thumbnails and automatic RomFS metadata repair on load.
- Full story playthrough: Hyrule and Lorule overworlds, houses, items (all 12 Y/X items, rods,
  bottles, Pegasus Boots, bell, hint glasses), enemies, combat, wall merging ([native/PAINTING.md](native/PAINTING.md)),
  dungeons, the final boss and the post-boss cutscenes (issue #69 fixed in v0.5.0).
- **Rebuilt MTSDF pause menu (v0.4.0):** 6 sections (`File`, `Display`, `Screens`, `Controls`,
  `Support`, `Advanced`), responsive Desktop / Handheld / Compact layouts, live preview & zoom
  guide, settings search (`/` / `Ctrl+F`), modified/reset indicators, binding conflict highlights,
  unified OSD toasts, `Show FPS` pill, and Startup Shader Prewarm card.
- **Controls, audio & QoL:** Dual-motor controller rumble (20 cues, strength / sustain / low-HP
  heartbeat), RGB controller LED cues, Left Shift walk & per-action hold-to-toggle, master volume &
  live audio device switcher, background pause/mute/input, colour-vision filters (protanopia /
  deuteranopia / tritanopia), input record/replay (`ALBW_RECORD` / `ALBW_REPLAY`), and local
  redacted bug-report bundles (`Esc > Support > Create bug report`).
- **Graphics & pacing:** Specialized fragment programs + binary program cache + startup prewarm,
  single-clock 60 Hz frame pacing with high-refresh/VRR support, widescreen 16:9 (`F10`), zoom-out
  (100–200 %) with neighbouring overworld terrain ([native/NEIGHBOUR_TERRAIN.md](native/NEIGHBOUR_TERRAIN.md)),
  Brightness & Contrast sliders, per-element PICA fog (Swamp Palace, Lorule caves, Lorule Castle 5F),
  and RomFS loose-file overrides.
- **Single-screen mode (`F9`):** Equipped item icons on top screen
  (`Esc > Screens > Corner X/Y/B HUD items`), file select / cutscene handling, `Tab` / right-stick
  click bottom menu with the game's own cursor, quick item strip on ZL / ZR, Start opens Items
  (`Esc > Screens > Open Items with`) and Select the Pause menu.
- **Saves:** automatic backups in `save/backup/` and repair of a damaged file (since v0.6.2).
- **Language:** `Esc > File > Game language` (or `language` in `layout.cfg`, or `ALBW_LANGUAGE`),
  defaulting to the system locale (EN / FR / DE / IT / ES), plus Arabic.

## Windows loader notes

`windows/build_windows.sh` (run on Linux) → `build/windows-release/` and `build/ALBW-windows.zip`.
`ALBW.exe` (`windows/loader.c`) spawns a suspended child to reserve fixed 3DS/ELF address ranges
before system DLLs load (`launch_reserved`, fallback `ALBW_NO_LAUNCHER=1`), maps the Linux i386
ELF, patches stack-canary `%gs` reads, binds `SDL3.dll`, static zlib, and `lx_*` POSIX/pthread
shims (including FLS thread-exit destructors, atomic `pread`, WaitOnAddress mutexes/condvars, and
pinned TLS for save states), and runs the game. Details: [windows/README.md](windows/README.md).

- Exports `NvOptimusEnablement` and `AmdPowerXpressRequestHighPerformance` for hybrid-GPU laptops.
- Linked with `--image-base,0x02000000 --dynamicbase --nxcompat --large-address-aware` so ASLR
  stays clear of the `0x00100000..0x007FFFFF` 3DS code range, and `--stack=0x200000,0x20000` (128 KB
  initial commit) so large Linux stack frames do not skip Windows stack-guard pages.
- Bundled Mesa fallback (`mesa/`) selects `GALLIUM_DRIVER=softpipe` when no D3D12 hardware adapter
  is present (no-GPU VMs / Remote Desktop) and keeps Mesa's D3D12 path when a hardware adapter
  exists.
- CLI flags handled by `ALBW.exe`: `--software-gl`, `--system-gl`, `--console`, and `--rom <file>`.
- Built-in opt-in one-click updater with SHA-256 verification and rollback (v0.3.0).

## Texture packs (issues #1 and #4)

Citra / Azahar-format replacement textures work (`native/render/texpack.c`, `cityhash.c`; hook in
`tex_upload`, `render.c`). A texture is found by
`tex1_<w>x<h>_<CityHash64 of its raw bytes>_<PICA format>_mip0.png` (the new hash,
`"use_new_hash": true`; old-hash packs are refused with a log line). Verified in gameplay with
Henriko Magnifico's ALBW 4K / 1080p packs on Linux and Windows (auto-discovered under
`texture-pack\` next to `ALBW.exe`). Since v0.3.0 PNG decoding runs asynchronously on a background
worker thread (`texpack_request` / `texpack_poll`) so loading high-res textures does not stall the
render thread; mip levels are generated, textures larger than `GL_MAX_TEXTURE_SIZE` are skipped,
and `ALBW_TEXPACK_MAX` caps upload dimensions for lower-VRAM GPUs. Not done: textures drawn by the
game at run time (as in Citra), old-hash packs, stereoscopic 3D (issue #1), and an explicit VRAM
memory budget for the full 4K pack.

## Open issues

See [ISSUES_TRIAGE.md](ISSUES_TRIAGE.md) for the full GitHub issue table. Active bugs as of v0.6.2:

| Ref | Issue | Notes |
|---|---|---|
| #75 | Dungeon map floor selector labels (`5F`, `4F`, `3F`, …) blank on bottom screen | Button frames and Link's head icon draw, text labels missing (verified vs Azahar) |
| #68 | Fairy revive / death blackout circle blanks out the whole screen | Circle closes too far instead of leaving Link visible |
| #63 | Water entry / exit splash sound effects cut off short | Audio / SFX |
| #70 | Misc graphical bugs | Buzz Blobs visible underground before pop-out; cut signs/scarecrow vanish abruptly; intermittent Item/Gear button rupee-digit glitch; corner merge split; Lorule fissure invert effect; cracks not shown on the map |
| #74 | PICA fog follow-ups from PR #73 | `003CBF44` init-time default `gr` block raw fog-off pair & multi-LUT save-state registry |
| – | **Paused:** merged (painting) camera looks from behind on Tower of Hera floating block `+x` face (6F) | Camera yaw ~`0xC0000000` vs expected ~`0x40000000`; suspects `0034D780`, `0066FA50`, `0034F96C` |
| – | Fire Rod ball still dark olive instead of orange (Tornado Rod fixed in v0.2.24, BOOT_LOG 202) | Needs a Fire Rod save state |
| – | Misc older visual/scene items | Dust effect leaving Link's house, graveyard gravestone occlusion, rods on bushes, sage pink aura, slot 4 close-up, dream nebula / stripe PTCL programs (see [MISSING.md](MISSING.md)) |

Open feature requests: stereoscopic 3D (#1), ARM64 Linux / iOS (#2, #64), 120+ FPS (#3), launcher
window (#6), ultrawide 21:9 / 32:9 (#22), cheats (#28), compressed ROMs (#32), saturation slider
(#40), hide HUD hearts/energy for OLED (#65).

Not bugs, but old save states: states saved by much older builds can carry stale data; playing from
an in-game save fixes it.

## Working notes

- **Host test suite (no ROM required):** `bash tools/run_host_tests.sh` (or
  `ALBW_HOST_TESTS_NO_32BIT=1 bash tools/run_host_tests.sh` on hosts without multilib). Runs 13
  standalone / compile / regression suites (including raw ARM pointer tripwire, `.gitattributes` LF
  check, `gen_ssmap` / `gen_stubs` checks, GL `.dynsym` export + `LD_PRELOAD` interposition test
  for #82, SDL3 video-driver retry test for #81, render/platform/layout/savestate tests, and
  `native/{core,framework,gameplay,hot,refs/lms}` tests) plus 2 optional differential tests when
  `build/decomp/shared/include` and commit `fed0c5f3` are present.
- **Check a release before publishing it:**
  - `windows/build_windows.sh` enforces that every undefined non-weak dynamic symbol in
    `build/win/albw` is provided by `windows/loader.c` or `SDL3.dll` (`imports, all provided`).
  - `tools/link.sh` enforces zero `ALBW_*`/`albw_*` tripwire stubs, zero exported `gl*`/`egl*`/`glX*`
    symbols in `.dynsym` (#82), strict `.ssmap` generation, and duplicate/collision-free
    `never_blocks[]` entries.
  - `tools/make_release_appimage.sh` runs in an Ubuntu 22.04 container (`podman`/`docker`, override
    `ALBW_CONTAINER=<path>`), verifies SDL3 has both `wayland` and `x11` drivers plus PulseAudio
    (#81), checks zero GL `.dynsym` exports (#82), and enforces glibc ceilings (`<= 2.34` game,
    `<= 2.35` SDL3).
- **Reproducing Steam Deck Game Mode without a Deck:** an Arch Linux container (`podman`, SteamOS is
  Arch) with `[multilib]` enabled, `xorg-xwayland` and `lib32-mesa lib32-libx11 ...`, running the
  extracted AppImage with `GAMESCOPE_WAYLAND_DISPLAY` set against a plain Xwayland.
- **Build:** `./build.sh` (first time with the ROM path). Relink only:
  `ALBW_FCONV_INTERIM=0 ALBW_JOBS=2 tools/link.sh`.
- **Experiments go to a separate binary:** `ALBW_LINK_OUT=build/albw-dbg tools/link.sh` so an active
  play session's `build/albw` is not overwritten mid-session.
- **Save-state compatibility:** same-build save / load is required; loading a state made by another
  build is best-effort since v0.5.0 (PR #96). See [AGENTS.md](AGENTS.md) and [native/SAVESTATES.md](native/SAVESTATES.md).
- **Test harness:** `ALBW_ROUTE="at 60;load N;..."` (`load` is 0-based: user slot N = `load N-1`),
  `SDL_VIDEO_DRIVER=offscreen`, `ALBW_SHOT=<frames>` + `ALBW_SHOT_DIR`, `ALBW_KEEP_AFTER_SCANOUT=1`,
  `ALBW_RECORD` / `ALBW_REPLAY` (they do not capture the item strip or the bottom menu: README).
- **Releases:** bump `VERSION`, commit, then build `tools/make_release_appimage.sh` (podman/docker,
  Ubuntu 22.04 container) and `ALBW_JOBS=2 bash windows/build_windows.sh` (→ `build/ALBW-windows.zip`);
  optional Android APK via `ALBW_JOBS=2 packaging/android/build_apk.sh`; copy artifacts into
  `build/release/` with the version in the name; push, tag, `gh release create`.
- **`./run.sh` does not relink:** it notes when sources are newer; `./run.sh --link` relinks. Check
  `pgrep -a albw` before relinking `build/albw`.
- **Speedrun save sets** (`Hyrule`, `IceThiefDesert`, `SkullSwampDark`, `TurtleLCastle`) are in
  `~/.local/share/albw-port/save-sets/` (copied from `fixtures/il_saves`): `Esc > File > Save folder`.

## Next steps

1. Fix open gameplay, controller-UI, audio, and render bugs (#75 blank floor labels, #68 fairy-revive blackout, #63 splash SFX, #70 misc
   graphical bugs, #74 PICA fog follow-ups).
3. Resume the paused Tower of Hera floating-block merge camera and remaining lost-stack-store /
   visual polish items.
4. Evaluate top open feature requests (#65 HUD hide, #40 saturation,
   #22 ultrawide, #3 120+ FPS, #2 / #64 ARM64).
