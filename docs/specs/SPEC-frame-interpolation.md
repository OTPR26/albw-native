# SPEC: 120 / 144 FPS & VRR Frame Interpolation

| | |
|---|---|
| Status | DRAFT rev 3 (2026-12-10): audited against `origin/master` @ `2939443d`; Wave 1 (Claude Fable 5.2 Max) and Wave 2 (GPT 6.2 Sol xhigh) adversarial first-principles reviews adjudicated. Wave 2C (2026-12-14): alpha admission + `ALBW_INTERP_ALPHA` debug present; gate (3) and the 5.2.3 presentation half met under the debug present (section 8.2); line references refreshed (sections 5.3, 6, 7). Owner decisions 2026-12-14 (D5–D10, section 9): Pre-Phase runtime gates recorded after the fact on `0701b6f7` (section 8.1), latency A/B moved to SPEC-perf-metrics Phase 2; light pairing key; no pending-cut game hook; Phase 2 ships 120 Hz, locked 144 Hz cut, VRR later; SDL frontend only. Wave 2F.2 (2026-12-16/17): skinned-palette scope - capture-time skeleton snapshots from post-write identity tags, hierarchy-exact palettes at every in-between picture (section 8.3) |
| Base | `origin/master` @ `2939443d` |
| Related | [ISSUES_TRIAGE.md](../../ISSUES_TRIAGE.md) Issue #3 ("120+ FPS"), PR #49 (unified 60 Hz pacing & dual-motor rumble), PR #71 (MTSDF pause UI & OSD), PR #80/#88 (`ss_convert` & RomFS protection), v0.4.1 (`GL_HIDDEN` `.dynsym` & `video_driver.h`), `qol_plat.c` (`ALBW_RECORD` / `ALBW_REPLAY`) |
| Decision owner | Sean |

All paths are relative to the repository root; links are written relative to this file. Line numbers
were verified against `2939443d` and may drift: prefer the named symbol when they disagree.
*(verified)* facts were checked directly in source; *(unmeasured)* timings/budgets require Linux /
Windows / Android runtime instrumentation before locking shipping refresh ceilings (Phase 0 telemetry;
input-to-present latency in [SPEC-perf-metrics](SPEC-perf-metrics.md) Phase 2, decision D5).

**North Star Goal:** Buttery-smooth, responsive high-refresh gameplay (**120 Hz, 144 Hz, 165/240 Hz,
and VRR**) with **minimal input-to-photon latency** (equal to or *lower* than today's 60 Hz port)
and **microscopic, rock-steady frame times**, while keeping ALBW's fixed **60 Hz** simulation
determinism, audio sync, input record/replay, and same-build save / load 100% intact
(cross-build save-state loading is best-effort since 2026-12-10, AGENTS.md section 2). Scope decided
2026-12-14 (D8): Phase 2 ships locked 120 Hz (2:1); locked 144 Hz (`5:12`) is cut; VRR is a later
best-effort item.

---

## 1. Executive Summary & Architecture Overview

**Two-Stage Strategy:**

1. **Pre-Phase Prerequisite PR (Independent ~16.67 ms Latency Win at 60 Hz): Unsplit
   Render-then-Present via `func_0032259C` Wrapper.**
   In today's [func_00322460.c](../../decomp/src/ghidra_fallback/ghidra_analyzed5_v4/003/func_00322460.c)
   frame loop, the game finishes Calc + Draw into `cmdlist[cur]` (list `k`), swaps frame `k - 1`
   in `func_0032259C`, sleeps ~16.67 ms in `func_00322880` (`present_maybe` -> `plat_end_frame`),
   and only *after* sleeping runs `func_00601390` (`nngxRunCmdlist`) for list `k`. Instead of
   splitting `kick()` inside `render_scanout(0)` (rejected in Wave 2 due to FBO loss, unsealed
   `G.bound`, triple-buffer desync, and uncommitted save-point transactions), a native wrapper on
   `func_0032259C` executes the **complete, unsplit `func_00601390()`** at the end of `0032259C`
   while display CS is still held, swaps the exact current-slot display buffers `i = param_1[0x49]`
   (mirroring the game's own [func_00322BF0.c](../../decomp/src/ghidra_fallback/ghidra_analyzed5_v4/003/func_00322BF0.c)
   lines 59–72), and unlocks display CS *before* `00322880`'s 16.67 ms wait. This cuts ~16.67 ms
   of latency even at 60 Hz (`~6.5 ms` input-to-swap) and makes `curr_frame == frame k` at present
   time (`~7.5 ms` first / `~16 ms` full response at 120 Hz), with zero changes to `present_maybe`,
   `wait_vblank`, `plat_end_frame`, or `func_00601390`.
2. **Phases 0–3: Resolved-Draw Sandboxed Replay + Submission-Scoped Provenance + Decoupled
   Display Scheduling.**
   - **Resource-isolated replay sandbox (`native/render/interp.{h,c}` + `render.c`):** Captures
     resolved draw packets, a versioned RTT pass dependency graph, retained sampler/program/LUT
     snapshots, and pre-uploaded frame-owned GL VBO/IBOs with replay-owned VAOs. Replay renders
     strictly into twin attachments, dedicated replay fog/fraglight LUT textures, and a dedicated
     `replay_screen[0]` presentation target — leaving real `Display` images, canonical
     `screens[0..1]`, live shared LUT textures, and live renderer state untouched.
   - **Lock-free invalidation generations:** Loader/background hooks bump an atomic generation
     counter (zero lock inversion with `gfx g_lock -> render g_lock -> h3d g_mx`); retirement of
     replay-owned GL resources is deferred while a replay frame references them. Canonical textures
     change in place, never between the sub-frames of a pair, and a frame that samples a changed
     texture is made ineligible for replay as the current frame (5.3.2).
   - **Submission-owned semantic metadata & full math:** Keeps changing pose floats out of
     `render_rec()`'s op pool (avoiding `BOOT_LOG 208` pool-GC hitches), tracks pass / model /
     mesh-submesh / material-light-set scopes independently, reconstructs full parent-local
     skeleton hierarchies (`func_00676BF4` layout, zero joint opening and zero 13.4% sword-swing
     shrinkage), and recovers world-space fragment lights via the exact producing `ViewMtx`
     inverse (`V_prod^-1`, zero `sdk/light.c` hooks and zero view-space chord error).
   - **Independent guest 60 Hz clock + display scheduling:** Keeps the guest 60 Hz vblank clock
     cleanly decoupled from display swaps, ships locked 120 Hz (`2:1`), and makes maintenance
     resumable with a guaranteed progress rule. Locked 144 Hz (`5:12`) needs measured presentation
     feedback that no platform provides and is cut; Free mode (VRR, waking before replay+composite)
     is a later best-effort item (D8).

---

## 2. Non-Negotiable Repository Invariants

Every PR must preserve all verified repository invariants ([AGENTS.md](../../AGENTS.md)):

1. **Save-State Static Exclusion ([tools/gen_ssmap.py](../../tools/gen_ssmap.py) lines 23–31):**
   - Excluded (host-side): `/native/platform/*`, `/native/render/*`,
     `/native/audio/(output|fx|mixer)\.o$`,
     `/native/runtime/(prof|crash|fatal|entry|lowmem|savestate|ss_ctx|ss_convert|pmem)\.o$`,
     `/native/sdk/(os|gfx|fs|memory|snd|light)\.o$`, `/native/assets/*`.
   - Saved in save states: `/native/sdk/{h3d,eft,lyt,prim,gr,h3d_fog}.o`, `/native/game/*`,
     `/native/gameplay/*`, all decompiled objects (`MAX_STATIC_RANGES = 248`).
   - **Rule:** Zero new static variables (including cached `getenv` statics, per
     [native/SAVESTATES.md](../../native/SAVESTATES.md) line 54) in saved modules. All
     interpolation state/arenas live in `native/render/interp.c` and `native/platform/`.
2. **Save-State Binary Serialization Stability:**
   - `render_pool_export()` ([native/render/render.c](../../native/render/render.c) line 4676)
     serializes `ROp` via `op_len()`; `h3d_ss_state()` ([native/render/h3d.c](../../native/render/h3d.c)
     line 435) saves blob/vertex registry pointers (index buffers are dropped on load);
     `light_ss_export()` ([native/sdk/light.c](../../native/sdk/light.c) line 97) serializes
     `sizeof(Side)` (`LSD1`); `albw_gfx_ss_write()` serializes `sizeof(G)`.
   - **Rule:** Prefer not to alter `sizeof(ROp)`, `H3dVtx`, `struct Side`, or `struct G`. If one
     changes, a state of an older build must be refused by the section size check, not misread.
3. **Save/Load Gates ([AGENTS.md](../../AGENTS.md) §2, revised 2026-12-10):**
   - Same-build save / load is required: gate every PR on (1) same-process save + load and
     (2) fresh-process save + load of a busy-3D state.
   - Cross-build loading is best-effort: no parked-function prologue / callsite preservation, no
     `never_blocks[]` additions and no `ss_convert.c` hardening are required, and a refused older
     state is acceptable. `tools/link.sh`'s automatic `never_blocks[]` check must still pass.
4. **Weak-Hook, `.dynsym`, Host-Test & Cross-Platform ABI Hygiene ([AGENTS.md](../../AGENTS.md) §1, §3, §5):**
   - Never declare bare undefined `__attribute__((weak))` symbols; provide weak default bodies
     where optional. Extend [tools/link.sh:265](../../tools/link.sh) tripwire regex to also reject
     `interp_` symbols in `build/stubs.c` (alongside `ALBW_`/`albw_` and the rumble audit).
   - Wire `native/render/interp.c` into BOTH [native/render/test/build.sh](../../native/render/test/build.sh)
     AND `suite_render_standalone()` in [tools/run_host_tests.sh:413](../../tools/run_host_tests.sh)
     (it compiles `render_shadow_test` directly).
   - All GL function pointers in `interp.c` remain `static` / `GL_HIDDEN` with `GLPCS` calling
     convention ([gl.h:134](../../native/platform/gl.h)); zero exported `gl*`/`egl*`/`glX*`
     symbols in `.dynsym`.
   - Keep `-msse2 -mfpmath=sse` x86-only; follow existing ARM/Android FP flags in
     [tools/link.sh:13](../../tools/link.sh). OpenGL 3.3 Core + OpenGL ES 3.2 only.
   - All non-weak `UND` dynamic symbols in `build/win/albw` (including any backend timing calls)
     must pass [windows/build_windows.sh:66](../../windows/build_windows.sh) against
     [windows/loader.c](../../windows/loader.c) and `SDL3.dll` (`AGENTS.md §5`).
   - *Platform build scope note:* `tools/link.sh` currently builds Linux x86, Linux armhf, Windows
     (`build_windows.sh`), and Android (`armeabi-v7a`). macOS is a design target only until a
     macOS link target exists in the repository.
5. **Once-Per-Tick Determinism:**
   - `albw_ss_frame_point()`, `shot_maybe()`, `prof_frame()`, `plat_rumble_frame()`,
     `plat_qol_input()` ([qol_plat.c:295](../../native/platform/qol_plat.c), `ALBW_RECORD`/
     `ALBW_REPLAY`), `plat_qol_frame()`, and bottom-screen PBO readers (`title_composite`,
     `items_composite`, `skip_composite`) run strictly once per 60 Hz guest tick on untouched
     canonical targets. Hotkeys and save-state requests arriving during sub-frames queue to the
     guest tick boundary.

---

## 3. Architectural Alternatives & Disqualified Paths

| Criterion | **Recommended: Unsplit Render-then-Present + Resolved Sandboxed Replay** | Re-invoke Game Draw Phase (SoH / Zelda64Recomp) | Pure Untagged `render.c` Replay | Screen-Space Motion-Vector / Depth Warp | Native 120/144 Hz Simulation (`dt`) |
|---|---|---|---|---|---|
| **Feasibility in `albw-native`** | **Very High** — native `ROp` stream + submission-owned provenance | **Unsafe** — draw phase mutates particle sim, capture ring, double-buffered sub-lists | High technically, fragile matching | Medium (extra MRT/MV + disocclusion pass) | **Infeasible** (~26k fixed-60Hz decomp funcs) |
| **Input-to-Photon Latency** | **~7.5 ms first / ~16 ms full at 120 Hz** (faster than today's ~23 ms 60 Hz) | Comparable if draw-order fixed | Comparable only with Pre-Phase | Worse (+1 full rendered frame) | Lowest (infeasible) |
| **Visual Fidelity** | **Excellent** (parent-local hierarchy skinning, world-recovered lights, versioned RTT twins) | Risky (re-entry breaks RTT/capture ring) | Broken on cull-order shifts, bone hierarchy, lights | Ghosting/disocclusion halos on Link, water, shadows, HUD | N/A |
| **Sub-Frame Cost** | **Low** (zero guest RAM reads, pre-uploaded GL buffers, `alpha == 1.0` bypass) | Higher (re-runs game C++ trees) | Low | High on GLES 3.2 / iGPUs | Higher CPU |
| **Save-State Safety** | **Very High** (`present_maybe`/`wait_vblank`/`plat_end_frame` untouched; atomic Pre-Phase) | **High Risk** (mutates 3DS RAM mid-tick) | Very High | High | Destroys determinism |

*Verified disqualifications:* `func_002E3DF4` -> `func_003F8250` ([native/sdk/eft.c:145](../../native/sdk/eft.c))
fuses particle stepping with draw emission and emitter reaping; `func_0014C108` destructively pops
a capture ring; `func_002FE9CC`/`002FEA3C` flip double-buffered sub-lists;
[native/gameplay/link_walk.c:18](../../native/gameplay/link_walk.c) hardcodes per-frame timestep-1
integration (`SPEED_ON_GROUND = 0.095f`) alongside hundreds of integer `StateMgr` frame counters.

---

## 4. Pre-Phase Prerequisite PR: Unsplit Render-then-Present at 60 Hz

### 4.1 Why Rev 2's Split-Kick Inside `render_scanout(0)` Was Replaced
Wave 2 (GPT 6.2 Sol) proved four fatal defects in trying to run a split `kick()` out of
`render_scanout(0)`: (1) `render_transfer`/`render_block_copy` clobber `screens[0].fbo` bound by
`plat_begin_screen(0)`; (2) `G.bound` is a mutable write cursor touched by `004960AC`, `0049A944`,
`00322BF0`, `wait_vblank_paced`, `albw_gfx_service`, and loader `00504ED0`, not an atomic seal;
(3) substituting `early_dst` while `G.shown_mem` names `(i+2)%3` desyncs the triple buffer, breaks
`albw_gfx_screens_shown()`, breaks the `0x18a` 30 Hz bottom gate, and cannot distinguish left vs
right eye buffers by dimensions; and (4) splitting `RQ_COPY` (`render_block_copy` without
`texture_copy`) breaks intra-batch dependencies while running `RQ_B2L` before `albw_ss_frame_point`
creates a save point inside an uncommitted renderer transaction.

### 4.2 Unsplit Coherent Execution via `func_0032259C` Wrapper
In [func_00322460.c](../../decomp/src/ghidra_fallback/ghidra_analyzed5_v4/003/func_00322460.c)
(lines 32–56) *(verified)*, every normal gameplay tick holds display CS (`*DAT_00322570`), records
all Calc + Draw commands into `cmdlist[cur]` targeting display buffer slot `i = param_1[0x49]`,
calls `VCALL(self, 0x78)` (`func_0032259C`), unlocks display CS, calls `VCALL(self, 0x7C)`
(`func_00322880` -> `present_maybe` -> 16.67 ms wait), re-locks display CS, and runs
`func_00601390()` (`nngxRunCmdlist`).

The game itself ALREADY has an exact render-then-swap sequence in
[func_00322BF0.c](../../decomp/src/ghidra_fallback/ghidra_analyzed5_v4/003/func_00322BF0.c)
(lines 46–72) *(verified)* using slot `i = param_1[0x49]` (`0x400`: `param_1[i + 0x4c]`,
`0x410`: `param_1[i + 0x57]`, `0x401`: `param_1[i + 0x4f]` gated by `*(char*)((int)param_1 + 0x18a) == 0`).

**Clean Pre-Phase Mechanism (restricted strictly to the proven `00322460` -> `0032259C` producer):**
Wrap `func_0032259C` via [native/wraps.txt](../../native/wraps.txt) (strong `func_0032259C` calling
`func_0032259C__decomp`, leaving `func_00322460`, `00322880`, `present_maybe`, `wait_vblank`,
`plat_end_frame`, and `func_00601390` **100% unchanged**):

1. Call `func_0032259C__decomp(param_1, param_2, param_3)` as usual.
   - On frame 0 (`param_1[0x53] < 1`), `0032259C__decomp` returns early and line 50 of `00322460`
     runs frame 0 normally (clean boot/first-present behavior).
   - On normal ticks (`param_1[0x53] >= 1`), `0032259C__decomp` clears `cmdlist[1 - cur]`, swaps
     slot `(i + 2) % 3` (idempotent when already shown at that serial!), and re-binds `cmdlist[cur]`
     (list `k`, 100% sealed, display CS still held!).
2. If `ALBW_RENDER_EARLY` is enabled (A/B toggle; default on once validated) and `param_1[0x53] >= 1`
   and the bound list still has unexecuted requests (`req_run < req_used`, naturally false if
   HOME/Sleep applet `00322944`/`0032274C` already drained via `00322BF0`):
   - Call `func_003E35DC(func_0010EE40(), func_001022F4())` (honors `ALBW_FLUSH_INVAL=1`; no-op by
     default at [gfx.c:830](../../native/sdk/gfx.c)).
   - Call the **original, unsplit `func_00601390()` (`nngxRunCmdlist` -> full `kick()`)** —
     executing `RQ_DMA`, `RQ_FILL`, `RQ_CMD3D`, `RQ_COPY` + `texture_copy`, `RQ_B2L` +
     `frame_into`, `req_run++`, and completion callback `0049AD24` in **100% original order**!
   - Bind and swap slot `i = param_1[0x49]` using the exact explicit buffer IDs and `0x18a` gate
     of `func_00322BF0.c:59–72`:
     - `func_005FEF2C(0x400, ...); func_005FF5DC(param_1[i + 0x4c]);`
     - `func_005FEF2C(0x410, ...); func_005FF5DC(param_1[i + 0x57]);`
     - If `*(char*)((int)param_1 + 0x18a) == 0`: `func_005FEF2C(0x401, ...); func_005FF5DC(param_1[i + 0x4f]); nngxSwapBuffers(0x402);` else `nngxSwapBuffers(0x400);`
   - Seal the canonical submission metadata (`submission_id`, `render_cfg_gen`, `disp_id[2]`) for
     Phase 0 capture.
3. Return to `func_00322460`:
   - Line 37 unlocks display CS (`*DAT_00322570`) **before** `00322880`'s 16.67 ms wait (zero
     loader starvation, preserving [BOOT_LOG.md:133](../../native/BOOT_LOG.md)).
   - `00322880` -> `present_maybe()` -> `present_now()` scans out `G.shown_mem[0..1]` (which IS
     now canonical tick `k`!) into `screens[0..1]`, runs `albw_ss_frame_point()` on a **100%
     committed renderer/GFX1 state**, and sleeps 16.67 ms.
   - Line 50 calls `func_00601390()` on `cmdlist[cur]`, where `l->req_run == l->req_used` already
     (`done == 0`), making it a clean natural no-op! Lines 51–55 flip `cur` and advance
     `param_1[0x49] = (i + 1) % 3`.

### 4.3 Latency Impact & Pre-Phase Verification Gates
| Pipeline *(illustrated: `W = 4 ms`, `2.5 ms` headroom; unmeasured: SPEC-perf-metrics Phase 2 measures it, D5)* | First visible response | Full response |
|---|---|---|
| Today: 60 Hz VSync lock + late start | ≈ 23 ms | ≈ 23 ms |
| Today: 60 Hz software pacing | ≈ 21 ms | ≈ 21 ms |
| **Pre-Phase: Render-then-present, 60 Hz (lock + late start)** | **≈ 6.5 ms** | **≈ 6.5 ms** |
| **Pre-Phase + Interp: Render-then-present, 120 Hz** | **≈ 7.5 ms** | **≈ 16 ms** |

**Mandatory Pre-Phase Verification Gates** (the Pre-Phase shipped as PR #96, merged 2026-12-10 with
`ALBW_RENDER_EARLY` on by default; its runtime gates were recorded after the fact, decision D5, results
in section 8.1):
1. End-to-end input latency (`ALBW_RENDER_EARLY=0` vs default): moved to
   [SPEC-perf-metrics](SPEC-perf-metrics.md) Phase 2 (input-to-present latency, its section 4.5), since
   no latency instrumentation exists yet (D5). The table above stays an estimate until then.
2. Audit `func_0049AD24` (`vtbl+0x8C`, GPU-done tick callback) firing ~16 ms earlier and the
   save-state parking of `0032259C` (same-build save / load safety: PR #96 found that it can park a
   saved thread, during player-name keyboard entry `00458E18 -> 0032274C -> 00322BF0 -> vtbl+0x7C`, so
   it stays out of `never_blocks[]` and its wrapper keeps no state); verify `render_frame_end()`'s
   `albw_view_refresh()` / `plat_frame_end_hook()` (widescreen/zoom toggle) applies cleanly between ticks.
3. Verify first boot (`[0x53] < 1`), alternate framework loops (`004960AC`/`0049A944`/`00322BF0`
   untouched), `RQ_COPY` followed by a draw consuming its destination (`0014C108`), early/fallback
   transitions, bottom-screen 30 Hz cadence (`0x18a`), `albw_gfx_screens_shown()`, 1-frame
   `ALBW_SHOT` baseline shift, and **same-process + fresh-process save/load** (the legacy-release
   state test was dropped on 2026-12-10, section 2.3). `ALBW_RENDER_EARLY` is read once per process,
   so the transition gate runs as two separate processes (D5): the same input with the switch on and
   off, and a state saved in one mode loaded in a fresh process of the other.

---

## 5. Resolved-Draw Sandboxed Replay & Concurrency Contract (Phase 0)

### 5.1 Submission Sealing, Entry-State Capture & Resolved Draw Packets (W2-M1, W2-M4)
- **Explicit sealing:** Seal an `InterpFrame` on a complete canonical submission from the proven
  frame producer (ignoring keepalive presents and incomplete/non-display utility kicks), tagged
  with a monotonic `submission_id` (consecutive across canonical submissions: an aborted kick
  returns its id) and `render_cfg_gen` (bumped on resize, scale, widescreen,
  zoom, save-state load, pause, or display change).
- **Capture hooks:** `render_exec_cmds` ([render.c:5002](../../native/render/render.c)),
  `render_exec_op` ([render.c:4781](../../native/render/render.c) — capturing leaf ops *including*
  decoded/live-translated ops emitted by `ext_call()` at [render/h3d.c:1157](../../native/render/h3d.c)!),
  `render_fill`, `render_transfer` ([render.c:2362](../../native/render/render.c)),
  `render_block_copy` ([render.c:2467](../../native/render/render.c)), `render_draw` /
  `render_draw_indexed` ([render.c:4301](../../native/render/render.c)), and `render/h3d.c` `draw()`.
- **Captured entry state & normalized draw packets:**
  - Snapshot the inherited logical renderer state at submission entry (target/attachment identity,
    viewport/scissor, frag, texunits + enable/coord routing, tev, program/variant, vsf, vsb, attr,
    fog, H3D layout/material, fraglight) so multi-chunk submissions or inherited first-uses replay
    identically to canonical execution.
  - Pack records into a grow-only variable-length byte arena using `op_len(op)`
    ([render.c:4386](../../native/render/render.c)).
  - **Normalized resolved draw packets (W2-M4):** Capture `ROP_DRAW` *after* the `0x80` high-bit
    index-address repair ([render.c:4913](../../native/render/render.c)) and `vmin`/`vmax`
    validation ([render.c:4301](../../native/render/render.c)). Record resolved layout, fixed
    attributes, effective index type/count, base vertex, compiled `Program*`, resolved sampler
    state (LOD clamps, wrap, filter, border), and offsets into a **fenced, frame-owned GL VBO/IBO**
    uploaded **once** at capture. Replay draws through **replay-owned VAOs** (never re-entering
    `vtx_upload_coalesced` or assuming binding `curr_frame.vbo` alters H3D VAOs!).

### 5.2 Versioned RTT Dependency Graph & Complete Sandbox Isolation (W2-C1, W2-C5, W2-M2, W2-M10)
1. **Versioned RTT pass graph (replaces flat `addr -> twin` map):**
   - Model every render-target write, fill, `render_transfer`, and `render_block_copy` with
     resolved `(src_ver, dst_ver, attachment_kind [color|depth|stencil], shape/format, logical &
     physical rects, sph() scaling, clear/load op)`, faithfully distinguishing `surface_at()`
     containing matches, `bind_unit()` exact-base RTT matches ([render.c:3191](../../native/render/render.c)),
     B2L row-offset transfers + scissor clear on `s->fbo` ([render.c:2443](../../native/render/render.c)),
     and `render_block_copy()` rules ([render.c:2467](../../native/render/render.c)).
   - **Every effective attachment mapped:** Both explicit AND inherited `R.cur_c` / `R.cur_d`
     attachments ([render.c:3616](../../native/render/render.c)) resolve to replay twins — live
     game color or depth/stencil attachments are NEVER bound writable during replay.
   - **Exact bottom-screen pruning:** Prune bottom-screen passes by computing the exact dependency
     closure of the selected top output (never by fragile "after top transfer" heuristics). If a
     partial/blended pass reads an uncaptured prior attachment version, either seed the twin from a
     captured input snapshot or mark the frame ineligible for replay (fall back to canonical).
2. **Dedicated replay LUT textures & full GL state isolation (W2-C5, W2-M1):**
   - Replay uses its own dedicated `R.replay_fog_tex` and `S.replay_tex` (fraglight LUTs) fed from
     immutable captured fog/LUT snapshots — `fog_bind()` ([render.c:3921](../../native/render/render.c))
     and `fraglight_upload()` ([fraglight.c:412](../../native/render/fraglight.c)) NEVER overwrite
     the canonical GL LUT textures!
   - `render_replay_end()` restores exact logical state AND coherently invalidates ALL GL shadow
     caches (`g_glprog_bound`, FBO/tex/VAO/current-attrib shadows, `g_gl_rvao_enabled_valid`,
     `g_cur_fy`, uniform shadows, `FLLoc.gen`), keeps specialization generations monotonic, NEVER
     rewinds live `R.vbo_off`/`R.ibo_off`, and excludes `R.st` counters, deferred fills, and trace
     accumulators from replay.
   - **Shared GL state contract (invariant 2):** capture and replay leave every piece of shared GL
     object / context state a later canonical draw or another GL user can observe exactly as they
     found it: bindings (units 0-7, samplers, framebuffers, VAO, buffers), fixed-function state, the
     current generic vertex attribute values, the contents of every VAO they did not create (VAO 0
     included), and canonical texture / buffer objects. A fresh object name's first bind is checked by
     a binding query before anything is written through it (a rejected bind leaves the previous object
     bound). The one documented exception is the uniform values of render.c's own programs: no other GL
     user binds those programs, and `render_replay_end` invalidates every uniform shadow so canonical
     re-uploads each uniform it reads before drawing - no later draw can observe the replay's values.
   - **Conservative refusals instead of GL emulation:** a sampler object another GL user left bound on
     units 0-3 (checked at capture open and close), a surface without a framebuffer / texture, a
     missing replay VAO, or a rejected first bind make the frame ineligible or the replay fall back.
3. **Canonical `screens[0..1]` vs Presentation Target (W2-C1, W2-M10):**
   - Canonical `screens[0..1]` ALWAYS hold the untouched `alpha = 1.0` canonical images (used by
     `albw_ss_frame_point` thumbnails, `shot_maybe()` / `ALBW_SHOT`, and bottom-screen PBO
     readers!).
   - Interpolated sub-frames (`alpha < 1.0`) render into `R.replay_disp[0]` and scan out into a
     separate **`replay_screen[0]` FBO** (explicitly binding the target FBO before scanout and on
     any fallback clear!). `plat_composite` / `plat_composite_subframe` composites from
     `replay_screen[0]` when `alpha < 1.0` and from canonical `screens[0]` when `alpha == 1.0`
     (zero replay cost at `alpha == 1.0`, zero contamination of thumbnails or `ALBW_SHOT`!).
   - *Status (Wave 2C): the presentation half is met under the debug present.* With `ALBW_INTERP=1
     ALBW_INTERP_ALPHA=<a>` the present replays the sealed frame at `a` into `replay_screen[0]` and
     `plat_composite_to` ([platform.c:3041](../../native/platform/platform.c)) shows that texture for the top screen
     whenever this present's replay succeeded (`interp_present_take`, taken once per `plat_end_frame` at
     [platform.c:3452](../../native/platform/platform.c), cleared after its composites; the top window only with
     `g_separate`); otherwise the canonical `screens[0]`. Canonical `screens[0..1]` are never written, so `ALBW_SHOT` and
     thumbnails stay canonical by construction. The debug present replays at `alpha == 1.0` too
     (`ALBW_INTERP_ALPHA=1`); skipping the replay at `alpha == 1.0` is Phase 2's scheduling. Off on Android (the
     second display's size race, PR #104 F3, is not fixed). Real-game evidence for the platform half (Phase 0's replay
     output equals the canonical target, so identical hashes and shots alone cannot tell which texture was composited):
     a scratch build (never committed) that painted a 64x64 magenta block into the texture `interp_present_take` returns
     showed that block in every `ALBW_WIN_SHOT` window shot of an `ALBW_INTERP_ALPHA=0.5` run (title screen, frames
     600-1500, the top screen only in the window there), while its `ALBW_SHOT` top and bottom shots stayed identical to
     interpolation off. Not covered by that run: the bottom screen's composite (not in the window at those frames) and
     the clear after the composites (no host test compiles `plat_composite_to`).

