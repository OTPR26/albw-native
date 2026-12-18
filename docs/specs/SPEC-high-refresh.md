# SPEC: Frame Rate 120 Beyond a Fixed 120 Hz Panel: VRR 2:1, the Fixed-Cadence Slips, and What Not to Build

| | |
|---|---|
| Status | **Rev 6 (2026-12-17): (f) playtested and deleted (D8 outcome, 5.6).** The paired 120 Hz playtest found the prototype never reached STEADY and made the run worse; it is not merged. (a) and Phase 0 are unaffected. Rev 5 (2026-12-17): queue claims corrected after the prototype's GPT review** (5.6's queue caveat, 10.1's `test_sub_steady_queue`). DECIDED rev 4 (2026-12-17): D1-D11 decided by Sean, each the recommended option (section 11); next is Phase 1, the (f) prototype behind `ALBW_SUB_STEADY=1` (Phase 0 optional; (a) only after Phase 0 and its watchdog and detector red tests). Rev 3 (2026-12-17): written against `origin/master` @ `31a52708` (#166 merged). Rev 2: completeness critique (same model family). **Rev 3: cross-family review (GPT-6.3 Astra, high; author Claude Opus 5.5), 19 findings, 18 confirmed and 1 partial on adjudication, the math reproduced in a model**: a capacity watchdog (6.3), a redesigned VRR detector with an insufficient-evidence state (7.3), a cross-tick spacing guard (6.2), the fence renamed GPU-ready (5.1), a state machine for (f) (5.6), latency stated as three quantities (5.1, 5.6), Phase 0 corrected (9.1), acceptance on PresentMon display durations (10.3), and (a) blocked until the watchdog and detector have red tests (9). Decisions D1-D11 were open at rev 3 |
| Base | `origin/master` @ `31a52708` |
| Related | [SPEC-frame-interpolation.md](SPEC-frame-interpolation.md) sections 7.1, 7.2, 8.4 (the 2:1 schedule, its loss rules, fork F1) and D8 (locked 144 Hz cut); PR #157 (frame_rate 120), #159 (vsync auto one refresh on Windows), #164 (2F.2), #166 (continuous late-present allowance + telemetry) |
| Decision owner | Sean |

All paths are relative to the repository root; links are written relative to this file. Line numbers
were checked against `31a52708` and drift: prefer the named symbol when they disagree. *(verified)* facts
were re-read in this checkout. *(reported)* facts come from the owner's playtest logs (r6, 2f2-r1,
pacefix-r1), which are not in the repository; their analysis is summarised in
[SPEC-frame-interpolation.md](SPEC-frame-interpolation.md) 8.4. Platform facts carry a confidence:
**H** (primary source or our own source code), **M** (community source or a single measured report),
**L** (inference or conflicting reports).

**Guiding rule.** The project's niche is low-end performance. Anything here is opt-in, costs nothing
when off (frame-interpolation D9), and is built only where a measurement says it will work.

## 1. Problem

Frame rate 120 (PR #157, #164, #166) presents two pictures per 60 Hz guest tick, locked 2:1: an
in-between picture at alpha 0.5, then the canonical one. It has two problems.

1. **It only runs on a display at about 120 Hz.** `pace_sub_eligible` refuses any rate with
   `pace_vsync_multiple(hz) != 2` ([pacing.h](../../native/platform/pacing.h) line 485, `PACE_SUB_HZ`)
   *(verified)*. The owner's panel is 144 Hz with G-Sync, which is now the common gaming panel (144, 165,
   170, 240 Hz, nearly all VRR). The owner's 120 tests were run with the panel set to 120 Hz. At 144
   (143.96 Hz as SDL reports it), frame_rate 120 stays inactive and vsync auto runs swap interval 0 plus
   the 60 Hz pacer (`pace_vsync_auto` returns 0 for a rate that is not a multiple of 60, pacing.h lines
   209-212; the comment above `plat_apply_vsync`, [platform.c](../../native/platform/platform.c) line
   1396) *(verified)*.
