#!/usr/bin/env python3
"""Source checks for the perf-metrics wiring that perfstats_test.c cannot see (docs/specs/SPEC-perf-metrics.md
4.3, review round 4): where the hooks sit relative to the swap, the scheduler core and the event pump, and the
smoke scripts' summary wait. Run from the repository root:  python3 native/platform/test/perf_wiring_check.py
"""
import re
import sys


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def body(src, head):
    """the brace-matched body of the first definition that starts with head"""
    i = src.find(head)
    if i < 0:
        return None
    i = src.find("{", i)
    depth = 0
    for j in range(i, len(src)):
        if src[j] == "{":
            depth += 1
        elif src[j] == "}":
            depth -= 1
            if depth == 0:
                return src[i:j + 1]
    return None


fails = []
plat = read("native/platform/platform.c")
perf = read("native/platform/perf.c")
gfx = read("native/sdk/gfx.c")

pef = body(plat, "void plat_end_frame(void)")
pto = body(plat, "static __attribute__((noinline)) void pace_to(")
pend = body(perf, "static void perf_present_end(")
if not (pef and pto and pend):
    sys.exit("perf wiring: plat_end_frame / pace_to / perf_present_end not found (renamed?)")

# R4-1: the pacer's fast-swap test reads the primary swap's own return, stamped before perf_present_end's
# telemetry work (sorting, stderr), not a clock read taken after it
m = re.search(r"SDL_GL_SwapWindow\(last\);\s*(\w+)\s*=\s*plat_ticks_ns\(\);\s*perf_present_end\(\1\);", pef)
if not m:
    fails.append("R4-1: plat_end_frame must stamp the swap return right after SDL_GL_SwapWindow(last) and hand "
                 "it to perf_present_end")
elif not re.search(r"frame_pace\(now,\s*%s\)" % re.escape(m.group(1)), pef):
    fails.append("R4-1: frame_pace must receive the swap-return stamp (%s) for the fast-swap test" % m.group(1))
if re.search(r"pace_swap_fast\(g_work\.end,\s*now\)", pto):
    fails.append("R4-1: pace_to's fast-swap test reads `now` (taken after the perf hook), not the swap return")

# R4-2: the off-thread counters and the area are sampled at the present boundary while the main thread still
# holds the core, not after the swap
snap = pef.find("perf_present_snap();")
blk = pef.find("albw_sched_block_begin();")
if snap < 0 or blk < 0 or snap > blk:
    fails.append("R4-2: perf_present_snap() must run in plat_end_frame before albw_sched_block_begin()")
if "perf_counters(" in pend or "perf_area(" in pend:
    fails.append("R4-2: perf_present_end samples counters / the area after the swap (use the snapshot)")

# R5-2 (Fable 5.2): the wait to get the app core back after the swap and pacing is its own cause (core_wait):
# stamped immediately before albw_sched_block_end(), ended by perf_frame_start() right after it
if not re.search(r"perf_core_wait_begin\(\);[^;{}]*?\balbw_sched_block_end\(\);\s*perf_frame_start\(\);", pef):
    fails.append("R5-2: plat_end_frame must call perf_core_wait_begin() immediately before albw_sched_block_end(), "
                 "then perf_frame_start()")

# R5-3 (Fable 5.2): a marker line at every area change, whatever the frame time: not only inside the slow-frame
# line (printed when that frame is itself over ALBW_FRAME_MS) or the summary
fm = body(pend, "if (g_perf.frame_ms_lim")
sm = body(pend, "if (g_perf.summary)")
if "ps_format_area_marker(" not in pend:
    fails.append("R5-3: perf_present_end prints no area-change marker (ps_format_area_marker)")
elif (fm and "ps_format_area_marker(" in fm) or (sm and "ps_format_area_marker(" in sm):
    fails.append("R5-3: the area-change marker is printed only for slow frames or with the summary")
elif not re.search(r"if \(fr\.flags & PF_A\)", pend):
    fails.append("R5-3: the area-change marker must print on the frame's A flag")

# R5-4 (Fable 5.2): each output line is one fwrite. On Windows stderr is unbuffered (_IONBF, loader.c) and
# redirected to albw.log, so msvcrt's fprintf writes it a byte at a time: about 0.7 ms per frame-ms line on
# the main thread, against fwrite's 6 us (measured, review round 5)
# (Codex round 5: every stderr write in perf.c, the start-up notices included)
for m in re.finditer(r"\bf?printf\s*\(\s*stderr|\bfputs\s*\(|\bputs\s*\(", perf):
    fails.append("R5-4: perf.c:%d writes to stderr directly (one write per byte on Windows); use perf_emit"
                 % (perf.count("\n", 0, m.start()) + 1))