### 5.3 Resource Version Retention & Lock-Free Concurrency Contract (W2-C6, W2-M3)
1. **Zero lock-order inversions (AB/BA deadlock prevention):**
   - Existing lock order is `gfx g_lock -> render g_lock -> h3d g_mx`. Background/loader hooks
     (`h3d_forget_range`, `h3d_register_file_body`, `h3d_blob_set`, `render_display_unregister`,
     `render_set_scale`, `render_set_widescreen`, `render_mem_written`, fog/fraglight LUT
     registration) **NEVER** acquire `render g_lock` from under `h3d g_mx`, **NEVER** enter replay,
     and **NEVER** delete GL objects directly.
   - Instead, they publish a lock-free atomic invalidation generation:
     `__atomic_fetch_add(&g_interp_inval_gen, 1, __ATOMIC_RELEASE)`.
   - Replay runs on the GL owner against retained immutable frame data, validates
     `g_interp_inval_gen` and `render_cfg_gen` before issuing draws, and holds **zero registry
     locks across swaps, sleeps, or Core-0 token reacquisition**.
2. **Immutable resource versions & deferred retirement (W2-M3):**
   - **Canonical textures change in place, outside the sub-frames of a pair (decided 2026-12-14).** A
     game re-upload (`tex_upload_body`, including the draw-time upload of a dirty texture in
     `bind_unit` during a submission), a texture-pack replacement (`tp_drain`), `tex_prewarm` or mip
     growth writes the entry's own GL object. Before the write, `interp_texture_mutated` makes every
     retained frame that samples that object ineligible (fallback `INTERP_FB_TEX_MUTATED`) and fails a
     capture in progress that already sampled it. No new texture object is published; the earlier
     publish-new design is dropped.
   - Why this costs no in-between frames in practice: replay draws only `curr`'s captured draws, so an
     in-between frame samples `curr`'s textures and never `prev`'s. Pairing never requires `prev`'s
     textures: a previous frame that sealed eligible and was demoted afterwards by an in-place texture
     write (`INTERP_FB_TEX_MUTATED`, capture not failed) is still paired (counted as
     `paired_prev_tex`, "paired-prev-textures-changed"), because Phase 1 takes only host metadata
     (matrices, skeletons, lights, `TexMtx`) and the retained vertex buffers from it. Every other
     ineligibility reason still snaps. All in-place writes, including the draw-time uploads of the next
     submission, happen after every sub-frame of the `(prev, curr)` pair is presented. Only a texture
     that is sampled and then overwritten within the same submission (a mid-submission DMA, block copy
     or draw-time re-upload) fails that capture: that frame cannot be replayed, so the pair ending in it
     shows the canonical frame, and the next pair snaps (its previous frame failed): two ticks without
     in-betweens. Measured on 2026-12-14 (Linux headless, p103
     build, about 30,800 ticks across Link's house, the castle, field areas, area boundaries and menus):
     0 changed-bytes re-uploads without a pack and 0 same-submission losses. With the 4K pack, 119
     replacements landed only in load bursts. Grass and flower sway is a per-instance model matrix,
     texture-pattern animation binds a different texture, and UV scroll is `TexMtx`: none of them
     re-uploads.
   - Invariants that keep this true: (a) no replay or scheduler path may require `prev->eligible`
     beyond the `INTERP_FB_TEX_MUTATED` exception above (`ip_admit`: a previous frame is admitted when
     eligible, or when its only fault is a post-seal texture write); (b) no in-place texture write
     between the sub-frames of a pair: `tp_drain` and `tex_prewarm` run at the tick boundary, and
     `bind_unit`'s draw-time uploads inside the next submission, after the last sub-frame of the pair
     (7.2); (c) all sub-frames of a pair are presented before that tick's `render_frame_end` (7.1).
   - Retire replay-owned GL textures, buffers and VAOs only once no retained frame and no pending GPU
     fence references them.
   - During replay (`R.replaying == 1`), strict **no-validate / no-upload** binds retained GL
     resource versions directly with their captured sampler/program state (never compiling shaders
     synchronously on a miss).
   - **No silent single-draw drops:** If ANY required resource version or dependency is missing or
     invalidated mid-frame, abort replay for that slot and display the **complete canonical frame**
     (never silently dropping an occluder, stencil mask, or RTT producer!).

---

## 6. Submission-Scoped Semantics & Rigorous Math (Phase 1)

### 6.1 Submission-Scoped Provenance & Independent Ownership Scopes (W2-M5, W2-M6)
Wave 2 proved that interning per-frame changing floats (`ROOT0`/`ROOT1`) via `render_rec()` blows
past the 200k-entry op-pool GC threshold (`BOOT_LOG 208` hitch!) and that vertex lights descending
from `c79..c84` down to `c37..c42` overlap bone palettes and straddle 16-register chunks.

**Clean Phase 1 Provenance Design:**
- **Zero changing floats in `render_rec()`:** Changing transforms and skeleton snapshots go into a
  **bounded, submission-owned host metadata arena** inside `native/render/interp.c` (reset each
  submission, zero op-pool growth, zero GC pressure!). Any lightweight in-stream tag (`H3D_INTERP_TAG`
  ignored by `ext_op`) carries only a low-cardinality static/reusable identity or bounded
  submission metadata index (with command-buffer space budgeted explicitly).
- **Four independent ownership scopes (never colliding on one `active_owner_ptr`):**
  1. **Pass / Camera scope:** Tagged at `camera_rec()` ([sdk/h3d.c:1671](../../native/sdk/h3d.c)),
     keyed by validated `(pass_target, view_ptr, lifetime_gen)` (direct callers `00132784`,
     `003BB8EC`, `002FF5D0`, `0054391C` verified non-stack, though not all are `cam+4`).
  2. **Model scope:** Tagged at `func_00170558`, `func_00387E58`, `func_002C3870`, `func_00171510`,
     explicitly carrying inherited model identity across `00170558`'s `prev`-element skip
     ([sdk/h3d.c:2015](../../native/sdk/h3d.c)).
  3. **Skinned palette write provenance (W2-M6; built in Wave 2F.2, section 8.3):** a post-write
     identity tag (`H3D_INTERP_TAG`, `render/h3d.h` `H3D_TAG_PALETTE | H3D_TAG_POST`, packed by
     `h3d_pal_tag_pack`) right after each palette write of `func_005683D0` (`skinned_mesh_rec`,
     [sdk/h3d.c:1875](../../native/sdk/h3d.c)) and `func_00568224` (`list_mesh_rec`,
     [sdk/h3d.c:1843](../../native/sdk/h3d.c)): skeleton, mesh, sub-mesh index (or the cull bone of the
     list path), matrix count, kind, path, start register `G8(loc, 2)`, and the model instance, plumbed
     from the two callers `func_00170558` / `func_00387E58` (the Ghidra-prototype entry points pass 0:
     unknown). A static identity, so equal tags intern into one op-pool entry; recorded only while
     `interp_skin_tags_wanted()` (off, or `ALBW_INTERP_SKIN=0`: the command stream is unchanged).
     The skeleton snapshot is taken by value when the kick executes the tag inside a capture
     (`render/h3d.c` `h3d_cap_palette`; no frame exists while Draw records), once per skeleton per
     submission: parents, the 0x40-byte bone records, world matrices and the model's world matrix.
     Every read is first range-checked against the **committed** heap / device memory
     (`albw_mem_ss_region`, not the `PROT_NONE` reservations), with `1 <= nbones <= 1024`, mode `<= 2`,
     bones `< nbones`, the tag's kind and count equal to the sub-mesh's, and finite inverse binds; a
     failure reads nothing further and refuses that record (bounds, bone range, kind). Snapshots and
     palette records (bones, kind, the copied inverse binds) live in a **separate, bounded per-frame skin
     store** beside the frame arena (512 skeletons, 4096 records, 4 MiB or `ALBW_INTERP_ARENA_MB / 8`):
     past it a record is refused as budget and the skeleton snaps, never the frame (no
     `INTERP_FB_OVERFLOW` from skin data). The ownership walk links each tag to the `3 nb` registers its
     palette ops just wrote and **validates** it: the palette rebuilt from the snapshot
     (`interp_skin_palette`, the same `mtx34` product order as `sdk/h3d.c`, both `-ffp-contract=off`)
     must equal the claimed floats bit for bit, else the skeleton snaps (mismatch). The 16-register
     chunks do not matter (one claim spans them); a draw that reads what is left of a partly overwritten
     palette, before or after another draw took it, snaps the skeleton (the overwrite rule, 6.2.4). The `c79`-down vertex-light overlap is **detected
     per draw, not made immune**: a draw that takes a palette claim, has `B(12)` and a variant that runs
     `vertex_lights`, and whose palette reaches the light registers (`c[85 - 6 n .. 84]`; `i0` is never
     uploaded, so `n = 1`, `c79..c84`) reads those registers as lights too, so its skeleton snaps
     (`VERTL_OVERLAP`; 0 on the route).
  4. **Material / Light-Set scope:** Tracked independently on `func_00565204` (`TexMtx`/`TexTran`)
     and `ROP_FL(FL_POS)` (emitted at [sdk/light.c:204](../../native/sdk/light.c)). Lights pair
     between `prev` and `curr` by the render-side key `(pass, light id, ordinal in draw order)`
     (decision D6, 2026-12-14), read from the captured op stream: no hook in `sdk/light.c`. When the
     light count differs between `prev` and `curr`, the lights snap (replay `curr`) and the reason is
     counted.
  `RPROG_EFT` particle pass camera `c85..c92` is matched by value against the captured 3D camera
  (zero hooks in `sdk/eft.c`; particles step at 60 Hz while camera-locked until Phase 3).

### 6.2 Hierarchy-Exact Skinning, World-Recovered Lights & Guards (W2-M7)
All math runs in IEEE-754 single precision (x86 SSE / ARM VFP, `-ffp-contract=off`), unit-tested
in `native/render/test/interp_test.c`:

1. **Bit-identity fast path (~80–90% of poses):** `memcmp(prev, curr, bytes) == 0` emits `curr`
   verbatim.
2. **Camera `ViewMtx` (`3x4` `[R | t]`):**
   - Extract orthonormal $R$ and world eye $E = -R^T t$; Shepperd $R \to q$; shortest-arc SLERP
     (`nlerp` when $\text{dot} > 0.9995$); LERP $E$; rebuild $t(\alpha) = -R(\alpha) E(\alpha)$.
   - Geometric guards ($\|E_1 - E_0\|_2 > 3.5$, forward dot $< 0.82$, `ProjMtx` ortho/persp flip or
     $>25\%$ focal jump) + the consecutive-submission latch (`INTERP_CUT_NONCONSEC`). On a cut,
     display canonical `curr` at every sub-frame. No pending-cut game hook for now (decision D7,
     2026-12-14): `INTERP_CUT_PENDING` (`func_00120FBC` blend frames `== 0`) stays defined in
     `interp_math.h` (exercised by `interp_test`) but the producer does not set it. A hook is
     added only if Phase 1's visual gate shows a cut that gets through these guards, since it would
     touch the save-state layout.
   - `NormMtx` (`c3..c5`): verify equality with active `ViewMtx` upper 3×3 at capture (`1e-4`);
     derive from `View(α)` if matched, else rigid-interp on its own key. Audit env blocks CALLed
     at [sdk/h3d.c:2239](../../native/sdk/h3d.c) and leave ambiguous values current.
3. **Rigid `WrldMtx` (`3x4` `[A | T]`):**
   - Jump/scale/handedness guards ($\|T_1 - T_0\|_2 > 4.0$, $s_j < 10^{-5}$, scale ratio $>2.5\times$,
     $\text{sign}(\det A)$ flip -> snap to `curr`). Polar/TRS + mirrored-prop handling + SLERP.
4. **Full Parent-Local Hierarchy Skinning (W2-M7 — Zero Joint Opening, Zero Limb Shrinkage):**
   - Verified skeleton layout in [func_00676BF4.c:51–106](../../decomp/src/ghidra_fallback/ghidra_analyzed5_v4/006/func_00676BF4.c):
     `nbones = *(int32_t*)(skel + 0x08)`, `parent_idx[b] = *(uint16_t*)(*(uint32_t*)(skel + 0x04) + 2*b)`
     (root when `parent >= nbones`), world matrices `W[b]` at `*(uint32_t*)(skel + 0x14) + b*0x30`,
     and static `inv_bind[b]` at `G32(G32(mesh, 0x2C), 0x70) + b*0x64 + 0x2C`
     ([sdk/h3d.c:1833,1851](../../native/sdk/h3d.c)).
   - Snapshot `W[0..nbones-1]` once per skeleton per submission into the host arena (shared across
     all submeshes and weapon/shield attachments referencing that `skel`!).
   - At replay (per changed skeleton, cached for the sub-frame):
     - Root bones (`parent >= nbones`): $W_{\text{root}}(\alpha) = \text{TRS\_SLERP}(W_0, W_1, \alpha)$.
     - Child bones in topological order (`parent < nbones`): compute exact parent-local transforms
       $L_0[b] = W_0[\text{parent}]^{-1} W_0[b]$ and $L_1[b] = W_1[\text{parent}]^{-1} W_1[b]$
       (exact for H3D scale mode `0` Standard, and for modes `1` Maya SSC and `2` Softimage only under a
       uniformly scaled parent — for mode `2` a uniform accumulated parent scale, since `func_00677B90`
       applies the componentwise accumulated scale to the unscaled world last; under a NON-uniformly
       scaled parent both yield a sheared local, which cuts and snaps the skeleton — a known limitation,
       shear is not interpolated), interpolate $L[b](\alpha) = \text{TRS\_SLERP}(L_0[b], L_1[b], \alpha)$, and
       reconstruct $W[b](\alpha) = W[\text{parent}](\alpha) \cdot L[b](\alpha)$.
     - Rebuild palette entry: smooth (`kind & 1`) $P_i(\alpha) = W[\text{bone}_i](\alpha) \cdot \text{inv\_bind}[\text{bone}_i]$;
       rigid $P_i(\alpha) = W[\text{bone}_i](\alpha)$. Guard singular parents ($|\det| < 10^{-6}$)
       and child-local offset jumps (more than 4.0 world units through $W_1[\text{parent}]$, an animation
       discontinuity) by snapping the skeleton group cleanly.
   - **Result:** Watertight joints AND rigid, zero-shrinkage 60° sword swings / spin attacks!
   - **Implementation (2F.2, `render/interp.c` `ip_skin_pair` / `ip_skin_eval` / `ip_patch_for`):**
     - *Pairing key.* A current skeleton with a claimed draw pairs with the previous frame's skeleton at
       the same address when both are valid, the previous picture drew it, and their bone count, scale mode,
       parent array, ResModel (or both named by several ResModels in their submission, sharing one of the
       first two) and, when both are known and neither is
       named by several models (`MODEL_MULTI`), the model instance are equal. Palette records are not
       paired: a record's palette is a function of the skeleton pair and its own static bones and inverse
       binds, so draw order, pass count and sub-mesh culling do not matter. `interp_skel_prepare_ex` runs
       once per pair (the 2F.1 mode-1-exact path), with the model's world matrix as a virtual root only
       when both sides have one known model; `interp_skel_eval_ex` runs once per paired replay at alpha.
     - *Snaps (the whole skeleton, never part of it: every draw of it shows the current palette, counted
       by reason, `InterpSkinResult`).* Capture: bounds, budget, kind (any record of the skeleton).
       Walk: validation mismatch (or a tag with no write before it), a draw that reads registers of the
       active palette without taking it - changed by a writer the stream does not show (stale), or left of
       a palette partly overwritten before or after another draw took it (a skinned draw reads `c25..c84`,
       an unskinned one `c25..c27` only: an unskinned draw whose `c25..c27` an unskinned model's matrix or
       the wall strip replaced reads none of it, nothing snaps; counted `overwrite-by-model` when a tagged
       model took them), a vertex-light overlap (6.1 item 3). Pairing: no previous skeleton at that
       address or none of it drawn in the previous picture, the previous skeleton invalid (what it showed
       is not its snapshot),
       identity (the key above differs). Prepare: the guards above and 2F.1's (teleport, shear,
       singular, hierarchy, non-finite, handedness, scale jump, SSC flip / mismatch / degenerate frame;
       mode 2 under a non-uniform parent scale cuts, counted apart). Evaluate: the in-between skeleton
       or **any rebuilt palette product** non-finite or beyond 1e12 (`interp_skin_palette` returns -2;
       all records of the skeleton are rebuilt before any draw is patched): `SNAP_EVAL_NONFINITE` for
       that replay. A main-camera cut (E13) patches nothing.
     - *Bone range.* A bone `>= nbones` refuses its record. A record with a single entry (the list
       path's cull bone `0xFFFF`, a kind-0 matrix) blends with nothing, so only its own draws stay
       current (`bone-range-verbatim`); a record with more entries snaps the whole skeleton.
     - *Patch.* A draw of a record of a lerped skeleton gets the rebuilt palette as one more
       `InterpPatch` span over `c[start .. start + 3 nb - 1]` (the record index is in the patch key, so
       two draws sharing a VSF block and camera but not a palette never share an upload); any other
       palette draw is the current frame's. `ALBW_INTERP_SKIN=0` turns the whole scope off (no tag,
       capture or patch).