2. **On a fixed 120 Hz cadence it slips (fork F1).** The display's refresh slot sits at a phase φ after
   the guest vblank that drifts slowly with the two crystals. When φ falls inside the range of the tick's
   submit time, a tick submitted after φ shows its in-between picture a refresh later. The tick comes back
   φ past its deadline, which drops the next in-between picture, and six such ticks within 120 lose the
   schedule for 1-5 s *(reported)*:
   - pacefix-r1 (1083 s, #166): 15 losses (1440 ticks at 60), **10 of them F1 slips** while φ was 4.2-6.9 ms
     and work 4-6 ms; 325 in-between pictures dropped; φ fell in a straight line at about -18 µs/s, with
     no re-phasing at area changes. No loss with the F1 signature came while φ was under 4 ms or over 7 ms.
     The other five losses did fall in windows with φ at 0.1-1.8 ms, and each has another cause: three in
     the 2:13 load stretch (`tex_upload` 54 ms, work 11-16 ms), one at an area change, one at the φ wrap
     (log lines 243, 248, 267, 381, 1704).
   - 2f2-r1 (292 s): 12 losses, 10 of them F1 slips, φ at -17 µs/s.
   - The owner's panel had G-Sync on in both runs, yet φ drifted as on a fixed cadence. Two readings fit: at
     120 fps on a 120 Hz panel G-Sync sits at its ceiling and behaves as V-Sync, or G-Sync never engaged for
     this GL window at all (4.2). Either way the cadence was fixed. The model reproduces it:
     `test_sub_sim_fixed_cadence_slips` ([pacing_test.c](../../native/platform/test/pacing_test.c) line
     2258) loses at φ 5 and 6.5 ms and not at 3.5 or 8 ms *(verified)*.

What the owner sees is one irregularity about every 2 s: switches to 60 and back, dropped in-between
pictures, cut frames. On a fixed 120 Hz cadence the model says a drop holds the previous canonical picture
for three refreshes (25 ms); the log counts drops, not holds. "60 feels most consistent" follows from that.

## 2. Goals and non-goals

Goals:

1. Frame rate 120 on a VRR panel whose maximum is above 120 Hz (144, 165, 240 ...), when VRR actually
   engages, with evenly spaced pictures.
2. No F1 slips there (no fixed slot), and a designed fix for F1 on a fixed 120 Hz cadence (non-VRR 120 Hz
   panels, and VRR panels whose maximum is 120 Hz, where 120 fps sits at the ceiling).
3. Never worse than today when VRR is not engaged: detect it where the swap timing can show it, and
   otherwise say so in the log rather than guess. Whatever the detector concludes, a display that cannot carry
   two presents a tick must never slow the guest clock for long (the capacity watchdog, 6.3).
4. The guest 60 Hz clock, record / replay determinism, audio and save states unchanged (frame-interpolation
   7.1 two-clock contract).
5. Zero cost when off, and no change at all to frame_rate 60.

Non-goals:

- **Fixed 144 Hz** (uneven 2 / 3 presents a tick with an alpha sequence) and **general N:M**: costed in
  section 5 and not built.
- **Automatic VRR detection** through vendor APIs (NVAPI, ADLX): section 4.4; not now.
- **Exclusive fullscreen.** We keep SDL3's borderless desktop fullscreen.
- **A presenter thread.** Frame-interpolation section 9 keeps it out; nothing here needs one.
- **Interpolating the projection or camera TexMtx** (the vertical-judder hypotheses of the playtest 3
  analysis): separate work, independent of the display rate.
- **Android and the Qt frontend** (frame-interpolation D9).

### 2.1 Where this departs from SPEC-frame-interpolation.md

This SPEC designs the "later, best effort" Free mode that frame-interpolation 7.1 and D8 left open. It keeps
the two-clock contract (7.1), the drop-remaining-sub-frames rule (7.1), the budget accounting (7.2) and the
zero-cost opt-in (D9) unchanged, and departs from that SPEC's design record in these places, each argued
where it is made:

| Frame-interpolation says | This SPEC says | Where |
|---|---|---|
| 7.1 Free mode: `swap_interval = 0` | interval 1 (D4) | 5.1 |
| 7.1 Free mode: user caps `120`, `144`, `Unlocked` | 120 only (one replay a tick); 144 and unlocked are (b) / (e), not built | 5.2, 5.5 |
| 7.1 Free mode: wake early by `replay_est + composite_est` before the slot | the tick's work already precedes the present; the pacer instead *delays* the in-between swap to `vblank + D` | 5.1 |
| 7.1 / D8: locked 144 Hz is cut because "no platform provides presentation feedback" | cut because of cost (2.2-2.4 replays a tick); feedback is not needed (RT64, Ship of Harkinian) and exists on some platforms | 4.6, 4.7, D9 |
| 8.4 F1 candidates (i) / (ii) / (iii), "the owner's call" | (i), made concrete as (f) with a state machine, prototyped behind a switch, independent of (a) | 5.6, D8 |
| 7.2 loss rules judge from the swaps' returns only | VRR 2:1 adds a capacity watchdog that does not depend on D or on the loss window | 6.3 |

If D8 and D9 here are taken, frame-interpolation 7.1's Free-mode paragraph and its D8 should point here.

## 3. How frame rate 120 presents today *(verified)*

- **Schedule.** `plat_sub_show` (platform.c line 3621) makes one yes / no decision a tick through
  `pace_sub_show` (pacing.h line 662). `plat_sub_present` (platform.c line 3640) swaps the in-between
  picture, draws the second composite (`g_comp_repeat = 1`) and returns; the canonical swap follows at
  platform.c line 3956. **There is no sleep between the two swaps**: the 8.33 ms spacing comes from swap
  interval 1 on a 120 Hz panel.
- **Guest clock.** `pace_soft(g_dbg_speed, 1)` (platform.c line 3803), the software grid with late-now. No
  present moves it.
- **Alpha.** `PACE_SUB_ALPHA` is 0.5 (pacing.h line 452). `plat_sub_alpha` (platform.c line 3555) calls
  `interp_subframe_alpha` once a tick for the next tick; the replay runs in `present_now` (sdk/gfx.c) before
  `plat_end_frame` and publishes one texture (`interp_present_take`,
  [interp.c](../../native/render/interp.c) line 3415). `interp_subframe_alpha` (interp.c line 3399) accepts
  any alpha in the open interval (0, 1) (alpha 1 is the canonical picture itself); the plumbing is one
  replay a tick.
- **Swap interval.** The schedule asks for plain interval 1, never adaptive (`pace_vsync_ask`, pacing.h
  line 521; the reason in the comment above it, lines 517-520: an adaptive swap that misses its refresh
  tears and returns at once, so a late tick is never seen). A non-negative interval other than 1 reported
  back by the driver is refused (`PACE_SUB_INTERVAL`, line 486).
- **Judging.** A sub-frame tick back more than `PACE_SUB_LATE_DROP_NS` (4 ms) past its deadline drops the
  next in-between picture; 6 ticks late *from the presents* within 120 lose the schedule; backoff 60, 120,
  240, 300 ticks; grace 60 (180 at most) after a hitch or snap (pacing.h lines 435-451). "Late from the
  presents" is `pace_sub_late_present` (line 807): the canonical swap's return past the later of the next
  guest vblank and the submit plus one refresh. The refresh is the panel's (platform.c lines 3752, 3779).
- **Telemetry.** `ALBW_PACE_TRACE=1` prints the pace-sub line every 600 ticks with, since #166, the slot
  phase φ (`pace_sub_slot_phase`, pacing.h line 819), the canonical swap wait p50 (the present-path class)
  and submit-to-return figures.

## 4. Platform facts

### 4.1 What the Windows build presents through *(verified, H)*

- **The GL driver is the system's.** `choose_gl` ([windows/loader.c](../../windows/loader.c) line 2186)
  keeps the system `opengl32.dll` unless it offers only "GDI Generic" or OpenGL below 2.0, or
  `ALBW_SOFTWARE_GL=1` / `--software-gl` is given (`--system-gl` forces the system driver). The bundled
  `mesa/` (`opengl32.dll`, `libgallium_wgl.dll`) is a fallback through `SDL_OPENGL_LIBRARY`; it keeps
  Mesa's Direct3D 12 driver when a hardware adapter exists and uses softpipe otherwise. `albw.log` says
  which: `albw: OpenGL: system driver - <renderer>`. On the owner's machine that is NVIDIA's driver
  (GL 4.6, a 3.3 context) *(reported)*.
- **The window layer is SDL3**, `SDL3.dll` next to the executable. Fullscreen is
  `SDL_SetWindowFullscreen(win, ...)` at start-up (platform.c lines 1221, 1225) and from Esc > Display,
  F11 or Alt+Enter (`plat_fullscreen_set`, line 2113), with no `SDL_SetWindowFullscreenMode` call anywhere
  in `native/`. SDL3: "By default a window in fullscreen state uses borderless fullscreen desktop mode"
  (<https://wiki.libsdl.org/SDL3/SDL_SetWindowFullscreen>; a NULL mode is the same,
  <https://wiki.libsdl.org/SDL3/SDL_SetWindowFullscreenMode>, H). So the game is always a window to
  Windows, fullscreen or not: VRR depends on the windowed / borderless path below.

So on an NVIDIA or AMD PC, VRR depends on that vendor's OpenGL driver presenting a borderless window
through a path VRR can use. On the Mesa fallback, which is the low-end case, it does not apply (4.3).

### 4.2 VRR on Windows

- Windows' own requirement for DXGI apps is a flip-model swap chain (`DXGI_SWAP_EFFECT_FLIP_*`) with
  `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`, presented at sync interval 0 with `DXGI_PRESENT_ALLOW_TEARING`
  "in a windowed mode - including border-less fullscreen mode"
  (<https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays>, H). A
  flip-model window covering the screen can bypass the compositor (DirectFlip, then Independent Flip), and
  PresentMon shows which mode was used
  (<https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model>,
  H). Windows 11's "Optimizations for windowed games" moves windowed and borderless DX10 / DX11 games from
  blt to flip model, which unlocks VRR for them; it does not name OpenGL
  (<https://devblogs.microsoft.com/directx/updates-in-graphics-and-gaming/>, H for DX10 / 11; M that OpenGL
  is excluded, from its scope and third-party guides).
- **NVIDIA OpenGL.** Driver 353.06 added G-Sync in windowed mode ("Enable G-SYNC for windowed and full
  screen mode", <https://www.nvidia.com/en-us/geforce/news/g-sync-gets-even-better/>, H); the control
  panel's other choice, full screen only, is not in that article (M). Since driver 526.61 the control
  panel's "Vulkan/OpenGL present method" offers Auto, native, and "Prefer layered on DXGI swapchain",
  which presents GL and Vulkan through a DXGI swap chain (<https://www.pcgamingwiki.com/wiki/Nvidia_Profile_Inspector>,
  M; the version is PCGamingWiki's, not seen in NVIDIA's release notes). The default is Auto, and one
  report believes Auto falls back to a GDI-copy present (<https://github.com/doitsujin/dxvk/issues/5171>,
  L: a user's guess, about DXVK, not about VRR). One measured report (mpv, OpenGL, fullscreen) got no
  G-Sync on Auto ("monitor shows Normal") and G-Sync with the layered option, confirmed by PresentMon
  ("Hardware: Independent Flip", 237 of 237 presents) and the monitor's indicator
  (<https://github.com/the-database/mpv-AnimeJaNai/issues/224>, M). **So on Auto, G-Sync for our
  borderless GL window is not assured (L), and no log has shown that it ever engaged for this game.**
  The playtest 3 analysis's "VRR at 60 is smooth" is an assumption.
- **AMD OpenGL.** Since 23.7.1 AMD presents GL and Vulkan through DXGI only with Windows HDR on
  (<https://www.pcgamingwiki.com/wiki/Topic:Xxtxh91tem0bcfe1>, L); FreeSync reports for borderless windows
  conflict (L).

### 4.3 Mesa's Windows drivers (H, Mesa source, `src/gallium/winsys/d3d12/wgl/d3d12_wgl_framebuffer.cpp`, main branch)

- **d3d12 (GLOn12):** a `DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL` swap chain created with `ALLOW_TEARING` (lines
  186, 195); an interval below 1 presents `Present(0, DXGI_PRESENT_ALLOW_TEARING)`, otherwise
  `Present(interval, 0)` (lines 368-371). That meets Windows' VRR requirement, so VRR is possible there
  (whether the bundled Mesa build matches main is not checked).
- **softpipe / llvmpipe:** GDI copy presents (M): no VRR.
- The loader uses Mesa only where the system GL is missing or broken (4.1): those PCs are rarely VRR
  setups. **VRR does nothing for the project's main audience.**

### 4.4 Linux (H for the kernel and NVIDIA README; M for desktops)

- DRM: `vrr_capable` (connector, read-only) and `VRR_ENABLED` (CRTC, the compositor's hint); the range is
  not exposed (<https://docs.kernel.org/gpu/drm-kms.html>, "Variable Refresh Properties").
- NVIDIA README 580.95.05: `__GL_VRR_ALLOWED=0` "disables VRR flipping for the application"; with
  `__GL_SYNC_TO_VBLANK` on "the frame rate is limited to the monitor's maximum refresh rate"
  (<https://download.nvidia.com/XFree86/Linux-x86_64/580.95.05/README/openglenvvariables.html>, H). Our
  NVIDIA path is usually X11 / XWayland with GLX; that VRR there needs a fullscreen, flipping window is
  general X11 knowledge, not in this README (M).
- X11 + AMD: Mesa's `adaptive_sync` driconf (on by default for radeonsi) plus the DDX's `VariableRefresh`
  option and a flipping fullscreen window. KDE: Adaptive sync Never / Automatic (fullscreen only) /
  Always. GNOME: VRR out of experimental in 50, off by default (M).

### 4.5 Swap interval under VRR

Three different kinds of statement, kept apart:

- **What the API guarantees (H).** `WGL_EXT_swap_control` / `GLX_EXT_swap_control` set a *minimum* number of
  video frame periods between buffer swaps. They say nothing about when the swap call returns, how deep the
  driver's queue is, or what the panel shows. A driver control panel can override the interval ("Vertical
  sync: Off / On" in NVIDIA's Manage 3D settings). `WGL_EXT_swap_control_tear` lets a late swap with a negative
  interval go out unsynchronised; that permits a tear, it does not promise a visible one.
- **The display model we assume (M).** On a VRR panel below its maximum, interval 1 refreshes the panel when a
  picture arrives, but not sooner than 1 / max after the last one; at or above the maximum it behaves as
  V-Sync (the NVIDIA README's "limited to the monitor's maximum refresh rate", H for NVIDIA Linux). Interval 0
  lets the panel follow the presents below the maximum and can tear at or above it. `pacing_test`'s display
  model has exactly this panel (`SimDisp.floor`, pacing_test.c line 1782: a refresh when a frame comes, not
  sooner than R after the last) *(verified)*.
- **What we have measured.** On the owner's NVIDIA driver at a fixed 120 Hz, interval-1 swaps returned at their
  own latch (pacefix-r1, 2f2-r1); in r6 they never waited and the driver blocked inside the next GL calls
  instead *(reported)*. Nothing has been measured under VRR.

So interval 1 *should* cost nothing below the maximum and *should* not tear when a late canonical picture
lands within 1 / max of the in-between one; both are the model, not a guarantee, and the playtest checks
them (10.3). On Linux Wayland, SDL3's backend keeps the EGL interval at 0 and paces with frame callbacks
itself (the note above `plat_swap_interval_shared`, platform.c; SDL 3 `SDL_waylandopengles.c`, M), so the
WGL / GLX reasoning does not carry over there.

### 4.6 Can the game tell whether VRR is engaged?

- **SDL3: no.** The request was closed as "not planned" in October 2024, the maintainer writing "it
  sounds like this isn't currently possible" (VRR can switch at any time, and Wayland's feedback is per
  surface and frame) (<https://github.com/libsdl-org/SDL/issues/8772>, H). `SDL_DisplayMode.refresh_rate`
  is the mode's rate, which on a VRR panel is its maximum.
- **DXGI** `DXGI_FEATURE_PRESENT_ALLOW_TEARING` says the display could tear, not that VRR is active, and a
  GL app has no swap chain to ask (H).
- **NVAPI** `NvAPI_Disp_GetVRRInfo` ("since Release: 525", "Windows 10 and higher") returns
  `bIsVRREnabled` ("Set if VRR Mode is currently active on given display"), `bIsVRRPossible`,
  `bIsVRRRequested`, `bIsVRRIndicatorEnabled` and `bIsDisplayInVRRMode`
  (<https://github.com/NVIDIA/nvapi/blob/main/nvapi.h>, H). The only real "is VRR active" signal on
  Windows, NVIDIA only; untested from the 32-bit MinGW loader (it needs `nvapi_QueryInterface` with SDK
  IDs) (L for us).
- **AMD ADLX** reports the FreeSync setting, not activity (H).
- **Wayland presentation-time v3** has a per-frame `variable_rate` flag (H for the protocol); SDL3 does not
  expose it, and our NVIDIA path is usually X11.
- **From our own swaps (heuristic).** On a present path whose swaps return when their own picture latches
  (pacefix-r1 and 2f2-r1: canonical wait p50 8.27 ms at 120 Hz *(reported)*), a fixed 144 Hz cadence
  quantizes swap waits to [0, 6.94] ms and puts every interval between swap returns on a multiple of
  6.94 ms, while VRR below its maximum gives waits near 0 (for presents at least 1 / max apart) and return
  intervals that follow the pacer. On a path whose swaps never wait (r6) both look the same. So: **"not
  engaged" can be shown on blocking paths only; elsewhere the answer is "not confirmed"**, and near-zero
  waits never *confirm* VRR, because a path whose swaps never wait gives them too (7.3). Note that the
  slot phase #166 logs (`pace_sub_slot_phase`: the return modulo the refresh, from the tick's *guest*
  vblank) is tight only when the refresh divides the tick: at a fixed 144 Hz (2.4 refreshes a tick) it
  steps through five values, so it cannot be the detector's input (7.3).
- **`WGL_OML_sync_control`** (`wglGetSyncValuesOML`: UST, MSC and SBC counters) is the WGL twin of GLX's
  and would give the swap count and the refresh count at a known time, through SDL3's GL context. Whether
  NVIDIA's or AMD's Windows driver exposes it, and whether its MSC means anything under VRR, is unverified
  (L). It is an optional Phase 0 diagnostic (a check for the extension string in the log), not a design
  input.
- **Correction to frame-interpolation 7.1 / D8.** "No platform provides presentation feedback" is too
  strong: Wayland presentation-time, GLX `OML_sync_control`, possibly `WGL_OML_sync_control`, and DXGI
  `GetFrameStatistics` do. None is known to be reachable through SDL3's OpenGL path on Windows with a vendor
  GL driver, which is what matters here.
- **Weak evidence from the forced 144 Hz run (8.4 of the frame-interpolation SPEC):** swap-to-swap p50 /
  p95 / p99 of 8.73 / 16.87 / 18.29 ms are not multiples of 6.94 ms, which fits VRR (or swaps that never
  wait) better than a fixed 144 Hz cadence. But the canonical swap waited up to a 144 Hz refresh for the
  in-between one (p99 6.83 ms), which fits both a fixed cadence and VRR's minimum spacing of 1 / max (the
  current schedule swaps the two back to back). Swap returns are not scanout, so this is L either way.

### 4.7 Prior art (H: read from source by the rev 1 research at the commits named; not re-read in rev 2)

- **RT64 / Zelda64Recomp** (rt64 `d9817c68`, Zelda64Recomp `b65c482e`): the game runs on its own 60 Hz VI
  clock; RT64 presents on another thread at the display's refresh by default. An integer tick accumulator
  sets 2 or 3 display frames per game frame at 144 (12 per 5), with evenly spaced interpolation weights
  between the previous and current game frame. It sleeps to `lastPresent + 1/rate` and presents with
  V-Sync, skips in-between frames that would miss their window, and has no lost mode, no presentation
  feedback and no VRR detection. Its in-between frames are cheap: it re-runs vertex transforms on the GPU.
- **Ship of Harkinian / libultraship** (Shipwright `bc1cc040`, libultraship `759b1340`): the same
  accumulator; its DXGI backend estimates the vblank interval from `GetFrameStatistics`, its SDL / OpenGL
  backend uses interval 1 plus a timer.
- **RetroArch, Dolphin, Ryujinx, Azahar:** no interpolation; they rely on VRR or a cap
  (<https://docs.libretro.com/guides/optimal-vsync/>, M).

**What that changes.** Open-loop scheduling (V-Sync plus a timer, uneven frame counts, evenly spaced
alphas) works in shipped ports without presentation feedback. So D8's reason for cutting locked 144 Hz
("needs feedback no platform provides") is the wrong reason. The cost reason (5.2) stands.

## 5. Design options

T = 16.67 ms (one guest tick); R = the panel's refresh period.

### 5.1 (a) VRR 2:1: 120 pictures a second inside the VRR range

Run the existing 2:1 schedule on a VRR panel whose maximum is above 120 Hz, and place both presents with the
pacer instead of the panel's slots:

- **Targets.** The in-between picture at `t_A = vblank + D`, the canonical one at `t_B = t_A + T/2`. D is a
  latency offset covering the tick's work *up to composite A being GPU-ready*: the input is the time from the
  guest vblank to composite A's fence signalling (CPU work, the replay's and the composite's GPU time), not
  the CPU submit alone. D = 0 (swap as soon as the picture is GPU-ready) is the simpler variant (D5 (b)):
  the work jitter then shows as frame-time jitter, which VRR displays faithfully.
- **D's estimator, in numbers** (D5 (a); PaceLate, pacing.h lines 299-365, is the model for the code):
  - the sample is vblank-to-GPU-ready of composite A, one a tick in the schedule;
  - the window is the last 240 samples (4 s); a sample whose wait timed out (the picture was not ready by
    `t_A + S`, step 1 of 6.2) is right-censored and enters the window as "above any value", so the
    nearest-rank p95 stays exact while fewer than 5 % of samples are censored and reads "at the cap" beyond;
  - `D = clamp(p95 + 0.5 ms, D_min, D_cap)` with `D_min` 1.0 ms and `D_cap` T/2 − 1.0 ms (7.33 ms: `t_B`
    lands at least 1 ms before the next guest vblank, for B's swap and the tick's post-swap work);
  - D starts at `D_cap` (from the first tick in the schedule, after a retry, and after any reset of 7.4)
    and moves down only after a full window;
  - up at once: a skip raises D to `min(D_cap, max(D + 1 ms, p95 + 0.5 ms))`;
  - down slowly: at most 0.05 ms a tick (a 1 ms fall takes 20 ticks), and only while `p95 + 0.5 ms` has been
    below D for the whole window. The fall bound is also what the cross-tick spacing guard (6.2 step 1)
    relies on.
- **How much room D has: unmeasured.** At internal scale 8 on the RTX 3090 (pacefix-r1, *reported*) the
  tick's CPU work was 4-6 ms in play and the replay alone about 4.1 ms of GPU time (5.2). If those added,
  vblank-to-GPU-ready would be 8-10 ms, past `D_cap`, and (a) would skip often at scale 8. They overlap at
  least in part (fixed 2:1 kept 99.2 % of in-between pictures at that scale, and its in-between picture must
  also be done before a slot), but by how much is not known. So the work on (a) starts by adding the
  vblank-to-GPU-ready time of composite A to the fixed 2:1 trace, which costs one fence a tick while
  `ALBW_PACE_TRACE` is on, and reads it at scales 1, 4 and 8 before writing the scheduler.
- **Why a sleep before the canonical swap is required.** Without it, on a 144 Hz VRR panel with interval 1,
  the canonical picture would flip 6.94 ms after the in-between one (the panel's minimum spacing), and the
  next in-between one 9.72 ms after that: an alpha-0.5 picture shown at 0.58 of the canonical-to-canonical
  interval, a 60 Hz unevenness.
- **GPU-ready, not flip time.** A fence after composite A signals when the GPU has finished the commands
  before it. It does not say when the picture flips: the swap can still wait on the driver's queue, the
  compositor or the panel. What the fence buys is that the swap call carries a finished picture, so on a
  driver whose swaps never wait (r6) the GPU's own lateness does not slip into the flip unseen. The rules:
  - the sync procs are resolved explicitly when VRR 2:1 is applied (as `rb_mode_init` does for readback,
    platform.c lines 596-605, which today runs lazily from `rb_begin`); a context without them (`glFenceSync`,
    `glClientWaitSync`, `glDeleteSync`) refuses VRR 2:1 with its own reason rather than running unfenced;
  - the fence is created in the presenting context right after composite A and flushed there (`glFlush`, or
    `GL_SYNC_FLUSH_COMMANDS_BIT` on the first wait), so the wait can never stall on unsubmitted commands;
  - the wait is bounded by what is left to `t_A + S` (0 if already past);
  - every result is handled: `ALREADY_SIGNALED` / `CONDITION_SATISFIED` mean ready; `TIMEOUT_EXPIRED` means
    not ready (skip A, 6.2, and a censored D sample); `WAIT_FAILED` is logged once, treated as not ready, and
    three in a row leave VRR 2:1 with a reason, as the readback code retires a failing path (platform.c
    lines 734-760);
  - every fence is deleted by the end of its tick, whatever happened;
  - in the trace, a second fence after composite B measures B-ready, so that B's GPU lateness and the
    swap's own wait are told apart.
  This removes CPU / GPU overlap for the in-between picture in this mode only.
- **Swap interval 1, not 0** (D4), *if Phase 0 shows VRR engaging at interval 1* (9.1). By the display model
  (4.5) interval 1 costs nothing below the maximum, makes a late canonical picture that lands within 1 / max
  of the in-between one wait rather than tear, and if VRR is not engaged judders instead of tearing, which is
  measurable on blocking paths (7.3). None of that is an API guarantee. The playtest 3 analysis and
  frame-interpolation 7.1's Free mode proposed 0; interval 0 hides every late swap, the same reason adaptive
  was refused (pacing.h lines 517-520). Interval 1 also keeps the swap-interval contract of the lost state
  (`pace_sub_asks_interval1`, line 507: a loss never changes the interval). If VRR engages only at interval 0,
  that is a separate decision (D4 (c)), not a pass.
- **Eligibility.** The opt-in (section 7), VSync Auto or On (as today, `pace_sub_eligible`), GL sync objects,
  and a reported rate in the **measured class**: at first only 143.5-144.5 Hz (143.86, 143.96 and 144.00 as
  drivers report a 144 Hz panel), where S is 1.0-1.1 ms. Other classes (165, 170, 240 Hz) are added one at a
  time after their own playtest; nothing below 128 Hz is ever eligible, where S falls to 0.22 ms (D10).
  SDL reports the mode's rate, not the VRR range, so the class is a statement about the panel's maximum
  only. A VRR panel with a 120 Hz maximum stays on the fixed 2:1 path (it is at the ceiling).
- **Alpha.** 0.5, unchanged: one replay a tick, the same GPU cost as today.
- **Removes F1.** There is no fixed slot phase.
- **Accounting** (today `pace_sub_show` counts an in-between picture before its composite, pacing.h line
  662, and `g_sub_tick` drives the swap histograms, the phase window, `pace_sub_end`'s `showed_sub` and the
  title's picture count, platform.c lines 3905, 3774, 3995). A same-tick skip is decided after that, so VRR
  2:1 keeps four counts: replay produced, A prepared (composite A drawn), A swapped, canonical swapped.
  Every counter, histogram and the title count is updated only after the swap it describes, and the sims
  assert `A prepared = A swapped + skips` and `ticks judged = A swapped + skips + canonical only`.

Cost: a pacer-placed sleep, a fence and a bounded wait inside `plat_sub_present` (all inside
`albw_sched_block_begin`, platform.c line 3951, so other game threads run meanwhile, and no registry lock
held: 7.2's rule); a same-tick skip with its accounting; the spacing guard (6.2); the capacity watchdog
(6.3); the VRR detector (7.3) and its reset rules (7.4); the opt-in; telemetry; sims. Estimated size, revised
up after review: pacing.h about 300-450 lines plus 800-1200 lines of sims, platform.c about 200 lines,
layout / menu / README about 50. No interp change; GPU cost as today (one replay a tick).

**Latency, as three different quantities** (the same split as 5.6):

1. *Canonical age on the guest grid.* The canonical picture is swapped at `vblank + D + T/2`; at frame_rate 60
   on the same VRR panel it would be swapped when ready (about `vblank + work`). So it is about
   8.33 ms + (D − work) older when swapped, and the in-between picture shows half the motion at
   `vblank + D`. That is the structure of fixed 2:1 (frame-interpolation 4.3: about 7.5 ms first, 16 ms
   full response).
2. *The difference against today's policy on the same workload.* Measured in paired, seeded sims (VRR 2:1
   against fixed 2:1 on a 120 Hz panel, the same work series), not derived.
3. *Input-to-display.* Not measured by anything we have: PresentMon gives present-to-display, not input. A
   claim about it needs an outside measurement (a camera, or a latency analyser), or it is not made.

Risks: VRR may not engage at all for a borderless GL window on NVIDIA's default present method (4.2), or only
at interval 0, which Phase 0 settles before any code; on swaps that never wait, the game cannot confirm VRR
(4.6); the work budget is the same as fixed 2:1 (a tick whose work exceeds about T/2 cannot keep the
schedule); a display that cannot carry 120 presents is caught by the watchdog (6.3), not by the loss window.

### 5.2 (b) Fixed 144 Hz: 2 or 3 presents a tick with an alpha sequence

144 Hz is 2.4 refreshes a tick: 12 presents per 5 ticks, for example 3, 2, 3, 2, 2 (2, 3, 2, 3, 2 is a
rotation of it), alpha stepping by 5/12: 1, 0.417, 0.833, 0.25, 0.667, 0.083, 0.5, 0.917, 0.333, 0.75,
0.167, 0.583. 143.96 Hz against the 60.000 Hz guest grid slides the pattern by a whole slot every 25 s.

What it needs: a replay **per present** inside `plat_sub_present` (a new interp API: replay at a given
alpha, return a texture), a target reused after each swap or a third target, a concurrency review (the
replay would run inside `albw_sched_block` while game threads run, and takes the render lock; 7.2 forbids
registry locks across swaps), a present-count schedule, per-present alpha, and every loss rule re-tuned to
6.94 ms slots.

Cost: **11 replays per 5 ticks** (2.2 a tick) at best, when the pattern is aligned so that one present in
12 is the exact canonical picture; at 143.96 Hz the ratio is 3599 : 1500 (2.399 presents a tick) and the
pattern drifts, so almost no present lands exactly on alpha 1 and the budget is **about 2.4 replays a
tick**; up to 3 in one tick. Measured replay GPU time (`GL_TIME_ELAPSED` around the replay, the `gpu`
field of `interp-perf`) at internal scale 8 on an RTX 3090, over the 107 windows of 512 replays in pacefix-r1 *(reported)*: window p50
median 4.1 ms, 3.5-4.8 ms for the middle 90 % of windows, 5.7 ms the worst window; window p99 median 4.8
ms, 8.2 ms the worst. (The playtest 3 analysis's "about 3.5 ms" is the low end.) A three-replay tick then
needs about 12-15 ms of GPU for the replays alone, plus the canonical render and two composites, against
the 16.67 ms tick on the fastest GPU we have tested. Replay cost at scale 1-2 is not measured. Every
fallback (a skip, a drop) shows a picture at the wrong time, because 4 of 5 ticks have no alpha-1 slot; at
2:1 the fallback is exact.

Verdict: **not worth doing.** It is the only option that helps a 144 Hz panel without VRR, but it costs
2.2-2.4 replays a tick, runs against the low-end niche, and that panel can usually be set to 120 Hz instead.
Size, for the record: a new interp API, a third target or reuse protocol, a concurrency review, a new
schedule and re-tuned loss rules - larger than (a) and (f) together.

### 5.3 (c) General N:M

- **n:1 at 180 / 240 Hz** is a clean generalization of 2:1 (n − 1 replays a tick, alphas k/n). At 240 it is
  3 replays in 4.17 ms slots, which does not fit at scale 8. 180 Hz panels are rare. A 240 Hz VRR panel can
  run (a) instead.
- **Non-integer rates** (144, 165) are (b).

Verdict: **not built.** (a) is meant to cover VRR panels above 120 Hz at one replay a tick, one measured
rate class at a time (D10).

### 5.4 (d) VRR at 60 only (what exists)

Frame rate 60 at 144 Hz: vsync auto runs interval 0 plus the 60 Hz pacer. With VRR engaged the panel
refreshes at 60 and each picture is held evenly; without it, interval 0 can tear. Cost: nothing.
Unverified: whether VRR engages (4.2). This SPEC leaves it unchanged; Phase 0 measures it.

### 5.5 (e) RT64-style open-loop schedule at the display's refresh

The way (b) would actually be built: a timer to `lastPresent + 1/rate`, interval 1, a tick accumulator for
2 / 3 presents, alphas from display time, skip what misses its window, no lost mode. It needs no
presentation feedback (4.7), so it differs from (b) as the frame-interpolation SPEC described it (which
wanted a phase estimate), but it has (b)'s replay cost exactly. RT64 can afford it because its in-between
frames are cheap; ours are a full resolved-draw replay. **Not worth doing** for the same reason as (b).

### 5.6 (f) The fixed-cadence slips on a 120 Hz panel (fork F1)

(a) removes F1 only where VRR runs below its maximum. On a fixed 120 Hz cadence (non-VRR 120 Hz panels;
120 Hz-maximum VRR panels and TVs) F1 stays. The physical steady state is already benign: on a blocking
path, once a tick slips, its canonical swap returns at `next vblank + φ`, the next tick starts there
(late-now), submits after its own φ slot, and presents one slot later too. Every tick then runs 2:1 one
refresh later on the guest grid, evenly (what that costs in latency is less than a refresh, below). What
turns this into drops and losses is the judging rule, which reads the steady φ as lateness.

Candidate (i) from the frame-interpolation SPEC 8.4, made concrete: **tolerate a steady sub-refresh delay**,
through an explicit state machine. Rev 2's version ("the lateness within ±0.3 ms of the measured φ, over the
loss window") failed review twice over: at exactly 120 Hz (T = 2R) a canonical return at `V + T + L` has a
slot phase `(T + L) mod R = L`, so a lateness compared with a φ measured from the same returns always
matches; and today's rule drops the next in-between picture on the first late tick, which returns the next
tick to an on-time start, so the run of steady late ticks the conditions were to look at never forms.

**Inputs**, kept in `PaceSub` (pacing.h) and updated on every judged tick whether or not `ALBW_PACE_TRACE` is
on (today the trace's report is what resets the window histograms, platform.c line 3722, so nothing in
the rule may read them):

- *Blocking path*: the canonical swap wait's p50 within 1 ms of R over the last 240 judged ticks.
- *Phase estimate* φ̂: a circular estimate of the canonical return modulo R from the tick's guest vblank
  (the mean direction of unit vectors at angle 2π·phase/R, exponentially weighted with a 120-tick half-life),
  and its resultant length ρ (1 = all phases equal). It is *causal*: a tick is judged against the φ̂ of the
  ticks before it and only updates φ̂ afterwards. Usable when at least 240 ticks have fed it and ρ ≥ 0.9
  (a spread of about ±0.15 R, ±1.2 ms at 120 Hz). The phase drifts about 0.3 µs a tick (pacefix-r1:
  −18 µs/s), so a prior estimate stays valid from tick to tick, and a circular estimate survives the wrap
  through 0 that a linear median does not.
- *A steady-late candidate tick*: late from the presents (`late_present` > `PACE_SUB_LATE_DROP_NS`), its
  lateness within ±0.3 ms of φ̂ (circular distance), φ̂ < R − 0.5 ms, and the guest stepped exactly one
  vblank since the last present.

**States** (the switch `ALBW_SUB_STEADY=1` turns the machine on; off, everything is judged as today):

| State | Entered | A candidate tick | Any other late tick | Leaves |
|---|---|---|---|---|
| ACQUIRE | start, after any reset (7.4), after ABANDON | judged as today | judged as today | to ARMED when the path is blocking and φ̂ is usable |
| ARMED | from ACQUIRE | **provisional excuse**: no drop, not counted; to PROVISIONAL | judged as today | to ACQUIRE if the path stops blocking or φ̂ stops being usable |
| PROVISIONAL | the first candidate | excused while it stays a candidate and its lateness has grown by at most 0.3 ms over the last 8 ticks; the 8th in a row → STEADY | ABANDON | an on-time tick → ARMED (a one-off slip; at most one provisional excuse per 120 ticks, so a later one is judged as today) |
| STEADY | 8 candidates in a row | not late: judged against `deadline + φ̂` | ABANDON | an on-time tick → ARMED (the late state ended, e.g. at the φ wrap) |
| ABANDON | any late tick that is not a candidate, growth past 0.3 ms over 8 ticks, a gap, the path leaving "blocking" | - | - | that tick is judged as today (counts, drops); then ACQUIRE with φ̂ kept |

The growth guard is over a defined span: a display that cannot carry two presents a tick grows its lateness
every tick (16.67 ms a tick for a 60 Hz panel read as 120, 3.33 ms for 100 Hz), far past 0.3 ms in 8 ticks,
so it abandons on the second late tick and is then judged exactly as today; the one-per-120 cap on
provisional excuses bounds what it can hide before that to one tick in 120. The slow-display sims are the
red tests that hold this (10.1).

**What it costs in latency, as three quantities** (derived from the model; Phase 1 measures them, 10.1 and
10.3). On a 120 Hz own-latch path, the early state starts the tick at the guest vblank V and the canonical
picture latches at `V + φ + R`; the late state starts the tick at `V + φ` (late-now) and the picture latches
at `V + φ + 2R`.

1. *Canonical age on the guest grid*: +R, **+8.33 ms**, for every tick in the late state.
2. *Against today's policy on the same workload*: less than that. A tick whose work from an on-time start
   exceeds φ slips anyway (φ 5 ms, work 6 ms: today's drop returns the next tick to an on-time start, and
   it slips again), so the early state is only available to the ticks whose work fits before φ. The figure
   is the paired, seeded sim difference in mean canonical age, (f) on against off, over φ below, inside and
   above the work distribution.
3. *Input-to-display*: the late state also samples input φ later, so from the tick's start the canonical
   picture shows `2R − (φ + R) = R − φ` later than in the early state: **+5.3, +3.3 and +1.8 ms at φ 3, 5 and
   6.5 ms**, not +8.33. This assumes the swap returns at its own latch; a saturated queue that returns on an
   older latch would add more (the queue caveat below). Nothing we have measures input-to-display;
   the playtest's verdict stands in for it.

**The queue caveat** (rev 5). In the 2:1 cadence every swap is called before the next slot, so a saturated
driver queue (a swap with Q frames waiting returns when the oldest latches) is a pure delay line: in steady
state its returns, waits and φ match own-latch timing exactly, and nothing measured inside the late state
tells them apart. The prototype's GPT review reproduced this: a Q 3 queue reached STEADY and hid one more
refresh (latch age 47.1 against 38.8 ms). What does tell them apart is a slot that passes between a return
and the next call: it frees a place in a queue, whose next swap returns at once, while an own-latch swap
still waits for the slot after its call. The machine therefore narrows to that witness (10.1,
`test_sub_steady_queue`): ARMED excuses a candidate only on it, every excused tick's in-between swap must
return at the slot, and an episode ends after 1800 excused ticks (30 s; the next candidate is judged as
today, one drop, and a new witness is needed). Four cases stay that swap timing cannot prove, and each
needs PresentMon (display-side durations and queue depth) on the playtest:

1. A path that turns into a queue mid-episode stays hidden for up to 1800 excused ticks, until the renewal
   drop drains it and no new witness comes.
2. A display that skips the exact refresh the witness waits across: a queue then blocks one refresh longer
   and passes as a witness once; the episode is then bounded as in 1.
3. A driver that returns at every vblank, whether or not its own frame latched, with a stale frame already
   queued: its timing is own-latch timing exactly, in every state. The hidden frame is common to on and off,
   but off's drops drain it and on's renewals drain it only once per 1800 ticks.
4. A non-blocking swap of about 4 ms that happens to return on a slot: the witness assumes a swap that does
   not block returns well under R/2, so this one passes once.

**How long the late state lasts.** Once STEADY, until φ drifts down through 0 and wraps (one cycle took about
450 s in pacefix-r1: wraps at about 165, 615 and 1060 s) or something else drops a picture. When φ is below
the work range, today's rule already runs the late state without a word (`test_sub_sim_fixed_cadence_slips`
at φ 3.5 ms: no loss, every tick one refresh later), so (f) changes nothing there. Frame-interpolation 8.4's
candidate (ii) (present the in-between picture at the slot after φ on purpose) lands in the same late state;
(f) gets there without steering the present.

Cost: pacing.h about 120-200 lines (the phase estimate, the state machine, its counters) plus about 400-600
lines of sims; platform.c a few lines (feed the canonical wait and the return, the switch). Risk: the naive
version of this ("tolerate one refresh") kept a 60 Hz display at 40 ticks a second and failed 36 checks
(pacefix investigation, frame-interpolation 8.4); the growth guard, the one-vblank guard and the excuse cap
are what prevent that, and the slow-display sims stay its red tests. Swaps that never wait give no φ and no
blocking path, so (f) stays in ACQUIRE there (they showed no F1 slips either).

Verdict: **worth prototyping, independent of (a)**, behind `ALBW_SUB_STEADY=1` with its red tests first,
because it targets what the owner's runs actually lost (10 of 15 schedules in pacefix-r1) on the setup that
works today, at no GPU cost. Whether it ships on by default is the playtest's call (D8): the trade is
evenness against a measured few milliseconds of latency, not a guaranteed win.

**Playtest result (2026-12-17): deleted.** The owner ran the prototype (local branch `feat/pace-slip-tolerance` @ `da61420c`) on and off at a fixed 120 Hz, G-Sync on, without PresentMon. The runs were shorter than 10.3 asks: about 3.7 minutes on and 4.4 minutes off.

| | `ALBW_SUB_STEADY=1` | off |
|---|---|---|
| ticks reaching PROVISIONAL / STEADY | 0 / 0 (ARMED 8,658 ticks, 18 refused for no witness) | n/a |
| canonical returns past the deadline | 1,168 of 12,384 (9.4%) | 176 of 14,710 (1.2%) |
| mean return age (latency proxy) | 15.7 ms | 13.0 ms |
| drops to 60 Hz (late in-between presents) | 4 | 1 |
| frames over 20 ms | 201 | 148 |

The state machine never excused a tick, so it bought nothing, while ARMED's blocking waits on the canonical present (240 of them) coincided with about 8 times more late returns and 2.7 ms more latency. The owner also felt the camera was worse with it on. The planned gate was default-off merge only if PresentMon was clearly positive. These numbers are clearly negative, so the branch was deleted unmerged. The F1 slips stay as they are (D8 (c)), and any further work on them starts from a new design, not from this prototype.

## 6. Judging and loss rules per option

### 6.1 Summary

| Rule (today, pacing.h) | Fixed 2:1 + (f) | (a) VRR 2:1 | (b) / (e) fixed 144 (not built) |
|---|---|---|---|
| Deadline | next guest vblank (or after the game's own wait, `pace_sub_frame`) | `t_A` and `t_B`, the pacer's own targets | per-slot targets |
| Drop: `PACE_SUB_LATE_DROP_NS` 4 ms, drops the *next* in-between picture | kept; a candidate tick in PROVISIONAL or STEADY is not late (5.6) | replaced by a **same-tick skip** (6.2); `drop_next` unused | more than half a 6.94 ms slot: re-expressed in slots |
| `pace_sub_late_present` allowance (submit + 1 R) | kept | not used for the loss window: the targets are known, no slot to wait for; its job (a display too slow for two presents) moves to the watchdog | submit + (presents before the last) × R |
| Refresh fed to it (platform.c lines 3752, 3779) | panel R | **must not be the panel's** (6.94 ms at 144): the schedule's slot T/2 for telemetry | panel R |
| Loss: 6 within 120, backoff 60-300, forgive 300, grace 60 / 180 / 120 | kept | kept, counting persistent skips (work past `t_A + S` with D at its cap), not swap waits | re-tuned to 2-3 slots a tick |
| Capacity watchdog (6.3) | not needed: `pace_sub_late_present` already loses a slow display (`test_sub_sim_slow_display_real`) | **required**, independent of D and of the loss window | would be required |
| Slot-phase telemetry (`pace_sub_slot_phase`, from the guest vblank) | (f) keeps its own causal circular estimate in `PaceSub`; the trace window only prints | not used: at a fixed 144 Hz it steps through five values a tick; the detector reads return intervals and waits (7.3) | would be the alpha source |
| Gap rule (`count == last + 1`), the game's vblank wait (`pace_sub_frame`) | kept | kept; a gap the presents caused also feeds the watchdog | kept |
| F1 slips | excused by (f) on blocking paths once STEADY | gone (no fixed slot) | worse (three phases a tick) |

### 6.2 VRR 2:1 in detail

D is frozen for the tick: the D that sets `t_A` and `t_B` is read once at the tick's start, and a change
applies from the next tick (falling at most 0.05 ms a tick, 5.1). `B_prev` is the previous tick's canonical
swap call (the actual call, not its target), and `G = 1/max + 0.3 ms` is the least spacing allowed between
any two swap calls.

1. After composite A, create and flush its fence (5.1). Let `A_min = max(t_A, B_prev + G)`: the **cross-tick
   spacing guard**. Without it, A(n+1) − B(n) = T/2 + D(n+1) − D(n) − B(n)'s lateness, which a 1 ms fall
   in D and a 1 ms late B make 6.33 ms, under the 6.94 ms minimum. Wait on the fence for at most what is
   left to `t_A + S`, then let `t` = now:
   - ready and `t ≤ A_min`: sleep to `A_min`, then **re-check** the clock (`pace_sleep_until` can oversleep,
     platform.c line 3360, `g_wake_err`): still at or before `t_A + S`, swap A; past it, skip A;
   - ready and `A_min < t ≤ t_A + S`: swap A at once;
   - not ready by `t_A + S`, or `A_min > t_A + S` (the guard cannot be met this tick): **skip A**: no swap;
     composite B draws over it. Counted as a skip, not a drop (5.1, accounting).

   S = T/2 − 1/max − 0.3 ms (1.09 ms at 144 Hz) keeps the spacing to B above the panel's minimum. The skip
   is possible because the decision is taken at present time; the fixed path can only drop the next tick's
   picture, since it learns of the slip from the swap's return.
2. After composite B, sleep to `max(t_B, A_call + G)` and swap. Past it: swap at once; B's overrun (its call
   past `t_B`) is recorded for the watchdog (6.3), and the next tick's guard (step 1) absorbs it: the next A
   is delayed or skipped, never placed within G of this B. Recovery is the next tick's ordinary schedule; a
   late B is never "made up" by moving the guest clock.
3. D adapts (5.1). A skip with D at its cap counts toward the loss window (6 within 120). A hitch or snap
   opens the usual grace.
4. Every swap's call, return and wait go to the detector (7.3), not to the loss window.
5. Every tick goes to the capacity watchdog (6.3).
6. While lost, VRR not engaged, or switched off by the watchdog: one present a tick on the same software grid
   at interval 1, as today (`pace_sub_asks_interval1`); on a VRR panel that is VRR at 60.

### 6.3 The capacity watchdog (VRR 2:1)

Rev 2 judged VRR 2:1 only by skips with D at its cap, dropped `pace_sub_late_present` from its loss window,
and kept the gap rule. The review's counter-example, reproduced in a model of 6.2: a panel that the game
reads as 143.96 Hz but that shows a fixed 60 Hz (a compositor at 60, a wrong mode report), blocking swaps,
D 4 ms, work 1.5 ms. The tick that shows A and B ends a refresh late, the next one starts late (late-now),
its count steps by two (a gap: B alone, no A, so no skip), and the one after is on time again: **40 ticks a
second, 0 skips, 0 detector samples**, for about a fifth of display phases (111 of 600 phase and D cases at
60 Hz; 90 and 100 Hz panels kept 60 ticks a second and skipped A instead). Nothing in rev 2 would ever end
it.

The watchdog watches throughput, not D. Over the last 120 ticks of the schedule (ticks in a grace, the Esc
menu and Debug > Speed excluded, as for the loss window), it trips on any of:

- **throughput deficit**: those ticks took more than 120 × T × 1.02 of wall time (under 58.8 ticks a
  second);
- **gaps the presents caused**: 3 or more gaps whose previous tick's canonical swap returned past the next
  guest vblank while its submit was before `t_B` (the display, not the work, made the tick late);
- **persistent B overruns**: 6 or more canonical swaps returning more than G past `t_B`;
- **persistent skips**: skips on half or more of those ticks, whatever D is (a schedule that skips that often
  is canonical-only with D's latency added).

A trip is a **capacity loss**: canonical-only at interval 1 with the usual backoff (60, 120, 240, 300 ticks),
logged with its cause. After 3 capacity losses in one display session (7.4) the schedule stays
canonical-only until a reset event, with the status `120 Hz (display too slow)` (D11). In the 40-tick model
above the gap test trips within 6 ticks.

The watchdog's bounds are stated separately (the rev 2 "never below 59.9 ticks a second" was impossible: a
60 Hz display must show at least 6 two-picture ticks per loss, so 10 losses in 3600 ticks cap the whole run
at 3600 / (3660 / 60) = 59.02 ticks a second):

| Bound | Value | Where it is tested |
|---|---|---|
| Detection | within 12 ticks of the schedule at 60 Hz real, within 120 at 90 / 100 Hz real | 10.1 |
| Lost-state throughput | at least 59.9 ticks a second (one present a tick fits any of these displays) | 10.1 |
| Retry overhead | at most 12 two-picture ticks per retry before the next trip | 10.1 |
| Whole run | at least 59.5 ticks a second over 3600 ticks at 60 Hz real (three trips, then off) | 10.1 |

## 7. Detection and opt-in UX

### 7.1 Settings

- **layout.cfg `vrr 0 | 1`** (default 0) and an Esc > Display row **"Variable refresh (G-Sync / FreeSync):
  Off / On"**, next to Frame rate. It changes only what frame_rate 120 does on a panel above 120 Hz; it is
  ignored at frame_rate 60 and on a 120 Hz panel. Rationale: VRR is a property of the user's display setup
  the game cannot read (4.6), so the user states it once; a new `frame_rate` value ("120 VRR") would mix
  the setting with the setup.
- **Env vars for one run:** `ALBW_VRR=0|1` (over layout.cfg, as `ALBW_FPS` is). Debug only:
  `ALBW_VRR_D_US=<n>` (a fixed D, 0 = present when GPU-ready) and `ALBW_VRR_FORCE=1` (skip the detector,
  never the watchdog), for sims-to-playtest comparisons. `ALBW_SUB_STEADY=1` turns on (f)'s prototype
  (5.6) on the fixed 2:1 path. Nothing else.
- **Frame rate row status:** today the row shows `120 Hz`, `120 Hz (60 for now)` while lost and
  `120 Hz (inactive)` ([menu.c](../../native/platform/menu.c) lines 1095-1098). New: `120 Hz (VRR)`
  (running VRR 2:1), `120 Hz (inactive: VRR off)` on a panel above 120 Hz without the opt-in, `120 Hz (VRR
  not detected)` after the fallback, `120 Hz (display too slow)` after the watchdog's third trip (6.3).
  VRR 2:1 also needs VSync Auto or On, as frame rate 120 does today.
- **README** (the 120 Hz section): the two ways to get 120: set the display to 120 Hz, or turn VRR on in the
  game and in the driver. On NVIDIA: G-Sync "windowed and full screen", and, if the G-Sync indicator stays
  off, "Vulkan/OpenGL present method: Prefer layered on DXGI swapchain" in a program profile for
  `ALBW.exe` (if Phase 0 shows it is needed, and that the per-program setting is enough, D2).

### 7.2 Log lines

- At apply: `platform: frame rate 120: 143.96 Hz display, VRR 2:1 (user setting; VRR not confirmed)`.
- While the detector lacks samples, once at the end of its observation period: `... VRR 2:1: not enough
  swaps to judge the cadence (<n> of 480)`.
- When the observation period ends with no fixed cadence: `... VRR 2:1: no fixed cadence in <n> swaps (VRR,
  or a driver whose swaps do not wait: not confirmed)`. The game never logs "VRR engaged": near-zero waits
  also come from swaps that never wait (4.6). Only the playtest's outside measurement (PresentMon and the
  indicator, 10.3) can verify VRR.
- On fallback: `... VRR 2:1 off: swap returns follow a fixed 143.96 Hz cadence (VRR not engaged): 60 Hz
  pacing`.
- On a watchdog trip: `... VRR 2:1: the display did not keep up (<cause>): the canonical picture alone, retry
  in <n> ticks`; after the third, `... stays off until the display changes`.

### 7.3 The VRR detector

Rev 2 counted only swaps called at least 1/max + 0.3 ms after the previous return. For two swaps 8.33 ms
apart that means "the previous swap waited at most 1.04 ms". At a fixed 144 Hz the five waits of a cycle
step by 1.39 ms, so at most one swap in five qualifies, and none at all for a quarter of the display phases:
in a model of 6.2 at exactly 144.000 Hz, 35 of 140 phases gave 0 samples in 480 ticks, and the samples that
did qualify all had waits of 5.6-6.6 ms, a biased median. At 143.96 Hz the phase drifts 0.28 ms a second,
so the blind spell passes in about 1.3 s of every 5 s; at a rate reported as exactly 144.000 it can last
forever. The filter existed to keep VRR's own minimum spacing out of the waits; the spacing guard G (6.2)
now keeps every swap call at least 1/max + 0.3 ms after the previous call, which does that job for all
swaps, so the detector reads all of them.

**Two tests, kept apart:**

- *Quantisation* (the shape of the cadence): over all consecutive swap returns, A and B alike, the share of
  return-to-return intervals within 0.3 ms of a whole multiple of 1/max. A fixed cadence whose swaps return
  at their latch puts nearly all of them there; the pacer's 8.33 ms on a 144 Hz VRR panel sits 1.39 ms from
  the nearest multiple; a path whose swaps never wait returns when called, which also looks like the pacer.
- *Blocking* (whether the swaps wait at all): the p50 of every swap's wait (return less call). Over a fixed
  144 Hz cadence the waits spread over [0, 6.94) ms, p50 about 3.5 ms; under VRR, or on a path that never
  waits, they stay near 0.

**States** (runtime; "externally verified" is never one of them):

| State | When | What runs |
|---|---|---|
| UNKNOWN | from apply and after any reset (7.4), until 480 swaps outside a grace have been seen | VRR 2:1 on the user's word |
| INSUFFICIENT EVIDENCE | the observation period (3600 ticks of the schedule, 60 s) ended with fewer than 480 swaps (skips, menus, losses), or the two tests disagree | VRR 2:1 on the user's word; logged once; keeps collecting |
| FIXED-CADENCE EVIDENCE | in a window of 240 ticks with at least 480 swaps: quantisation share ≥ 0.8 **and** wait p50 > 1/max / 4 | the fallback: VRR 2:1 inactive with that reason until a reset event (7.4) |
| NOT CONFIRMED | the observation period ended with at least 480 swaps and no fixed-cadence window | VRR 2:1 on the user's word; logged once; the detector keeps judging every window |

The tests run on every 240-tick window for as long as the schedule runs, not only during the observation
period (a driver setting changed mid-run at the same rate reaches no event the game sees). At a maximum that
is a multiple of 120 (240 Hz), 8.33 ms is itself a multiple of 1/max, so quantisation cannot separate the
two; blocking still can on blocking paths, and a fixed 240 Hz cadence shows 120 pictures a second evenly
anyway (it is fixed 2:1 with a 4.17 ms slot, where F1 can return in a smaller form). The detector is not
the watchdog: a display too slow for two presents is the watchdog's (6.3), whatever the detector's state.

A false NOT CONFIRMED on a path that never waits costs a 24 Hz judder (four pictures for one refresh, the
fifth for two) that the user sees and can turn off; a false FIXED-CADENCE costs only the feature until a
reset.

NVAPI detection (4.6) is not built now (D7).

### 7.4 When the detector, the watchdog, D and (f) reset

Today `plat_check_display_vsync` re-applies vsync only when the refresh rate changes (platform.c line 1495),
and `plat_sub_new_display` returns at once when the schedule is not active (line 3525). A schedule made
inactive by the detector would then never be reset by a monitor move at the same rate. The present path can
also change at the same rate: Windows moves a window between independent flip and composition on focus,
overlap and fullscreen changes; Optimus and MUX switches change the GPU; SDL assigns a window to the display
its centre is on; NVIDIA on Linux syncs to one output when displays are mixed (M).

| Event | Detector | Watchdog (capacity losses, backoff) | D | (f) state and φ̂ |
|---|---|---|---|---|
| Another display (`SDL_EVENT_WINDOW_DISPLAY_CHANGED`, even at the same rate) | UNKNOWN | cleared | `D_cap` | ACQUIRE, φ̂ cleared |
| Display mode change | UNKNOWN | cleared | `D_cap` | ACQUIRE, φ̂ cleared |
| Fullscreen toggled | UNKNOWN | cleared | `D_cap` | ACQUIRE, φ̂ cleared |
| Window focus regained (the foreground changed) | UNKNOWN | kept | kept | ACQUIRE, φ̂ kept |
| GL context re-created | UNKNOWN | cleared | `D_cap` | ACQUIRE, φ̂ cleared |
| VSync setting or the VRR setting changed | UNKNOWN | cleared | `D_cap` | ACQUIRE, φ̂ cleared |
| Render scale changed | kept | kept | `D_cap` | kept |
| A loss or a watchdog trip | kept | counted | kept | ACQUIRE, φ̂ kept |

These resets run whether or not the schedule is active.

## 8. Effect on low-end machines

- **Cost when off:** none. The eligibility check gains one flag; no per-tick work is added at frame_rate 60
  or on fixed 2:1 (with `ALBW_SUB_STEADY` off; on, (f) adds a few arithmetic operations a tick).
- **Who benefits:** (a) needs a VRR panel above 120 Hz and a GPU with headroom for one replay a tick (4-5
  ms at scale 8 on an RTX 3090). (f) helps any 120 Hz-maximum panel at no GPU cost. Low-end PCs usually
  have 60 Hz panels, often no VRR, and the Mesa fallback where VRR is unavailable or unlikely (4.3): **this
  SPEC does nothing for them, and does not cost them anything.**
- **What would hurt them:** (b) / (e) at 2.2-2.4 replays a tick. Not built.
- **A budget 144 Hz laptop without VRR** gets nothing from (a). If its panel offers 120 Hz, fixed 2:1 with
  (f) applies; otherwise frame_rate 120 stays inactive, as today. This is the honest gap (b) would fill, at
  a cost such machines cannot pay.

## 9. Phasing and recommendation

| Phase | Scope | Gate to start | Exit |
|---|---|---|---|
| **0: measure (no code, about 30-40 minutes of the owner's time)** | the protocol in 9.1 | none | for each present method, whether VRR engages **at swap interval 1** (frame_rate 120) and at interval 0 (frame_rate 60), from PresentMon and the indicator, against a VRR-off control; every setting restored |
| **1: (f) prototype behind `ALBW_SUB_STEADY=1`** | red tests first (10.1: acquisition, the φ wrap both ways, queue saturation, slow displays, post-swap stalls, the paired latency sims); then the phase estimate and state machine in pacing.h, a few lines in platform.c; default off | none: it needs neither Phase 0 nor (a) | sims green; a paired 120 Hz playtest, switch on and off (10.3); then D8: default on, keep as a switch, or delete |
| **2: (a) design to red tests** | the vblank-to-GPU-ready trace on fixed 2:1, read at scales 1 / 4 / 8 (5.1); `SimDisp`'s VRR mode honouring phase; the watchdog (6.3), detector (7.3), spacing guard (6.2) and accounting (5.1) as sims that fail on today's code | Phase 0 shows VRR engaging at interval 1 under a setting D2 accepts | the red tests reviewed (cross-family) before any scheduler code |
| **3: (a) VRR 2:1** | pacing.h targets, D estimator, same-tick skip, watchdog, detector, resets (7.4); platform.c fence, guard and sleeps in `plat_sub_present`, slot refresh for VRR; layout / menu / README | Phase 2's tests reviewed | sims green; headless gates; a playtest at 144 with the trace and PresentMon (10.3) |
| Not built | (b), (c), (e), NVAPI | a measured need: e.g. replay cost at scale 1-2 low enough and users with 144 Hz non-VRR panels asking | |

### 9.1 Phase 0 protocol

Rev 2's protocol could approve the wrong thing: at 143.96 Hz, frame_rate 60 with VSync Auto presents at
interval 0 (`pace_vsync_auto` returns 0 off a 60 multiple) while forced 120 presents at interval 1, and
Microsoft's VRR path for windows is interval 0 with tearing allowed, so a positive frame_rate 60 run says
nothing about interval 1. Its PowerShell lines also left `ALBW_FPS` and `ALBW_FPS_FORCE` set, so its run 3
silently repeated run 2, and the loader keeps only one previous log (`albw.log.1`, windows/loader.c lines
2421-2425), so runs overwrote each other.

**Before.** Write down, in a notes file next to the captures, every setting this protocol might touch, so it
can all be put back: on NVIDIA Control Panel's Set up G-SYNC page, whether G-Sync is on, for which display,
and "full screen" or "windowed and full screen"; the primary display; under Manage 3D settings, both the
global values and any program profile for `ALBW.exe`: Monitor Technology, Vertical sync, Max Frame Rate,
Low Latency Mode, Vulkan/OpenGL present method; the driver version (System Information); any frame cap
(RTSS or similar); Windows' HDR and "Optimizations for windowed games". Then:

- G-Sync on for this panel, "windowed and full screen" (a global page: it cannot be set per program);
- the G-SYNC indicator on (Display menu);
- the panel at 144 Hz; the game fullscreen (layout.cfg `fullscreen 1`) and VSync Auto (layout.cfg);
- the present method changed **in a program profile for `ALBW.exe` first** (Manage 3D settings > Program
  Settings), so that no other application changes; the global setting only if the program profile is
  ignored (D2);
- PresentMon (<https://github.com/GameTechDev/PresentMon>), its console app, one capture file per run.

**Each run** starts from a clean environment in its own child shell, so no variable leaks into the next, and
ends with its files archived at once:

```powershell
# from the folder with ALBW.exe; $run is the run's name, $vars its variables (empty for none)
$out = "phase0"; New-Item -ItemType Directory -Force $out | Out-Null
pwsh -NoProfile -Command "Get-ChildItem Env:ALBW_* | Remove-Item; $vars; .\ALBW.exe"
Copy-Item albw.log "$out\$run-albw.log"
```

with PresentMon capturing `ALBW.exe` to `$out\$run.csv` for the run's 60 s (for example
`PresentMon --process_name ALBW.exe --output_file phase0\$run.csv --timed 60 --terminate_after_timed`; the
flags vary by version, check `--help`). About 60 s each in the same outdoor area, standing still for 10 s
and then walking.

| Run | G-Sync | Present method (`ALBW.exe` profile) | `$vars` | Swap interval it must log |
|---|---|---|---|---|
| C (control) | **off** | Auto | `$env:ALBW_FPS='120'; $env:ALBW_FPS_FORCE='1'; $env:ALBW_PACE_TRACE='1'` | 1 |
| 1 | on | Auto | (none: frame_rate 60) | 0 |
| 2 | on | Auto | as run C | 1 |
| 3 | on | Prefer layered on DXGI swapchain | (none) | 0 |
| 4 | on | Prefer layered on DXGI swapchain | as run C | 1 |
| 5 (only if 3 / 4 engage and 1 / 2 do not) | on | the one that engaged | as run C, windowed (`fullscreen 0`) | 1 |

After each run, check the archived log's `platform: vsync auto: 143.96 Hz display, swap interval <n>` line
(and, for runs C / 2 / 4 / 5, the `platform: frame rate 120: ... swap interval 1` line): a run that logged
another interval is void and repeated. Optional: note whether the GL extension string lists
`WGL_OML_sync_control` (4.6).

**Reading it.** From the PresentMon file, per swap chain (`SwapChainAddress`) and per present mode: the
`PresentMode` ("Hardware: Independent Flip" or "Hardware Composed: Independent Flip" is a flip VRR can use;
"Composed: Copy with GPU GDI" or "Composed: Flip" mean DWM composition, where VRR is not expected), the
`SyncInterval`, and the display durations (`MsBetweenDisplayChange`). VRR engages in a run if the indicator
shows it, the mode is a hardware flip, and the display durations follow the presents instead of sitting on
multiples of 6.94 ms the way run C's do. The forced runs show the current schedule's uneven 6.94 / 9.72 ms
spacing even with VRR engaged; that is expected and is what (a) would fix. The trace adds the swap-wait
class (the canonical wait p50 about 0 or about a refresh). PresentMon's view of a native OpenGL present is
limited (a GL window not layered on DXGI may show a runtime of "Other" and fewer fields); a run it cannot
classify counts as "not shown", not as a pass.

**What it decides.** Only an interval-1 run (2, 4 or 5) engaging opens Phase 2. VRR engaging at interval 0
only (runs 1 / 3 but not 2 / 4) is D4 (c), not a pass. Engaging only with the layered method is D2.

**After.** Put every setting back as the notes file has it (the program profile removed or reset, G-Sync's
mode, the indicator, the panel's rate), and keep the `phase0` folder with the notes.

**Recommendation.**

- **Do Phase 0 first**; about half an hour decides whether (a) is worth any code, and it is now more code than
  rev 2 thought (5.1, 6.3, 7.3).
- **(f) is the change with the surest payoff, and the only one to build now.** It targets what the owner's
  runs actually lost (10 of 15 schedules in pacefix-r1), on the setup that works today (the panel at 120 Hz),
  with no driver setting and no GPU cost. It goes in behind a switch with its red tests first, because rev
  2's version would not have worked (5.6), and its latency price, a few milliseconds by the model, is the
  playtest's to judge.
- **(a) only if Phase 0 shows VRR engaging at interval 1**, and then only after its watchdog, detector and
  spacing guard exist as failing sims (Phase 2). Its honest value is convenience: the owner can already get
  frame rate 120 by setting the panel to 120 Hz, so (a) saves a display-settings switch and keeps 144 Hz for
  the desktop and other games. Against that it costs roughly 1000-1800 lines with its sims and a new class of
  driver-dependent behaviour. If Phase 0 is negative, or positive only at interval 0, or only with a global
  present-method change, the recommendation is not to build it.
- **Not worth doing:** fixed 144, N:M and the RT64-style schedule (2.2-2.4 replays a tick, against the
  low-end niche). In the frame-interpolation SPEC, D8's reason should be rewritten from "needs feedback" to
  "costs 2.2-2.4 replays a tick".

## 10. Test plan

### 10.1 `pacing_test` ([pacing_test.c](../../native/platform/test/pacing_test.c), run by `tools/run_host_tests.sh`, also the `_win` build)

Every new test below is written first and seen failing on master (or on the switch off) before the code it
covers. Throughput bounds are stated per quantity (detection, lost state, retry overhead, whole run), never
as one figure for a run that is meant to lose.

**Phase 1, (f) behind `ALBW_SUB_STEADY=1`** (the display model as it is: a fixed 120 Hz cadence):

- `test_sub_sim_fixed_cadence_slips` becomes red-then-green with the switch on: 0 losses and 0 drops at φ 5 and
  6.5 ms once STEADY, the 2:1 one refresh later; unchanged with the switch off.
- `test_sub_steady_acquire`: the first candidate tick is excused provisionally (no drop), the 8th in a row
  reaches STEADY; a one-off slip followed by an on-time tick returns to ARMED; a second provisional excuse
  within 120 ticks is judged as today.
- `test_sub_steady_causal`: at exactly 120.000 Hz (T = 2R), a tick's own return never feeds the φ̂ it is judged
  against; ticks late by a lateness that differs from the prior φ̂ by more than 0.3 ms are judged as today
  (the rev 2 rule would have excused them all).
- `test_sub_steady_wrap`: φ drifting down through 0 and, separately, up through R (both signs of the crystal
  drift), at -18 and +18 µs/s: STEADY ends at the wrap, no loss at the wrap that today's rule would not also
  have, φ̂ re-acquired after it.
- `test_sub_steady_queue` (rev 5): a saturated queue is a pure delay line and matches own-latch timing in steady
  state (5.6's queue caveat), so the lateness alone cannot reject it. The narrowed rule: an episode starts only
  on a witness (a slot passes between a return and the next call, and the own-latch swap still waits for the
  slot after its call; a queue's swap returns at once); every excused tick's in-between swap must return at the
  slot; episodes are capped at 1800 excused ticks, after which the next candidate is judged as today and a new
  witness is needed. Cases: Q 1-4, display phases 1, 3, 5 and 7 ms, exact and ±150 ns drift, prefilled or not,
  and the review's repro (Q 3, φ starting at 6.9 ms and drifting into the band through R). Pass: identical to
  the switch off across the queue cases. A path that turns into a queue mid-episode is held to the 1800-tick
  bound, not to equality.
- `test_sub_steady_slow`: `test_sub_sim_slow_display_real`, `test_sub_sim_display_capacity`,
  `test_sub_sim_present_bound`, `test_sub_sim_slips`, `test_sub_sim_heavy`, `test_sub_sim_vrr_lost` and
  `test_sub_sim_hitch_slow` rerun with the switch on: the same losses (within 1), the same lost ticks (within
  60), the same whole-run ticks a second (within 0.05). The bound is "no worse than today", not 59.9: today's
  slow-display test needs at least 10 losses in 3600 ticks, which caps a 60 Hz display read as 120 at 59.02
  ticks a second (6.3).
- `test_sub_steady_post_stall`: work after the canonical swap (the Esc menu, `plat_qol_frame`: `Sim120.post`)
  of 2-6 ms on some ticks: never read as a steady delay (the lateness is not the slot's).
- `test_sub_steady_no_trace`: the same results with the trace's window resets every 600 ticks and with none.
- `test_sub_steady_latency` (the paired sims for 5.6's three quantities): the same seeded work series, switch on
  and off, φ below (2 ms), inside (5 ms) and above (8 ms) the work distribution; reports the mean and p95 of the
  canonical age on the guest grid and of the start-to-display time. Checks only the signs and the model's
  bounds (on minus off at most R on the grid, at most R − φ from the tick's start); the numbers go to the
  playtest notes.

**Phase 2, (a) as failing sims before any scheduler code:**

- Harness: `sim120_tick` gains a VRR mode with a pacer-placed sleep before each swap, a GPU-ready delay between
  the submit and the fence (a per-tick GPU time drawn like the work, with a queue-aware GPU timeline: a fence
  signals after the previous frame's GPU work too), oversleep (0-0.5 ms, as `g_wake_err` sees), D with 5.1's
  numbers, and a VRR panel at 144 Hz maximum. `SimDisp`'s VRR mode is fixed first: with `floor` set it ignores
  `phase` today (`disp_swap_n`, pacing_test.c line 1834), so the "grid phases" of a VRR run must come from the
  guest grid's start, or four phase runs are one run.
- Unit: `test_sub_eligible` (line 957): 144 and 165 stay refused without the opt-in; with it, eligible in the
  143.5-144.5 Hz class only; 165 / 240 refused until their class is added; 120 with the opt-in is the fixed
  path. `test_vsync_ask` (line 1661): VRR 2:1 asks plain interval 1. New: the targets; D's estimator
  (censored samples, the start at `D_cap`, rise on a skip, fall of at most 0.05 ms a tick); the skip decision
  at `t_A`, `t_A + S` and past it; the spacing guard; the accounting identities (5.1).
- **`test_sub_sim_vrr21_f1`**: the F1 scenario (`test_sub_sim_fixed_cadence_slips`'s seed) on the 144 Hz VRR
  model with the opt-in on, with work 4-6 ms so that composite A is GPU-ready before `D_cap` (the rev 2 range
  of 4-7.5 ms plus composite and GPU time left no room for "0 skips"). Pass: eligible at 143.96 Hz, 0 losses,
  skips under 0.5 %, B − A latch spacing 8.33 ± 0.5 ms at p99, A-to-next-A latch 16.67 ± 0.5 ms at p99, guest
  clock never re-anchored. Red on master twice over: `pace_sub_eligible` refuses 143.96 Hz, and with the force
  flag the back-to-back swaps latch B 6.94 ms after A.
- **`test_sub_sim_vrr21_watchdog`** (6.3): displays at 60, 90 and 100 Hz reported as 143.96, each with Q 1, Q 3,
  own-latch and swaps that never wait, across 40 display phases and D 2 / 4 / 6 ms. Pass: the trips within 12
  ticks at 60 Hz and 120 at 90 / 100 Hz; at least 59.9 ticks a second while tripped; at most 12 two-picture
  ticks per retry; at least 59.5 ticks a second over 3600 ticks; off after the third trip. Red against rev 2's
  rules: at 60 Hz about a fifth of the cases ran at 40 ticks a second with 0 skips and 0 detector samples.
- **`test_sub_sim_vrr21_detector`** (7.3): a fixed own-latch cadence at exactly 144.000 Hz and at 143.96 Hz
  across 140 display phases (the whole of one refresh): FIXED-CADENCE EVIDENCE within 2 windows (480 ticks) at
  every phase; returns 8.33 ms apart with waits near 0: never; swaps that never wait at a fixed 144: NOT
  CONFIRMED at the end of the observation period, never FIXED; a schedule skipping most A's: INSUFFICIENT
  EVIDENCE, logged once. Red against rev 2's filter: 35 of 140 phases blind at 144.000.
- `test_sub_sim_vrr21_guard`: D falling by its maximum each tick with B late by 0-2 ms and wakes oversleeping by
  0.5 ms: no two swap calls closer than G, every A either at `A_min` or skipped, the accounting identities hold.
- `test_sub_sim_vrr21_heavy`: GPU-ready past `t_A + S` on every third tick, then on every tick: skips (not
  drops), D at its cap, then a loss (6.2 step 3) or a watchdog trip (persistent skips), whichever comes first;
  the lost state at least 59.9 ticks a second.
- `test_sub_sim_vrr21_reset`: each event of 7.4's table resets what the table says, also while the schedule is
  inactive.
- `test_sub_sim_vrr21_240`: a 240 Hz VRR panel as the F1 test, S = 3.87 ms (eligible only once that class is
  added, D10).
- A 120 Hz-maximum VRR panel with the opt-in: the fixed path runs (at the ceiling), every existing sim's result
  unchanged.

### 10.2 Route VERIFY (headless, Linux, software GL)

As in frame-interpolation 8.4: `ALBW_FPS=120 ALBW_FPS_FORCE=1 ALBW_VRR=1 ALBW_VRR_FORCE=1` under
`ALBW_SPEED=0`, `tools/overnight/route_press.txt` to frame 7000, with and without `ALBW_INTERP_VERIFY`; the
`ALBW_INTERP_HASH` file equals an off run's of its class; same-process (save 5600, load 6000) and
fresh-process save / load. Pacing must not change game state. (The headless gates run unlimited,
`ALBW_SPEED=0`, where the pacer does not wait in real time, so this gate proves that the VRR path leaves
game state alone, not its timing; the sims and the playtest cover timing.)

### 10.3 Playtest telemetry and acceptance

The game's own figures say what it asked for; only PresentMon's display durations say what the panel showed.
So acceptance reads PresentMon, per swap chain (`SwapChainAddress`) and per present mode, over play outside
area loads (the loads located from `albw.log`), and the game's trace explains failures. A run whose PresentMon
file cannot classify the GL presents (4.2, 9.1) cannot pass.

**Trace (`ALBW_PACE_TRACE=1`).** For (f): the state machine's state counts, ticks excused (provisional and
steady), abandons by cause, φ̂ and ρ. For (a): the mode, D p50 / p95 and its censored share, the swap-call
error against `t_A` / `t_B` (p50 / p99), A and B swap waits p50 / p99, the quantisation share, skips, the
detector's state, the watchdog's counters and trips.

**Pass for Phase 1, (f)** (a paired playtest at 120 Hz: two runs of at least 15 minutes, about two φ drift
cycles, the same route, switch on and off, order alternated):

- 0 F1 losses with the switch on (a loss whose lateness matched φ̂), and the loss count lower than the switch
  off;
- display durations other than one refresh (outside 8.33 ± 0.5 ms) under 0.5 % of presents with the switch on;
  the longest hold outside loads at most 25 ms;
- the excused-tick count matching the time spent STEADY;
- the owner's verdict on feel, switch on against off, with the paired sims' latency figures (10.1) in front of
  him. If the verdict is "no better", the switch is deleted, not kept.

**Pass for Phase 3, (a)** (at 144 Hz with VRR verified outside the game: the indicator on and a hardware flip
mode in PresentMon; 10 minutes of play):

- display duration error against 8.33 ms, both tails: p50 within 0.3 ms, p95 within 1.0 ms, p99 within 2.0
  ms; under 1 % of durations below 7.5 ms and under 2 % above 9.2 ms;
- dropped presents (never displayed) under 1 %;
- the longest hold at most 25 ms;
- the displayed rate 119-121 pictures a second for the game's swap chain in its flip mode;
- no loss and no watchdog trip; skips under 1 % of ticks;
- the owner's verdict on smoothness against frame_rate 60 at 144 Hz.

Fail on any of these keeps the feature off by default and unadvertised in the README.

## 11. Decisions (Sean)

Each decision lists the choices and what follows from each. "Rec." marks the recommendation. Sean approved
every recommendation on 2026-12-17; each decision's first line records it.

- **D1: run Phase 0 (9.1, corrected) before any VRR code.**
  - **Decided (Sean, 2026-12-17): (a), run Phase 0 (9.1) before any VRR code.**
  - (a) Yes (rec.): about half an hour of the owner's time with every setting recorded and restored; if VRR
    never engages at interval 1, (a) (about 1000-1800 lines with its sims) is never written.
  - (b) No, build (a) straight away: saves the half hour, risks building a mode that cannot engage on the
    owner's driver.
- **D2: if VRR engages only with "Prefer layered on DXGI swapchain".**
  - **Decided (Sean, 2026-12-17): (a), ship (a) with the setting as a program profile for `ALBW.exe` if Phase 0 shows the profile is enough; (c), do not ship (a), if only the global setting works.**
  - (a) Ship (a) and document the setting **as a program profile for `ALBW.exe`** (rec., if Phase 0 shows the
    profile is enough): the feature is opt-in and no other application changes. The setting reportedly
    resets with driver updates (one forum report,
    <https://steamcommunity.com/app/392160/discussions/0/3830918083255323164/>, L); the README says so.
  - (b) Ship it even if only the global setting works: the README then says plainly that it changes how every
    other GL / Vulkan app presents. Not recommended: a support burden for a convenience feature.
  - (c) Do not ship (a): 144 Hz owners set the panel to 120 Hz instead. The recommendation if only (b) works.
- **D3: opt-in UX.**
  - **Decided (Sean, 2026-12-17): (a), a separate `vrr 0|1` setting and Esc row.**
  - (a) A separate `vrr 0|1` setting and Esc row (rec.): one more row; `frame_rate` keeps meaning "pictures
    a second", and the VRR fact about the setup is stated once.
  - (b) A `frame_rate` value "120 VRR": no new row; but the row then mixes a rate with a display fact, and
    switching panels means re-picking the rate.
- **D4: swap interval in VRR 2:1.**
  - **Decided (Sean, 2026-12-17): (a), swap interval 1, only if Phase 0 shows VRR engaging at interval 1; (c), do not build (a), if VRR engages at interval 0 only.**
  - (a) 1 (rec.), **only if Phase 0 shows VRR engaging at interval 1**: by the display model (4.5) a late
    canonical picture within 1 / max of the in-between one waits instead of tearing, and on blocking paths a
    fixed cadence is detectable (7.3). Not an API guarantee.
  - (b) 0 (the playtest 3 analysis, frame-interpolation 7.1 Free mode): late swaps are hidden (a tear instead
    of a wait), and the detector loses its blocking test.
  - (c) If VRR engages at interval 0 only: do not build (a) (rec. in that case); (b) would need its own design
    and review.
- **D5: the latency offset D.**
  - **Decided (Sean, 2026-12-17): (a), adaptive D with 5.1's numbers; a fixed D stays as the debug override `ALBW_VRR_D_US`.**
  - (a) Adaptive, with 5.1's numbers (rec.): the right-censored p95 of vblank-to-GPU-ready plus 0.5 ms, within
    [1.0 ms, T/2 − 1.0 ms], starting at the cap, up at once on a skip, down at most 0.05 ms a tick; latency
    only as large as the work needs; the most code of the three.
  - (b) 0, swap as soon as GPU-ready: lowest latency; the work's jitter (1-3 ms) shows as uneven frame times,
    which VRR displays faithfully; and it needs the spacing guard more often.
  - (c) Fixed (for example 6 ms): simplest; too high wastes latency on light scenes, too low skips on heavy
    ones. Useful as the debug override `ALBW_VRR_D_US`.
- **D6: what the VRR detector does.**
  - **Decided (Sean, 2026-12-17): (a), fall back on fixed-cadence evidence only; INSUFFICIENT EVIDENCE and NOT CONFIRMED keep running on the user's word and say so once.**
  - (a) Fall back on fixed-cadence evidence only; INSUFFICIENT EVIDENCE and NOT CONFIRMED keep running on the
    user's word and say so once (rec.): a user with VRR off on a blocking path gets 60 Hz pacing and a status
    line instead of a 24 Hz judder; on a path that never waits nothing can be shown, and the log says that.
  - (b) Log only: never wrong about the user's setup, but a wrong opt-in judders until the user notices.
- **D7: NVAPI VRR detection.**
  - **Decided (Sean, 2026-12-17): (a), no NVAPI detection now.**
  - (a) Not now (rec.): no NVIDIA-only code path in the 32-bit MinGW loader; the blind spot stays on
    non-blocking paths.
  - (b) Build it: the only real "VRR active" signal on Windows, NVIDIA only; unknown effort, untested from
    our loader.
- **D8: F1 on a fixed 120 Hz cadence.**
  - **Decided (Sean, 2026-12-17): (a), prototype (f) behind `ALBW_SUB_STEADY=1`, red tests first; a paired playtest then decides default on, switch, or delete.**
  - **Outcome (Sean, 2026-12-17): delete.** The paired playtest was clearly negative (5.6's playtest result); the prototype was not merged, and the slips are accepted as in (c) for now.
  - (a) Build (f) as a prototype behind `ALBW_SUB_STEADY=1`, red tests first, then a paired playtest decides
    default on, switch, or delete (rec.): it targets the losses that dominated the owner's runs, at no GPU
    cost; the price by the model is +8.33 ms of display age on the guest grid but only +1.8 to +5.3 ms from
    the tick's start (R − φ), for as long as the late state lasts (5.6: possibly most of a 7-8 minute drift
    cycle).
  - (b) Build (f) on by default straight away: saves a playtest round; ships a latency trade nobody has felt.
  - (c) Accept the slips and keep measuring: no code, no latency change; about 8 losses per 10 minutes stay.
- **D9: fixed 144, N:M, RT64-style.**
  - **Decided (Sean, 2026-12-17): (a), fixed 144, N:M and the RT64-style schedule stay cut; frame-interpolation D8's reason is rewritten from presentation feedback to cost.**
  - (a) Keep them cut, and rewrite frame-interpolation D8's reason from presentation feedback to cost (rec.):
    2.2-2.4 replays a tick, against the low-end niche.
  - (b) Revisit if replay cost at scale 1-2 is measured low and 144 Hz non-VRR users ask.
- **D10: which panels (a) accepts.**
  - **Decided (Sean, 2026-12-17): (a), the measured 144 Hz class only (143.5-144.5 Hz) at first, each further class after its own playtest, never below 128 Hz.**
  - (a) The measured 144 Hz class only, 143.5-144.5 Hz, at first; each further class (165, 170, 240) after its
    own playtest; never below 128 Hz (rec.): S is 1.0-1.1 ms at 144, 0.22 ms at 128.
  - (b) Every reported rate of 128 Hz or more (rev 2): covers more panels untested, with almost no skip window
    at the low end.
- **D11: what the capacity watchdog does after it trips (6.3).**
  - **Decided (Sean, 2026-12-17): (a), the usual backoff, and after 3 trips in one display session canonical-only until a reset event, with the status `120 Hz (display too slow)`.**
  - (a) The usual backoff, and after 3 trips in one display session canonical-only until a reset event, with
    the status `120 Hz (display too slow)` (rec.): at most three short episodes of 40-ish ticks a second, then
    60 Hz pacing for good.
  - (b) Retry forever with the backoff, like a loss: recovers by itself if the display recovers, at the price
    of a hitch every 5 s on a display that never will.

## 12. Risks

- VRR never engages for this window under the default driver setting, or only at interval 0, or only with a
  global present-method change (Phase 0 decides; D2, D4).
- The detector is blind on swaps that never wait; there a user with VRR off sees a 24 Hz judder until they
  turn the setting off. The watchdog still protects the guest clock there.
- The watchdog's thresholds (6.3) are set from models, not from a slow display seen in the field; a real one
  may trip it later or earlier than the sims say.
- The fence wait removes CPU / GPU overlap for the in-between picture in VRR mode, which may cost
  throughput on a GPU-bound scene; the skip rule then gives the picture back rather than slowing the game.
- A fence says GPU-ready, not displayed; on a driver with a deep queue the flip can still come late, and only
  PresentMon sees that (10.3).
- (f) widens what the judging rule tolerates; its guards (growth, one vblank, the excuse cap) are only as good
  as the slow-display sims, which must stay red-first for every change to it.
- (f) holds the late state far longer than "while φ is in the work band" (5.6). If the owner feels it, the
  fallback is D8 (c), or a later rule that drops one in-between picture on purpose once φ leaves the work
  band to return to the early state.
- (f)'s latency figures are the model's; nothing we have measures input-to-display.
- At internal scale 8, vblank-to-GPU-ready of composite A may exceed `D_cap` (5.1), so (a) may skip often
  there; Phase 2's first step measures it, and a lower scale is the user's remedy, as for fixed 2:1.
- Everything here rests on one owner machine (RTX 3090, NVIDIA GL). AMD, Intel and Linux compositors are
  unmeasured; the README says so.