# R4-3: no event pump inside an open gfx_wait scope (an os.c wait reached from the pump would be counted twice)
n = 0
for r in re.finditer(r"albw_perf_scope_begin\(PS_GFX_WAIT\);(.*?)albw_perf_scope_end\(PS_GFX_WAIT\);", gfx, re.S):
    n += 1
    if "pump(" in r.group(1):
        line = gfx.count("\n", 0, r.start()) + 1
        fails.append("R4-3: gfx.c:%d: pump() runs inside the PS_GFX_WAIT scope" % line)
if n < 2:
    fails.append("R4-3: expected the gfx_wait scopes of wait_vblank and wait_vblank_paced, found %d" % n)

# M104 (frame interpolation producer probes, PR #104 merged over the perf scopes): in present_now the per-screen
# readback sits in the scan-out loop (its screen target is still bound; VERIFY / HASH only), and the probes (a
# forced replay) run after the PS_SCANOUT scope has closed and before plat_end_frame (the frame boundary:
# perf_present_snap, the swap), so a replay is never charged to scanout nor to the next frame
pn = body(gfx, "static void present_now(")
if not pn:
    fails.append("M104: gfx.c present_now not found (renamed?)")
else:
    so = re.search(r"albw_perf_scope_begin\(PS_SCANOUT\);(.*?)albw_perf_scope_end\(PS_SCANOUT\);", pn, re.S)
    # the readback of screen s in the same loop body as that screen's plat_begin_screen(s) and render_scanout(s, ...)
    # (a second loop after the scan-outs would read the last-bound bottom target twice: Codex gpt-6.2-sol F7)
    loop = body(so.group(1), "for (int s = 0; s < 2; s++)") if so else None
    if not loop or not re.search(r"plat_begin_screen\(s\);.*render_scanout\(s,.*interp_producer_screen\(s,", loop, re.S) \
            or len(re.findall(r"interp_producer_screen\(", so.group(1))) != 1:
        fails.append("M104: present_now must read screen s back (interp_producer_screen(s, ...)) after its render_scanout, "
                     "in the same scan-out loop body, once")
    if not re.search(r"albw_perf_scope_end\(PS_SCANOUT\);\s*if \(probe\) interp_producer_present\(\);\s*"
                     r"plat_end_frame\(\);", pn):
        fails.append("M104: present_now must run interp_producer_present() between the end of the PS_SCANOUT "
                     "scope and plat_end_frame()")

# P2-1 (frame interpolation Phase 2, frame_rate 120): plat_sub_present draws the tick's second (canonical) composite
# after perf_present_begin stamped the present, so that composite's time is the present's (swap_ms): plat_composite
# must not open the PS_COMPOSITE scope for it (g_comp_repeat), or frame n's render time would count work after its
# own end, twice
pc = body(plat, "static void plat_composite(const Layout *l)")
if not pc or not re.search(r"if \(!g_comp_repeat\) albw_perf_scope_begin\(PS_COMPOSITE\);", pc) \
        or not re.search(r"if \(!g_comp_repeat\) albw_perf_scope_end\(PS_COMPOSITE\);", pc):
    fails.append("P2-1: plat_composite must leave the PS_COMPOSITE scope out for the repeat composite (g_comp_repeat)")
psp = body(plat, "static __attribute__((noinline)) void plat_sub_present(")
if not psp or "g_comp_repeat = 1;" not in psp:
    fails.append("P2-1: plat_sub_present must draw its composite with g_comp_repeat set")
if not re.search(r"perf_present_begin\(\);\s*if \(g_sub_tick\) plat_sub_present\(last\);[^\n]*\n\s*SDL_GL_SwapWindow\(last\);", pef):
    fails.append("P2-1: plat_end_frame must run plat_sub_present between perf_present_begin and the primary swap")
# P2-2: the repeat composite draws what the tick's first composite decided, calling nothing that counts per call:
# update_ui_banner_text spends the title toast's frame budget (update_ui.c toast_frames), so twice a tick would end it
# early. The repeat branch of menu_update_banner draws the text the first composite kept
mc = read("native/platform/menu.c")
mub = body(mc, "static MENU_NOINLINE void menu_update_banner(")
rep = re.search(r"if \(g_comp_repeat\) \{(.*?)\n    \}", mub or "", re.S)
if not rep or "update_ui_banner_text" in rep.group(1) or "goto draw" not in rep.group(1):
    fails.append("P2-2: menu_update_banner's g_comp_repeat branch must draw the kept text without update_ui_banner_text")
