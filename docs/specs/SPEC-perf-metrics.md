# SPEC: Performance Metrics: Frame-Time Summary, Frame Log, Hitch Attribution, Latency, GPU Time, Benchmark

| | |
|---|---|
| Status | APPROVED rev 4 (2026-12-12): rev 3 plus Sean's decisions D1-D12 (section 8, all taken). Phase 1a implemented on `feat/perf-metrics`; the text below matches that code, and section 10 lists where the implementation departs from rev 4 as first written; 1b, 2, 3, 4 not started |
| Base | `master` @ `948cf0dc` (branch `feat/perf-metrics`) |
| Related | `ALBW_FRAME_MS` / `ALBW_PACE_TRACE` / Show FPS (`native/platform/platform.c`), `ALBW_FRAME_TRACE` (`native/sdk/gfx.c`), `ALBW_PROFILE` (`native/runtime/prof.c`, `tools/prof_report.py`), `ALBW_RECORD` / `ALBW_REPLAY` (`native/platform/qol_plat.c`), `ALBW_ROUTE` (`platform.c:2466`), [SPEC-frame-interpolation.md](SPEC-frame-interpolation.md), [AGENTS.md](../../AGENTS.md) sections 1, 2, 3, 5, 6, 7, 8 |
| Decision owner | Sean |

All paths are relative to the repository root; links are written relative to this file. Line numbers
were checked against `948cf0dc` and may drift: when they disagree, go by the named symbol.

## 1. Why

Today the port can say "about 60 fps" (Show FPS pill and title, `ui_draw.c:639-646`,
`platform.c:3429-3446`). It can also print a slow frame's length with three counts
(`frame_ms_trace`, `platform.c:3300-3320`). It cannot say:

- how bad the tail is (p99, 1% low, hitches per minute) without a debugger attached;
- what a 90 ms frame was spent on. The `ALBW_FRAME_MS` counts mix shader compiles with binary-cache
  loads (`render.c:1091`, `1410`), and the interval runs from one entry of `plat_end_frame` to the
  next, so it includes the previous frame's pacing sleep;
- how long a button press takes to reach the screen;
- how much GPU time a frame costs, which matters on llvmpipe and on weak iGPUs;
- how albw-native compares with another port (albs) on equal terms.

Users already attach `albw.log` to bug reports. A compact summary line in it would make most
performance reports useful without a second round-trip.

## 2. Goals and non-goals

Goals, in Sean's order:

1. **Rolling summary line** in `albw.log`, on by default, from 10 s windows: avg fps, p50/p95/p99
   frame time, 1% low, worst frame, counts of frames over 20 ms and over 33 ms (print policy: D3).
2. **Per-frame CSV** (`ALBW_FRAME_LOG=<csv>`): one row per present, with game, render CPU, GPU and
   wait times, plus hitch-cause columns and flags.
3. **Hitch attribution:** `ALBW_FRAME_MS` prints a breakdown by cause.
4. **Input-to-present latency** from SDL event dequeue to the present of the frame that consumed
   the input.
5. **GPU time per pass** from GL timestamp queries (opt-in).
6. **One-command benchmark** (cold and warm `ALBW_REPLAY` run), plus a PresentMon method for
   comparing albw-native with other ports fairly.

Non-goals:

- **Display-side metrics.** In OpenGL the port cannot see flips. "Dropped", "displayed",
  `MsBetweenDisplayChange` and `MsUntilDisplayed` come only from PresentMon. The port reports
  **late** frames, never "dropped" ones.
- **An in-game graph or percentile overlay.** The pill stays an average. This can be revisited
  once the numbers have proved themselves.
- **Emitting PCLStats / Reflex ETW markers**, which would let PresentMon compute `MsPCLatency`.
- **Changing pacing behaviour.** Metrics observe the pacer; they never steer it. `g_work.start`
  (`platform.c:3280`) and the late-start estimate stay as they are.
- **Replacing `ALBW_PROFILE`.** The sampler still answers "which function"; this spec answers
  "which frame, and which cause".
- **Cross-build save-state compatibility** (AGENTS.md section 2).

## 3. Repository invariants this design obeys

1. **Save states (same-build).** All metric state lives in modules states never capture
   (`tools/gen_ssmap.py:25-30`): a new `native/platform/perf.c`, `#include`d by `platform.c` like
   `qol_plat.c` (`platform.c:3292`), plus counters in `native/render/*`, `native/sdk/os.c` and
   `native/sdk/fs.c` (both excluded, `gen_ssmap.py:29`). Nothing goes in `native/sdk/services.c` or
   another saved module beyond a call (4.5). No timestamp is held in a `plat_end_frame` local
   across `albw_ss_frame_point()` (`platform.c:3342`), or in a game-thread local across a park
   point: a load restores the saving process's stack. `plat_ss_loaded()` (`platform.c:418-425`)
   resets the frame state, as `pace_restart()` does.
2. **Cross-build states are out of scope** (AGENTS.md section 2): no `noinline` for save-state
   reasons, no `never_blocks[]` entries. `frame_ms_trace` and its "stack frame must stay as in older
   builds" comment (`platform.c:3298-3299`) are deleted.
3. **Hooks** (AGENTS.md section 1): cross-module entry points are `albw_perf_*` (or `albw_os_*`,
   `albw_texpack_*`, `albw_fs_*` for counter readers), so the `link.sh:265-269` stub tripwire catches
   a missing one. Strong bodies in `perf.c`; weak no-op default bodies in `native/render/render.c`
   for the hooks that `render.c` and `gfx.c` call, so the Qt frontend (`native/frontend/qt/fe_plat.c`)
   and `render_shadow_test` link without the platform layer. **Off-thread producers call no hook:**
   `texpack.c` (linked alone by `texpack_async_test`, `run_host_tests.sh:448-450`), `fs.c` and
   `os.c` each export their own 32-bit counters through a reader function, and `perf.c` polls them
   once per present (its own weak defaults return zeros).
4. **No exported GL** (AGENTS.md section 3): timer-query entry points are `static` `igl_*` pointers
   from `SDL_GL_GetProcAddress` (pattern `interp.c:24-64`; on Windows this also applies the stdcall
   thunk, `loader.c:1933-1977`). Nothing is added to `gl.h`'s `GL_FUNCS`. `glGetError` only through
   `gl_err_take` / `gl_err_drain` (`gl.h:160-185`; grep test `run_host_tests.sh:430-434`).
5. **Windows loader** (AGENTS.md section 5): only `fopen`, `setvbuf`, `fwrite`, `fflush`,
   `fprintf`, `snprintf`, `qsort`, `clock_gettime`, `getenv`. Never `printf` (clang may lower it to
   `puts`), `puts`, `fputs`, `strdup`, `gettimeofday`, or `__atomic_*_8`; cross-thread counters are
   32-bit `__atomic_fetch_add` / `__atomic_store_n` / `__atomic_load_n` (precedents
   `mixer.c:574`, `fraglight.c:203`; `qol_plat.c:61` uses a 32-bit compare-exchange).
6. **One clock for timestamps:** `plat_ticks_ns()` (`SDL_GetTicksNS`, `platform.c:1182`), the base
   of SDL event timestamps. `gfx.c` `now_ns`, `texpack.c` `now_ms` and `os.c` `monotonic_now`
   (`CLOCK_MONOTONIC`, another epoch on Windows, `loader.c:1488-1503`) may measure **durations**
   that cross into `perf.c`, never timestamps. The CSV header records one (`ticks_ns`,
   `CLOCK_MONOTONIC`) anchor pair for alignment with PresentMon's QPC time.
7. **Logging:** Windows stderr is unbuffered (`loader.c:2436`) and bug reports carry its last 60 KB
   (`loader.c:59-78`) or 900 bytes (crash dialog, `loader.c:80-97`), so nothing per frame goes to
   stderr and the default-on line count is bounded (D3). With stderr redirected to `albw.log` (not
   a console) msvcrt gives an unbuffered `fprintf` no temporary buffer, so it writes the line a byte
   at a time: measured 0.70 ms for a 279-byte `frame-ms:` line and 0.38 ms for a summary line, against
   6 µs for one `fwrite` (review round 5). Every `perf.c` line is therefore formatted into a buffer
   and written by `perf_emit` in one `fwrite`. The CSV is its own fully buffered `FILE`
   (`lx_fopen` adds `b`: LF rows).
8. **Privacy:** the clipboard copy is not redacted (`loader.c:59-78`), so default-on lines carry no
   path, file, save, player name or window title. The CSV path is printed once, only when
   `ALBW_FRAME_LOG` is set (precedent: `replay: <path>`, `qol_plat.c:382`).
9. **LF only** (`.gitattributes:3`) for new sources, scripts, CSV fixtures and replay routes.

## 4. Definitions

### 4.1 Frame and its phases

- **Primary present.** The `SDL_GL_SwapWindow(last)` call at `platform.c:3400`. `last` is the only
  window in single-window mode. In separate-window mode (the default, `layout.c:51`) it is the
  vsync window, which presents second (`platform.c:3378-3394`).
- **Secondary swap** (`swap0`). In separate-window mode the first window's swap (`platform.c:3393`)
  is not a frame, but it is timed as its own scope and counted under `wait`-side blocking
  (`blocked.swap0`), because a driver that ignores swap interval 0 on the second window blocks there.
- **Frame n** is the interval between primary present n-1 and primary present n. Two stamps are
  taken on the main/GL thread in `perf.c` helpers:
  - `t_pres[n]` (`albw_perf_present_begin`), taken immediately before the primary swap call;
  - `t_start[n]`, taken at the very end of `plat_end_frame` in present n-1, **after**
    `albw_sched_block_end()` (`platform.c:3447`), so the wait to get core 0 back after the swap and
    pacing is wait time, not frame work. (The pacer's own `g_work.start`, `platform.c:3280`, is
    earlier and unchanged.)

| Quantity | Formula (ms) |
|---|---|
| `frame_ms` | `t_pres[n] - t_pres[n-1]`; matches PresentMon's `MsBetweenPresents` (PresentMon stamps about 0.5 ms after the call) |
| `busy_ms` | `t_pres[n] - t_start[n]` |
| `wait_ms` | `frame_ms - busy_ms` = swap(n-1) + menu/qol(n-1) + pace(n-1) + core reacquire(n-1) |
| `core_wait_ms` | the core reacquire: `albw_sched_block_end()` in present n-1, from `perf_core_wait_begin()` immediately before it to `t_start[n]` (review round 5) |
| `swap_ms` | duration of the primary swap call of present n-1 |
| `pace_ms` | duration of `frame_pace()` in present n-1 (sleep, spin and late-start delay) |
| `render_ms` | inclusive wall time of the top-level render scopes in 4.3 that fall inside `busy` |
| `blocked_ms` | main-thread time inside `busy` spent not running game or render code: `gfx_wait` + `wait_sync` + `sleep` + `sched` + `swap0` + `romfs_main` (4.3) |
| `game_ms` | `max(0, busy_ms - render_ms - blocked_ms)` (**derived**: game logic plus untimed glue) |
| `gpu_ms` | first to last GL timestamp of frame n (Phase 3), GPU **elapsed** time |
| `gpu_pass_ms` | sum of the per-pass GPU timestamp intervals (Phase 3); elapsed, not busy: it includes GPU starvation while the CPU is still submitting |

**No PresentMon CPU mapping.** PresentMon v2 defines `CPUStart` as the previous present's start
plus its time in the Present API, `MsCPUBusy` as present start minus `CPUStart`, and `MsCPUWait` as
the time in the Present API. For GL it reports `MsInPresentAPI` of about 0, so its `MsCPUBusy` is
about `MsBetweenPresents` and includes albw's pacing sleep, which runs outside the swap in
`frame_pace()` (`platform.c:3428`). `busy_ms` / `wait_ms` therefore have **no** PresentMon
equivalent; cross-port CPU headroom comes only from each port's own instrumentation (4.6).