5. **World-Recovered Fragment Lights (W2-M7 — Zero `sdk/light.c` Hooks, Zero Chord Error):**
   - For each `FL_POS` light recorded under pass `p` with known orthonormal producing view
     $V_{\text{prod}} = [R_p \mid t_p]$, paired with its `prev` light by `(pass, light id, ordinal
     in draw order)` (D6; a light count that differs between `prev` and `curr` snaps, 6.1):
     - Recover exact world-space endpoints at capture: directional $d_w = -R_p^T d_v$; positional
       $p_w = R_p^T (p_v - t_p)$; spot direction (only when spot enabled!) $s_w = -R_p^T s_v$.
     - At replay: interpolate in world space (LERP $p_w$; shortest-arc SLERP / normalized LERP
       $d_w, s_w$ with near-antipodal guard $\text{dot} < -0.999 \Rightarrow$ snap), then transform
       back by the pass's interpolated $V_p(\alpha)$!
   - Stationary point lights stay rock-solid even during 30°+ camera orbits — zero chord error and
     zero hooks in `sdk/light.c`!
6. **UV Texture-Matrix Wrap (M7):** Apply `d = b - a; d -= roundf(d);` **only** to translation
   components (`m[3]` of each `TexMtx` row, [render/h3d.c:30](../../native/render/h3d.c)) when the
   bound unit's wrap mode is Repeat (`wrap_s == 2` / `wrap_t == 2`); snap otherwise.
7. **Wall-Merge Dynamic Strip (`IOWN_WALL`, W2-M4):** Obey C2 (zero per-sub-frame CPU uploads!).
   Either blend the two retained endpoint vertex buffers in a lightweight shader path (`mix(pos0, pos1, u_alpha)`)
   when topology matches, or snap in Phase 1 and enable shader-blending once topology matching is
   verified.

---