# P2-3 (Codex F9): ui_osd_draw runs in both composites of a frame_rate 120 tick. Its per-tick bookkeeping - the
# save-state note, the toast prune - must run in the first one only. The FPS pill counts every picture but game frames
# only in the first composite (pace_rate_note's repeat = g_comp_repeat), or it would read about 120 FPS for 60 game
# frames (PR #157 r2: it shows both, "60.0 FPS | 120 Hz")
osd = body(read("native/platform/ui_draw.c"), "static UI_DRAW_NOINLINE void ui_osd_draw(")
m = re.search(r"if \(!g_comp_repeat\) \{", osd or "")
once = body(osd[m.start():], "if (!g_comp_repeat)") if m else None
if not once or "albw_ss_note_seq()" not in once or "g_osd_count = live;" not in once \
        or (osd or "").count("pace_rate_note(&g_osd_rate, now, g_comp_repeat);") != 1 or "pace_rate_note" in once:
    fails.append("P2-3: ui_osd_draw must call pace_rate_note(&g_osd_rate, now, g_comp_repeat) once, outside "
                 "if (!g_comp_repeat), and read the save-state note and prune the toasts under it only")
# P2-4 (Codex F4): plat_init takes the DRM lease after plat_set_windows applied the swap intervals; the schedule's
# eligibility (plat_sub_window_ok: no 2:1 schedule with a lease) must be applied again once the lease is up
pin = body(plat, "int plat_init(") or ""
if not re.search(r"plat_lease_init\(\);\s*\n\s*if \(g_lease && plat_frame_rate\(\) == 120\) plat_apply_vsync\(\);", pin):
    fails.append("P2-4: plat_init must re-apply vsync (frame_rate 120's eligibility) after a successful plat_lease_init")
# P2-5 (Codex F5): a minimized or hidden top window shows nothing: no replay asked for it (plat_sub_alpha) and no
# in-between picture presented (plat_sub_show)
for head in ("static void plat_sub_alpha(void)", "static __attribute__((noinline)) int plat_sub_show(void)"):
    b = body(plat, head)
    if not b or "plat_sub_top_shown()" not in b:
        fails.append("P2-5: %s must check plat_sub_top_shown() (minimized / hidden top window)" % head)
# P2-6 (Codex F8): ALBW_RENDER_EARLY=0 runs no frame interpolation producer, so no in-between picture can be made:
# frame_rate 120 asks albw_gfx_render_early_enabled() (only then: frame_rate 60 calls nothing new)
fra = body(plat, "static __attribute__((noinline)) void plat_frame_rate_apply(") or ""
if not re.search(r"int interp = on && albw_gfx_render_early_enabled\(\);", fra):
    fails.append("P2-6: plat_frame_rate_apply must turn interpolation on for frame_rate 120 only with the early-render "
                 "producer (albw_gfx_render_early_enabled)")
# P2-7 (Codex F2): a driver that runs an adaptive interval for the 2:1 schedule (asked for plain 1) is not eligible
pav = body(plat, "static void plat_apply_vsync(void) {") or ""
if "plat_sub_apply(mode, hz, adaptive ? 0 : got);" not in pav or "try_adaptive && SDL_GL_SetSwapInterval(-want)" not in pav:
    fails.append("P2-7: plat_apply_vsync must try adaptive only where pace_vsync_ask allows it and hand the schedule an "
                 "adaptive interval as refused")

# R4-6: both smoke scripts ask for a 1 s summary window and wait for the summary as well as the screenshot
sh = read("tools/smoke_release.sh")
ps = read("tools/smoke_release_windows.ps1")
if not re.search(r"\bALBW_PERF_INTERVAL=1\b", sh):
    fails.append("R4-6: tools/smoke_release.sh does not set ALBW_PERF_INTERVAL=1")
if not re.search(r"\[\[ -s \$shot \]\][^\n]*PERF_RE", sh):
    fails.append("R4-6: tools/smoke_release.sh stops on the screenshot without waiting for the perf: summary")
if not re.search(r"ALBW_PERF_INTERVAL\s*=\s*'1'", ps):
    fails.append("R4-6: tools/smoke_release_windows.ps1 does not set ALBW_PERF_INTERVAL = '1'")
if not re.search(r"Test-Path \$bottom[^\n]*\$perfRe", ps):
    fails.append("R4-6: tools/smoke_release_windows.ps1 stops on the screenshot without waiting for the summary")

for f in fails:
    print("perf wiring: " + f, file=sys.stderr)
print("perf_wiring_check: %d failed" % len(fails))
sys.exit(1 if fails else 0)