`render_frame_end()` (`gfx.c:376`) runs after present n-1's swap and pacing, so its uploads and
shader finalisation land in frame n. That is correct: they lengthen the interval that ends at
present n. Game threads also run during swap and pacing (`albw_sched_block_begin`,
`platform.c:3399`), so `game_ms` counts main-thread time only. The CSV header says so. `busy_ms`
includes in-frame waits (the game's vblank and sync waits); `blocked_ms` separates them out, and
`work_ms = busy_ms - blocked_ms` is the headroom figure.

**Main-thread blocking.** The main game thread is also the GL thread and runs on core 0 of the
two-core scheduler (`albw_sched_main_thread`, `os.c:317-325`; `g_core[2]`, `os.c:170`). Its waits
are, besides the swap and pacing:

- gfx.c vblank waits: the `gfx.c` `sleep_ns` calls (`gfx.c:147-152`) in the loops of `wait_vblank`
  (`gfx.c:1672`) and `wait_vblank_paced` (`gfx.c:1702`). The loops' `pump(false)` runs outside the
  scope: an `os.c` wait reached from the event pump (an `ALBW_ROUTE` step) is then counted once, as
  `wait_sync` / `sleep` / `sched`, not also as `gfx_wait`. In the default pacer the GL thread usually
  returns at `gfx.c:1700` after the present, so this is small;
- svc waits in `os.c`: `sleep_ns` (`os.c:117-123`, svcSleepThread), `arb_wait` (`os.c:376-399`,
  address arbiter), `wait_objects` (`os.c:555-595`, WaitSynchronization1/N);
- scheduler turns: `sched_preempt_check` (`os.c:263-275`) and `sched_yield_turn`
  (`os.c:278-290`), where another core-0 game thread (one doing a RomFS read or a decode, say) holds
  the core.

`os.c` times each of these as a whole (release, block, reacquire) **only on the main thread**,
identified by its scheduler record: `t_sched == g_main_sched`, which `albw_sched_main_thread` sets. No
new thread-local variable is added, so the TLS layout stays as it is. With `ALBW_SCHED=parallel` there
is no main record, nothing is counted, and these waits read as `game`. A state load sets the main
thread's `t_sched` back to the saving process's record. That record lives in the fixed `pmem` arena and
is allocated at the same point in every process of a build. Checked after a fresh-process load: the
loading process's own record and the restored one were both `0x48000050`. So the test still holds
after a load. Each timer starts only
where its call can block, so a wait that returns at once reads no clock. Each wait is charged to exactly
one total: `sleep_ns` starts its timer only after its `ns <= 0` branch, so `Sleep(0)`, which goes to
`sched_yield_turn` (`os.c:118`), counts as `sched` alone; and a main-thread nesting depth lets only
the outermost timed wait add its duration, so a wait reached from inside another is never counted
twice (the doubled time could fit inside `busy` without raising `O`). The main thread is the saving
thread and never parks inside an `os.c` wait, so these single-writer, single-reader `uint64_t`
ns totals need no atomics. `albw_sched_block_begin` / `_end` are not counted by `os.c`; their
callers time them (gfx.c loops as `gfx_wait`, `plat_end_frame` as wait).

**Excluded frames.** A frame is marked `X` and kept out of every statistic (still written to the
CSV) when its interval contains a `pace_restart()` (Esc menu, name entry, prewarm, `plat_init`,
state load, background pause; `platform.c:3207-3218`, callers `platform.c:424`, `1156`, `3522`,
`menu.c:2589`, `2884`, `qol_plat.c:278`), a state save, or is the first present after start.
`pace_restart()` calls `albw_perf_discontinuity()`, so every pause path is covered in one place.
A **state save** is detected through `albw_ss_committed()` (`qol_plat.c:945`, strong in the platform
layer, called synchronously by `do_save` at `savestate.c:947`): it calls `albw_perf_ss_saved()`,
which marks the current frame `X` and `V`. A save that fails before commit is not detected (rare;
documented).

**Speed mode.** When Debug > Speed is not 100 or `ALBW_SPEED` is set (`platform.c:3416-3427`), the
summary carries `speed=<pct>` and `P` follows the pacer's period. Each frame takes `P` and its `F`
flag from the `frame_pace` that paced its interval (recorded by `perf_pace_end`), not from the live
setting at the present, so a speed change made after the pacer ran (an `ALBW_ROUTE` `speed` step in the
input pump, the Debug menu) cannot judge an interval paced at 100 % against a 400 % period. When speed is 0 or less
(unlimited), `P`, `late` and `hitch` are not computed and print as `-` (the pacer's own `missed`
test also requires `speed > 0`, `platform.c:3262`).

### 4.2 Window statistics

The window is tumbling. It closes at the first included present where
`t_pres - window_start >= ALBW_PERF_INTERVAL` (default 10 s). It also closes early when its ring of
4096 samples fills, which happens at uncapped speed. Let `x[0..N-1]` be the included `frame_ms`
values of the window, sorted ascending, and `P` the pacer's current period in ms, computed as in
`pace_frame_after` (`platform.c:3258-3261`): `pace_lock_period(k, hz)` when vsync-locked, else
`pace_grid_ns(1, speed)` (16.667 at speed 100 unlocked).

- `fps = N * 1000 / sum(x)`: time-weighted, as in CapFrameX. It is not the mean of per-frame fps.
- `pXX`: linear interpolation between closest ranks (numpy default, "type 7"). With
  `h = (N-1) * q`, the value is `x[floor h] + (h - floor h) * (x[floor h + 1] - x[floor h])`.
  For `N = 1` every percentile is `x[0]`.
- `low1 = 1000 / mean{ x_i : x_i >= p99 }`, labelled "1% low (avg)". This is the Gamers Nexus /
  CapFrameX average method, and p99 is always printed beside it (the "percentile" 1% low that
  PresentMon's app and overlay show is about `1000 / p99`). The integral (RTSS) variant appears only
  in benchmark reports (4.6). No 0.1% low over 10 s: about 600 frames gives fewer than one sample.
- `max = x[N-1]`. Its top cause (4.4) is printed with it.
- `>20` and `>33` count frames with `x_i > 20.0` and `x_i > 33.333` ms.
- `late` counts frames with `x_i > 1.5 * P` (the pacer's `missed` test, `platform.c:3262`).
- `hitch = sum{x_i : x_i > 1.5 * P} / sum(x)`, as a percentage. This is a time share, so one
  200 ms hitch outweighs ten 21 ms frames.
- `work99`: the p99 of `work_ms = busy_ms - blocked_ms`, the main thread's CPU headroom under the
  cap. (`busy_ms` itself includes in-frame waits and is not headroom.)
- `x`: the count of excluded frames in the window.

**Session totals** use a fixed histogram with no allocation: 0.05 ms bins up to 100 ms, 1 ms bins
up to 2000 ms, then an overflow bin. They are printed by `plat_shutdown()` (4.7) with percentiles
interpolated inside the bin, so their precision is the bin width. The session `low1` averages the
samples **by rank**: the ranks above `floor((N-1) * 0.99)`, plus that rank when p99 falls exactly on
it, each valued as the percentiles are. So the tail always holds the right number of frames. Frames
tied exactly at p99 cannot be told apart inside a bin. The total line then keeps only their share of
the top 1%, while the window formula above takes every tied frame. Frame times in ns are practically
never tied, and on continuous data the two agree within one bin (`perfstats_test.c`). The top rank is
the recorded `max` itself and no rank's estimate exceeds it, so a lone stall in the overflow bin counts
at its exact duration (one 8.9 s frame among 99 x 16 ms gives `low1=0.11`, not the bin midpoint's
0.18), and frames clustered at the bottom of a bin never give a percentile above `max`.

### 4.3 Measurement points (all on the main/GL thread unless noted)

**Scope model.** Main-thread scopes are pushed on a small stack in `perf.c` (depth 8; deeper pushes
are counted as an overflow and charged to the parent). Each nanosecond is charged to the **innermost
open scope** (exclusive self-time). Each scope also records its inclusive wall time for the
`render` component columns. So `tp_drain`'s call of `tex_put_replacement` (`render.c:5011`) is
charged to `tex_upload`, not twice; `tex_prewarm`'s call of `tex_upload` (`render.c:4950`) is
charged to `tex_decode` / `tex_upload`; a shader compile inside `render_exec_cmds` is charged to
`shader`, and `exec`'s self time excludes it.

| Scope / counter | Where | Notes |
|---|---|---|
| `t_pres`, `swap_ms` | `plat_end_frame`, around `SDL_GL_SwapWindow(last)` (`platform.c:3400`) | `perf_present_snap()` (static in `perf.c`, which `platform.c` includes) runs before `albw_sched_block_begin()`, while the main thread still holds the core: it samples the off-thread counters and the area (below) at the present boundary, so worker reads during the swap go to the next frame and no game thread can change the area mid-read. `perf_present_begin()` only stamps `t_pres`. `plat_end_frame` stamps the swap's return; `perf_present_end(t)` gets that stamp, builds frame n's record (ending at `t_pres`) and prints. So formatting, printing and a window close's sort never delay the swap. That work falls in frame n+1's wait part, ahead of the pacer, and the pacer's fast-swap test (`pace_swap_fast`, 0.5 ms) reads the same swap-return stamp, so the hook's work cannot turn a fast swap into a slow one |
| `swap0` | `platform.c:3393` (separate-window mode) | blocked |
| menu/qol pause | `menu_run` / `ne_service` / `plat_qol_frame` (`platform.c:3411-3413`) | an open menu, a name entry or a background pause marks the frame `X` (each ends in `pace_restart`) |
| `pace_ms` | around `frame_pace(now)` (`platform.c:3428`) | |
| `core_wait_ms` | `perf_core_wait_begin()` immediately before `albw_sched_block_end()`, to `t_start` | the wait to get the app core back after the swap, menu/qol and pacing: another game thread holds it (at an area change, one reading the new area). Its own wait-side cause, not `wait_other` (review round 5) |
| `t_start` | after `albw_sched_block_end()` (`platform.c:3447`) | last statement of `plat_end_frame` |
| render `exec` | `gfx.c` `exec_request` (`gfx.c:587-627`), around `render_exec_cmds`, `render_fill`, `render_transfer`, `render_block_copy` | one scope per request; DMA is not timed |
| render `scanout` | `present_now`, the `render_scanout` loop (`gfx.c:367-374`) | |
| render `composite` | `plat_composite` calls (`platform.c:3370`, `:3392`) | |
| render `frame_end` | `render_frame_end` (`gfx.c:376`; `render.c:5105-5170`) | contains `spec_poll_pending`, `variant_prewarm_step`, `spec_prewarm` (`render.c:5124-5127`), `tp_drain`, `tex_prewarm` |
| `shader_c`, `shader_b`, `shader` (ms) | **As implemented:** the counts come from one `render.c` helper, `shader_note(binary, counter)`, which replaces every `render_*_builds++` site listed below. The `shader` **scope** is not placed at those sites. It sits in the platform's GL helpers that every site goes through: `gl_shader_start` / `gl_shader_finish`, `gl_program_start` / `gl_program_finish` and `gl_load_program_binary` (`native/platform/platform.c`). The original site list follows. One helper `shader_note(bool binary)` plus a `shader` scope, replacing **every** `render_variant_builds++` / `render_spec_builds++` site: `program_build` (`render.c:1014-1043`), `variant_finalize_pending` (`1044-1062`), `build_variant` (`1079-1107`: binary at `1091`, compile at `1104`), `variant_prewarm_step` (`1109-1140`, binary at `1132`), `spec_finalize_pending` (`1282-1301`), `spec_program` (`1343-1507`: binary at `1410`, compile at `1507`), `startup_prewarm` (`1667+`: `1714`, `1766`, `1812`, `1887`), `spec_prewarm` (`1913-1971`) | compile and binary-cache hit counted **separately**; the scope times `gl_shader_start` / `gl_program_start` (where `glCompileShader` / `glLinkProgram` run, `platform.c:197-236`; a driver may spend the whole compile there), `gl_shader_finish` / `gl_program_finish` and the binary load. Asynchronous builds start in one frame (`variant_prewarm_step` `1140-1143`, `spec_program` `1429-1432`) and finish in a later one (`*_finalize_pending`): each call's wall time goes to the frame that runs it, and the count goes to the frame that finalizes. Prewarm work inside `render_frame_end` during play (`ALBW_NO_STARTUP_PREWARM=1`, or `variant_prewarm_step`) is a frame cause; `startup_prewarm` before the first present is in an `X` frame |
| `tex_n`, `tex_decode`, `tex_upload` | `tex_upload` (`render.c:3211-3372`): around `texdecode` and around `glTexImage2D` (`:3352`); `tex_put_replacement` (`render.c:3175-3203`) as `tex_upload` | |
| `texpack_sync` | synchronous `texpack_load` (`render.c:3287`, `3296`) | the classic 50-100 ms PNG-decode hitch |
| `texpack_drain` | `tp_drain` (`render.c:4971+`) | its uploads are charged to `tex_upload` (innermost scope) |
| `texpack_worker` (worker thread) | `tp_worker`, around its `lookup_hashed` call (`texpack.c:309`), **not** inside `lookup_hashed` (`texpack.c:161`), which the synchronous `texpack_load` (`texpack.c:250`) also calls | `texpack.c` measures the duration with its own `now_ms` (`texpack.c:21`) and adds 32-bit µs with a relaxed `__atomic_fetch_add`; `albw_texpack_worker_us()` reads it. Parallel work, never a main-thread cause |
| `romfs_n`, `romfs_kb`, `romfs` (any thread) | `File::Read` `func_003C9A84` (`fs.c:1722-1775`) for ROM / VROM handles; `albw_fs_romfs_read` (`fs.c:1230`) | `fs.c` counters: 32-bit atomics in µs, KB and counts, read through `albw_fs_romfs_stats()` |
| `romfs_main` | the same, when `albw_os_is_main_thread()` (the `os.c` scheduler-record test above) | separate `fs.c` counters (main thread only); blocked |
| `gfx_wait` | the `for (;;)` loops of `wait_vblank` (`gfx.c:1672`) and `wait_vblank_paced` (`gfx.c:1702`) | blocked (each `gfx.c` `sleep_ns` there; `pump(false)` runs outside the scope, so an `os.c` wait it reaches is not counted twice) |
| `wait_sync`, `sleep`, `sched` | `os.c`: `arb_wait` + `wait_objects`; `sleep_ns` past its `ns <= 0` branch; `sched_preempt_check` + `sched_yield_turn` (4.1) | main thread only, outermost wait only; `albw_os_main_waits(uint64_t out[3])` returns the ns totals; blocked |
| area | dereference the guest pointer stored at `data_00709DF8` (the scene manager), validated like `dbg_guest_ptr` (`debug_spawn.c:28`, `70-76`); course `s8` at `+0x18`, scene `s32` at `+0x1C` | `perf.c` declares its own **strong** `extern char data_00709DF8[]` (the one at `savestate.c:80` is file-local). `platform.c`, and so `perf.c`, links only into the game, which always defines the symbol, and a bare weak undefined is the pattern AGENTS.md section 1 warns against. It is sampled once per present in `perf_present_snap`, before the core is released for the swap, not in `plat_poll` (which runs on every pump). The "area load pending" marker (`L` flag) needs a field confirmed in Ghidra first; until then `L` is not emitted |

**Thread safety.** Main-thread scopes and `os.c`'s main-thread totals are plain `uint64_t` ns.
Counters written by other threads (texpack worker, RomFS readers) are `uint32_t` µs / KB / counts
updated with `__atomic_fetch_add(..., __ATOMIC_RELAXED)`; the main thread snapshots them at each
present and takes unsigned-wrap deltas (a µs counter wraps every 71 minutes, far above one frame).
The latency handoff (4.5) is two `uint32_t`: the pending button mask (main thread,
`__atomic_store_n`) and the consume stamp (game thread, 32-bit `__atomic_compare_exchange_n` from 0;
precedent `qol_plat.c:61`). No locks, no 64-bit atomics.

### 4.4 Hitch attribution

Each frame record holds per-cause **exclusive** ms: `shader`, `tex_decode`, `tex_upload`,
`texpack_sync`, `texpack_drain` (self time only), the self time of each render component, `exec`,
`scanout`, `composite` and `frame_end` (together `render_ms` minus the render causes above, each
`>= 0` because causes are exclusive and nested inside render scopes; one `render_other` until review
round 5, which hid whether a first-draw `exec` or a `scanout` stall made the hitch),
`gfx_wait`, `wait_sync`, `sleep`, `sched`, `swap0`, `romfs_main`, and `game` (derived). The causes
sum to at most `busy_ms`; if a counter overlap pushes them over (for example a main-thread RomFS
read that also waits in `os.c`), `game` is clamped to 0 and the frame gets flag `O` (overlap). The
**top cause** is the largest over the whole frame: the busy causes above plus the wait-side
components `swap` (the primary swap of present n-1), `pace`, `core_wait` (the core reacquire, 4.1) and
`wait_other` (`wait_ms - swap_ms - pace_ms - core_wait_ms`: menu/qol, the title update and `perf.c`'s
own present-end work), excluding `game` unless `game` is over 50% of `busy`, and
excluding `pace` unless the pacer slept longer than the period `P` it paced with (`pace_ms > P`; with
no limit, `P` is 0). A sleep of at most `P` is the pacer working: the frame was on time, or it waits
for the next vsync slot after an overrun. Ranked raw, that ordinary 13-16 ms sleep outranked every busy
cause of a slow frame (review round 5). So a 90 ms
swap followed by 4 ms of game work reads `max=94.00(swap)`, not `(game)`, and a 33 ms frame with 17 ms
of busy work and a 16.3 ms pacer sleep names its busy cause, not `pace`. Off-thread work
(`texpack_worker`, `romfs` on other threads) is reported as context ("in parallel"), never as the
cause of main-thread time; a large `sched` with parallel `romfs` or `texpack_worker` reads as
core-0 contention.

### 4.5 Input-to-present latency (Phase 2)

1. **Dequeue.** In `plat_poll` (`platform.c:2694-2698`), keyboard and gamepad press events
   (non-repeat key down, gamepad button down, mouse button down) store
   `t_deq = plat_ticks_ns()` and `t_os = e.common.timestamp` for the earliest press in the batch.
   On Windows, `t_os` comes from `GetMessageTime` at 1-16 ms precision, so it is reported only as
   an upper bound. `plat_poll` runs on the main thread.
2. **Pending.** At the end of `plat_poll`, if `in.down` (`platform.c:2902`) has new bits that a pad
   status can carry (`HID_PAD_MASK` without bit 13, `services.c:829`, `868`, `876`) and no sample is
   pending, a pending sample `{t_deq, t_os, present index, mask}` is opened (main-thread state in
   `perf.c`), `mask` being those bits. The main thread then clears the consume stamp and publishes
   `mask`, both with 32-bit `__atomic_store_n`. `ALBW_REPLAY` and `ALBW_ROUTE` presses have no
   event; for them `t_deq` is the time of injection, and the sample is tagged `src=script`.
3. **Consume.** Only the pad read counts: `PadReader::ReadLatest` (`services.c:864`) calls a new
   platform function `albw_perf_pad_read(out->hold)` right after its `hid_input_blocked()` clear
   (`services.c:879`), so it sees the status the game actually receives (a call only; no state in
   the saved `services.c`). The touch reader (`services.c:889`) does not count. The function may
   run on any game thread, including while the main thread is in the swap after `sched_release`.
   If `hold & mask` (relaxed load) is nonzero, it stores the low 32 bits of
   `plat_ticks_ns() / 1000` (nonzero; 0 means none) into the consume stamp with a 32-bit
   `__atomic_compare_exchange_n` from 0, so the first matching read wins. It reads and writes
   nothing else.
4. **Present.** At each `albw_perf_present_begin`, if a sample is pending, the main thread loads
   the stamp. If it is nonzero, `t_con` is rebuilt from the 32-bit µs (wrap-safe against the current
   time). A `t_con` before `t_deq` (a read that raced the publish of `mask`) is discarded: the stamp
   is cleared and the sample stays pending. Otherwise the sample resolves at this present's
   `t_pres`, and `mask` is reset to 0. A press released before any pad read saw it never matches and
   is dropped by the 30-present rule below.

Metrics: `in2con_ms = t_con - t_deq`; `in2pres_ms = t_pres - t_deq` (the headline, CSV `lat_ms`);
`os2pres_ms = t_pres - t_os` (upper bound); `lat_frames` (presents from dequeue to that present).
A press still unconsumed after 30 presents is dropped (menus, cutscenes that ignore input). These
are **lower bounds on input-to-photon**: the game's own pipelining (sead may draw the previous
tick's state) adds whole frames, and so does the display. The calibration in 4.6 measures that
offset once. Output: the CSV columns `lat_ms`, `lat_frames`, `lat_src`, `in2con_ms`, `os2pres_ms`
(reserved and empty from Phase 1b, filled in Phase 2) on the row of the resolving present, and the
summary suffix `lat50` / `lat95`.

### 4.6 Benchmark and PresentMon method (Phase 4)

- **`tools/bench.sh <route>`** (Linux / WSL) and **`tools/bench_windows.ps1 <route>`** create a
  fresh temp directory and run the route **cold** (`ALBW_PROGRAM_CACHE` and `ALBW_PROGRAM_BIN` are
  **file** paths, `render.c:1534-1560`, set to files that do not yet exist inside it; on Mesa a
  fresh `MESA_SHADER_CACHE_DIR` there), then **warm** (the same files again). Each run starts from
  a cleared child environment, as `tools/smoke_release_windows.ps1:45-50` builds it (every inherited
  `ALBW_*`, `XDG_*` and `HOME` removed: an inherited `ALBW_DATA_DIR` outranks the other folders,
  `windows/update_check.h:73-90`, and the Windows launcher deletes `update.req` there,
  `windows/loader.c:243-249`), then sets `HOME` and `ALBW_DATA_DIR` inside the temp directory,
  `ALBW_NO_UPDATE_CHECK=1`, the AGENTS.md section 7 isolation variables, an isolated `layout.cfg`,
  `ALBW_NO_POPUP=1` and
  `ALBW_PLAYER_NAME=Link` (name entry is skipped only for those or `ALBW_ROUTE`,
  `services.c:412-414`, not for `ALBW_REPLAY`; the route is recorded the same way), `ALBW_FRAME_LOG`,
  `ALBW_REPLAY=<route>` and the new `ALBW_REPLAY_QUIT=1` (today a replay keeps running after its
  last step, `qol_plat.c:329-331`; the switch sets `g_quit_req` there). The scripts refuse to start
  while an `ALBW*` process runs. **A run counts only if its log has `replay: done after <N> frames`**,
  printed only when the script reaches its end (`QOL_RP_END`, `qol_plat.c:330-332`), with `N` equal
  to the route's frame-line count; otherwise the scripts reject the run and write no report. A
  divergence (`replay: diverged`) or a malformed route (`replay: stopped`) also sets `g_quit_req`
  (`qol_plat.c:307-336`) and exits 0 through `quit_now` (`gfx.c:348-352`), so a clean exit and a
  drained CSV do not prove the route ran to its end.
- **`tools/perf_summary.py`** reads frame-log and PresentMon CSVs, applies the 4.2 formulas, and
  prints **both** "1% low (avg)" and "1% low (percentile)" (`1000 / p99`), the integral 1% low
  (sort slowest-first, accumulate to 1% of total time, take that frame time) and, for runs of at
  least 10,000 frames, the 0.1% low; it writes a Markdown table plus JSON. A frame log holding
  several sessions (4.7, restart) is split at each header.
- **Cross-port numbers** are always computed by `perf_summary.py` from raw CSVs, never read off the
  PresentMon app or overlay (their 1% low is a percentile of per-frame fps).
- **Cold-cache limits** go in every report: the OS file cache cannot be dropped without root, and
  Windows driver shader caches cannot be cleared portably. `ALBW_FS_DELAY_US` (`fs.c:1744-1748`) can
  approximate a cold disk.
- **PresentMon method** (`docs/perf-benchmark.md`): one pinned PresentMon console version;
  `--process_name <exe> --delay <s> --timed <s> --qpc_time_ms --output_file`, default (v2) metrics.
  `--qpc_time_ms` writes `CPUStartQPCTime` (QPC in ms) in place of the default `CPUStartTime`,
  which counts from recording start and so shares no origin with the frame log. On Windows
  `CLOCK_MONOTONIC` is QPC (`loader.c:1488-1503`), so `perf_summary.py` maps frame-log `t_ms`
  through the header's `anchor_ticks_ns` / `anchor_mono_ns` pair onto QPC ms and compares the same
  gameplay interval in both captures. PresentMon needs Performance Log Users membership, which
  Sean sets up himself (D10); the scripts never elevate. Both ports run the same route segment, display, refresh,
  window mode, internal resolution and vsync mode, in single-window mode (separate windows present
  twice per frame). Record `PresentMode`: a flip-versus-copy mismatch voids the comparison. Compare
  pacing (`MsBetweenPresents` p50 / p99, both 1% lows, late counts), GPU (`MsGPUBusy` where the
  runtime reports it), what the user sees (`MsBetweenDisplayChange`, frames not displayed) and input
  (`MsAllInputToPhotonLatency`, keyboard only); report the median of 3 runs. **Not compared:**
  `MsCPUBusy` / `MsCPUWait`, which for a port that sleeps outside Present (albw) are about
  `MsBetweenPresents` and 0 (4.1). CPU headroom is compared only between each port's own
  instrumentation (albw: `work_ms`), labelled as such. **Self-check:** on one albw run, `frame_ms`
  must agree with `MsBetweenPresents` (4.9).
- **Latency calibration:** a route with one scripted press that has a visible effect, plus
  `ALBW_SHOT` frame diffs, gives the game's frames-until-visible offset, added to `in2pres` in
  reports.
- **Demanding-scene fixtures (D8 follow-up, after the default route ships).** The default route
  (boot to the first Hyrule Field transitions) is light. For a heavier load, fixtures are built from
  the game's own in-game save files, `SaveCommon.bin` plus one `Save_N.bin`, saved at a demanding
  late-game spot (dense scene, many actors, effects). Unlike `.state` save states, which encode our
  build's memory layout and are refused across builds (AGENTS.md section 2), these are in the
  game's format and stay valid across our builds. The bench scripts copy them into the isolated
  save folder (`ALBW_SAVE_DIR`), boot, load the file through the normal file-select path, then
  drive the scene with either `ALBW_ROUTE` closed-loop steering (robust to small divergence) or an
  `ALBW_REPLAY` recorded from that same load. Must be checked before such a fixture counts:
  (1) **replay determinism from an in-game save load**: two consecutive runs of the same recording
  from the same save files reach `replay: done after <N> frames` without `replay: diverged`, on
  Linux (llvmpipe) and on Windows, and on two builds a release apart; (2) that the load path from
  boot to gameplay (title, file select, load) is itself scripted inside the recording or route, so
  no manual step remains; (3) that the save files carry no personal data beyond the in-game player
  name (set it to `Link`) and are committed as `binary` under `tools/bench/`; (4) that a save made
  by one build loads in the current build (the game's format, but our save path, `do_save` /
  `fs.c`, must not have changed what it writes). If determinism fails, fall back to
  `ALBW_ROUTE` steering only and report its run-to-run spread with the numbers.

### 4.7 Output formats

**Summary line** (stderr; at most 220 bytes, a hard cap that `ps_format_summary` enforces by truncating;
ordinary values give about 150-160 bytes before the optional suffixes; no paths):

```
perf: t=120 n=600 fps=59.98 p50=16.67 p95=16.91 p99=17.42 low1=55.12 max=41.20(texpack_sync) >20=3 >33=1 late=2 hitch=0.4% work99=9.80 x=0 mode=soft+vsync
```

Fields: `t` integer seconds since `plat_init`; `n`, `>20`, `>33`, `late`, `x` integers; `fps`,
`low1` and every ms field 2 decimals; `hitch` 1 decimal plus `%`; `late` / `hitch` print `-` when
speed is 0 or less. `mode` reuses the existing `pace:` names (`platform.c:3239-3241`): `soft`,
`soft+vsync`, `vsync-lock`, `speed`, `unlimited`, `legacy`, `legacy-vsync-lock`, and with frame_rate 120's schedule
active `120-subframes` (in-between pictures) or `120-lost` (the canonical picture alone until the retry). `vsync-lock` (the
swap paces the game) needs a swap interval of k on a k x 60 Hz display: VSync On or Auto at 60 Hz, or
Auto at 120 / 180 / 240 Hz on Linux. The Windows build's Auto waits at most one refresh
(`pace_vsync_auto`), so at 120 / 180 / 240 Hz it shows `soft+vsync` (`soft` if the driver refuses the
interval). That capped Auto, with the driver running the one-refresh interval, also turns on late-now
(`pace_late_now_on`, as `ALBW_PACE_LATE_NOW=1` does): when a swap returns after its frame's 60 Hz vblank,
the next frame starts at once instead of waiting for the vblank after, so on a swap that blocks to the
next refresh 10-16 ms frames still come about 16.7 ms apart (`mode` stays `soft+vsync`), not 33 ms. A
refused interval (`soft`) keeps the wait, as VSync Off does. frame_rate 120's schedule asks plain interval 1
itself (`pace_vsync_ask`) and always runs late-now; its interval is not a capped Auto (`120-subframes` / `120-lost`).
Suffixes appear only
when they apply: `speed=<pct>`; `lat50=<ms> lat95=<ms>` (Phase 2, at least 5 samples in the window);
`gpu50=<ms> gpu99=<ms>` (Phase 3); `gpu=sw` when `GL_RENDERER` names llvmpipe or softpipe.

**Print policy** (D3): every window is computed; a window is printed when it is the first window of
the session or after a discontinuity, has `late > 0` or `>33 > 0`, differs from the last printed
`fps` by 1 or more, or 60 s have passed since the last printed line (heartbeat). `ALBW_PERF=2` prints
every window. A window with no included frame prints nothing.

**Total line.** `plat_shutdown()` prints `perf: total ...`: the summary fields over the session
(from the histogram) plus `self=<us>/frame selfmax=<us>`, the cost of `perf.c`'s own per-frame work:
the present-end and frame-start hooks are timed; every other main-thread hook call (scope begin / end,
shader note, present stamp, pace stamps) is counted and priced at a per-call cost that `perf_hook_ns`
times once at init, since timing each call would double its cost. Not included: the `os.c` and `fs.c`
clock reads, which happen inside waits and reads that block anyway.
`plat_shutdown()` is reached by `quit_now` (`gfx.c:347-353`, window close and `g_quit_req`, so also
`ALBW_ROUTE ...;quit` and `ALBW_REPLAY_QUIT`), `entry.c:174`, the update handoff
(`menu.c:203`) and Reset game (`plat_restart`, `platform.c:2048-2081`). A process killed by a
signal SDL does not turn into `SDL_EVENT_QUIT` in time, or by `KILL`, prints no total.

**Slow-frame line** (`ALBW_FRAME_MS=<ms>`, replacing today's format; nothing parses the old one):

```
frame-ms: f=1234 92.00 ms: busy 86.10 (render 77.40: exec 74.00 frame_end 2.10 composite 0.90 scanout 0.40; blocked 0.40: sync 0.40; game 8.30) wait 5.90 (swap 1.20 pace 4.70) | top texpack_sync 70.20 | texpack_sync 70.20 tex_decode 2.10 frame_end 2.10 composite 0.90 exec 0.80 tex_upload 0.60 scanout 0.40 shader 0.30 | tex 3 shader 0c/1b | romfs 12 340KB 1.20 (main 0.00) | area 3:12->3:14
```

Printed when `frame_ms > lim` (new frame definition). `f` is the present's own `g_plat_frames`
(today's line prints the previous frame's number). Render components are inclusive; the cause list
after `top` is exclusive (there `exec`, `scanout`, `composite` and `frame_end` are each component's self
time, so `exec 74.00` before `top` and `exec 0.80` after it are the same scope's inclusive and self time), largest first, causes under 0.05 ms omitted. Only nonzero blocked kinds
are listed. In the `wait` part, `core_wait` and `other` appear only when nonzero (0.005 ms or more):
`wait 20.97 (swap 0.03 pace 16.32 core_wait 4.62)`. `0c/1b` = compiled / binary-loaded. Capped at 1000 lines per session, then one
`frame-ms: further lines suppressed`.

**Area-change marker** (review round 5): whenever a frame's area differs from the last known one (flag
`A`; both known), one line, whatever that frame's time and whether it is excluded:

```
perf: area 1:17->0:15 f=3526
```

`course:scene` before and after (4.3), and the present's `f`. It prints when `ALBW_PERF` is not 0 or
`ALBW_FRAME_MS` is set, is not counted against the `frame-ms:` cap, and carries no path or name. The
transition's hitches come about 135 frames after the change, so a suite finds them by windowing the
`frame-ms:` lines (or CSV rows) after each marker; the `area A->B` tag at the end of a `frame-ms:` line
appears only when the change frame is itself slow. The summary regex (`^perf: t=`) does not match it.

**Frame log CSV** (`ALBW_FRAME_LOG=<path>`): opened once in **append** mode (Reset game re-execs
with the same environment, `plat_restart`; each session starts with its own two header lines),
`setvbuf` full buffering (64 KB), flushed at each window close. `plat_shutdown()` writes any
delayed rows, then `fflush` and `fclose`. From Phase 3, rows are written **4 presents late** so
non-blocking GPU results can fill their own row; a result still missing then stays empty (Phase
1b writes rows immediately). Line 1, with values percent-encoded (`%`, space, `,`, `=`, control
bytes):

```
# albw-frame-log v1 build=<VERSION> gl=<GL_RENDERER> hz=<refresh> anchor_ticks_ns=<n> anchor_mono_ns=<n> game_ms=main-thread-derived
```

Line 2 names the v1 columns, in order (43 fields):

`frame,t_ms,frame_ms,busy_ms,wait_ms,swap_ms,swap0_ms,pace_ms,core_wait_ms,render_ms,exec_ms,scanout_ms,composite_ms,frame_end_ms,blocked_ms,gfx_wait_ms,wait_sync_ms,sleep_ms,sched_ms,game_ms,gpu_ms,gpu_pass_ms,shader_c,shader_b,shader_ms,tex_n,tex_decode_ms,tex_upload_ms,texpack_sync_ms,texpack_drain_ms,texpack_worker_ms,romfs_n,romfs_kb,romfs_ms,romfs_main_ms,lat_ms,lat_frames,lat_src,in2con_ms,os2pres_ms,area,top,flags`

`t_ms` is `t_pres` as `plat_ticks_ns() / 1e6`. Times are ms with 3 decimals; `render` component
columns are inclusive, cause columns (`shader_ms` .. `texpack_drain_ms`, the blocked kinds,
`romfs_main_ms`) exclusive; `area` is `course:scene`; `top` is the top-cause name; `lat_src` is
`event` or `script`. `flags` is a `|`-separated set: `S` shader compiled, `B` shader binary loaded,
`T` texture decode/upload, `P` texpack sync load, `D` texpack drain, `W` texpack worker busy, `R`
RomFS read (any thread), `M` RomFS read on the main thread, `A` area changed, `L` area load pending
(once confirmed, 4.3), `X` excluded, `V` state save/load, `F` speed not 100, `O` cause overlap
(4.4). Columns are only appended; any change bumps `v<N>`, and `perf_summary.py` reads columns by
name. Phase 1b leaves the GPU and latency columns empty.

### 4.8 Environment variables

| Variable | Default | Effect |
|---|---|---|
| `ALBW_PERF` | `1` | `0` turns off the summary, the total line and latency tracking; the scopes stay on only when `ALBW_FRAME_MS` is set (it needs them), otherwise every hook returns on one static flag; `2` prints every summary window. The off-thread producers (`os.c` main-thread waits, `fs.c` RomFS counters, the texpack worker) keep counting: they call no hook, and gating them would take a flag shared across translation units (4.9) |
| `ALBW_PERF_INTERVAL` | `10` | summary window in whole seconds, clamped to 1..3600 |
| `ALBW_FRAME_LOG` | unset | CSV path (4.7) |
| `ALBW_FRAME_MS` | unset | slow-frame breakdown threshold in ms, 0..100000 (existing name, new format) |
| `ALBW_GPU_TIMING` | `0` | `1`: GPU columns and summary fields; `2`: also a per-pass line every 600 presents |
| `ALBW_REPLAY_QUIT` | `0` | `1`: quit when the `ALBW_REPLAY` script ends (Phase 4) |

These are read once into statics in `perf.c`. Parse rules: unset or empty means the default;
numeric variables use `strtol` base 10, and a value with trailing junk or out of range is ignored
(default kept) with one notice line; `ALBW_REPLAY_QUIT` uses `pace_env_flag` (`pacing.h:346-349`).
A one-line notice is printed when a non-default value is active, as `platform.c:3079-3080` does. The
new names do not collide with existing ones (`ALBW_GPU`, `platform.c:952`, is a different switch).

### 4.9 Overhead budget

| Path | Budget | How it is checked |
|---|---|---|
| Default on, per frame (main thread) | at most 20 µs mean: about 2 × (requests + 8) `plat_ticks_ns` reads, one ring store, about 12 counter loads | `self=` in the total line; throughput A/B (below) |
| Main-thread `os.c` waits | two `clock_gettime` per wait, main thread only | A/B |
| Window close | at most 300 µs: copy, then `qsort` of at most 4096 floats, then at most one `fwrite` (`perf_emit`; an `fprintf` alone costs about 0.4 ms on Windows, section 3 item 7); runs after the primary swap (`perf_present_end`), so it never delays a present | `self=` max |
| `ALBW_FRAME_LOG` | at most 15 µs per frame plus buffered I/O; never an unbuffered write per frame | throughput A/B with the log on |
| `ALBW_GPU_TIMING` | at most 0.2 ms CPU per frame; never `glFinish`, and never reading a query that is not yet available | `gl_err` drain clean; A/B |
| Off-thread atomics | one relaxed `fetch_add` per RomFS read or texpack job | none (negligible) |

**Throughput A/B:** the same 3,600-frame replay at `ALBW_SPEED=0` (unpaced) **with the line
`vsync off` in the isolated `layout.cfg`** (key, space, value: `layout_load` needs two
whitespace-separated tokens and skips a `vsync=off` line, `layout.c:546`; swap interval comes from
the layout's vsync setting, not from speed, `platform.c:1341-1354`), with `ALBW_PERF=0` and with the
default, median of 3 runs each. A run counts only if its log shows `platform: vsync off: ... no
vsync` (`platform.c:1370`), i.e. an effective primary swap interval of 0. The default may lose at
most 1.0% of throughput, `ALBW_FRAME_LOG` at most 2.0%. Both arms run the producers (the two
`clock_gettime` per blocking main-thread wait, the clock reads and relaxed `fetch_add` per RomFS read or
texpack job), so the A/B measures the hooks and the summary, not the producers. Their cost is bounded
per operation and small beside the syscall, sleep or PNG lookup each one times.

**Agreement self-check** (Phase 4): albw's `frame_ms` against PresentMon's `MsBetweenPresents` on
one run, over the same QPC-aligned interval (4.6). The p50 must agree within 0.1 ms and the p99
within 0.5 ms.

### 4.10 GPU timing (Phase 3)

- **Queries:** `GL_TIMESTAMP` counters (`glQueryCounter`) only, never `GL_TIME_ELAPSED`.
  `interp_replay_frame` times with `GL_TIME_ELAPSED` and skips its timing when another query is
  open (`interp.c:877-886`); timestamps open no query, so interpolation telemetry is unaffected.
- **Placement:** frame start, before and after each `exec` request (summed into `scene`), around
  `scanout`, `composite` and `frame_end`, and before the swap. **No query call is made while
  `g_gl_err_window` is set** (the interpolation capture window, `render_cap_entry` ..
  `render_cap_end`, `render.c:6139-6186`, entered from `interp.c:703` / `762`, `gl.h:161-170`): while
  it is set, per-exec stamps are skipped and that frame's `scene` is the span between the stamps
  just outside the window. Pool of 128 queries per frame in a ring of 4 frames; when it runs out, the
  remaining `exec` pairs merge into one span.
- **Readback** only once `GL_QUERY_RESULT_AVAILABLE` is set on the frame's last query (pattern
  `ip_gpu_timer_poll`, `interp.c:829-844`); never `glFinish`.
- **Support:** core in desktop GL 3.3. GLES uses `GL_EXT_disjoint_timer_query` if present and drops
  frames with `GL_GPU_DISJOINT_EXT` set; otherwise the columns stay empty. llvmpipe / softpipe
  values are CPU rasterisation time, tagged `gpu=sw`. All GPU values are elapsed time, not busy time.
- **Errors:** at init, one query round-trip must leave `gl_err_take()` clean, else GPU timing turns
  itself off with one log line.
- **Per-pass line** (`ALBW_GPU_TIMING=2`, every 600 presents):
  `gpu: scene p50 4.10 p99 6.02 | scanout 0.21 | composite 0.35 | frame_end 0.12 | frame 4.90 (passes 4.80)`.

## 5. Delivery

Gates for every PR: `bash tools/run_host_tests.sh` (32- and 64-bit), which must still build and run
`texpack_async_test` (`texpack.c` alone), `render_shadow_test` (`render.c` without the platform
layer) and the `qt_c_compile` suite (`fe_plat.c`); no `albw_` / `ALBW_` stubs in `build/stubs.c`; no
exported `gl*` in `.dynsym`; `bash windows/build_windows.sh` reports `imports, all provided`; an
`ALBW_SS_AT=300:save:1,600:load:1` run plus a fresh-process load show no negative or over-1-s
`frame_ms` and flag the save and load frames `X`; `git diff --cached --check` clean (LF); review by a
different model family, both families recorded in the merge basis.

| Phase | PR content | Acceptance |
|---|---|---|
| **1a** (items 1, 3) | `native/platform/perfstats.h` (pure math, formatting, and the frame-record / discontinuity / window state machine); `native/platform/perf.c` (`#include`d in `platform.c`; thin glue: clocks, hooks, output); scope stack; scopes in `gfx.c`, `render.c`, `platform.c`; `os.c` main-thread waits; `texpack.c` / `fs.c` counters; `shader_note` helper; `frame_ms_trace` removed; `albw_perf_discontinuity` in `pace_restart`; `albw_perf_ss_saved` from `albw_ss_committed`; reset in `plat_ss_loaded`; total line in `plat_shutdown`; README env rows; `perfstats_test.c` | Host tests green (gates above); headless smoke shows at least one `perf:` line matching the regex; a dev run with `ALBW_ROUTE='...;quit'` shows a `perf: total` line; a forced hitch (`ALBW_NO_ASYNC_TEXPACK=1` with an HD pack) yields a `frame-ms:` line whose `top` is `texpack_sync`; in separate-window mode `swap0` appears and `game` does not absorb it; `ALBW_PERF=0` (without `ALBW_FRAME_MS`) prints no `perf:` line; throughput A/B within budget |
| **1b** (item 2) | `ALBW_FRAME_LOG` CSV writer (append, percent-encoded header, drain in `plat_shutdown`), with the GPU and latency columns reserved. **From review round 5 (R5-7):** the 1000-line `frame-ms:` session cap is spent in under a minute on hardware where most frames are slow; replace it with a per-window line budget whose suppressed count the summary prints, or make the CSV the record a suite reads | The CSV row count equals the included plus excluded presents; every row has 43 fields; a Reset game run yields two sessions in one file |
| **2** (item 4) | latency markers in `plat_poll`, `albw_perf_pad_read(hold)` (called after the `hid_input_blocked()` clear, `services.c:879`); latency columns; `lat50` / `lat95` | Scripted `ALBW_ROUTE 'press A'` rows show `lat_src=script` and `lat_frames` of 1 or more; on a manual keyboard run, `lat_ms` is no more than `frame_ms * 3` at p95 |
| **3** (item 5) | `igl_*` timer queries in `native/render` (new `gputime.c` or inside `render.c`); the 4-present row delay; GPU columns; the `gpu:` line. **From review round 5 (R5-6):** CPU scopes cannot attribute GPU-bound stalls (`scanout` is where the driver's sync lands), so this phase lands before Phase 4 gates on cause names; until it does, a suite gates transitions on frame time only and never on a `scanout` cause | No GL errors (`gl_err_drain` clean); interp telemetry and capture eligibility unchanged with `ALBW_GPU_TIMING=1` (interp counters equal on the same replay); GLES build compiles and leaves the columns empty; `gpu=sw` under llvmpipe |
| **4** (item 6) | `ALBW_REPLAY_QUIT`; `tools/bench.sh`, `tools/bench_windows.ps1`, `tools/perf_summary.py`; committed route under `tools/bench/` (LF); `docs/perf-benchmark.md` with the PresentMon method. **From review round 5 (R5-8):** the output cannot tell a cold run from a warm one, so the report records the driver shader cache and file cache state, measured outside the game, for each run (4.6) | The cold and warm runs finish unattended and write one report, and both logs show `replay: done after <N> frames` with the route's frame count (4.6); the cold run shows `shader_c > 0` and the warm run `shader_c == 0` (counting every site in 4.3); the PresentMon agreement self-check passes on Sean's machine |

## 6. Tests

- **Host logic:** `native/platform/test/perfstats_test.c`, compiled and run inside the
  `for m in "${ARCHES[@]}"` loop of `suite_platform_standalone` (`run_host_tests.sh:477-547`,
  `-std=gnu11 -O1 -Wall -Wextra -Werror`), so the suite count stays 19. Math cases: percentiles
  against hard-coded numpy type-7 values; `N` = 0, 1, 2; all-equal input; one 500 ms outlier; `low1`
  with ties at p99; time-weighted `fps`; `>20`, `>33`, `late`, `hitch` exactly at their thresholds;
  speed 0 printing `-`; histogram percentiles within one bin; 32-bit counter-wrap deltas; the 32-bit
  µs consume-stamp rebuild across a wrap, and a stamp older than `t_deq` left pending. State-machine cases (event sequences fed to
  `perfstats.h`): present / scope / discontinuity / save events produce the expected `X` frames and
  window contents; early window close on a full ring; the print policy (first window, heartbeat,
  late, fps change); nested scopes charge exclusive time, the render components' self times `>= 0`, causes sum to at most
  `busy`, overflow sets `O`; top-cause selection, including a 90 ms primary swap plus 4 ms of game work that must name `swap`; exact strings from the summary, total, frame-ms and
  CSV formatters (byte limits, percent-encoding, empty GPU and latency fields); a lone overflow-bin
  stall and a bin-bottom cluster in the session totals; the pacer's period across a speed change.
- **Wiring** (review round 4): `native/platform/test/perf_wiring_check.py`, run once by
  `suite_platform_standalone`, checks what the pure tests cannot: the swap-return stamp before
  `perf_present_end` and handed to the pacer, `perf_present_snap` before `albw_sched_block_begin`, no
  `pump()` inside a `gfx_wait` scope, and both smoke scripts' summary wait.
- **Python parity** (Phase 4): `tools/perf_summary.py` joins the `py_compile` list
  (`run_host_tests.sh:205-213`); an inline test checks it reproduces the C numbers on
  `tools/tests/fixtures/frame_log_v1.csv` (with two sessions) and parses a 20-line PresentMon
  fixture.
- **Headless smoke** (Phase 1a): the `tools/smoke_release.sh:98-104` launch (xvfb, llvmpipe,
  `ALBW_SHOT` at frame 900, about 15 s of play) with an isolated log. `ALBW_SHOT` only writes PPMs
  (`platform.c:2923-2965`) and the script then sends `TERM` and `KILL` 2 s later
  (`smoke_release.sh:39-43`), so the smoke checks **only periodic lines**: pass if
  `grep -E '^perf: t=[0-9]+ n=[0-9]+ fps=[0-9.]+ p50='` matches (the first window always prints).
  Both smoke scripts set `ALBW_PERF_INTERVAL=1` and wait for the screenshot **and** that line (within
  the timeout), so a low `--frame` / `-Frame` cannot stop a healthy run before the first window closes.
  The `perf: total` line and the CSV drain are checked in a separate dev run that ends with
  `ALBW_ROUTE='...;quit'`, not in the release smoke (AGENTS.md section 8). With `ALBW_FRAME_LOG`,
  line 1 starts `# albw-frame-log v1` and line 2 has 43 columns; with `ALBW_PERF=0` and no `ALBW_FRAME_MS`, no `perf:` line (with `ALBW_FRAME_MS`, the area markers still print).
- **Windows** (Phase 1a): `tools/smoke_release_windows.ps1` already reads `albw.log`
  (`smoke_release_windows.ps1:67`); it gains the same `perf:` regex check (D11). The `imports, all
  provided` gate covers the loader.
- **Overhead:** the 4.9 throughput A/B in WSL (llvmpipe) and on Windows (host GPU), results in the
  PR description.

## 7. Risks

- **`game_ms` is derived:** a missed blocking path (say an untimed driver stall inside `exec`)
  reads as game or render time. The CSV header says so; Phase 3 GPU columns expose driver-side
  stalls.
- **Core-0 contention:** another core-0 game thread doing a RomFS read or a decode holds the core
  and the main thread waits in `os.c`. This shows as `sched` (or `wait_sync`) with parallel `romfs`
  / `texpack_worker`, not as the cause; finding which thread held the core needs `ALBW_PROFILE`.
- **Scope cost grows with requests per frame;** near 200 requests the default path nears budget.
  `self=` shows it; the fallback is one `exec` scope per command list.
- **Latency is a lower bound** (4.5); Windows OS timestamps are coarse; simultaneous presses in one
  poll batch read as one sample.
- **PresentMon with GL** (Runtime=Other, kernel-side stamps) is unverified on Sean's machine; a GDI
  copy or composed present mode limits cross-port comparison to ports in the same mode.
- **Log growth:** a printed line is about 150 bytes. With the D3 print policy, clean play prints
  one line a minute (about 6.5 hours in the 60 KB clipboard copy); sustained stutter prints up to
  six a minute (about 65 minutes). Past that the clipboard copy loses the startup lines (GL renderer,
  settings); see D3.
- **Cold runs are only partly cold on Windows** (driver shader caches, OS file cache); reports say so.

## 8. Decisions

All twelve decisions were taken by Sean on 2026-12-12. D1, D2, D4, D5, D6, D7, D9 and D11 take the
recommendation as written; D3, D8, D10 and D12 record his choice below.

- **D1 (taken: recommendation):** a frame is primary-swap-call to primary-swap-call
  (`MsBetweenPresents`), not `plat_end_frame` entry as `ALBW_FRAME_MS` measures today; frame work
  starts after `albw_sched_block_end()`.
- **D2 (taken: recommendation):** 1% low = "1% low (avg)", `1000 / mean(frame_ms >= p99)`, always
  beside p99; percentile, integral and 0.1% variants only in benchmark reports.
- **D3 (taken: print on change plus once a minute):** the summary is on by default with 10 s
  windows, but a window prints only when it is the first, follows a pause, has late or >33 ms
  frames, changes fps by 1 or more, or 60 s have passed since the last printed line. `ALBW_PERF=2`
  prints every window. (Rejected alternatives: plain 10 s, plain 30 s, the `loader.c` head-plus-tail
  copy.)
- **D4 (taken: recommendation):** the summary names the worst frame's top cause
  (`max=41.20(texpack_sync)`), so default logs carry attribution without `ALBW_FRAME_MS`.
- **D5 (taken: recommendation):** change `ALBW_FRAME_MS` in place (same name, new format and frame
  definition), no compatibility mode; nothing parses the old line.
- **D6 (taken: recommendation):** input-latency tracking rides on `ALBW_PERF` (about one stamp per
  press) and shows in the summary only with at least 5 samples per window.
- **D7 (taken: recommendation):** GPU timing is opt-in only (`ALBW_GPU_TIMING`), `GL_TIMESTAMP`
  pairs, none inside the interpolation capture window; GLES uses `EXT_disjoint_timer_query` or
  leaves the columns empty.
- **D8 (taken: proposed route as the default for now, plus a follow-up):** the default benchmark
  route is a committed `ALBW_RECORD` file (input only, no game data): boot, new file, Link's house,
  the first two Hyrule Field area transitions, about 120 s. Sean also wants a more demanding game
  state, and `.state` save states break across releases (AGENTS.md section 2), so they cannot be
  benchmark fixtures. **Follow-up (after Phase 4's default route):** benchmark fixtures built from
  the game's own in-game save files (`SaveCommon.bin` plus `Save_N.bin`, in the game's format, which
  is stable across our builds, unlike `.state` files), saved at a demanding late-game spot and
  loaded through the normal file-select path, then driven by `ALBW_ROUTE` closed-loop steering or by
  an `ALBW_REPLAY` recorded from that load (4.6).
- **D9 (taken: recommendation):** add `ALBW_REPLAY_QUIT=1` (`qol_plat.c`) instead of killing the
  process on a log marker: clean exit code, and the CSV is drained in `plat_shutdown`. Exit 0 alone
  does not mean the route finished (divergence exits 0 too); the benchmark also requires the
  `replay: done after <N> frames` line (4.6).
- **D10 (taken: Sean joins Performance Log Users himself):** the PresentMon harness never
  self-elevates and never changes group membership; Sean adds himself to Performance Log Users once.
  The version is pinned in `docs/perf-benchmark.md`.
- **D11 (taken: recommendation):** add the `perf:` periodic-line grep to `tools/smoke_release.sh`
  and `tools/smoke_release_windows.ps1`: a log check on existing switches, not a game hook (AGENTS.md
  section 8); no `perf: total` check there (the smoke kills the process). A release without summary
  lines has a broken frame loop.
- **D12 (taken: split):** Phase 1 is split into **1a** (summary line and slow-frame breakdown, with
  attribution) and **1b** (CSV); the 4-present row delay moves to Phase 3.

## 9. Review log

### Round 1: internal Claude critique (2026-12-12)

Reviewer: Claude (same family as the author), so this round does **not** satisfy the cross-family
review requirement. Each finding was re-checked against `948cf0dc`.

| # | Finding | Ruling |
|---|---|---|
| R1-1 | (high) `blocked_ms` misses the main thread's `os.c` waits (sleep, arbiter, WaitSynchronization, core-turn), and `t_start` precedes `albw_sched_block_end` | **Applied.** Confirmed: the main game thread is core 0 in `os.c` (`os.c:317-325`), waits at `os.c:117`, `376`, `555`, `263`, `278`; `albw_sched_block_end` at `platform.c:3447` follows `g_work.start`. Added main-thread `os.c` wait totals (`wait_sync`, `sleep`, `sched`), `gfx_wait`, moved `t_start` after `albw_sched_block_end`, core-0 contention risk (4.1, 4.3, 7) |
| R1-2 | (high) PresentMon `MsCPUBusy` / `MsCPUWait` mapping wrong for GL | **Applied.** Mapping removed from 4.1 and the 4.6 comparison; `busy99` replaced by `work99` (busy minus blocked) |
| R1-3 | (high) weak defaults only in `render.c` break `texpack_async_test` | **Applied.** Confirmed `run_host_tests.sh:448-450`. Off-thread producers (`texpack.c`, `fs.c`, `os.c`) export counters and call no hook; gate names the three harnesses (3.3, 5) |
| R1-4 | (medium) nested scopes double-count; `render_other` can go negative | **Applied.** Confirmed `tp_drain` -> `tex_put_replacement` (`render.c:5011`), `tex_prewarm` -> `tex_upload` (`4950`). Exclusive self-time scope stack; test case added (4.3, 4.4, 6) |
| R1-5 | (medium) `texpack_worker` scope inside `lookup_hashed` also times synchronous loads | **Applied.** Confirmed `texpack.c:250` and `309`; scope moved to `tp_worker` |
| R1-6 | (medium) shader site list incomplete, `variant_finalize_pending` range wrong | **Applied.** Confirmed all sites by the `render_*_builds++` grep; one `shader_note` helper at every site; ranges fixed |
| R1-7 | (medium) latency consume marker is cross-thread and 64-bit; touch reader counted | **Applied.** 32-bit µs stamp, relaxed store, from a new `albw_perf_pad_read` called at `services.c:867` only; resolved on the main thread |
| R1-8 | (medium) Phase 2 metrics have no output format | **Applied.** `lat_frames`, `lat_src`, `in2con_ms`, `os2pres_ms` reserved in CSV v1; Phase 2 acceptance rewritten against them |
| R1-9 | (medium) smoke / quit-flush premises wrong | **Applied.** Confirmed `shot_maybe` never exits, `stop_pg` TERM then KILL, no SIGTERM handler in `native/`, `plat_shutdown` on every quit path including `menu.c:203` and `plat_restart`. Drain, close and total in `plat_shutdown`; CSV in append mode; release smoke checks periodic lines only; total checked in a dev `;quit` run |
| R1-10 | (medium) benchmark: cache vars are files, replay stalls at name entry, unpaced A/B still vsync-capped | **Applied.** Confirmed `render.c:1534-1560`, `services.c:412-414`, `platform.c:1341-1354`, `platform.c:3262`. File paths, `ALBW_NO_POPUP` / `ALBW_PLAYER_NAME`, `vsync=off` for the A/B, `-` for speed 0 |
| R1-11 | (medium) per-exec queries contradict the no-query-in-capture rule | **Applied.** No query while `g_gl_err_window` is set; outer stamps give `scene`; acceptance checks interp counters unchanged |
| R1-12 | (medium) default 10 s lines push startup diagnostics out of the 60 KB clipboard copy | **Applied** as the D3 print policy (change-driven plus 60 s heartbeat), with the loader head-plus-tail copy listed as an alternative for Sean |
| R1-13 | (low) wrong citations: atomics precedent, area poll location, `data_00709DF8` is a pointer, file-local weak extern, line drift | **Applied.** Citations fixed; area read as a validated dereference with its own weak extern, sampled in the present hook. Also found: the `+0x48` "pending" marker has no precedent in the code, so `L` waits for a Ghidra-confirmed field |
| R1-14 | (low) separate-window first swap untimed | **Applied.** `swap0` scope, counted as blocked; acceptance case added |
| R1-15 | (low) output formats ambiguous | **Applied.** Decimals per field, existing `pace:` mode names, percent-encoded header values, `t_ms` origin, `P` from the pacer, numeric parse rules |
| R1-16 | (low) no state-save detection mechanism | **Applied.** `albw_ss_committed` (already strong in `qol_plat.c:945`, called synchronously from `do_save`) calls `albw_perf_ss_saved` |
| R1-17 | (low) 1% low and GPU fields won't match PresentMon's numbers | **Applied.** Cross-port numbers only via `perf_summary.py` from raw CSVs; both 1% lows printed; GPU values labelled elapsed (`gpu_busy_ms` renamed `gpu_pass_ms`) |
| R1-18 | (low) Phase 1 carries later-phase machinery | **Applied.** Phase 1a / 1b split (D12); row delay moved to Phase 3. GPU and latency columns stay reserved in v1 so the format does not bump (R1-8) |
| R1-19 | (low) test gaps | **Applied in part.** State machine moved into `perfstats.h` with event-sequence tests; Windows smoke `perf:` grep; harness gates named. **Rejected:** adding an "imports, all provided" gate, which section 5 already lists |

### Round 2: Codex gpt-6.2-astra, medium (2026-12-12)

Reviewer: OpenAI Codex (a different model family from the author, Claude), so this round satisfies
the cross-family requirement for the SPEC. Adjudicated by Claude against `948cf0dc`; PresentMon
claim checked at the cited v2.5.1 README.

| # | Finding | Ruling | Evidence | Change made |
|---|---|---|---|---|
| R2-1 | (high) Windows benchmark can delete a live `update.req` via an inherited `ALBW_DATA_DIR` | **Confirmed** | `update_check.h:73-90`: `ALBW_DATA_DIR` outranks the portable folder, XDG and HOME; `loader.c:243-249` calls `DeleteFileA(req_file)` there on every launch; AGENTS.md section 7's list omits `ALBW_DATA_DIR`; `smoke_release_windows.ps1:45-50` already clears `ALBW_*` / `XDG_*` / `HOME` for this reason | 4.6: both bench scripts start from the smoke harness's cleared child environment, set `HOME` and `ALBW_DATA_DIR` in the temp dir, and `ALBW_NO_UPDATE_CHECK=1` |
| R2-2 | (high) swap or pacing hitch attributed to unrelated busy work | **Confirmed** | `frame_ms` includes swap(n-1) and pace(n-1) (4.1), placed inside the interval at `platform.c:3399-3400`, `3428`; 4.4 ranked only busy causes, and `game` qualified at >50% of `busy`, so 90 ms swap + 4 ms game gave `(game)` | 4.4: top cause ranks `swap`, `pace` and `wait_other` beside the busy causes; test case added (6) |
| R2-3 | (high) shader timer misses `glCompileShader` / `glLinkProgram` | **Confirmed** | `platform.c:197-206` compiles in `gl_shader_start`, `227-236` links in `gl_program_start`; the `*_finish` helpers only query status; async starts at `render.c:1140-1143`, `1429-1432` finish in a later frame | 4.3: the `shader` scope also times the start calls; each call's time goes to the frame that runs it, the count to the finalizing frame |
| R2-4 | (high) latency marker can acknowledge a press the game never received | **Confirmed** | 4.5 accepted any marker change since the last present, so a read between that present and the dequeue resolved the sample (negative `in2con`); `services.c:879` zeroes the status after the read when `hid_input_blocked()` | 4.5: pending button mask published by the main thread; `albw_perf_pad_read(out->hold)` after the blocked clear, first matching read wins by 32-bit compare-exchange; stamps before `t_deq` discarded; 4.3 thread-safety, Phase 2 row and tests updated. Generation counter not added: the mask plus the `t_con >= t_deq` check cover the race |
| R2-5 | (high) `Sleep(0)` counted as both `sleep` and `sched` | **Confirmed** | `os.c:118` sends `ns <= 0` to `sched_yield_turn` (`os.c:278-290`), which can wait for the core; 4.1 timed both functions whole | 4.1 / 4.3: `sleep` timer starts after the `ns <= 0` branch; outermost-only nesting depth for main-thread waits. Codex's suggested test not added as a `perfstats_test.c` case: the double count happens inside `os.c` and is invisible to `perfstats.h`; the depth guard makes it structurally impossible |
| R2-6 | (medium) A/B `vsync=off` line is silently ignored | **Confirmed** | `layout.c:546` needs two whitespace tokens, so `vsync=off` is skipped and the default `auto` (`layout.c:61`) stays; `platform.c:1341-1345` picks the swap interval from it | 4.9: the line is `vsync off`; a run counts only if the log shows `platform: vsync off: ... no vsync` (`platform.c:1370`) |
| R2-7 | (medium) failed replay can yield a successful benchmark report | **Confirmed** | `qol_plat.c:307-322` (divergence) and `:334-336` (parse error) set `g_quit_req`; `gfx.c:348-352` `quit_now` exits 0; only `QOL_RP_END` prints `replay: done after <N> frames` (`:330-332`) | 4.6: a run counts only with that line and `N` equal to the route's frame-line count; Phase 4 acceptance and D9 updated. Uses the existing EOF-only log line rather than a new marker |
| R2-8 | (medium) PresentMon command lacks a clock shared with the frame log | **Confirmed** | PresentMon v2.5.1 README: `CPUStartTime` is "the time since recording started" by default; `--qpc_time_ms` outputs "the query performance counter value converted to milliseconds" (`CPUStartQPCTime`); `loader.c:1488-1503` derives `CLOCK_MONOTONIC` from QPC | 4.6: `--qpc_time_ms` added; `perf_summary.py` maps `t_ms` through the header anchor onto QPC ms and compares the same interval; 4.9 self-check says so |

### Round 3: Phase 1a implementation review (2026-12-12)

An external review of the Phase 1a branch, adjudicated by Claude against the branch. Both model
families are recorded in the merge basis.

| # | Finding | Ruling | Change made |
|---|---|---|---|
| R3-1 | (high) `tools/smoke_release.sh` lost its executable bit (100755 to 100644), and `tools/release.sh:76` runs it directly | **Confirmed** (`git ls-files -s`) | Mode restored. `scripts_and_metadata` now fails when a script that `tools/release.sh` runs directly is not 100755 in the index (red first) |
| R3-2 | (medium) `self=` left out the scope hooks that 4.9 budgets | **Confirmed**. Before the fix, a diagnostic build measured 41-45 scope calls per frame at about 35 ns each, about 1.5 µs per frame missing from `self=1.1-1.5us` | `PsSelf` (`perfstats.h`, tested). Every main-thread hook call is counted and priced at a cost timed once at init (4.7). Throughput A/B run (section 10) |
| R3-3 | (medium) section 5 / Phase 1a gates not run | **Confirmed** | Gates run; results in section 10 |
| R3-4 | (low) `t_sched == g_main_sched` could fail after a fresh-process load | **Refuted** for same-build states. The main record is allocated at the same `pmem` address in every process. After a fresh-process load, a diagnostic printed `g_main_sched` (the loading process's record) and the restored `t_sched` (the saving process's record) as the same `0x48000050` | 4.1 documents the assumption |
| R3-5 | (low) per-present work runs between `t_pres` and the swap | **Confirmed**. Before the fix, a diagnostic measured `t_pres` to swap call at a mean of 15 µs and a maximum of 133-191 µs with `ALBW_FRAME_MS` lines | The record, the lines and the window close moved to `perf_present_end`, after the swap (4.3) |
| R3-6 | (low) SPEC text disagreed with the code | **Confirmed** | 4.1, 4.3, 4.7, 4.8 and 4.9 reconciled; section 10 added |
| R3-7 | (low) test gaps: `ps_hist_low1`, session `work99`, the counter-snapshot glue | **Confirmed**. The new `low1` test exposed a real error: 4.21 against an exact 4.07 (3.6%) on 1000 frames with long frames in the tail | `ps_hist_low1` now selects the tail by rank (4.2). `PsCounters` / `ps_counters_in` move the snapshot arithmetic out of `perf.c` into tested code |
| R3-8 | (low) the "19 suites" commit text is not an error | **Confirmed** (no change) | none |

### Round 4: Codex gpt-6.2-sol, high (2026-12-11)

Reviewer: OpenAI Codex gpt-6.2-sol at high effort (a different model family from the author, Claude), on
the Phase 1a branch at `be698424`. Adjudicated by Claude against the whole functions and their callers.
Every confirmed finding was fixed red first: `perfstats_test.c` cases, or the new
`perf_wiring_check.py` (section 6), or a smoke-script run, failed before the fix and pass after it.

| # | Finding | Ruling | Evidence | Change made |
|---|---|---|---|---|
| R4-1 | (high) `perf_present_end`'s work (a window close's sort, a `stderr` write) runs before the pacer's `now`, so a swap back in 0.4 ms can read as 0.6 ms and miss the 0.5 ms fast-swap signal that ends a late start | **Confirmed** | `plat_end_frame` called `perf_present_end()` right after the swap and sampled `now` later; `pace_to` tested `pace_swap_fast(g_work.end, now)` (`pacing.h`, `PACE_SWAP_FAST_NS` 0.5 ms); `self=` max is about 100 µs on llvmpipe, and Windows `stderr` is unbuffered (`loader.c:2436`) | `plat_end_frame` stamps the swap's return before the hook, passes it to `perf_present_end(t)` and through `frame_pace(now, swap_ret)` to `pace_to`'s fast-swap test (the Esc menu's own `pace_to` calls see 0 and use `now`, as before). The rest of the pacer keeps `now` |
| R4-2 | (medium) counters and the area are sampled after the swap, with the core released: worker activity during the swap lands in the frame that ended, and a course change during it can attach the new area (or a torn `{course, scene}`) to the old frame | **Confirmed** | `albw_sched_block_begin()` ran before the swap and `perf_present_end` read `perf_counters` / `perf_area` after it; the area's `s8` and `s32` are two separate reads of game memory that other game threads write while the main thread is out of the core | `perf_present_snap()` samples both before `albw_sched_block_begin()`, while the main thread holds the core; `perf_present_end` uses that snapshot |
| R4-3 | (medium) an `os.c` wait reached from `pump(false)` inside a vblank wait is counted as both `gfx_wait` and `wait_sync`, understating `game` / `work99` without raising `O` | **Confirmed** (mechanism); the specific `ALBW_ROUTE` course-change chain to `func_0049D884`'s lock was not traced end to end | both loops (`wait_vblank` and `wait_vblank_paced`; Codex named only the first) kept `PS_GFX_WAIT` open across `pump(false)`; `pump` runs `plat_poll`, which runs `route_step` and `dbg_tick` (game calls such as `dbg_warp`); `os.c`'s main-thread waits are counted independently of the scope stack | The `gfx_wait` scope now covers only each `sleep_ns`; the pump runs outside it (its own time reads as `game`, the untimed glue) |
| R4-4 | (medium) `ALBW_PERF=0` still pays for the producers' clock reads and atomics, and the off/on A/B leaves that cost out | **Refuted** as a defect (the premise is true) | 4.8 limits `ALBW_PERF=0` to the hooks and the summary; R1-3 made the producers hook-free on purpose (`texpack_async_test` builds `texpack.c` alone); 4.9 budgets them separately ("two `clock_gettime` per wait", "one relaxed `fetch_add` per RomFS read or texpack job"), each beside a syscall, sleep or PNG lookup it times. Gating them needs a flag shared by `os.c`, `fs.c`, `texpack.c` and `perf.c`, i.e. a new exported symbol | No code change. 4.8 and 4.9 now say the producers keep counting and the A/B does not measure them |
| R4-5 | (medium) the session histogram prices a lone overflow-bin stall at the bin midpoint (8.9 s reads as 5.45 s, `low1` 0.18 instead of 0.11), and bin-bottom clusters give percentiles above `max` | **Confirmed** | `ps_hist_rank` spread every bin's samples to `lo + (j + 0.5) / h * w` with the overflow width `max - 2000`, and `ps_hist_low1` used the same values; the red test gave `low1` 0.1835 (exact 0.1124) and, for 100 frames of 16.00 ms, `p99` 16.049 above `max` 16.00 | The top rank is `max` itself and no estimate exceeds it, in `ps_hist_rank` (percentiles, `work99`) and `ps_hist_low1` (4.2) |
| R4-6 | (medium) both smoke scripts stop 2 s after the screenshot, which a run with a low frame count reaches before the first 10 s window closes | **Confirmed** for a non-default `--frame` / `-Frame`; the default 900 frames (about 15 s) passes | `smoke_release.sh` and `smoke_release_windows.ps1` broke out of the wait loop on the screenshot alone and then required the summary; red: the old script with `--frame 120` against a stand-in for AppRun failed with `no perf: summary line` | Both set `ALBW_PERF_INTERVAL=1` (an existing switch, AGENTS.md section 8) and wait for the screenshot and the summary, within the timeout |
| R4-7 | (low) a speed change made in the input pump after the pacer ran (an `ALBW_ROUTE` `speed` step) judges the interval against the new period: 16.67 ms paced at 100 % reads late against a 400 % threshold | **Confirmed** | `route_step` sets `g_dbg_speed` during `plat_poll` (in `present_now` after `plat_end_frame`); `perf_present_end` read the live `perf_period_ns()` / `g_dbg_speed` for the interval that had already been paced | `perf_pace_end` records the period and speed `frame_pace` used (`ps_frame_paced(f, ns, period, speed)`); the next present judges its interval by them, and the live values apply only when no pacer ran (4.1) |

### Round 5: transitions on real hardware, Claude Fable 5.2 (2026-12-12)

Reviewer: Claude Fable 5.2 on `fcee7305`, with scripted area transitions on Windows 11, an RTX 3090 and
a Ryzen 5800X3D (render scale 8 and 2, `ALBW_FRAME_MS=20`). The same model family as the author, so this
round is not the cross-family review. Sean's decision: fix 1-5 in Phase 1a, record 6-8 in later phases.
Each fix failed a `perfstats_test.c` case or a `perf_wiring_check.py` check before it, except where noted.

| # | Finding | Ruling | Evidence | Change made |
|---|---|---|---|---|
| R5-1 | (fix before merge) `top` and the summary's `max=...(cause)` name `pace` for the pacer's ordinary sleep, which outranks any slow frame whose busy causes are each under 13-16 ms. Revises R2-2 | **Confirmed** | `ps_top_cause` ranked raw `pace`; f=4930 `33.43 ms: busy 17.09 (exec 15.77) ... pace 16.31 \| top pace 16.31` | `pace` competes only when `pace_ms > P` (the pacer's own period, 4.4). `test_pace_cause`: the logged frames, the session max cause, an oversleeping pacer |
| R5-2 | (fix before merge) the wait to get the app core back after the swap and pacing is unnamed `other` | **Confirmed** | `albw_sched_block_end()` (`os.c` `sched_acquire`) sits between the pacer and `perf_frame_start`; f=3526 `other 4.62` at area 1:17->0:15 | new wait-side cause `core_wait` (4.1, 4.3, 4.4, 4.7; CSV column `core_wait_ms`). Wiring check R5-2, `test_core_wait` |
| R5-3 | (fix before merge) an area change prints only when the change frame is itself slow, and the hitches come about 135 frames later | **Confirmed** | the `area A->B` tag lived only in `ps_format_frame_ms`, behind `frame_ms > lim` | `perf: area A->B f=N` at every change (4.7). Wiring check R5-3, marker strings in `test_strings` |
| R5-4 | (fix before merge) each printed line costs about 0.8 ms of main-thread time on Windows (`selfmax` 629-1192 µs, budget 300 µs) | **Confirmed**, mechanism traced | `loader.c` freopens stderr to `albw.log` and sets `_IONBF`; msvcrt's `fprintf` then writes a byte at a time. Measured with the loader's setup: 0.70 ms per 279-byte line, 0.38 ms per summary; one `fwrite` 6 µs | `perf_emit`: one `fwrite` per line (3, item 7; 4.9). Wiring check R5-4 (the five `fprintf` sites) |
| R5-5 | (should fix) `render_other` hides whether `exec` or `scanout` stalled | **Confirmed** | `render_other` summed the four components' self time; f=3661 (exec 56.10) and f=3665 (scanout 65.86) both read `top render_other` | each component's self time is its own cause, `exec` / `scanout` / `composite` / `frame_end` (4.4, 4.7). `test_render_component` |
| R5-6 | (follow-up) CPU scopes cannot attribute GPU-bound stalls: `scanout` is where the driver's sync lands, not where the time was spent | **Deferred to Phase 3** | `render_scanout` is one state query and one quad; at scale 8, 15-70 ms `scanout` frames vanish at scale 2 | Phase 3 row: GPU timestamps come before the Phase 4 benchmark suite gates on causes; until then transitions are gated on frame time only, never on a `scanout` cause |
| R5-7 | (follow-up) the 1000-line `frame-ms:` cap is spent in under a minute where most frames are slow, after which transitions go unreported | **Deferred to Phase 1b** | `PERF_FRAME_MS_LINES`, `perf.c` | Phase 1b row: a per-window line budget with the suppressed count in the summary, or the CSV as the record. The area markers (R5-3) are outside the cap already |
| R5-8 | (follow-up) the output cannot tell a cold run from a warm one (`shader 0c/0b` in both with `shader_loading start`; a revisit as slow as the first visit) | **Deferred to Phase 4** | the cold- and warm-cache runs | Phase 4 row: the benchmark records driver-cache and file-cache state outside the game (4.6) |


## 10. Phase 1a implementation notes

Where the code departs from rev 4 as first written (the text above is already updated):

1. **Main-thread identification** (4.1): the scheduler-record test replaces the `_Thread_local` flag, so
   the TLS layout does not change. The `os.c` timers start only where a call can block.
2. **Hooks.** Main-thread hooks act only on the thread that ran `plat_init`
   (`pthread_self() == g_perf.tid`); calls from other threads are ignored. The present, pace and
   frame-start hooks are `static` functions in `perf.c`, which `platform.c` includes; they are not
   `albw_perf_*` symbols.
3. **Present order** (4.3): the counters and the area are sampled before the core is released
   (`perf_present_snap`), only `t_pres` is stamped right before the swap, and the record is built after
   it from the swap-return stamp that the pacer's fast-swap test also reads (round 4).
4. **Shader scope placement** (4.3): in the platform GL helpers, not at each `render.c` site. One
   `shader_note(binary, counter)` helper keeps the debug counters and the perf counts together.
5. **Area pointer** (4.3): a strong `extern`, not weak.
6. **Summary length** (4.7): a 220-byte hard cap, not a 160-byte soft limit.
7. **Output additions** (4.7): the `frame-ms:` line adds `other` to the wait part when nonzero,
   `texpack_worker <ms> (parallel)`, `none` when no render cause reaches 0.05 ms, and `| overlap` for flag
   `O`. The total line adds `selfmax=`.
8. **`self=`** (4.7, 4.9): measured hooks plus counted, calibrated hook calls.
9. **Session `low1`** (4.2): selected by rank.
10. **`ALBW_PERF=0` with `ALBW_FRAME_MS`** (4.8): the scopes stay on for the slow-frame line.
11. **`fs.c`**: an `ALBW_FS_DELAY_US` delay counts as read time.
12. **`P` per interval** (4.1): from the pacer that paced it, not the setting at the present (round 4).
13. **`gfx_wait`** (4.3): the vblank loops' `sleep_ns` only; the event pump is outside the scope (round 4).
14. **Top cause** (4.4): `pace` competes only above the pacer's period (round 5, revising R2-2).
15. **`core_wait`** (4.1, 4.3): the app-core reacquire is its own wait-side cause (round 5).
16. **Area marker** (4.7): `perf: area A->B f=N` at every change (round 5).
17. **Output** (3, item 7): every line in one `fwrite` (`perf_emit`), not `fprintf` (round 5).
18. **Render self time** (4.4): one cause per component, `exec` / `scanout` / `composite` / `frame_end`,
    not `render_other` (round 5).

**Gate results** (WSL, llvmpipe under xvfb, isolated folders):

- `bash tools/run_host_tests.sh`: 21 passed, 0 failed (32 and 64 bit), including `perfstats_test`.
- `bash windows/build_windows.sh`: `270 imports, all provided`.
- `ALBW_SS_AT=300:save:1,600:load:1` in one process, and a save at 700 followed by a load at 400 in a
  fresh process (`ALBW_FRAME_MS=0`): the save and load frames are excluded (no `frame-ms:` line), and no
  `frame_ms` is negative. Frames over 1 s do appear after the fresh-process load (frames 402-405, up to
  8.9 s). They are real main-thread render time: `busy` is within 12 ms of `frame_ms`, almost all of it
  `exec`. Without a load, frames over 1 s appear the same way on first entry into the field scene
  (frame 430). On llvmpipe that is first-draw JIT work, not a timestamp error, so the gate's
  "over 1 s" clause cannot hold on llvmpipe.
- `ALBW_ROUTE='...;quit'` runs print `perf: total`. `ALBW_PERF=0` prints no `perf:` line.
- Forced hitch: `ALBW_NO_ASYNC_TEXPACK=1` with a synthetic pack of three 4000x4000 PNGs for the
  textures uploaded at frames 6, 11 and 12. Those three `frame-ms:` lines read `top texpack_sync`
  (234, 219, 257 ms), matching `ALBW_TEXPACK_LOG`'s 181-223 ms loads.
- Separate-window mode: `swap0` appears in the blocked part and is not counted as `game`.
- Throughput A/B (4.9). Setup: `ALBW_SPEED=0`, `vsync off` in the isolated `layout.cfg`, title screen,
  and 1500 frames timed between the route's `log` step at frame 300 and its quit. Runs were
  interleaved, three per arm. `ALBW_PERF=0` gave 19.08 / 19.34 / 19.47 fps (median 19.34); the default
  gave 19.28 / 19.44 / 19.91 fps (median 19.44). The default is not slower; the run-to-run spread on
  llvmpipe is about 2%, so the test resolves no difference under that, and the 1% budget is not
  contradicted. The default runs printed `self=2.82-3.13us/frame selfmax=101us`, inside the 20 µs /
  300 µs budgets. Under xvfb the display reports 0 Hz, so `plat_apply_vsync` sees no change and prints
  no `platform: vsync` line; the 4.9 log check therefore cannot be met there. Swap interval 0 is shown
  by its absence: with `vsync auto` the same setup prints `swap interval 1`. Host-GPU (Windows) A/B:
  not run (Sean's GPU was in use).
- `t_pres` to swap call, measured by a temporary diagnostic in the same `ALBW_FRAME_MS=25` 1500-frame
  run: before the fix, mean 15.0 µs and maximum 133 µs; after it, mean 0.04 µs and maximum 0.13 µs.
- After the round 4 fixes: host tests 21 passed, 0 failed (`perf_wiring_check` 0 failed, `perfstats_test`
  156 checks, 0 failed, 32 and 64 bit); no `albw_` / `ALBW_` / `rumble_` stubs; the same five exported
  `albw_perf_*` hooks. A default `ALBW_ROUTE='wait 900;quit'` run printed `perf:` lines and `perf: total ...
  self=3.32us/frame selfmax=64us`. `ALBW_SS_AT=300:save:1,600:load:1`: frames 300 and 600 excluded, no
  negative `frame_ms`. `ALBW_PACING_LEGACY=1` and `ALBW_PERF=0` runs as before. `tools/smoke_release.sh
  --only x11` against a stand-in for AppRun (`build/albw`, stderr appended to `last-run.log`): the old
  script at `--frame 120` reported `no perf: summary line`, the new one found nine; the new one at the
  default frame 900 passed.
- After the round 5 fixes (and the Codex gpt-6.3-astra xhigh pass on them): host tests 21 passed, 0 failed
  (`perfstats_test` 182 checks, `perf_wiring_check` 0 failed, 32 and 64 bit); 0 `albw_` / `ALBW_` / `rumble_`
  stubs; 0 exported `gl*`; the same five `albw_perf_*` exports; `windows/build_windows.sh`: `270 imports, all
  provided`. Headless (llvmpipe, offscreen): `perf: total` printed, no `top pace`, no `render_other`; the
  title's first area load read `wait 42.97 (swap 0.00 pace 8.34 core_wait 34.63) | top core_wait 34.63` with
  `romfs 77 4717KB` in parallel; a run with two real area changes printed exactly two `perf: area` markers.
- Host GPU (Windows 11, RTX 3090, Ryzen 5800X3D; Sean's layout at render scale 8 in isolated folders, his
  program cache copied; the display ran at 144 Hz, so `mode=soft`), the round-5 route of 7 scripted
  transitions, the same session, before (`fcee7305`) and after:

  | | before | after |
  |---|---|---|
  | `ALBW_FRAME_MS=20`: `self=` / `selfmax=` | 58.00 µs / 1426 µs (467 lines) | 4.79 µs / 237 µs (430 lines) |
  | default: `self=` / `selfmax=` | 3.43 µs / 744 µs | 2.97 µs / 259 µs |
  | `top` over the `frame-ms:` lines | `render_other` 304, `pace` 163 | `scanout` 401, `exec` 14, `wait_sync` 9, `core_wait` 4, `tex_decode` 1, `game` 1 |
  | transitions found | 2 of 7 (`area A->B` tags) | 7 of 7 (`perf: area` markers) |

  f=2758 (a RomFS burst, 85 reads, 6266 KB) read `other 9.78 | top pace 16.21` before and
  `core_wait 10.99 | top core_wait 10.99` after.