## 7. Decoupled Pacing, Presentation Feedback & Tick Budget (Phase 2)

### 7.1 Decoupling Guest 60 Hz Clock from Display Scheduling (W2-M8)
Wave 2 proved that feeding uneven `2, 2, 3, 2, 3` physical swaps directly into `PaceClock` injects
`13.89 / 20.83 ms` jitter into the guest vblank clock and breaks `PaceLock`'s 92% guard, and that
`SDL_GL_SwapWindow` return timestamps do not equal physical scanout on Wayland FIFO/mailbox, DWM,
GLX, or gamescope.

**Phase 2 scope (decision D8, 2026-12-14):** locked 120 Hz (`2:1`) ships. Locked 144 Hz (`5:12`) is
cut: it needs measured presentation feedback, which no platform provides. Free mode (VRR) is a later
best-effort item, not part of Phase 2. The 144 Hz and Free-mode text below is kept as design record.

**Two-Clock Independence Contract:**
1. **Guest 60 Hz Master Clock (`PaceClock`):** Remains smooth and monotonic for `plat_vblank_count()`
   / `plat_vblank_until()`, audio sync, `00322880` vblank deltas, and `ALBW_RECORD`/`ALBW_REPLAY`
   determinism. Guest tick boundaries never oscillate by `13.89 / 20.83 ms`.
2. **Display Presentation Scheduler:**
   - **Locked Mode (Physically Locked VSync):**
     - **Integer multiples (`n * 60 Hz`: 120 / 180 / 240 Hz):** Clean `n` display intervals per
       guest tick (`alpha = 1/n .. n/n = 1.0`, with `n/n` scanning out canonical `screens[0]`).
       Phase 2 ships `n = 2` (120 Hz, D8).
     - **Locked 144 Hz (`5:12` phase schedule) — cut (D8):** Display slots would fire on the 144 Hz
       crystal while guest ticks advance on the rational `5/12` average clock (e.g., 59.940 Hz on a
       143.855 Hz panel — zero 6.9 s slip), with phase-specific expected intervals in the lock
       guard and **measured presentation feedback** required before advertising physical lock
       (`wp_presentation_time` on Wayland, GLX `OML_sync_control` on X11, `DwmGetCompositionTimingInfo`
       on Windows, with bounded queue depth `<= 1` and explicit clock fallback when feedback is
       unavailable or under nested gamescope). No platform provides that feedback, so it is not built.
     - Advance display phase over missed slots without advancing guest time; if a compositor swap
       stalls, drop remaining sub-frames of the tick immediately to protect 60 Hz audio/sim.
     - *Present paths differ (8.4, the r6 / 2f2-r1 allowance).* On some (NVIDIA with G-Sync in r6) swaps
       never block and the flip wait lands inside GL calls; on others (a fixed 120 Hz cadence in 2f2-r1,
       likely windowed or DWM-composed) the swaps' timing reads as each returning when its own picture
       latches - a hypothesis, not a measured latch: no platform here gives presentation feedback, and a
       saturated queue that returns when an older picture latches shows the same wait and return phase, a
       refresh earlier. If so, on such a path the display's slot phase against the guest grid decides
       slips: a submit past the in-between picture's slot shows it a refresh later, and the tick comes back
       that phase past its deadline. The phase drifts with the two crystals (about 1 ms a minute there) and
       is set at start-up.
   - **Free Mode (VRR / G-Sync / FreeSync or VSync OFF) — later, best effort (D8):**
     - `swap_interval = 0`. Software-paced at an **integer multiple of 60 Hz** inside the VRR
       panel's range (e.g., 120 FPS on 144/165 Hz VRR -> `alpha = [0.5, 1.0]`, 1 replay/tick) or
       user-selected cap (`120`, `144`, `Unlocked`).
     - *Fixed 165 Hz note (W2-M9):* A 120 FPS Free cap on a fixed non-VRR 165 Hz panel still has
       uneven physical frame durations; document explicitly that judder-free output requires VRR
       or an integer multiple (`120 / 180 / 240`).
     - **Early wake before work (W2-M9):** In Free mode, wake ahead of the target presentation
       slot by `replay_est_ns + composite_est_ns` (NOT right before swap!), and cap sub-frame spin
       tails (`<= 300 us`) while leaving `pace_mark_work_end()` ([platform.c:3087](../../native/platform/platform.c))
       strictly for the canonical tick.

### 7.2 Full Budget Accounting & Resumable Maintenance (W2-M9, C5)
- **Honest replay workload:** 120 Hz runs 1 replay + 1 canonical render/tick (`60 replays/s + 60
  canonical/s`). (The cut 144 Hz `5:12` mode would have run 11 replays per 5 ticks, `132 replays/s +
  60 canonical/s`.)
- **Measure everything in Phase 0 (`ALBW_INTERP_PERF=1`):** Log p50/p95/p99 of CPU submit, GPU
  completion (timer queries where available), actual presentation delta, queue depth, missed
  display slots, and worst-case guest tick delay across `render_scale` 1×–4×.
- **Resumable maintenance with guaranteed progress (W2-M9):** Break shader finalization, prewarm,
  `tp_drain()` ([render.c:5324](../../native/render/render.c)), and op-pool GC
  ([render.c:5500–5520](../../native/render/render.c)) into bounded incremental steps that run in
  mid-tick idle slots when headroom exists AND guarantee bounded forward progress even at 60 Hz or
  during sustained sub-frame drops (never starving). Exception: `tp_drain()` and `tex_prewarm()`
  write canonical textures in place, so they never run between sub-frames; they stay at the tick
  boundary (5.3.2 invariant b). Their progress is already guaranteed (`tp_drain` applies at least one
  replacement per tick). One 4K replacement plus mip generation can still exceed the 2 ms budget in a
  single item (measured up to 87 ms on software GL); splitting a replacement across ticks is a
  separate follow-up.
- **Sub-frame loop & `plat_end_frame` preservation:** Runs inside `albw_sched_block_begin/end`
  ([platform.c:3496](../../native/platform/platform.c)) via `noinline frame_pace()` -> `noinline
  plat_interp_subframes()` (holding zero registry locks across swaps/sleeps!). In dual-window
  `g_separate` mode, sub-frames present to the **top window only**. `plat_end_frame`'s inline
  title block ([platform.c:3534](../../native/platform/platform.c)) stays untouched.
- **Input & UI:** `plat_poll_subframe()` pumps window/display events, queues hotkeys/save requests
  to the tick boundary, and tracks held state vs queued button edges without ever invoking
  `plat_qol_input()`. Add `frame_rate 60 | 120` (default `60`; `ALBW_FPS` override; no `144`, D8;
  `match` and `unlocked` wait for the later modes) in `layout.{h,c}` and
  `Esc -> Video -> Frame Rate` in `menu.c`, pacing `menu_run()`
  ([menu.c:2603](../../native/platform/menu.c)) at display Hz when enabled. Interpolation stays opt-in
  and costs nothing when off (D9).

---

## 8. Phased Delivery Plan & Acceptance Gates

Every PR must pass: (a) `tools/run_host_tests.sh` (32- & 64-bit), (b) `build/stubs.c` check (zero
`ALBW_`/`albw_`/`interp_` stubs + active rumble audit), (c) zero exported GL symbols in `.dynsym`,
(d) `bash windows/build_windows.sh` (`imports, all provided`), and (e) **same-process +
fresh-process busy-3D save/load**. (Former gates on `never_blocks[]` additions, parked-function
prologue / callsite preservation and legacy-release state loading were dropped on 2026-12-10:
cross-build save states are best-effort, AGENTS.md section 2.)

1. **Pre-Phase PR — Unsplit Render-then-Present at 60 Hz (`func_0032259C` wrapper):** shipped as PR #96,
   merged 2026-12-10 (`9ff9f409`): `ALBW_RENDER_EARLY` on by default, `=0` off, read once per process. The merge
   record (author and reviewer model families, gates run before and after the merge) is a comment on PR #96 (D10).
   - Gates: first boot (`[0x53] < 1`), `004960AC`/`0049A944`/`00322BF0` untouched, `0014C108` COPY-then-draw
     consumer, early/fallback transitions (two processes, D5), 30 Hz bottom cadence (`0x18a`), `func_0049AD24`
     (`vtbl+0x8C`) audit, `albw_gfx_screens_shown()`, 1-frame `ALBW_SHOT` baseline update, and same-process +
     fresh-process save/load. The latency A/B moved to SPEC-perf-metrics Phase 2 (D5).
   - **Status: runtime gates recorded after the fact (D5)** on master `0701b6f7`, 2026-12-14: Linux x86 build,
     headless (SDL offscreen, software GL), each run with its own HOME / XDG / data directories, input from
     `tools/overnight/route_press.txt` (first 21 presses) with `ALBW_SPEED=0`. A frame's hash is the
     `ALBW_INTERP_HASH` hash of both screen targets (FNV-1a over RGBA), recomputed from an `ALBW_SHOT` shot of every
     frame, because `ALBW_RENDER_EARLY=0` has no producer and writes no `ALBW_INTERP_HASH` lines. On early-on runs
     the recomputed hashes equal the run's own `ALBW_INTERP_HASH` lines (submission `i` is presented at frame
     `i + 1`).

     | Gate | Result |
     |---|---|
     | 1-frame `ALBW_SHOT` baseline: route to frame 7000, default vs `=0` | **Pass.** For every frame `N` = 1..7000, early on equals early off at `N + 1` on both screens (7000 / 7000; the off run changes between `N` and `N + 1` in 6327 top and 1402 bottom frames, all matched). Unshifted, 6336 frames differ. No other difference. An explicit `=1` run equals the default (7001 `ALBW_INTERP_HASH` lines, 70 shots). |
     | First boot (`[0x53] < 1`) | **Pass.** Frame 1 is the same boot image in both modes; early off shows it again at frame 2 (the shift). |
     | 30 Hz bottom cadence (`0x18a`) | **Pass**, from the baseline: all 1402 bottom-screen changes keep the one-frame shift, so the bottom screen updates on the same ticks in both modes. |
     | Same-process save / load: save at 5600, load at 6000, early on and off | **Pass** in both modes. "Saved state 1" / "Loaded state 1", no stub or fatal. After the load, 97 of 100 frames equal the frames after the save (frame `6000 + k` = `5600 + k - 1`). The other three are the load frame, one cleared frame (6001) and a top-only frame (6002, bottom still cleared), the same in both modes. A second on / off pair of runs keeps the one-frame shift before the load and after it. |
     | Fresh-process load of each mode's slot at frame 300 | **Pass** in both modes: 99 of 100 frames equal the same-process continuation (`300 + k` = `6000 + k`). The 100th is the load frame. |
     | Early / fallback transition, two processes (D5) | **Pass.** Same input with the switch on and off: the baseline row (the route never fell back after boot: `ALBW_RENDER_EARLY_STATS` reports 0 of every 600 early submissions more than one present apart). One state file loaded in a fresh process of each mode, no unexplained frame either way: a state saved with early off and loaded with it on leads the off run by exactly one frame from the first frame after the load. A state saved with early on and loaded with it off equals the early-on load frame for frame for 700 frames, so the off process keeps the early phase. That is not explained here; it shows no wrong frame. |
     | `albw_gfx_screens_shown()` | **Pass.** After a load, save-state pictures wait for it ("the loaded game has not drawn both screens yet") and resume once both screens show the loaded game. Same process: from frame 6002 with early on, 6003 with it off (the shift). Fresh process: from frame 303 in both modes. |
     | `0014C108` COPY-then-draw consumer | **Pass.** On the route above, 0014C108 runs every frame but never issues its capture copies. Under gdb, all 17507 B2L calls through frame 7001 came from `func_004964F8`. A copy of a local game save (title -> file 1 -> Begin) followed by opening the item menu ("Equip your items.") fires them: 0014C108 issues one block-image copy at frame 3675, and the menu then draws the captured image behind it. Over frames 3300-4300 of that scene, every frame `N` with early on equals frame `N + 1` with it off (1001 / 1001 top, all bottom), including the capture frame. |
     | `004960AC` / `0049A944` / `00322BF0` untouched | **Pass.** PR #96 changed none of them. Its code diff is `sdk/gfx.c`, `gfx_early.h`, `render_early.c`, `render_early_test.c` and the `func_0032259C` line of `native/wraps.txt`. |
     | `func_0049AD24` (`vtbl+0x8C`) audit | **Pass.** The audit is in PR #96: `CmdList.early_cb_fired` makes the completion callback fire once per tick, `render_early_test` covers it, and it is saved with the list. At runtime the game's simulation is identical in both modes over 7000 frames (the baseline row), so the earlier callback changes no game state on this route. |
     | Latency A/B | Not run: moved to SPEC-perf-metrics Phase 2 (D5). |

     Run-to-run note: headless runs under heavy CPU load (load average 30 to 95 from other jobs) are not fully
     deterministic, as PR #136 lists. One early-on save/load run fell one frame behind the baseline at submission 2668,
     before any save. The repeated early-on runs (`=1`, and a second same-process run) and the early-off runs agree
     with the baseline. The rows above therefore compare a load with its own run, or one state file across
     modes.
