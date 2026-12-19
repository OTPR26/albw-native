# A Link Between Worlds – native PC port

A native build of *The Legend of Zelda: A Link Between Worlds* (Nintendo 3DS) for Linux, Windows
and Android (plus an experimental 32-bit ARM Linux build), made from decompiled game code (based on
[albw-decomp-ai](https://github.com/7akeem0/albw-decomp-ai): see [Credits](#credits)). The game
logic runs as real C on your PC; graphics, sound, input and files are rewritten with SDL3 + OpenGL.
No emulator.

<p align="center"><img src="docs/screenshots/title.png" alt="Title screen running in the port (top and bottom screen)" width="400"></p>

**Work in progress.** Playable through the final boss on Linux and Windows, with a few remaining
bugs (including two known crashes in the final post-boss cutscenes; the credits and post-credits
scene still play). See [Status](#status) and [STATUS.md](STATUS.md).

## You need your own game

No game data is included: no ROM, keys, assets or saves. You need a **decrypted dump of the
European release** (or the American one, below) that you made yourself:

```
0487 - Legend of Zelda, The - A Link Between Worlds (Europe) (En,Fr,De,Es,It) Decrypted.3ds
```

| | |
|---|---|
| Size | 748,580,864 bytes |
| SHA-1 | `4d2da91fa0edef9eef07e471527461396cc3faf2` |
| `.code` SHA-1 (what the build checks) | `2aeee593a695f2ce1196b844026567f227472f0b` |

The file name itself does not matter (a renamed file works); the contents must match.

**The American (USA) release also works to play** (`CTR-P-BZLE`, decrypted): the game code stays the
European one, and everything else is read from the USA ROM, with its English, French or Spanish text.
Save states are tied to the release they were saved with; regular saves are not. Building from source
still needs the European ROM. The Japanese release does not work.
Each release keeps its own save states, whichever launcher you use (Windows, AppImage, Android, `./run.sh`):
the game picks the folder from the ROM it detects. The European ROM's states stay in
`~/.local/share/albw-port/states` (where every earlier version kept them), the American ROM's go to
`~/.local/share/albw-port/states-usa`, made at the first save state. On Windows that is under
`%USERPROFILE%`, on Android in the app's data folder, and in portable mode (below) inside the portable
folder. `ALBW_STATE_DIR` still overrides both.
With `./run.sh`, put the American ROM's path in `~/.config/albw-port/rom_path_usa`: it is then played
by default (`./run.sh --eu` plays the European one from `rom_path`, `./run.sh --usa` the American one).
On Windows, `ALBW.exe --rom path\to\usa.3ds` always plays that file. Otherwise a ROM chosen earlier in the
file dialog (saved in `%USERPROFILE%\.config\albw-port\rom_path`) comes first; without one, `ALBW.exe` looks in
its `roms\` folder and next to it and takes a verified dump with the European dump's size (748,580,864 bytes),
else the first verified dump it finds, else an image without a product code. With both releases there, that is
the European one, unless the American dump has the same size (then the first one found): to play the American
one, use `--rom`, or keep only the American file there (and delete `rom_path` if it names the European one).

## Play

### Linux: download (easiest)

1. Download `ALBW-native-v<version>-x86_64.AppImage` from the [latest release](https://github.com/spacestate1/albw-native/releases/latest).
2. `chmod +x ALBW-native-*.AppImage`
3. `./ALBW-native-*.AppImage --rom /path/to/your/game.3ds` (the path is remembered; started
   from a file manager, it asks with a file dialog).

Runs on Ubuntu 22.04 / 24.04, Debian 12+, Fedora, Arch, SteamOS and similar (x86-64), on both
Wayland and X11 (with automatic Wayland -> X11 fallback since v0.4.1). It needs the system's 32-bit
C library and OpenGL driver; if they are missing, it tells you what to install.
No FUSE? Add `--appimage-extract-and-run`.

### Linux: build from source

```
git clone https://github.com/spacestate1/albw-native.git
cd albw-native
./build.sh /path/to/your/game.3ds
./run.sh
```

`build.sh` installs what it needs (asks for sudo), reads the game code from your ROM and compiles
(the first build takes a while: about 26,000 files). Fedora, Ubuntu, Mint, Debian, Arch (enable
`[multilib]`), openSUSE; it needs clang 19 or newer (installed automatically where the distribution
has it; Ubuntu 22.04 / Mint 21: get one from [apt.llvm.org](https://apt.llvm.org)). Rebuild later
with `./build.sh`.

### Windows

1. Download `ALBW-windows-v<version>.zip` from the [latest release](https://github.com/spacestate1/albw-native/releases/latest)
   and unzip it (keep all files in the folder together).
2. Put your decrypted European (or American) `.3ds` in the `roms\` folder (or next to `ALBW.exe`, or pick it in
   the file dialog on first start).
3. Double-click `ALBW.exe` (or start with `ALBW.exe --rom path\to\game.3ds`).

The Windows build is fully playable on Windows 10 / 11 hardware (releases up to v0.6.1 named the
package `-experimental.zip`). It includes dual-motor
controller rumble, HD texture-pack support, RecompLauncher metadata (`recomplauncher.json`), a
one-click updater in `Esc > Support` ([Updates](#updates)), and a bundled Mesa software OpenGL fallback for systems
without an OpenGL 3.3 driver.

To cross-build it from Linux after `./build.sh`: `bash windows/build_windows.sh` produces
`build/ALBW-windows.zip`. How the loader works: [windows/README.md](windows/README.md).

### Steam Deck

In desktop mode, `./build.sh /path/to/game.3ds` builds inside distrobox and makes
`build/ALBW-native-x86_64.AppImage` (or copy the release AppImage over). Add it to Steam as a
non-Steam game to play in Game Mode or Desktop Mode (use v0.4.1 or newer: v0.4.1 fixes both the
Steam Desktop Mode overlay crash, issue #82, and Wayland/X11 startup fallback, issue #81; earlier
AppImages before v0.2.19 also needed `APPIMAGE_EXTRACT_AND_RUN=1 %command%` or no Steam Linux
Runtime compatibility tool).
L3 (or Guide) opens the game's menu; the mouse cursor hides while the controller is in use.

### ARM Linux (32-bit ARM build, AYN Thor)

The game code keeps the 3DS's 32-bit memory layout, so on ARM it is built as a 32-bit ARM program
(ARMv8 in AArch32). It runs on 64-bit ARM Linux systems whose CPU and kernel run 32-bit programs (the
AYN Thor under Armada: cores 0-2 and 5-6, `allow_mismatched_32bit_el0`). Build it on a 32-bit ARM
system or container (Arch Linux ARM armv7: `clang lld llvm python sdl3 mesa libglvnd`), then
`python3 tools/build_decomp.py --snapshot decomp --arch armhf` and `ALBW_ARCH=armhf tools/link.sh`.
`tools/make_armhf_bundle.sh` packs the program with its own loader and libraries
(`build/albw-armhf.tar.gz`). Start it with `albw.sh --rom /path/to/game.3ds`.

In Armada's Game Mode the top screen fills the display and the bottom screen goes on the Thor's
bottom panel (leased from gamescope), with its touchscreen. `ALBW_DRM_LEASE=<connector>|auto` and
`ALBW_TOUCH_DEVICE=/dev/input/eventN` set this by hand. `albw.sh` sets both from Armada's device
profile.

### Android

Prebuilt Android APKs are not included in v0.3.0–v0.4.1 releases (the last prebuilt
`ALBW-native-v0.2.32-armeabi-v7a.apk` is on the
[v0.2.32 release](https://github.com/spacestate1/albw-native/releases/tag/v0.2.32)). To build a
current APK from source, run `packaging/android/build_apk.sh` after
`python3 tools/build_decomp.py --snapshot decomp --arch android` (needs the Android SDK and NDK).

The default APK requires 32-bit app support. For ARM64-only devices such as the Odin 3 Portal,
follow the [experimental ARM64 build instructions](tools/arm64/README.md). The ARM64 build
uses a separate compiler target and produces `build/ALBW-native-arm64-v8a.apk`.

On first start, choose your decrypted `.3ds` (see [You need your own game](#you-need-your-own-game)). It is
copied into the app once. An APK built from current source takes the European or the American game. The
v0.2.32 APK takes only the European one: it rejects the American game and deletes the copy it made.
On-screen buttons sit below the screens (configurable under
`Esc > Screens > On-screen controls`: On / Auto / Off, plus `Second display` for dual-display
handhelds such as the AYN Thor); MENU opens the same menu as Esc on PC. In single-screen mode in
landscape, the SCREEN button under R does what Tab does on PC (see Single-screen mode below), so the
bottom screen stays in reach without a controller. In-game saves carry over
between versions; save states do not.

## Controls & pause menu

In the Android pause menu, open **Controls → Target device**. A connected controller
is selected automatically. **Button layout** switches between Nintendo (A right),
Xbox (A below), and Labels (as reported by the controller). The menu follows that
layout. Select an action and press a physical button to rebind it. Manual bindings
take priority over layout presets. Android Back cancels a pending rebind.

Keyboard (rebind anything in `Esc > Controls`); controllers work too, with the buttons where they
are on a 3DS, plus dual-motor rumble (20 cues, strength / sustain / opt-in low-HP heartbeat in
`Esc > Controls`) and RGB controller light cues on supported pads.

| 3DS | Key | | 3DS | Key |
|---|---|---|---|---|
| Circle pad | arrow keys | | L / R | Q / W |
| A | X | | Start | Enter |
| B | Z | | Select | Right Shift / Backspace |
| X | S | | D-pad | I J K L |
| Y | A | | Walk (hold) | Left Shift (30–90 % speed in `Esc > Controls`) |
| Touch screen | mouse on the bottom screen | | Hold-to-toggle | `T` (or right-stick click) on a binding row |

While standing or walking in the field, tap **ZL / L2** (keyboard **E**) or **ZR / R2**
(keyboard **R**) to pause and open the item strip. Tap up or down on the D-pad or
left stick to scroll.
Press **X** (keyboard **S**, requires the Pouch) or **Y** (keyboard **A**) to
equip the centre item on that button. Press **B** or either trigger to cancel.
The centre item shows **Y** alone until you have the Pouch, then **X** above **Y**.
The game's **A** button and a locked **X** sound a warning and leave the strip open.
The Items slider controls the list. Change bindings in Esc > Controls.
An `input.cfg` saved by an earlier version keeps ZL / ZR unbound (`ZL = none`), and E / R are
left off ZL / ZR when another binding already uses them: bind them in Esc > Controls, or use
the row's quick reset.

| Key | Action |
|---|---|
| Esc / F1 (controller: L3 or Guide) | pause menu (`File`, `Display`, `Screens`, `Controls`, `Support`, `Advanced`), with live preview, save-state thumbnails, search (`/` or `Ctrl+F`), and quick reset (`Backspace`, Pad-`X`, or clicking the row's `R` badge) |
| F2 / F3 | cycle screen layout preset / open interactive layout editor (joined window) |
| F4 | swap top and bottom screens (joined window) |
| F5 | one window or two windows |
| F6 / F7 / F8 (`Shift+F8`) | save state / load state / next (previous) slot (10 slots, with dual-screen previews in `Esc > File`) |
| F9 | single-screen mode on / off |
| F10 | widescreen top screen (16:9 wider view, not stretched) |
| F11 / Alt+Enter | toggle fullscreen |
| PageDown / PageUp | zoom out / back in (100–200 %): the top screen shows more of the world (also `Ctrl` + mouse wheel, and `Esc > Display > Camera zoom out` with live preview via `P`); on the overworld the neighbouring areas' landscape is drawn past the area's edge ([how](native/NEIGHBOUR_TERRAIN.md)) |
| F12 | screenshot |

### Pause menu sections

Since v0.4.0 the Esc menu is a scalable, responsive interface grouped into six sections:

- **File**: Resume, Save-state slot / Save / Load (with dual-screen preview thumbnails), Save
  folder (save sets), Language, Reset game, Quit.
- **Display**: Fullscreen, Resolution (1x–8x), Widescreen, Zoom & Live Zoom Preview (`P`),
  Brightness, Contrast, Colour vision (Protanopia / Deuteranopia / Tritanopia), Filter, Integer
  scale, VSync (`Auto | On | Off`, single-clock 60 Hz pacing for high-refresh/VRR displays), Frame
  rate (`60 Hz | 120 Hz`, [below](#120-hz-frame-rate-experimental)), Menu UI Scale, Pause menu layout.
  VSync `Auto` waits k refreshes per frame on a k x 60 Hz display (60, 120, 180, 240 Hz) and uses no
  vsync plus the 60 Hz pacer at other rates (144, 165 Hz). On Windows it waits at most one refresh: at
  120 / 180 / 240 Hz it runs like `On` (one refresh per swap plus the 60 Hz pacer), because a longer wait
  can be stretched by a VRR display and slow the game. There, when a frame's swap comes back after its
  60 Hz slot, the next frame starts at once instead of waiting for the slot after, so a slower PC (10-16
  ms a frame) whose driver holds each swap to the next refresh stays near 60 fps rather than 30.
  `ALBW_PACE_LATE_NOW=0` turns that off. While frame rate 120 runs, it asks one plain refresh per
  picture itself, with VSync `Auto` or `On` ([below](#120-hz-frame-rate-experimental)).
- **Screens**: Windows (one / two), Single-screen mode, Open Items with and Corner X/Y/B HUD items (when single-screen
  mode is on), Layout preset, Swap screens, Edit layout (plus On-screen controls and Second display
  on Android).
- **Controls**: Master volume, Audio playback device switcher (live), Target device (Keyboard /
  Controller), Reload `input.cfg`, Rumble strength / sustain / low-HP heartbeat, Controller light,
  Walk speed, Reset bindings, and per-action rebinding with crimson conflict highlights and
  hold-to-toggle.
- **Support**: Update now / Get from GitHub, Remind me later, Skip (while an update is out), Update
  status, Auto check for updates ([Updates](#updates)), Copy diagnostic log,
  Open log folder, Create bug report (local redacted bundle), Version / build info.
- **Advanced**: Background pause / mute / controller input, Prewarm shaders (`At startup | In game`),
  Show FPS (`Off | Overlay | Title`), Emulation speed, Logging, Particles, Fog, and Warp / Spawn
  enemy debug tools.

### 120 Hz frame rate (experimental)

`Esc > Display > Frame rate` switches between `60 Hz` (the default) and `120 Hz`. It is saved as
`frame_rate 60 | 120` in `layout.cfg`; `ALBW_FPS=120` (or `60`) overrides it for one run.

The game itself always runs at 60 frames a second. At 120 Hz every game frame is shown twice: first a
picture halfway between the previous frame and this one, then the frame itself, one 120 Hz refresh
later. The in-between picture is drawn by replaying the frame's draws with interpolated positions; it
changes nothing in the game itself (save states and recorded inputs behave as at 60 Hz). A change
starts to show in the in-between picture and is complete one refresh (about 8 ms) later.

What to expect:

- **Smoother:** the camera, animated characters (Link, enemies, NPCs: their poses are blended joint by
  joint), and objects that move as a whole (props, platforms, carried items, most scenery motion). Lights
  follow the camera. A character whose pose jumps (a teleport, a cut in its animation) shows the game frame
  for that frame instead.
- **Still 60 Hz:** particles and some texture animation (flowing water, scrolling surfaces) update once per
  game frame for now.
- **Needs** a display running at about 120 Hz (119.88 or 120) with VSync `Auto` or `On`, and the
  desktop (SDL) build; not on Android. Elsewhere (60, 144 or 240 Hz, VSync off, Debug > Speed other
  than 100 %, two windows on Wayland) the setting stays saved but the game paces at 60 Hz as usual; the menu shows
  `120 Hz (inactive)`. If the display cannot show two pictures a frame in time, the game shows each frame
  once (60 Hz) for a few seconds and tries again (`120 Hz (60 for now)`); the game itself keeps its 60 frames a second, as with frame rate 60.
  The slow frames of an area load do not count against it.
- **Show FPS** reads `60.0 FPS | 120 Hz` while it runs: the game's frames a second, then the pictures the game presents a second
  (the in-between ones too; what the compositor or display then skips, if anything, is not measured). `| 60 Hz` means
  each frame is presented once for now.
- It costs some CPU and GPU time per frame (the capture and one replay). The 60 Hz default costs nothing.

For smoothing of the whole picture, including particles, external frame generation works
on top of the 60 Hz game: for example Lossless Scaling (Windows), AMD Fluid Motion Frames (AFMF) or
NVIDIA Smooth Motion, where your GPU and driver support them. Those generate the in-between pictures
from the finished image, with their own trade-offs (added latency, artefacts around moving edges).

### Single-screen mode

One window shows one screen at a time – handy on a laptop, TV or the Steam Deck. Turn it on with
**F9** (or `Esc > Screens`).

- Click the **right stick** or press **Tab** to open the bottom menu over the game.
  This also works in joined and separate windows. Press it again or use **B** to go back.
  With Android's on-screen controls in landscape, the **SCREEN** button under R does the same in
  this mode.
- Use the **D-pad** or **left stick** to move and **A** to confirm. Hold **A** on the
  world switch once unlocked. Use **A** on a floor or scroll arrow in a dungeon.
  In Items, **A** assigns to **Y**. **X**
  still assigns directly, and so does **Y** outside single-screen mode. In Gear, **A** shows the selected equipment description again.
- During a tutorial or event, use the same **right stick** click or **Tab** to see
  a requested touch button. The event keeps running. Press **A** on the button
  and release it. Close the overlay to resume normal dialogue controls.
- **Start** opens the Items menu and pauses the game; **Start** or **B** closes it. **Select** opens the
  game's own pause menu. To have Start open the pause menu instead, set
  `Esc > Screens > Open Items with` to `Tab / right stick`.
- In Items, **A** sets the selected item to Y (and **X** to X, once you have the pouch). **Y** shows the item's
  description; **Y**, **B** or a tap / click puts it away (the tap does not reach the page under it). In Gear,
  **A** or **Y** shows it. It does not come up while a touch or click is already held on the menu: let go first.
  The buttons are listed below the menu by their 3DS names, as in the game's own prompts; the table under
  Controls & pause menu shows the default keys, and `Esc > Controls` your own bindings.
- While Items, the Map or Gear is open, **L** and **R** turn to the next page: Items, Map, Gear. The game is
  paused on each page and runs for a moment in between.
- In cutscenes **Start** goes to the game. In the opening, press
  **Start** to reveal Skip, then **Tab** or the **right stick** and **A** to tap it.
  Some demos have just the Skip button and no separate cursor.
- At the file select the save list (bottom screen) is shown by itself; the game switches back to
  the top screen when you start playing.
- During play, your equipped items (X, Y and B) are shown as small round icons in the bottom-right
  corner of the top screen, next to the A-button prompt. They are hidden in cutscenes and dialogue. Turn this off with
  `Esc > Screens > Corner X/Y/B HUD items`.

Saves and save states live in `~/.local/share/albw-port/`, settings in `~/.config/albw-port/`
(on Windows: `%USERPROFILE%\.local\share\albw-port\` and `%USERPROFILE%\.config\albw-port\`). Save
states are in `states/` (European ROM) and `states-usa/` (American ROM).

The port keeps copies of your saves in `save/backup/`: `latest` is the last complete save, and
`auto-01` (newest) to `auto-10` are the saves found when the game started. A damaged or missing save
file is put back from there by itself; with no copy of it, that slot becomes empty and the others are
kept. To go back by hand, close the game and copy the four `.bin` files from one of these folders
into `save/savedata/`.

### Language

The European game has English, French, German, Italian and Spanish text, all in your ROM (the American
one has English, French and Spanish; German, Italian and Arabic fall back to English). By default
the game follows your computer's language (English for any other). To choose: `Esc > File >
Game language`, use left/right, then choose Restart (Enter or A). Unsaved progress will be lost.
Esc or B cancels. The same setting is the `language`
line in `layout.cfg` (`system`, `en`, `fr`, `de`, `it`, `es`, `ar`, `pt`, `zh`). The environment variable
`ALBW_LANGUAGE` overrides it with a language code such as `ar` or a numeric 3DS code from 0 to 11.

Choose **Arabic** explicitly. At startup the port combines the translation,
font and title artwork with the European ROM in memory. No separate mod or installation is needed.
The 29 translated archives take precedence over loose files at those paths while Arabic is active.
If the ROM does not match the supported archives, the port logs a warning and falls back to English.
Use the same Arabic setting when loading a save state. Regular game saves can change languages.

**Portuguese (Brazil)** and **Simplified Chinese** use fan translations that are not included: they are
their makers' work, so you add the files yourself. Put them in the folder below, then choose the language
in the menu. Both work with the European and the American ROM.

| Language | Translation | Folder in `~/.local/share/albw-port/` | What to put there |
|---|---|---|---|
| Portuguese | [JumpManClub Brasil](https://www.jumpmanclubbrasil.com.br/) and Ryuzaki_MrL, v1.0 | `portuguese` | the `luma` folder from the download |
| Chinese | 3DS汉化吧 & ACG汉化组 ([#165](https://github.com/spacestate1/albw-native/issues/165)) | `chinese` | the `romfs` folder from the zip |

On Android the folders are in the app's data folder:
`Android/data/io.github.spacestate1.albwnative/files/.local/share/albw-port/portuguese` (or `chinese`). An APK
built from current source makes both when it starts. The v0.2.32 APK has neither language. Copy the files
there from a PC over USB, or with adb, for example:

```sh
adb push luma /sdcard/Android/data/io.github.spacestate1.albwnative/files/.local/share/albw-port/portuguese/
```

On Android 11 and later the phone's own Files app can't open `Android/data`, so use a PC.

Without the files the game starts in English and the log says why. While one of these is on, the `romfs`
override folder is not used, and save states made with it need the same language to load.
Replacing these files while the game is running isn't supported: quit first. Save states made after a replacement in
the same session may be refused or not match.

Set `ALBW_ARABIC_TRACE=1` to log archive sizes, pane dimensions, wrap decisions and line widths.

**Portable mode:** create a folder named `albw-data` next to the AppImage (or `ALBW.exe`) and
everything – saves, save states, settings, screenshots, logs – is kept in it. Or start with
`ALBW_DATA_DIR=/any/folder`.

**Input recording and replay:** `ALBW_RECORD=<file>` records frame-by-frame input (with periodic
position checkpoints); `ALBW_REPLAY=<file>` plays it back to reproduce runs or bugs. The controller's
item strip (ZL / ZR) and bottom menu (SCREEN: Tab, right-stick click, or the Android SCREEN button)
are not fully recorded: they act on the game directly before the input is recorded, and a replay
does not run them, so a replay of a run that uses them diverges from that point. The log warns about this when a
recording starts, and again the first time either is used during one.

**Performance numbers in the log:** `albw.log` gets a `perf:` line with frame-time statistics from 10 s
windows (fps, p50 / p95 / p99 frame time, 1% low, the worst frame and its cause, slow and late frames). It
is printed for the first window, after a pause, when frames ran late or the fps changed, and at least once a
minute; on exit a `perf: total` line covers the whole session. `ALBW_PERF=2` prints every window,
`ALBW_PERF=0` none; `ALBW_PERF_INTERVAL=<seconds>` changes the window. `ALBW_FRAME_MS=<ms>` prints a
`frame-ms:` breakdown of every frame longer than that (shader builds, texture uploads, texture-pack loads,
waits, swap, pacing). While either is on, each area change prints a
`perf: area <course:scene>-><course:scene> f=<frame>` marker. Details: [docs/specs/SPEC-perf-metrics.md](docs/specs/SPEC-perf-metrics.md).

**Laptops with NVIDIA + Intel / AMD graphics:** the game picks the NVIDIA GPU by itself (it needs the
32-bit NVIDIA OpenGL library: Arch `lib32-nvidia-utils`, Ubuntu / Debian `libnvidia-gl-<version>:i386`).
`ALBW_GPU=integrated` keeps the built-in GPU.

## Texture packs

On Android, open **Menu → Display → Azahar textures → Choose folder**. Select the shared
Azahar `load/textures` folder, its ALBW title-ID subfolder, or the directory with the
`tex1_..._mip0.png` files. Grant read access and restart the game. The app reads the
original files in place and remembers the folder. Select **Use default** to switch back
on the next launch. If you set `ALBW_TEXTURE_PACK` manually, that path takes precedence.

Replacement textures in the Citra / Azahar format work, for example
[Henriko Magnifico's 4K pack](https://www.henrikomagnifico.com/zelda-a-link-between-worlds-4k). Put
the pack in `~/.local/share/albw-port/texture-pack/` (Windows: a `texture-pack` folder next to
`ALBW.exe`), or point `ALBW_TEXTURE_PACK=<folder>` at it. The folder is the one with the
`tex1_..._mip0.png` files, or any folder above it (the pack zip's
`user/load/textures/00040000000EC300`). The pack must use the new hash (`"use_new_hash": true` in
its `pack.json`; the 4K pack does). Replacement textures decode asynchronously off the render thread
(since v0.3.0). `ALBW_TEXPACK_LOG=1` prints every lookup. A 4K pack needs a lot of video memory; the
1080p version is much lighter. `ALBW_TEXPACK_MAX=2048` (or 1024) shrinks the replacement textures to
that size for GPUs with little memory. Textures drawn by the game at run time are not replaced (as
in Citra). Stereoscopic 3D (issue #1) is not part of this.

## RomFS overrides

Loose files matching paths inside the European ROM's RomFS (for example translation patches or layout
edits) override the ROM's copies at start-up. Put them in `~/.local/share/albw-port/romfs/`
(portable / launcher mode: `<data>/share/albw-port/romfs/`), or point `ALBW_ROMFS_DIR=<folder>` at
the directory (for example `EU_English/FieldLight.szs` inside it; `US_English/...` with an American ROM). Only files that already exist in
the ROM's RomFS are replaced; `ALBW_FS_LOG=1` logs each matched override.

## Save sets (speed runs)

Keep several sets of save files and switch between them in the game. Make a folder `save-sets` next
to the game's `save` folder (`~/.local/share/albw-port/save-sets`) and put one folder per set in it
(for example `Hyrule`, `TurtleLCastle`), each holding `Save_0.bin` to `Save_2.bin` and
`SaveCommon.bin`. In the game press `Esc > File > Save folder` to pick one, then **Switch save
folder** and confirm **Apply save set & restart?**. The current save files are backed up to `save-backup/<time>/` (only when
they differ from the set), the set is copied in and the game restarts, so every attempt starts from
the same files.

## Debug tools

`Esc > Advanced` has the port's own test tools (the retail game has no debug menu):

- **Warp**: pick an area and a room, then **Warp now**. Link appears at the room's first entry point.
- **Enemy**: pick one of the enemies the current room has the data for, then **Spawn next to Link**.
- Logging, particles, fog, `Show FPS` (`Off | Overlay | Title`), and **Emulation speed**.

Warping and spawning can leave the story in an odd state: make a save state (F6) first, and do not
save the game afterwards on a file you care about.

## Updates

The AppImage and `ALBW.exe` ask GitHub for the latest release each time the game starts, in the
background: it never delays the start, and offline nothing happens. When a newer version is out, a
notice shows at the title screen for 12 seconds; open the menu while it shows (`Esc`, or L3 / Guide
on a controller) and you land on `Support`, which has:

- **Update to vX now** (asks once more before it quits the game): downloads the release, checks its
  SHA-256 against the one GitHub publishes for it, replaces the game (the old version is kept as
  `<AppImage name>.backup`, or `backup-<version>\` next to `ALBW.exe`) and starts the new version. If
  that does not start, the old one is put back and started. Offered when the game's folder is
  writable (not `Program Files`) and, on Linux, when the game runs from the AppImage file itself.
  In Steam Game Mode there is no progress window while it downloads (about 17 MB).
- **Get vX from GitHub** otherwise: opens the release page.
- **Remind me later** (the notice comes back after 24 hours) and **Skip vX** (no notice until a newer
  version is out; select it again to undo).

To turn the check off: `Esc > Support > Auto check for updates`, or the environment variable
`ALBW_NO_UPDATE_CHECK=1`. The request goes to `api.github.com` with the user agent
`albw-native/<version>` and, when the launcher can reuse GitHub's last answer (same game version; on
Linux also its saved release list), that answer's `ETag`, so an unchanged answer is not sent again;
nothing else from your computer. GitHub sees your IP
address, as with any download. The answer is kept in `update.cache` in the config folder, and on
Linux also in `update.release.json` (the release's download list, used to install it).

## Reporting a problem

Press `Esc` in the game, then **`Support > Create bug report`** to create a local bundle (logs,
changed settings, GPU info and screenshots of both screens, with your username and home path
redacted — nothing is uploaded), or **`Support > Copy diagnostic log`** and paste it (`Ctrl+V`)
into a new [issue](https://github.com/spacestate1/albw-native/issues/new). If the game stops with an
error before a window opens, the AppImage shows the end of the log in a dialog (and copies it where
`wl-copy` / `xclip` exist); on Windows the log is copied to the clipboard by itself. The log file:
`~/.local/state/albw-port/last-run.log` (AppImage, when not started from a terminal) or `albw.log`
(Windows). In Steam Game Mode, read the file from Desktop Mode. The log has no ROM data.

## Status

Working (as of **v0.4.1**): boot, title, file select, saving and loading, cross-build save states
with dual-screen thumbnails; the overworld (Hyrule and Lorule), houses, items, combat, wall merging,
and dungeons through the final boss on both Linux and Windows; HD texture packs, RomFS overrides,
dual-motor controller rumble, single-clock 60 Hz pacing, rebuilt pause menu and QoL features,
Wayland + X11 automatic fallback, and Steam Deck / Steam Desktop Mode overlay support.

Known problems: crashes in the final post-boss cutscenes (issue #69; the credits and post-credits
scene still play); blank dungeon-map floor number labels (#75); controller map-floor scrolling and
Hyrule/Lorule map switching in single-screen mode (#67, #72); fairy-revive blackout circle (#68);
short splash sound effects (#63); miscellaneous minor visual bugs (#70); and PICA fog / save-state
alias follow-ups (#74, #79). Full details: [STATUS.md](STATUS.md) and [MISSING.md](MISSING.md).
Please report what you find.

## How it works (short)

- `decomp/` – the decompiled game code, converted so it compiles natively.
- `native/` – written by hand: window, input, audio, the renderer, replacements for the 3DS system
  libraries, and fixes for decompiled functions (`native/compilefix/`, each with a note).
- `windows/` – the Windows loader.
- The game's data is read from your ROM at build time and never stored in the repository.

Notes: [native/BOOT_LOG.md](native/BOOT_LOG.md) (every bug and its fix),
[native/PAINTING.md](native/PAINTING.md) (wall merging step by step),
[native/DIDNT_WORK.md](native/DIDNT_WORK.md) (what was tried and failed).

Rules: no emulation (no CPU interpreter or recompiler, no GPU or OS emulation; 3DS library calls are
replaced function by function), hand-written GLSL shaders, no game data in the repository.

## Credits

Built on **[albw-decomp-ai](https://github.com/7akeem0/albw-decomp-ai)** by
**[7akeem0](https://github.com/7akeem0)** and contributors, the matching decompilation of
*A Link Between Worlds*: its matched sources (about 16,000 functions), address map and headers are
the base of the game code here (`decomp/` is a snapshot of them). Thanks also to
**[matthis](https://github.com/mmaupas/albw-decomp-ai)** for the decomp's automation tools, shared
headers and many matches. Unmatched functions come from [Ghidra](https://github.com/NationalSecurityAgency/ghidra)
output. Windowing, input and audio use [SDL3](https://www.libsdl.org/).

## License

The port's own code (`native/`, `tools/`, `windows/`, scripts) is licensed under the GNU General
Public License, version 2 or (at your option) any later version (GPL-2.0-or-later): see
[LICENSE](LICENSE). Code contributed before the change to the GPL was released under the MIT
license, whose notice is kept in [LICENSE.MIT](LICENSE.MIT). The license does not cover the game or
its data. The decompiled sources in `decomp/` come from albw-decomp-ai (and Ghidra), so the port's
license does not cover them. Upstream is MIT licensed (commit
`74ea4a6a`), with acknowledgements (`cb02f2b5`) and fork credits (`2fd61a92`). The snapshot mixes
matched sources from upstream `c84a86aa` and `10a229df` that pass the port's gates with sources kept
from an earlier snapshot (`9b615ded`): see [decomp/README.md](decomp/README.md).

## Legal

A fan project for preservation and study, not affiliated with or endorsed by Nintendo. *The Legend
of Zelda* and *A Link Between Worlds* are trademarks of Nintendo. You must own the game and dump it
yourself; do not ask for ROMs or keys.