2. **Phase 0 PR (Standalone) — Resolved Capture, Complete Sandbox, Lock-Free Invalidation & Telemetry:**
   - Deliverables: `native/render/interp.{h,c}` (wired into `native/render/test/build.sh`,
     `tools/run_host_tests.sh`, `tools/link.sh` `interp_` tripwire), resolved draw packets +
     versioned RTT dependency graph + replay twins + dedicated `R.replay_fog_tex` / `S.replay_tex`
     + `replay_screen[0]` + replay-owned VAOs + lock-free `g_interp_inval_gen` + deferred
     retirement of replay-owned resources + `interp_texture_mutated` ineligibility (5.3.2) +
     `ALBW_INTERP_PERF=1` telemetry.
   - **Decisive A -> B -> C Sandbox-Leak Gate:** Run canonical render **A** -> forced replay **B**
     -> canonical render **C** (with inherited state), exercising LUT changes, partial RTT writes,
     shared depth, `tp_drain()` replacement, and concurrent loader invalidation (`h3d_register_file`,
     DMA, audio) in between. Verify: (1) **B == A** pixel-identically at `alpha = 1.0`, or B refused
     with `INTERP_FB_TEX_MUTATED` when a texture A sampled was replaced in between, (2) **C**
     is pixel-identical to a run without **B**, and (3) `ALBW_SHOT` / save thumbnails from
     canonical `screens[0..1]` are pixel-identical to interpolation OFF at arbitrary `alpha`.
   - **Runtime producer wiring (Wave 2A):** `sdk/gfx.c` `albw_gfx_interp_begin` / `_end` bracket
     exactly the render-then-present wrapper's early `00601390` (`sdk/render_early.c`). A bracketed
     kick is sealed only when the renderer really wrote the top display image during it
     (`render_display_write_seq` moved: a GL copy into it succeeded); a utility kick, a zero-size
     transfer or a skipped copy is aborted. Submissions carry a monotonic id and `render_cfg_gen`,
     bumped by cause through `interp_note_cfg_event` (presentation geometry: every window's drawable
     pixel size, screen targets, window mode, single-screen flip, swap, preset; scale, widescreen,
     zoom, same-build state load, Esc-menu and background pause, display buffer or window display
     change). All of it is inert unless `ALBW_INTERP=1` (or `ALBW_INTERP_HASH`). SDL frontend
     only: the Qt frontend is out of scope (decision D9, 2026-12-14; it has no SDL GL context, and
     `ALBW_INTERP=1` there logs one line and stays off).
     The real-game gate runs as debug probes at the present that shows the sealed frame (`present_now`,
     after the game's display critical section, right after the canonical scan-out):
     `ALBW_INTERP_VERIFY=1` compares the replay's scan-out (`replay_screen[0]`) with the top screen
     target canonical `render_scanout` drew (same size and rotation; `ALBW_INTERP_VERIFY_DUMP=<dir>`
     for mismatch PPMs, created exclusively), `ALBW_INTERP_HASH=<file>` hashes both screen targets
     after the canonical scan-out per submission (identical, complete files from an
     interpolation-off run and a verify run of the same `ALBW_REPLAY` input = C unaffected by B) and
     `ALBW_INTERP_PERF=1` reports probe replay cost and fallback reasons on the real loop. Failed
     readbacks, write errors and sealed frames never presented are hard failures
     (`interp-verify-fail:` / `interp-hash-fail:` records, `status=INCOMPLETE` summaries).
     `ALBW_RENDER_EARLY=0` has no producer.
   - **Alpha admission & debug present (Wave 2C):** `interp_replay_frame` takes any finite alpha in `(0, 1]` (NaN,
     infinities, `<= 0`, `> 1`: `INTERP_FB_ALPHA`, canonical). Below 1 the current frame is paired with the previous one
     only when the previous is sealed and eligible (or eligible at its seal and demoted since only by an in-place texture
     write, `INTERP_FB_TEX_MUTATED`, 5.3.2), `submission_id == prev + 1` (ids number canonical display kicks only:
     an aborted utility kick returns its id, so only a display kick in between that was not sealed is an id gap), both
     carry the same `render_cfg_gen` and both pass the generation check; otherwise the replay snaps (the current frame exactly as at `alpha = 1.0`) and counts
     the reason (`InterpAdmit`: no-prev, prev-ineligible, id-gap, cfg-gen, prev-gens; `ALBW_INTERP_PERF` "admission:"
     and the producer report's "debug present:" counts) - never a silent fallback. Phase 0 has no interpolation scopes,
     so a paired replay shows the current frame verbatim (its output equals the `alpha = 1.0` output). A paired replay
     stamps the previous frame with its fence too. `ALBW_INTERP_ALPHA=<a>` (needs `ALBW_INTERP=1`; off on Android) makes
     the present replay every eligible sealed frame at `a` and composite `replay_screen[0]` for the top screen (5.2.3);
     a failed replay, a present of another top buffer, or a present whose canonical scan-out cleared the top screen
     composites the canonical target (the "debug present:" counts, `interp-present:` lines; "published" counts replays
     handed to the composite, which reach the screen only where the layout shows the top screen); an ineligible seal is not replayed and composites it too (counted under the producer's
     ineligible-seal fallback reasons, no `interp-present:` line). With `ALBW_INTERP_VERIFY=1` as well, the `alpha = 1.0` compare runs first and the present
     after it. **Gate (3) is met under the debug present:** `ALBW_SHOT` and save thumbnails read canonical
     `screens[0..1]`, which the debug present never writes; the real-game check is an `ALBW_SHOT` / `ALBW_INTERP_HASH`
     run with `ALBW_INTERP_ALPHA=0.5` identical to interpolation off (host test: `interp_sandbox_test` 29).
     Open (not a Wave 2C change): on the `tools/overnight/route_press.txt` route to frame 7000, `ALBW_INTERP_VERIFY=1`
     reports 98 replay-vs-canonical mismatches of 1 to 13 pixels with a channel delta of 1 (submissions 4522-4584, plus
     8 later). The PR #103 build (`68695251`) gives the same 98 mismatches at the same submissions. The canonical hash
     files are identical in both runs. The cause is replay rounding still to be found, and gate (1) needs it fixed.
3. **Phase 1 PR — Submission-Scoped Provenance & Hierarchy/World-Light Math:**
   - Deliverables: independent pass/model/palette/material scopes, submission-owned host metadata
     (zero op-pool growth), `func_00676BF4` parent-local hierarchy skinning, `V_prod^-1`
     world-space light recovery (lights paired by `(pass, light id, ordinal in draw order)`, a
     light-count change snaps and is counted, D6), repeat-only `roundf` UV wrap, shader-blended (or
     Phase-1 snapped) wall strip, and `native/render/test/interp_test.c`. No pending-cut game hook (D7).
   - Gates: `interp_test` (32- & 64-bit, `-Werror`) covering SLERP, mirrored TRS, 60° parent-local
     bone hierarchy (zero joint opening & zero length contraction), `V_prod^-1` 30° orbital point
     light (zero chord drift / snap), antipodal direction guard, repeat-only UV wrap, and cut
     latches; visual `ALBW_INTERP_ALPHA=0.5` check across Link run/roll/spin-attack, orbiting
     camera, enemies, shadows, water, speculars, camera-locked particles, wall-merge; bounded
     `ops_pooled`. The visual check also looks for camera cuts that get through the geometric guards
     and `INTERP_CUT_NONCONSEC`: one that does is the trigger for a pending-cut game hook (D7).
   - **Model scope and the scopes' seam (Wave 2D, 2026-12-14):** `sdk/h3d.c` records an `H3D_INTERP_TAG` (`render/h3d.h`;
     2 command words of a static identity - matrix owner, ResModel, register - so one op-pool entry per identity) right
     before each unskinned world-matrix write: `00170558` (not on its skip of a repeated model), `00387E58`, `002C3870`;
     only while `interp_tags_wanted()` (`ALBW_INTERP=1`): off, the command stream is unchanged. `00171510`'s wall strip
     stays untagged and replays the current frame (6.2.7). At the first paired replay that needs a frame, the ownership
     walk over its captured ops (pre-write tags; post-write tags for later scopes; per-register ownership ended by any
     other float write) gives each `RPROG_H3D_DEFAULT` draw its model when its captured registers still equal the tagged
     write; a paired replay matches (model, register) with the previous frame, pairs its distinct matrices (bit-identical
     ones, then the one left on each side; several left are ambiguous and snap) and patches
     `interp_rigid(prev, curr, alpha)` into the draw's registers before the uniform upload (`InterpPatch`; the replay's
     block caches key on (block, patch key)). Mismatches show the current matrix and are counted: unmatched, count,
     collision (the identity names another resource), cut (interp_rigid's guards), ambiguous. No pose data is copied. The seam
     (`InterpPatch` spans + fragment-light overrides, lazy per-frame scope tables, post-write tags) is the one the camera /
     NormMtx / light (2E) and palette (2F) scopes plug into; fragment-light overrides are refused until 2E adds the
     `fraglight_replay_apply` hook. Real game (route to frame 7000, `ALBW_INTERP_ALPHA=0.5`, d766b84d): 6597 paired /
     3 snapped (no-prev 1, prev-gens 2); 172,996 tags, 0 orphans, 0 stale; paired replays' model draws 154,455: 11,667
     interpolated, 142,393 bit-identical, 393 unmatched, 2 cut, 0 count, 0 collision (match 99.74 %); scope walk p50 /
     p99 0.068 / 0.201 ms per frame, evaluation 0.004 / 0.031 ms per replay. Canonical output is unchanged: the
     interpolated run's 7001 hash lines and 28 `ALBW_SHOT` files equal an interpolation-off run's of the same build,
     and an off run of master equals one of this branch at 4321b1c8 (the later commits change only interpolation-on
     code). This route has several timing-dependent outcome
     classes (they branch from submission 2668 onwards, off runs of master and of this build included), so off / on
     pairs are compared within a class. Busy-3D save / load: same-process (save 5600, load 6000) off and on; fresh-process
     load of that state, off vs `ALBW_INTERP_ALPHA=0.5`: 1000 hash lines and 21 shots identical, `ALBW_INTERP_VERIFY` 1000 /
     1000. Visual check: only an attached rigid prop (Link's shield in the intro) moves,
     half a frame behind the skinned hand holding it - expected until the palette scope (2F) lands; 2D alone is not the
     Phase 1 visual gate (no camera or skinning interpolation yet).
   - **Camera, NormMtx, effects-camera and fragment-light scopes (Wave 2E, 2026-12-15):** value-claimed from what every
     kept draw captured (its VSF and FL blocks): no tag, no `sdk/` change, no save-state impact. Camera instances are the
     distinct `c86..c92` values of the kept `RPROG_H3D_DEFAULT` draws per colour target, in order of first appearance; a
     paired replay pairs them by ordinal when a target has as many in both frames (another count, or a target new in the
     frame, keeps the current view: E1, E2) and cuts a pair by `interp_view_cut` with both projections (a projection-only cut
     under a still view included). A paired, uncut view is drawn as `interp_view(prev, curr, alpha)` in `c90..c92`; its
     projection, when it changed without a cut (the wall-merge camera eases `tan_half_fovy` and the lens shift `offset_y`),
     as `interp_proj(prev, curr, alpha)` in `c86..c89` (the clip xy rows interpolated; the depth and w rows stay the
     current ones, which the replay's fog LUT and polygon offset belong to; a pair with other w rows or a reflected or
     rotated clip axis is cut), a still view's too, and so do the effects draws matched to the instance (E3, 2026-12-17;
     `ALBW_INTERP_PROJ=0` keeps the current projection, as before; `ALBW_INTERP_CAMTRACE=<file>` logs each presented
     picture's main camera, the record travelling with the picture; `ALBW_INTERP_CAMTRACE_MAX=<n>` bounds it). A cut of the main instance (ordinal 0 of the target with the most H3D draws) leaves
     the whole replay canonical (E13); another instance's cut only its own draws (a still view's projection is judged on its
     own). NormMtx takes the interpolated rotation of the camera whose view rotation it is within 1e-4 (its own, else another
     instance's; ambiguous, more than 8 candidates or unmatched: current; E4). Effects draws whose `c86..c92` equal an
     instance of their target bit for bit take its view, and `c85` moves by the eye delta of the instance whose current eye it
     is (camera 0's, also in pass 1; E9); others (the UI camera of passes 2 / 3) stay verbatim. A draw whose own camera is cut
     or unpaired is drawn as the current frame: its NormMtx and effects eye too, also when they follow another camera. Two
     scopes that would patch the same registers refuse the replay (`INTERP_FB_PATCH`). Fragment lights follow D6 render-side (E14): the pass is the draw's camera instance, the ordinal the order
     of first appearance of a `(directional, position, spot)` value per (pass, light id); a paired changed value is recovered
     in world space through its pass's views and taken back by the replay's (the spot direction always, E8; `interp_light_pos`
     cuts a world-space jump over 4 units, E6); bit-identical values, and unpaired ones the previous group had, stay verbatim;
     any other unpaired or cut value, and a vector zero at either end, is held at its current world position under the
     replay's view (E5), never a view-space value riding the interpolated camera; a cut pass keeps its lights. `fraglight_replay_apply` takes the overrides (S3);
     `render_replay_draw` refuses a malformed patch as `INTERP_FB_PATCH`. `ALBW_INTERP_PERF_ALPHA=<a>` replays at `a` without
     compositing (the low-end probe; Android too). Camera-derived TexMtx (E10) and vertex lights stay current, counted.
     Real game (route to frame 7000, `ALBW_INTERP_ALPHA=0.5` + `ALBW_INTERP_VERIFY=1`, the alpha 1 compare running after each
     patched replay): `verified=7001 mismatched=0`; 6597 paired / 3 snapped. Main camera: 3218 interpolated, 2455 still, 4 no
     previous, 2 cut (a projection switch, a 7.7-unit / 108 degree shot change: both whole-frame canonical); continuous motion
     per tick p50 / p99 / p99.9 at most 0.04 / 0.14 / 0.16 units of eye travel and 0.25 / 0.75 / 1.25 degrees of forward turn
     (max 0.16 / 1.27; D7's 3.5 / 0.82 kept, E11). NormMtx: every H3D draw its own camera's rotation (not bit for bit, max
     deviation 7.1e-6), none unmatched. Effects draws: 99.94 % matched (47,961; 29 unmatched, 1,945 UI static). Lights
     (distinct values per paired replay): 2,921 interpolated, 14,743 bit-identical, 39 unpaired same value, 32 world-held, 0
     ordinal swaps. Scope cost on the same route against 2D's run with VERIFY: scope walk p50 / p95 0.077 / 0.171 ms per frame
     (2D 0.074 / 0.145), evaluation 0.006 / 0.012 ms per paired replay (2D 0.004 / 0.008), on a host at load average 70 to
     105. Canonical output is unchanged: the off run and the same-process save / load runs (save 5600, load 6000; off and
     alpha) each equal a stored #147 run of their outcome class (B, A, B); the alpha + VERIFY run is a fourth timing class
     (it branches at submission 2670, in the known 2668-2670 window); the fresh-process load of that state at 300, to 1000, is
     identical off, with `ALBW_INTERP_ALPHA=0.5` + VERIFY and with `ALBW_INTERP_PERF_ALPHA=0.5` + VERIFY (1000 hash lines, equal
     to #147's, 33 shots; VERIFY 1000 / 1000 each). Visual check of the debug present's window shots: no offset or lighting
     break between the interpolated frame and its endpoints (title fly-over, castle town, the house interior); a full
     registration check waits for skinning (2F) with the Phase 1 visual gate.
   - *Status (Wave 2F.1, math only, no runtime caller yet):* `interp_math` gains
     `interp_skel_prepare_ex` / `_eval_ex`. H3D scale mode 1 (Maya SSC, `func_006772EC`) is exact from the
     runtime bone records (the 0x40-byte array `*(skel + 0x0C)` points to): an SSC child decomposes against
     its parent's unscaled frame. A zero-scale bone and its non-SSC subtree keep their curr pose, carried by
     the motion of the frame they hang off (no detaching part; a part visible at curr whose moving frame cannot
     carry it cuts); an SSC child of a zero-scale parent stays exact through the
     parent's unscaled frame rebuilt from its record. A zero-scale parent that appears is shown at curr
     for the whole tick, so its SSC children are carried with it and its joints stay closed; under one
     that vanishes (hidden for the tick) they keep interpolating. The model matrix (`model + 0x104`)
     is a virtual root with a per-root world fallback. A root with the callback flag 0x10 (the model's
     callback may overwrite its world matrix) never takes the model: it interpolates its world TRS,
     and under a non-uniform model scale it can cut as before. `interp_light_pos` cuts a world-space jump over 4.0
     units (`INTERP_CUT_TELEPORT`). The merged `interp_skel_prepare` / `_eval` remain as the plain path;
     mode 2 stays cut and counted (no model uses it). Census of the EU RomFS (3.72 M sampled animation
     frames): a zero bone scale in 0.31 %, a visible SSC child of a zero-scale parent in 0.086 % (mostly
     `Link_MMabsorb`, the wall merge).
   - *Status (Wave 2F.2, 2026-12-16): the skinned-palette scope.* Skinned characters (Link, enemies, NPCs) are drawn in
     an in-between pose in every in-between picture. Built in four steps, each red-first: `interp_skin_palette`
     (`interp_math`: the palette as `func_005683D0` builds it, bit-exact against a copy of `sdk/h3d.c`'s `mtx34_mul` over
     10,000 products, refusing bad bones and returning -2 for a non-finite or out-of-range product; on a 3-bone arm with a
     60 degree elbow swing the joint opens by at most 2.75e-7 and the forearm length changes by at most 1.76e-7, where
     interpolating each palette entry on its own shrinks it by 13.4 %); the palette tag, the range-checked capture
     and the skin store (6.1 item 3); the walk's palette claims, validation, overwrite and vertex-light rules and the
     skeleton pairing; the per-replay evaluation, the patch span and the VERIFY check (6.2.4). Host tests:
     `interp_test` (six palette tests) and `interp_sandbox_test` section 32 (capture, walk, pairing and replay tests
     with synthetic game memory in the committed range, including an unreadable tail); deliberate breakages of the
     implementation (28 over the four steps) each failed a test.
     Real game (Linux, software GL, SDL offscreen, `ALBW_SPEED=0`, `ALBW_FPS=120 ALBW_FPS_FORCE=1`):
     - *Full 26-press route to frame 11000* with `ALBW_INTERP_PERF=1` (the producer's final report): 168,236 palette
       claims, 0 orphans, 0 stale; every capture refusal 0 (bounds, bone range, kind, budget), at most 13 skeletons, 33
       bones and 14 KiB of skin store per submission, model-multi 0, res-multi 0; invalid 0 for every reason (mismatch,
       overwritten, vertex-light overlap, bone range). Skeleton pairs: 16,001 lerped, 7,653 bit-identical, 47 with no
       previous skeleton, 0 previous-invalid, 0 identity, 1 cut (a teleport of the virtual root, the model pair, of a
       17-bone mode-1 skeleton); per replay 15,998 lerped, 0 evaluation non-finite. Palette draws of paired replays
       84,100: 73,357 patched, 10,743 current (bit-identical, new or cut skeletons). Changed SSC children decomposed
       against the parent's unscaled frame 168,261 (summed per pair), of them rebuilt from a zero-scale parent's record
       0; collapsed 0, virtual-root fallbacks 0, callback roots 0, mode 2 0.
     - *Cost* (the same route on PR #157's binary, run beside it; the 512 paired replays before submission 10,799):
       skin (pair + evaluate + palettes) p50 / p95 / p99 0.019 / 0.028 / 0.041 ms per paired replay (plan budget 0.25);
       scope evaluation p95 0.035 ms (#157: 0.008), scope walk p95 0.103 ms (0.081); submit (capture included) p50 /
       p95 40.41 / 50.95 ms against 40.45 / 50.99, so the capture's cost is inside the run-to-run noise of software GL.
       `ops_pooled` at frame 7000: 170,745, against 170,696 with `ALBW_INTERP_SKIN=0` (+49 palette tag identities).
     - *Gates* (first 21 presses): route to 7000 off twice, 120, and 120 + `ALBW_INTERP_VERIFY=1` + `ALBW_PACE_TRACE=1`:
       all four hash files class A (`eb91ab3735`); `verified=7001 mismatched=0 skin=78578/0 status=PASS`; 6998 of 7002
       ticks with an in-between picture (4 snapped). Same-process save 5600 / load 6000, off and 120 + VERIFY: both
       `da042c1eeb` (class A), VERIFY 6400 / 6400, `skin=65926/0`. Fresh-process load at 300 to 1000 of both states in
       both modes: all four `c7c6174120` (both states were saved in class A), VERIFY 1000 / 1000, `skin=13388/0`. Kill
       switch `ALBW_INTERP_SKIN=0` + VERIFY to 7000: class A, `skin=0/0`, PASS.
     - *What the skin VERIFY shows.* Each paired replay also evaluates the pair at alpha 0, rebuilds every drawn current
       record that has a drawn twin in the previous frame (same mesh, sub-mesh or bone, path, start register; a twin of
       another kind or matrix count fails) and compares it bit for bit with the floats the previous frame drew there; a
       failure makes the verdict FAIL. At alpha 0 `interp_skel_eval_ex` copies the previous skeleton and the twin comes
       from that same skeleton, so this checks the snapshots against what was drawn and the static bones / inverse
       binds / kind across frames. It does not check which previous skeleton the pairing chose (an address reused by
       another instance of the same mesh passes), nor the interpolation itself (the sandbox's replay tests and the
       screenshots do that). `skin=0/0` passes on its own: the gate scripts require `skin=n/0` with n > 0. The alpha 1 compare (`verified=N mismatched=0`) still runs before the patched replay;
       that patched uploads do not leak into a later alpha 1 replay is shown by the sandbox (`pal_patch_paired`).
     - *Screenshots.* A state saved at frame 8990 of the full route, loaded at 300 in two fresh processes (normal and
       `ALBW_INTERP_SKIN=0`), Link walking right then down, `ALBW_WIN_SHOT` at f - 1 and f for every 4th f in 320..640:
       all 81 triples present in both runs, the canonical pictures identical between them, and the two runs'
       in-between pictures differ only in a small box per frame (Link, about 1,000-4,000 pixels). Once the camera
       settles (f >= 544) the control's in-between picture equals `win_<f>` (0 or 16 pixels) while the normal one
       differs from both neighbours (Link's idle animation). In the crops read (f 340, 400, 440, 548, 604) the walking
       limbs of the normal in-between lie between the two endpoints, the control shows the current pose, and no joint
       opens and no triangle stretches. Link has no sword at that point of the story, so swings and attachments
       (sword, shield) are left to the owner's playtest.
     The Phase 1 visual gate (Link run / roll / spin attack, enemies, NPCs) now has everything but the material scope
     (2G) and is the owner's playtest. `ALBW_INTERP_SKIN=0` (read once per process) turns the skin scope off for an A/B
     look: no palette tag is recorded (the command stream is #157's), nothing is captured or patched.
4. **Phase 2 PR — Independent Guest/Display Scheduling (Locked 120 Hz) & Menu UI:**
   - Deliverables (D8): decoupled 60 Hz guest clock + Locked 120 Hz (`2:1`) scheduler in
     `pacing.h` + `pacing_test.c`, resumable maintenance with guaranteed progress, top-window-only
     `g_separate` sub-frames, `layout.{h,c}` + `menu.c` UI (`frame_rate 60 | 120`). Not in Phase 2:
     locked 144 Hz `5:12` (cut: no platform provides the presentation feedback it needs) and Free /
     VRR mode (a later best-effort item).
   - Gates (independent 60 Hz determinism + high-refresh qualification): (1) bit-exact 60 Hz
     `ALBW_RECORD`/`ALBW_REPLAY`, `00322880` vblank cadence, active controller rumble
     (`rumble_is_active_target() == 1`, `o->valid == 1`), and audio stability; (2) measured
     swap-timing histograms (swap timestamps: no platform provides presentation timestamps, D8),
     missed display slots, queue depth, and worst-case guest tick delay on Linux
     (X11/Wayland/gamescope), Windows (`ALBW.exe`), and Android.
     (3) the `INTERP_FB_TEX_MUTATED` fallback count stays 0 with and without the 4K texture pack
     outside load bursts, on a route that adds dialog text, a cutscene, a dungeon and effect-heavy
     combat (not covered by the 2026-12-14 measurement; dynamic font sheets are the likeliest
     CPU-written textures).
   - **Status (2026-12-15): locked 120 Hz only, scoped by the owner to judging camera and rigid-model interpolation by
     eye** (skinning: 2F.2, 2026-12-16, section 8.3; the material scope 2G on hold). `frame_rate 60 |
     120` (layout.cfg, Esc > Display > Frame rate, `ALBW_FPS` for one run; 60 by default; SDL desktop only, not Android).
     At 120, on a display at about 120 Hz (`pace_vsync_multiple(hz) == 2`) with vsync and plain swap interval 1 (not
     adaptive: a missed refresh waits, so a late tick is seen and dropped), with the early-render producer
     (`ALBW_RENDER_EARLY`), and with two windows only where each window has its own interval (not SDL's Wayland backend,
     which shares one), each tick presents a paired replay at alpha 0.5 (the top screen; the top window with
     `g_separate`), then the canonical picture (`plat_sub_present`, inside the app-core block before the canonical
     swap). The guest clock is the software grid with late-now (`pace_soft(speed, 1)`): no present re-anchors it, the
     vsync lock is not used. `PaceSub` (pacing.h) drops the next in-between picture when a sub-frame tick came back more
     than 4 ms past the next guest vblank (past the vblank after the one the game itself waited for inside the tick,
     when it did: `pace_sub_frame`, the r3 run below), loses the schedule after 6 such ticks within 120 ticks (every
     tick not lost ages the window, judged or not) whose presents made them late (3 within 60 until the r4 run below)
     (`pace_sub_late_present`: how far the canonical swap's return is past the later of the next guest vblank and the
     tick's submit plus one display refresh: a tick whose work ran up to the vblank or past it still drops, and only
     what its swaps added beyond that refresh counts - continuous since the r6 run below, before which only a submit
     past the vblank had the refresh; a tick whose work after the swap ran long, the Esc menu or `plat_qol_frame`,
     does not count, and a hitch's late presents, an area load's, are excused in its grace), and while lost presents the canonical picture alone
     at the same swap interval 1 on the same software grid (`pace_sub_asks_interval1`: no interval change, no vsync
     lock, no clock re-anchor at a loss or a retry; retried after 60, 120, 240, then 300 ticks at most, forgiven after
     300 ticks in the schedule; every tick's presents have one display refresh after its submit, and a hitch or
     a snapped replay opens a 60-tick grace: see the r2 loss policy and the r6 allowance below). Only ticks that may show an
     in-between picture forgive the failures (not a minimized window's or Debug > Speed's), and the schedule active
     again after a pause in it, or the primary window on another monitor, ends a loss from before (a new trial; a move
     to another monitor also forgets the backoff). Until the 2026-12-15 fix
     for the owner's 48 fps report (RTX 3090, a VRR panel at 120 Hz) a lost schedule went back to vsync auto, adaptive
     interval 2 and the 60 Hz vsync lock: on that panel the interval-2 swap came back every 20.8 ms (1/48 s: the panel's
     minimum rate, read from the numbers, not confirmed), `pace_lock_step` only drops swaps that are too fast, and the
     guest clock followed the swap - 48 ticks a second, the game at 80 % speed; the losses themselves came after area
     changes, in a session whose swaps waited little (p99 1.27 ms; the loss ticks' own waits were not logged, so the
     load-burst cause is inferred), and the VRR-floor model in `pacing_test` (`test_sub_sim_vrr_lost`) models that
     explanation rather than confirming it (`test_sub_sim_load_bursts`, `test_sub_sim_post_swap`). The lock's
     one-sided rule is master's too (frame_rate 60 at 120 Hz); it is left for its own change. A tick shows the canonical picture alone
     for a snapped or failed replay, a present not exactly one guest vblank after the last (30 Hz content), Debug >
     Speed, the Esc menu or a minimized top window. The drop is decided at the end of a tick, so the tick that came back
     late is late by up to about a refresh. The second composite draws the overlays the first one decided without their
     readbacks or per-tick counters (those stay once per tick). Maintenance stays where it was, at the tick boundary
     (`render_frame_end`, after both presents: progress every tick, no texture write between the two pictures);
     running it in mid-tick idle slots (7.2) is not built. Not
     built either: a driver-queue limiter (the schedule bounds its own presents and gives a slot back when late; the
     driver's render-ahead depth is the platform's), `menu_run` at display rate. `pacing_test` simulates the loop on a
     display model (120.000 / 119.88 / 120.1 Hz, a 48-120 Hz VRR panel, driver queue depth 1-3, heavy frames, load
     bursts, snaps, a 250 ms stall): no tick re-anchors the clock (lost ones neither), one drop per refresh slip on a 119.88 Hz
     panel (72 in 10 minutes), a repeated refresh instead on 120.1 Hz. Headless gates (Linux, software GL,
     `ALBW_FPS=120 ALBW_FPS_FORCE=1` under `ALBW_SPEED=0`, `tools/overnight/route_press.txt` to frame 7000; the hash file
     is `ALBW_INTERP_HASH`'s, the classes those of the route): with VERIFY, verified 7001 / 7001, 0 mismatches, 6998 of
     7002 ticks with an in-between picture (4 snapped); every 120 run's hash file equals an off run's of its class (the
     final head's 120 + VERIFY run = its off run, class B, bit for bit; on an earlier head also 120 alone = master's off
     run, class B, and 120 + VERIFY = that head's off run, class A). Same-process save / load (save 5600, load 6000), off
     and 120 + VERIFY: both in the known classes (A / B fingerprints), VERIFY 6400 / 6400. Fresh-process load at 300 to
     1000: each mode's state gives the same 1000 lines off and with 120 + VERIFY (1000 / 1000). Gate (2), Windows
     (`ALBW.exe`, RTX 3090): the owner's display runs at 143.96 Hz, where frame_rate 120 correctly stays inactive ("not a
     120 Hz display"); a forced run there (`ALBW_FPS_FORCE`, 144 Hz is not the 2:1 mode) measured swap-to-swap p50 / p95 /
     p99 8.73 / 16.87 / 18.29 ms, the canonical swap waiting up to a refresh for the in-between one (p99 6.83 ms), no
     drop after the loading phase. The 120 Hz histogram itself, Linux X11 / Wayland / gamescope, Android, gate (1)
     (record / replay, rumble, audio) and gate (3) are still open.
   - **Loss policy after the owner's r2 run (2026-12-15; RTX 3090, 120 Hz, G-Sync on, 205 s, `albw.log` of build r2).**
     The 2:1 schedule worked when it ran: swap-to-swap p50 8.33 ms, 5967 of 6132 ticks with an in-between picture,
     work99 6-8 ms in play. But it was lost 10 times for 4228 ticks (70 s), mostly in the first 95 s (title, file select,
     first area loads), and the doubling backoff reached 1920 ticks (32 s) before the first play area had 120.
     - *Cause at the title and the file select (fixed).* There the tick's submit lands at or just past the next guest
       vblank: the pacer's work estimate (pacer return to submit, waits included) sat at its 16.67 ms ceiling while
       perf's `work99` (waits excluded) read 9-10 ms in the same windows, sub-frame ticks came back 2.2 ms past the
       vblank at p50 (0.01 ms in play), and 130 of the first 440 ticks were late with only 6 of them from the presents.
       The game waits for the vblank inside its frame (`wait_vblank_paced` with nothing presented yet: `gfx_wait` is
       named as the longest frame's cause in the t=35 and t=55 windows), then draws. The two presents then start at the
       deadline, and the canonical swap's ordinary wait for the in-between picture's refresh (canonical swap wait p99
       7.55-7.87 ms early on) was counted as lateness from the presents. `pace_sub_late_present` now gives a tick
       submitted past the vblank one display refresh (`1e9 / hz`) for its presents; what the swaps add beyond that
       still counts. `pacing_test`'s `test_sub_sim_vblank_wait` models it: with queue depth 1, four of six display
       phases lost the schedule 6 times in 60 s (3571 of 3600 ticks at 60) before, none after.
     - *Loads (excused).* A hitch (a tick whose own work ran more than 4 ms past the vblank: an area load, a texture
       decode, a shader compile) or a snapped replay (the scene changed: `prev-gens` / `cfg-gen` snaps preceded the
       area changes in the log) clears the loss window and opens `PACE_SUB_GRACE` (60) ticks whose late presents still
       drop the next in-between picture but do not count (`pace_sub_grace`, reported as "excused"). The queued
       pictures of a hitch and its uploads waited for in the following swaps are the load's, not the display's.
       `test_sub_sim_load_gpu`: a 30 ms hitch then 20 ticks of 18 ms swap waits every 20 s lost the schedule 6 times
       before, none after; the same swap waits without a hitch before them still lose it.
     - *Backoff (capped).* 60, 120, 240, then 300 ticks (5 s) at most (was up to 3840), forgiven after 300 ticks in
       the schedule (was 600). A display really too slow for two presents a tick still loses at every try, now every
       5 s instead of every 32-64 s: about three late ticks and their drops each time, the price of getting 120 back
       within 5 s after a load episode the rules above do not recognize.
     - *Not explained by the log.* The episode after the area change at frame 5987 (lost, retried and lost again at
       60 and 120 ticks, about 3.5 s in area 1:32) came with exec spikes up to 38.75 ms, so its first loss was likely a
       hitch's; whether the later ones were the area's texture-pack uploads or that area being GPU-bound at internal scale 8
       with two renders a tick, the log cannot tell (no per-tick swap waits). Either way it now costs at most 5 s.
     - *Kept as it was (until r3, below).* The drop rule (a sub-frame tick back more than 4 ms past the vblank drops
       the next in-between picture) still used the pacer's vblank: dropping is how the presentation catches up after a
       lag, and a lag of 12-16 ms looks like the game's own vblank wait to the pacer (a submit just past the vblank,
       swaps within a refresh). So at the title, with a driver whose second swap blocks (queue depth 1), every other
       in-between picture was dropped at most display phases (`test_sub_sim_vblank_wait` with queue depth 1: 1800 of
       3600; queue depth 2: none): 90 pictures a second there instead of a lost schedule. Telling the two apart needed
       the game's vblank wait measured per tick: done after r3.
     - *Overlay.* The FPS pill counted game frames only (the second composite of a tick is skipped), so it read 60
       while 120 pictures a second were shown, and the owner took that for 120 failing. With frame rate 120 active it
       now reads `60.0 FPS | 120 Hz`: game frames, then pictures presented a second (in-between and canonical; 60 while
       lost, 90 while every other one is dropped). `pace_rate_note` / `pace_rate_label` (pacing.h, `test_rate`); the
       window title's Show FPS says the same. The figure counts the swaps the game issues (the pill: its composites of
       the primary window): no platform here reports which pictures the compositor or the panel actually showed (gate
       (2)), so a compositor that discards an in-between picture is not seen; the README says "presents", not "shows".
     - *After the GPT (Codex) review of this policy (2026-12-15).* The grace was renewable without end: a hitch or a
       snap within it reloaded it, so a display too slow for two presents a tick with a hitch every 30 ticks (a load
       that never ends, or late starts the slow display makes itself: a tick back 12 ms late plus 9 ms of work lands
       more than 4 ms past the next vblank) excused every late present and never lost the schedule
       (`test_sub_sim_hitch_slow`: 0 losses and 1673 excused in 60 s before; 13 losses and 3169 of 3600 ticks at 60
       after). An episode's grace now lasts `PACE_SUB_GRACE_MAX` (180) ticks at most, and the next episode may start only
       after `PACE_SUB_GRACE_COOL` ticks judged without one (a whole loss window, `PACE_SUB_LOST_WINDOW`: 60 until r4,
       120 since), so such a display loses within about 4 s of play.
       Ticks in a grace no longer count toward the 300 that forgive the backoff (they forgave it while their late
       presents were excused). The area loads modelled above still ride through (`test_sub_sim_load_gpu`). Kept: a
       tick submitted past the vblank has one refresh plus the usual 4 ms tolerance for its presents (the same
       tolerance an on-time tick has past the vblank); a display whose presents need between a refresh and a refresh
       plus 4 ms after such a submit keeps the schedule at about 90 pictures a second (every other in-between picture
       dropped) rather than losing it. Since the r6 allowance below this holds for every submit, also one just before
       the vblank (where the step gave none). Whether that should count is the same vblank-wait ambiguity as the drop rule
       (resolved after r3 for ticks whose game waited for the vblank itself; a submit past the vblank without such a
       wait is judged as here).
   - **Drop rule after the owner's r3 run (2026-12-15; RTX 3090, 120 Hz, G-Sync on, 234 s, `albw.log` of build r3).**
     "Mostly 120 Hz, with 90 Hz dips." Losses 0 for the whole run (the r2 loss policy holds), but 4033 of 13866 ticks
     showed the canonical picture alone because of a drop, every one after a late tick (4033 late ticks, 0 of them
     late from the presents, swap waits p99 0.11-0.13 ms: the driver queued both presents).
     - *Where.* The drops came in whole scenes at exactly 300 per 600 ticks: ticks 0-5400 (the title, the file select,
       areas 1:17 and 1:26; the cumulative late p50 of the sub-frame ticks 3.9-5.8 ms) and ticks about 10200-13400
       (areas 1:31, 1:24, 1:23), and none in areas 1:32 (ticks 5400-9960, late p50 down to 0.01 ms) and 1:15. Every
       tick of such a scene came back past the pacer's vblank; only the ones that showed an in-between picture are
       judged, so a judged late tick dropped the next one, which was not judged, and so on: every other in-between
       picture, 90 pictures a second (what the overlay showed).
     - *Mechanism (confirmed).* The game's frame waits for the vblank itself when none has passed since its last
       wait: USA 00322880 (the frame's `vtbl+0x7C`) presents in its first `nngxCheckVSync` (`present_maybe`), then
       calls the display context's wait (`vtbl+0x4C`, `wait_vblank_paced` with nothing presented) while the count
       still equals `this+0xA0`, the count at the end of its last wait. With frame_rate 60 on the desktop the pacer
       sleeps to the next vblank after every present (a late frame too: late-now is off there), so a vblank has
       always passed and the game never waits. Frame_rate 120 starts a late tick at once (`pace_soft(speed, 1)`), so
       after one late tick the pacer stops sleeping and the game's wait paces every tick: it ends at the vblank that
       is the pacer's deadline, the game works, and its present lands 4-6 ms past that deadline, tick after tick. The
       state holds until something changes the phase (an area change in the log), which is why whole scenes drop and
       others none. Work alone cannot explain the lateness: perf's `work99` (waits excluded) read 6.8-8.9 ms in the
       same windows while the pacer's work estimate (waits included) sat at its 16.67 ms ceiling, the game ran at
       59.9-60.0 ticks a second, and the longest frame of the t=50 window was `gfx_wait` (the scope of that wait). The
       presents keep a steady 2:1 cadence one vblank apart and land exactly where the pacer would have put them (the
       game's work after a vblank): nothing to catch up. Seen in a run too (Linux, software GL, `ALBW_FPS=120
       ALBW_FPS_FORCE=1`, boot to the first load, build with the fix): 247 of 432 ticks had the game's wait reach the
       pacer's vblank, and 245 sub-frame ticks back more than 4 ms past it were in time after the wait (each a drop of
       the next in-between picture before), 0 dropped. A software-GL run whose ticks all take longer than a vblank
       never waits (a vblank has passed): 1 tick in 600 in another boot.
     - *Fix (F2 option (c)).* `sdk/gfx.c` `wait_vblank_paced` on the presenting thread reports the vblank it waited for
       (`plat_vblank_waited`; a weak no-op elsewhere). `pace_sub_frame` gives such a tick (whose own work fit in a tick:
       *Budget* below) the vblank after the one it
       waited for as its deadline, the same budget a tick the pacer woke at that vblank has; the drop rule, the present
       lateness (`pace_sub_late_present`) and the hitch test (`pace_sub_work_late`) all use it. A lag of the game's work
       (no wait, or a wait that ended before the pacer's vblank) is judged from the pacer's vblank as before and drops
       the next in-between picture; a lag of the draws after the wait is judged from the vblank after the waited one,
       or presents a vblank late and shows the canonical picture alone (a gap): either way a slot is given back.
       `test_sub_sim_vblank_wait_drops`: the game waiting at the start of its frame, then 4.5-6.5 ms of work, at four
       display phases and driver queue depths 1-3, dropped 1800 of 3600 in-between pictures before (exactly every
       other), none after, each in-between picture latched a refresh before its canonical one; the controls (22 ms of
       work without the wait, 25 ms of draws after it, every 5 s) still give their slot back (a drop, a gap).
     - *Telemetry.* The pace-sub line adds `game's vblank wait: N ticks, M drops excused` (ticks whose game waited for
       the pacer's vblank or a later one; sub-frame ticks back more than 4 ms past the pacer's vblank but in time for
       the one after the game's wait). The late histogram is now the lateness past the deadline the rule judges; the
       guest tick delay (`interp_perf_note_present`, gate (2)'s worst-case guest tick delay) stays the lateness past the
       pacer's vblank (GPT review F3).
     - *Budget (GPT review 2026-12-15, F1).* A wait credits a tick only if the tick's own work fit in a tick: from the
       pacer's return to its submit (`g_work`), less the time the game's waits blocked (`plat_vblank_waited` reports it),
       at most one tick of the guest clock plus 4 ms. Without it, a game that works until just before the pacer's
       vblank, waits for it (the wait ends at once) and then draws 14 ms (about 25 ms of its own work) was judged from
       the vblank after the waited one, kept its next in-between picture, and its presents bunched on the display.
       Such a tick is now judged from the pacer's vblank and drops the next in-between picture, as the same work without
       the wait does (`test_sub_sim_vblank_wait_drops`, its third control: 0 drops before at every display phase and
       queue depth where the stall fits, one per stall after). The r3 scenes' ticks work 6.8-8.9 ms (`work99`), well
       inside the budget.
   - **Loss rule after the owner's r4 run (2026-12-15; RTX 3090, 120 Hz, G-Sync on, 196 s, `albw.log` of build r4).**
     The r3 drop rule held (dropped 94 of 11306 ticks, 0.8 %), but the schedule was lost 4 times (240 ticks at 60, and
     each loss also took the G-Sync panel down to about 60 Hz for a second).
     - *What the log shows.* 23 ticks came back late from their presents in the whole run, 11 of them excused in a
       grace, and the other 12 are exactly the 4 losses' 3 each (`present_late` steps 0 > 3, 3 > 17 with excused 0 > 11,
       17 > 20, 20 > 23 at the losses). Loss 1 came at the area change 0:26 > 1:17 (s20), loss 2 at 1:32 > 0:32
       (s150-160, a 46 ms `tex_upload` frame: 11 late ticks excused, then 3 more after the grace reached its 180-tick
       cap), loss 3 in steady play (5 ms of work; the trace second before it ran 16.50-16.84 ms a tick, the lost one had
       a 23.4 ms tick), loss 4 about 3 s after the area change 0:32 > 0:26 (longest ticks 27.3, 25.0, 25.0 ms in the
       trace seconds after it). Losses 2-4 were each retried after 60 ticks, so their backoff had been forgiven (300
       judged ticks) since the loss before: the groups are more than 240 judged ticks apart, and after every retry no
       tick was late from its presents until the next group. From about s119 the cumulative canonical swap wait p99
       jumped from 0.11-0.13 to 8.31 ms within one 600-tick line (in-between 0.13 to 2.53 ms): the canonical swap began
       waiting a refresh (120 presents a second on a panel capped at 120 Hz leave no slack), and single one-refresh
       slips (25.0 ms ticks) then came in steady play.
     - *Cause.* A slip is a tick late by about one refresh; its drop gives the slot back and the next tick is in step
       again. The loss rule (3 late-from-the-presents ticks within 60) read 3 such transient slips as a display too slow
       for two presents a tick and threw away 60 ticks of 120 for each.
     - *Rule (pacing.h `PACE_SUB_LOST_DROPS` 6, `PACE_SUB_LOST_WINDOW` 120; the per-tick drop rule unchanged).* A
       loss needs lateness that persists: 6 late-from-the-presents ticks within 120 judged ticks (`drops_win` is now
       128 bits). The grace's cool-down stays a whole loss window (`PACE_SUB_GRACE_COOL` = `PACE_SUB_LOST_WINDOW`, now
       120 ticks; see the GPT review below). Chosen with a sweep of the state
       machine (scratch `exp.c`; slips one refresh late, 20 seeds for the random rows), against 3 in 60, 4 in 60,
       4/5/8 in 120, 6 in 90 and "3 in 60 twice within 300 or 600 ticks":
       - the r4 run replayed in order (loss 2 with its renewed, capped grace, loss 3, loss 4): 3 losses with 3 in 60
         (it reproduces the log), 0 with 6 in 120 (also 0 with 4 in 60, 5 in 120, 8 in 120, 6 in 90 and the 300-tick
         strike; 1 with 4 in 120 and the 600-tick strike, which count loss 3 and loss 4 together);
       - a display too slow for two presents a tick (late every other tick) still loses within 10 ticks (8 with 5 in
         120, 14 with 8 in 120); in the display model `test_sub_sim_heavy` loses at tick 16 (7 before), 537 of 600
         ticks at 60 (573 before);
       - periodic slips every k ticks: lost for k up to 20 (3 slips a second or more), kept for k 24 and more (117.5
         pictures a second at k 24); 3 in 60 lost up to k 28, 8 in 120 and 6 in 90 keep k 20;
       - random isolated slips at 0.5 a second: 0.5 losses in 10 minutes (18.4 with 3 in 60, 2.4 with 4 in 60); at 1 a
         second 12.3 (65.0); bursts of 3-4 slips within a second every 3 s: 0 (101.0 with 3 in 60), every 2 s: 2.9;
       - the strike rules lose bursts of 3 every 10 s (21.4 in 10 minutes with 600 ticks) and are no faster on a slow
         display; 8 in 120 keeps a display slipping 2-3 times a second.
       5 in 120 also keeps the r4 run, but loses 69 times in 10 minutes to bursts every 2 s (6 in 120: 2.9) and 2.8 to
       random slips at 0.5 a second (0.5) for a slow display found 2 ticks sooner; 8 in 120 keeps a display slipping 3
       times a second, which shows a one-frame judder that often. 6 in 120 keeps every r4 group and 3-4 slip bursts
       down to one every 2 s, and drops a display that slips 3 times a second or more. Load handling is unchanged
       (`test_sub_sim_load_bursts`, `test_sub_sim_load_gpu`: 0 losses; `test_sub_sim_hitch_slow`: 12 losses, 3084 of
       3600 ticks at 60, was 13 and 3169), and the 119.88 Hz panel still drops 70-72 in-between pictures in 10 minutes
       and is never lost. Red first (`pacing_test`): `test_sub_transient_slips` (3 slips then 600 clean ticks, every
       placement of 3 slips within 60 ticks: 30856 of 30856 lost, Sean's loss 3 and loss 4 patterns, the two back to
       back) and `test_sub_sim_slips` (3 slips in the display model at 4 phases, queue depths 1-2: lost at each) failed
       before, pass after; a slip every 10 ticks still loses within 120, every other tick within 15.
     - *Not done: a longer grace for texture uploads.* Loss 2's late ticks after the 180-tick cap were 3, which the
       new rule keeps; a grace renewed by upload ticks would let a display that is slow while the texture pack streams
       hide behind it for longer than the cap allows (Codex F1 above), and the tick's upload time is not passed to the
       platform today. Revisit if a run shows 6 late ticks within 120 after a capped grace.
     - *GPT review (Codex, 2026-12-15, loss persistence).* With the window widened to 120 but the grace's cool-down
       left at 60 judged ticks, a snap or a hitch every 30 ticks (the grace renewed to its 180-tick cap, then 60 judged
       ticks, then the next episode clears the window) hid a display slipping every 12 ticks, 5 times a second: at most
       5 counted slips before each clear, never lost (3 in 60 lost it within the first cool-down). The cool-down is a
       whole loss window again (`PACE_SUB_GRACE_COOL` = `PACE_SUB_LOST_WINDOW`, asserted): such a display loses within
       the first 120 judged ticks (`test_sub_grace_bounded`, red before at a snap and at a hitch). Unchanged by it: the
       r4 replay (0 losses), the slow display (`test_sub_sim_heavy`), the 119.88 Hz panel, `test_sub_sim_load_bursts`
       and `test_sub_sim_load_gpu` (0 losses); `test_sub_sim_hitch_slow` spends 3084 of 3600 ticks at 60 (2904 with the
       60-tick cool-down). A test now places 6 slips at the window's far edge (lost within `PACE_SUB_LOST_WINDOW` ticks,
       not within one more): the earlier tests also passed with `drops_win`'s upper word ignored. Kept by design: up to
       5 slips within 120 judged ticks, bunched or spread (117.5 pictures a second or more), drop one in-between picture
       each and do not lose the schedule.
     - *Caveat.* While lost the old rule showed the canonical picture alone, so a slip episode that went on through
       those 60 ticks was not seen; after each retry nothing was late, which suggests the episodes had ended.
     - *Telemetry.* The pace-sub line (every 600 ticks with `ALBW_PACE_TRACE=1`, and the final one) ends with the
       in-between swap waits and the waits of the canonical swaps that followed an in-between picture (as the
       cumulative "canonical" figures: a canonical picture shown alone is not sampled) since the last line: their p99,
       and how many waited half a refresh or more (`pace_hist_over`, to its 0.02 ms bin: a wait in the bin that holds
       half a refresh counts), so a change of regime like s119's shows within one line instead of being diluted by the run
       so far. The loss message names the new numbers ("6 ticks within 120").
     - *Skinned characters (2F.2).* Interpolated since 2F.2 (section 8.3): a skinned model's bone palette is rebuilt
       from the in-between skeleton in every in-between picture; a skeleton snaps to its current pose for the whole
       tick on the counted reasons of 6.2.4 (on the route: 1 cut in about 23,700 skeleton pairs). Remaining:
       separate rigid attachments (sword, shield) are interpolated as rigid models (2D), not through the hand bone, so
       on a fast swing they can lag the hand by the chord error of their own interpolation (2F.3 attachment parenting,
       not built; to be judged in the owner's playtest); particles step at 60 Hz (Phase 3); TexMtx animation, the wall
       strip and vertex lights stay current (2G); mode 2 (Softimage) skeletons under a non-uniform parent scale cut (no
       model uses mode 2); palette tags share the op pool with canonical ops, as model tags do (at `POOL_MAX` a tag can
       take the slot of the canonical op after it; `interp.h`).
   - **Late-present allowance after the owner's r6 and 2f2-r1 runs (2026-12-16; r6: merged #157 + #159, 649 s;
     2f2-r1: #164's 2F.2 build, 292 s; both RTX 3090 at 120 Hz).**
     - *The step (r6, fixed).* `pace_sub_late_present` gave a tick's presents a refresh only when its submit was past
       the vblank: a tick submitted just before it had none, so the allowance jumped from 0 to a refresh at the
       vblank. In r6's 1:3 stretch (work estimate 15-16.7 ms) on swaps that never waited (0 of 449 over half a refresh
       in loss 1's window: the driver blocks inside GL calls instead) the usual 4-4.5 ms second composite and flip of a
       tick submitted a little early counted as late from the presents; r6 lost the schedule twice (s153, s187).
       Every tick's presents now have until the later of the vblank and the submit plus one display refresh (`work_end`
       known and not after the swap's return): continuous, no step. Loss 1 is probably this (no tick that second came
       back more than 5.67 ms late, so its counted ticks were submitted before the deadline); loss 2 (up to 9.46 ms
       late, the work estimate jumping from 5 to 12.1 ms after about 450 ticks of the Items / Map page) is undetermined
       from the log. Not chosen: counting a tick only when a swap waited (swaps never wait on that driver: it would turn
       the rule off). A display too slow for two presents a tick still loses when its presents pile up: its canonical
       swap returns more than a refresh plus 4 ms after the submit (every 60 Hz display modeled, and light work on a
       100 Hz one). One that can show more than one picture a tick but not two may instead keep the schedule at its own
       capacity (fork F3 below).
     - *Trade-off.* A scene whose submit plus second composite regularly overruns the deadline now keeps the schedule
       and drops every other in-between picture (about 90 pictures a second) instead of losing it - what r2 already
       accepted for a submit past the vblank, now for every submit (`test_sub_sim_near_deadline`: Q 3, a 6 ms second
       composite, every submit 1 ms early: 6 losses and 1134 of 1200 ticks at 60 before; 0 losses, every other
       in-between picture dropped after). `test_sub_sim_heavy` (13 ms of work, Q 1, the canonical swap waiting for the
       in-between picture's latch: in step with the display) is now "heavy but in step": 0 losses, a drop after every
       late tick (it lost within 60 ticks before). Its "a display too slow loses within a second" guarantee moved to
       `test_sub_sim_slow_display_real`: a display really at 60 or 100 Hz that the platform reads as 120, with 4 ms of
       work, on Q 1, a deeper queue (Q 3: its swaps wait once 3 frames are waiting) and swaps that return at their own
       latch, loses within 60 ticks and spends 3000 or more of 3600 ticks at 60, before and after; at 60 Hz also on
       swaps that never wait, the GL calls waiting for the queue instead (r6's path: the display model's `nb`, added
       after the Codex review of 2026-12-16, F3). There the queue's wait lands before the submit, so the first ticks
       read as a hitch and their late presents are excused for the grace's 3 s at most (`PACE_SUB_GRACE_MAX`) before
       the loss - under the step rule too (open, not changed here). A continuous allowance of two refreshes was
       rejected: the 100 Hz display then never loses
       (1200 drops instead), and 16 checks fail, the slow-display controls among them. Unit test: the result moves by
       at most the step of a submit swept across the vblank, and equals the swap's time after the submit less a
       refresh wherever the submit plus a refresh reaches the vblank (`test_sub_late_present`; the step rule jumped by
       4.5 ms to a whole refresh there).
     - *Display capacity (fork F3; Codex review 2026-12-16, F1).* The allowance and the 4 ms tolerance add up: a tick
       submitted within a refresh of the vblank counts only when its canonical swap returns more than a refresh plus 4
       ms (12.33 ms at 120 Hz) after the submit. A display that can show more than one picture a tick but not two - 100
       Hz that the platform reads as 120 - then keeps the schedule whenever its presents come back inside that: with 7.5
       ms of work or more on Q 1 or Q 3 (the canonical swap about 9.5 ms after the submit), with any on swaps that never
       wait (their queue's wait lands before the submit). Each late tick drops the next in-between picture, so the
       presents settle at the display's capacity: about 100 pictures a second, 2400 in-between pictures in 3600 ticks,
       the guest at 60 ticks a second, the queue never past the driver's, the clock never moved
       (`test_sub_sim_display_capacity`, known behaviour). The step rule lost these. In a sweep (60 / 100 Hz read as
       120; Q 1, Q 3, own-latch; 4 phases; 1-12 ms of work) 87 of 552 slow-display runs keep the schedule, all at 100
       Hz, against none under the step rule; every 60 Hz run loses. Options: (a) accept it and narrow the guarantee to
       "a display whose presents pile up loses": the kept schedule shows what the display can show and never slows the
       guest (recommended, until a playtest shows such a display); (b) count a tick past both the vblank plus 4 ms and
       its submit plus a refresh (the review's proposal): 73 of the 87 then lose, but so does a 120 Hz display that
       keeps up on a path whose swaps return at their own latch with 13 ms of work (5 losses, 964 of 1200 ticks at 60) -
       the path 2f2-r1's timing suggests; (c) a capacity measure (a drop on most judged ticks while the presents take more than a refresh
       after the submit) - its own design, after the r7 telemetry. The owner's call.
     - *Not fixed by it: the 2f2-r1 slips (fork F1).* 2f2-r1 had 12 losses (1132 ticks, 19 s at 60). Its present path
       was different from r6's: the canonical swap waited about a refresh on almost every tick (580-599 of 600 per line
       over half a refresh), consistent with each swap returning at its own picture's latch (a hypothesis: a saturated
       queue returning when an older picture latches would show the same wait and return phase, a refresh earlier; only
       presentation feedback or an outside measurement can tell them apart, and the slips' lateness of about the slot
       phase past the deadline fits the own-latch reading), on a fixed 120 Hz cadence (the slot phase fell in a straight
       line at -17 us a second through 9 losses and 8 area changes: no VRR re-phasing; likely windowed or DWM-composed
       without G-Sync - to confirm with the owner). The in-between picture's display slot sat 5-7.5 ms after the guest
       vblank, inside the light work's submit range (4-7 ms in the outdoor areas 0:20, 0:23, 0:31, 0:24): a tick
       submitted past the slot slips a refresh and returns that phase past its deadline, which counts when over 4 ms.
       The submit plus a refresh is still before the deadline there, so the continuous allowance judges these ticks
       exactly as the step did (the display model reproduces it: `test_sub_sim_fixed_cadence_slips`, known behaviour -
       losses at slot phases 5 and 6.5 ms, none at 3.5 or 8 ms, under both rules). After about t = 250 s the phase fell
       under 4 ms and the slips stopped counting; the next session's phase is the panel's at start-up. A naive rule
       tolerating a steady one-refresh delay removes these losses but hides a 60 Hz display (40 ticks a second) and
       fails 36 checks: it needs its own design. Candidates: (i) tolerate a steady sub-refresh delay only on a path
       whose swaps wait for a latch (canonical wait p50 about a refresh, measured), while the lateness does not grow and
       the guest never steps 2 vblanks between presents (2:1 one refresh later, +8.3 ms latency, instead of a drop and a
       hitch per slip); (ii) estimate the slot phase and, when it sits inside the work range, present the in-between
       picture at the slot after it every tick; (iii) accept it and only measure. Both (i) and (ii) change 7.1's drop
       rule: the owner's call, after the telemetry below has confirmed the slip model in a playtest.
     - *Not a pacing issue: the Game Over screen (2f2-r1, fork F2).* In its last ~10 s every present took about 20 ms:
       51-52 ticks a second in the schedule and while lost alike (one present a tick lost: s281 every tick 19-21.6 ms),
       on light CPU work (estimate 5-10 ms). The game's own vblank wait did not run there (its count stayed at 3759 from
       t = 250 s to the end; the 1310 -> 3759 climb was at t = 200-250 s in 0:31 / 0:32 / 0:25 / 0:26 with no loss). The
       loss there is the rule working as designed (presents slower than one a tick) and cost nothing: lost ran as
       slowly (`test_sub_sim_present_bound`: such presents lose, and lost ticks at least as fast as the schedule). A game
       that waits 2 vblanks a tick is handled already (every tick a gap, the canonical picture alone, never late:
       `test_sub_sim_game_waits_two`); interpolating across it would be a new feature. No pacing change: what needs
       measuring is why that screen's presents take 20 ms - at frame_rate 60 and 120 with `ALBW_FRAME_MS=20`,
       `ALBW_PACE_TRACE=1`, `ALBW_INTERP_PERF=1`; if 60 also runs at about 51 a second, it is a renderer cost on that
       screen (a full-screen effect at the internal scale, or a readback that makes the present synchronous).
     - *Telemetry (no behaviour change).* The pace-sub line ends with, since the last line, for ticks with an
       in-between picture: the submit to the canonical swap's return (what the allowance gives a refresh for) p50 / p99,
       how many over half a refresh and over a refresh + 4 ms (counted per tick against the refresh its allowance
       used, Codex 2026-12-16 F4); the second composite alone (the in-between swap's return
       to the canonical swap's call) p50 / p99 and over half a refresh; the canonical swap wait p50 (the present-path
       class: about a refresh on a path whose swaps wait for a latch - their own picture's or, on a saturated queue, an
       older one's -, about 0 when they never wait); the slot phase
       p10 / p50 / p90 (`pace_sub_slot_phase`: the canonical return modulo the refresh from the tick's guest vblank -
       tight on a fixed cadence, spread on VRR or swaps that never wait); then the ticks not judged (`PaceSub.unjudged`:
       the schedule running and not lost, the tick not allowed an in-between picture) by reason: menu or overlay,
       layout editing, top screen hidden, Debug > Speed. The end of tick, its loss / retry messages and the pace-sub
       line now come before the schedule's sleep (`plat_sub_events`; under Debug > Speed after `pace_to` as before,
       whose sleep has no late-now: Codex 2026-12-16 F2), which absorbs their time: after it the line shifted
       the next tick by about 1.3 ms every 600 ticks, and with the slot phase inside the work range it could turn that
       tick into a slip. The loss window and the grace's cool-down age on every tick that is not lost, judged or not
       (a menu's ticks too, so about 450 menu ticks empty the window); the comments said "judged ticks" - wording
       fixed, behaviour kept.

5. **Phase 3 PR (Follow-on Polish) — Per-Particle Motion & Animated 2D HUD/Minimap:**
   - Per-particle instanced interpolation (`c[1+10n..10+10n]` keyed by emitter + slot + monotonic
     age + bounded velocity fallback) and animated `nw::lyt` pane interpolation (`c32..c95`).

---

## 9. Explicit Not-Built List, Multi-Wave Adjudication & Decisions

### Not Built (By Design)
- **No native 120/144 Hz simulation (`dt` scaling)** (~26k fixed-60Hz decomp funcs).
- **No screen-space optical-flow / motion-vector warp** (disocclusion halos, heavier GLES cost).
- **No game draw-phase re-entry or 3DS RAM mutation** (side effects & save-state corruption).
- **No speculative extrapolation past `alpha = 1.0`** (collision overshoot & stop lag).
- **No dedicated presenter thread in Phases 0–2** (adds `~T_d + worst-case W` latency; revisit only
  if Phase 0 telemetry shows $W$ cannot fit $T_d$ on target hardware).
- **No locked 144 Hz (`5:12`) mode** (D8: it needs presentation feedback that no platform provides).
  VRR / Free mode is not in Phase 2; it is a later best-effort item.
- **No interpolation in the Qt frontend** (D9: SDL frontend only).
- **No pending-cut game hook (`func_00120FBC`)** unless Phase 1's visual gate shows a cut that gets
  through the geometric guards and `INTERP_CUT_NONCONSEC` (D7).
- **No hook in `sdk/light.c`** for light identity (D6: render-side key).
- **No attachment parenting (2F.3)** - a sword or shield following the hand bone instead of its own rigid
  interpolation - unless the skinning visual gate (the owner's playtest) shows hand / weapon separation.
- **No mode-2-exact skinning:** a Softimage (mode 2) skeleton under a non-uniform parent scale cuts and is
  counted (0 of the 1294 models in the EU RomFS use mode 2; 0 on the route).
- **No separate op pool for interpolation tags:** model and palette tags share the canonical op pool (a
  bounded static set: +49 entries on the route to 7000, far below `POOL_MAX`); a separate or reclaimable
  metadata pool is built only if a run shows the pool filling.

### Multi-Wave Review Adjudication Log
- **Wave 1 (Claude Fable 5.2 Max, rev 1 -> rev 2):** Accepted all 5 Critical (C1–C5), 10 Major
  (M1–M10), and Minor findings: established Render-then-Present prerequisite, sandboxed replay
  twins, strict no-upload replay, parked-stack preservation, `never_blocks[]` per PR, Phase 0
  budget telemetry, dual-window top-only sub-frames, and adopted D1–D4.
- **Wave 2 (GPT 6.2 Sol xhigh, rev 2 -> rev 3):** Accepted all 6 Critical, 10 Major, Minor, and
  Architectural Recommendations:
  - **W2-C1..C4:** Replaced split-kick inside `render_scanout(0)` with unsplit, coherent
    `func_00601390()` + explicit slot-`i` swap (`func_00322BF0.c:59–72` pattern) inside a
    `func_0032259C` wrapper (preserving display-CS unlock before `00322880` wait and eliminating
    FBO loss, unsealed `G.bound`, triple-buffer desync, `RQ_COPY` split bugs, and uncommitted
    save-point transactions).
  - **W2-C5:** Mapped both explicit and inherited `R.cur_c`/`R.cur_d` attachments; added dedicated
    `R.replay_fog_tex` and `S.replay_tex` LUT textures.
  - **W2-C6:** Replaced mutex-taking `interp_reset()` from `h3d_forget_range()` with lock-free
    atomic `g_interp_inval_gen` + deferred GL resource retirement; zero locks held across swaps.
  - **W2-M1..M4:** Added entry-state capture, normalized resolved draw packets (post-`0x80` fixup),
    complete GL shadow invalidation, versioned RTT dependency graph, `tp_drain()` publish-new /
    defer-free (superseded 2026-12-14 by in-place writes plus ineligibility, 5.3.2), `render_set_widescreen()` invalidation, whole-frame canonical fallback (no silent
    single-draw drops), replay-owned VAOs, and zero-upload wall-strip handling.
  - **W2-M5..M7:** Moved changing pose data out of `render_rec()` op pool into submission-owned
    host metadata, split into 4 independent ownership scopes, used palette write provenance over
    `c79`-overlapping register heuristics, upgraded to verified `func_00676BF4` parent-local
    hierarchy skinning (eliminating 13.4% 60° limb shrinkage), and upgraded lights to `V_prod^-1`
    world-space recovery (zero `sdk/light.c` hooks, zero orbital chord error).
  - **W2-M8..M10 & Minor:** Decoupled guest 60 Hz clock from uneven `2/3` swap counts, required
    measured presentation feedback for Locked modes (locked 144 Hz, which needed it, was cut by
    D8), fixed Free-mode wake order + resumable
    maintenance + 165 Hz documentation, separated canonical `screens[0..1]` from presentation
    `replay_screen[0]`, added `render_cfg_gen` + A->B->C sandbox-leak gate + `interp_` stub
    tripwire + `tools/run_host_tests.sh` wiring + normalized-instruction binary checks + all
    citation/platform/ABI corrections.

### Adopted Decisions (D1–D10)
- **D1 (Default mode):** Default `frame_rate` to `60` through all phases and at least one release.
  (The original `match` rule, integer multiples of 60 Hz unless the user picks 144 fixed `5:12`, is
  superseded by D8.)
- **D2 (PR slicing):** Pre-Phase -> Phase 0 -> Phase 1 -> Phase 2 -> Phase 3 as discrete PRs.
- **D3 (Latency pipeline):** Ship unsplit Render-then-Present *first* (Pre-Phase); never ship the
  high-latency in-place interpolation pipeline.
- **D4 (Bottom screen):** Prune bottom-screen work via exact top-output dependency closure on all
  sub-frames (and swap bottom window once/tick in `g_separate`) until Phase 3.

Owner decisions of 2026-12-14:
- **D5 (Pre-Phase gates after the fact):** PR #96 shipped `ALBW_RENDER_EARLY` on by default without
  its runtime gates recorded. They are recorded after the fact on master `0701b6f7` (section 8.1).
  The latency A/B moves to [SPEC-perf-metrics](SPEC-perf-metrics.md) Phase 2, since no latency
  instrumentation exists. The early/fallback transition gate is redefined as two separate processes
  (on vs off), since the switch is read once per process.
- **D6 (Light identity):** Lights pair by the render-side key `(pass, light id, ordinal in draw
  order)`. When the light count differs between `prev` and `curr`, snap (replay `curr`) and count
  the reason. No hook in `sdk/light.c` (6.1, 6.2.5).
- **D7 (Pending-cut latch):** No game hook for now. Cuts are caught by the geometric guards plus the
  consecutive-submission check (`INTERP_CUT_NONCONSEC`). A hook is added only if Phase 1's visual gate
  shows a cut that gets through; it would touch the save-state layout (6.2.2).
- **D8 (Phase 2 target):** Locked 120 Hz (`2:1`) ships. Locked 144 Hz (`5:12`) is cut: it needs
  presentation feedback that no platform provides. VRR is a later best-effort item (7.1, 8.4).
- **D9 (Qt frontend):** Out of scope: interpolation is SDL-frontend only. Interpolation stays opt-in
  and costs nothing when off.
- **D10 (#96 merge record):** The merge record of PR #96 (author and reviewer model families, the gates
  run before the merge and the ones recorded after it) is a comment on PR #96.
